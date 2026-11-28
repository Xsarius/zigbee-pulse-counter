/*
 * Zigbee sleepy end device (ZBOSS, nRF Connect SDK Zigbee add-on).
 *
 * v0.4: two endpoints, one per physical input.
 *   EP 1: Basic + Identify + Metering + Counter config (0xFC10)
 *   EP 2: Metering + Counter config (0xFC10)
 * Metering CurrentSummationDelivered = channel total in base units (L or Wh);
 * UnitOfMeasure / Multiplier / Divisor / MeteringDeviceType follow the role.
 * EP 1 also has Power Configuration (battery voltage + percentage).
 * Channel configuration is restored from / saved to flash (storage.c).
 *
 * Joining, rejoin with backoff and leave handling come from zigbee_app_utils'
 * default signal handler.
 */
#include "zb_device.h"
#include "channel.h"
#include "pulse.h"
#include "storage.h"
#include "battery.h"
#include "policy.h"

#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>
#include <app_version.h>
#include <ram_pwrdn.h>

#include <zboss_api.h>
#include <zboss_api_addons.h>
#include <zigbee/zigbee_app_utils.h>
#include <zigbee/zigbee_error_handler.h>
#include <zb_nrf_platform.h>
#include <zb_transceiver.h>
#include <nrf_802154.h>

#ifdef CONFIG_ZIGBEE_FOTA
#include <zigbee/zigbee_fota.h>
#include <zephyr/dfu/mcuboot.h>
#include <zephyr/sys/reboot.h>
#endif

LOG_MODULE_REGISTER(zb_device, LOG_LEVEL_INF);

#define EP_IN1             1
#define EP_IN2             2
#define EP_OF(ch)          ((zb_uint8_t)((ch) + 1))
#define WC_DEVICE_ID       ZB_HA_METER_INTERFACE_DEVICE_ID   /* 0x0053 */
#define WC_DEVICE_VERSION  0

/* Basic cluster identity (ZCL strings: first byte = length) */
#define WC_MANUFACTURER    "SDKJ Kuba Jaloszynski"
#define WC_MODEL           "water-counter"
#define WC_HW_VERSION      1

#if !defined ZB_ED_ROLE
#error "zb_device.c must be built for the End Device role (CONFIG_ZIGBEE_ROLE_END_DEVICE)"
#endif

BUILD_ASSERT(CH_COUNT == PULSE_CHANNELS, "one channel per pulse input");

/* ------------------------------------------------------------ custom cluster glue */

#define ZB_ZCL_CLUSTER_ID_WC_CONFIG WC_CONFIG_CLUSTER_ID
static void wc_config_init_server(void);
#define ZB_ZCL_CLUSTER_ID_WC_CONFIG_SERVER_ROLE_INIT wc_config_init_server
#define ZB_ZCL_CLUSTER_ID_WC_CONFIG_CLIENT_ROLE_INIT ((zb_zcl_cluster_init_t)NULL)

/* ------------------------------------------------------------ attribute storage */

#define ZCL_STR(n) zb_char_t n[33]

static struct {
	zb_uint8_t zcl_version;
	zb_uint8_t app_version;
	zb_uint8_t stack_version;
	zb_uint8_t hw_version;
	ZCL_STR(mf_name);
	ZCL_STR(model_id);
	ZCL_STR(date_code);
	zb_uint8_t power_source;
	ZCL_STR(location_id);
	zb_uint8_t ph_env;
	ZCL_STR(sw_build_id);
	zb_uint16_t identify_time;
	/* Power Configuration (battery) */
	zb_uint8_t bat_voltage;         /* 100 mV units, 0xFF = unknown */
	zb_uint8_t bat_size;
	zb_uint8_t bat_quantity;
	zb_uint8_t bat_rated_voltage;   /* 100 mV units */
	zb_uint8_t bat_pct_remaining;   /* 0.5 % units, 0xFF = unknown */
	zb_uint32_t bat_alarm_state;
} dev;

/* Per-endpoint ZCL attribute storage */
struct ep_attrs {
	/* Metering */
	zb_uint48_t summ_delivered;
	zb_uint8_t status;
	zb_uint8_t unit_of_measure;
	zb_uint8_t summation_formatting;
	zb_uint8_t device_type;
	zb_int24_t instantaneous_demand;
	zb_uint8_t demand_formatting;
	zb_uint8_t historical_formatting;
	zb_uint24_t multiplier;
	zb_uint24_t divisor;
	/* Counter config */
	zb_uint8_t role;
	zb_uint32_t pulse_value;
	zb_uint48_t meter_reading;
	zb_uint16_t release_ms;
	zb_uint32_t pulse_count;
};

static struct ep_attrs ea[CH_COUNT];
static struct ch_cfg cfg[CH_COUNT];   /* authoritative channel configuration */

/* ------------------------------------------------------------ attribute lists */

ZB_ZCL_DECLARE_BASIC_ATTRIB_LIST_EXT(basic_attr_list,
	&dev.zcl_version, &dev.app_version, &dev.stack_version, &dev.hw_version,
	dev.mf_name, dev.model_id, dev.date_code, &dev.power_source,
	dev.location_id, &dev.ph_env, dev.sw_build_id);

ZB_ZCL_DECLARE_IDENTIFY_SERVER_ATTRIB_LIST(identify_attr_list, &dev.identify_time);

/* Declared by hand: ZBOSS' own list marks BatteryVoltage as not reportable, and
 * a Configure Reporting request for it would then be refused, which makes the
 * whole Zigbee2MQTT "configure" step fail. */
#define RO_REPORT (ZB_ZCL_ATTR_ACCESS_READ_ONLY | ZB_ZCL_ATTR_ACCESS_REPORTING)
ZB_ZCL_START_DECLARE_ATTRIB_LIST_CLUSTER_REVISION(power_config_attr_list, ZB_ZCL_POWER_CONFIG)
ZB_ZCL_SET_ATTR_DESC_M(ZB_ZCL_ATTR_POWER_CONFIG_BATTERY_VOLTAGE_ID, &dev.bat_voltage,
		       ZB_ZCL_ATTR_TYPE_U8, RO_REPORT)
ZB_ZCL_SET_ATTR_DESC_M(ZB_ZCL_ATTR_POWER_CONFIG_BATTERY_PERCENTAGE_REMAINING_ID,
		       &dev.bat_pct_remaining, ZB_ZCL_ATTR_TYPE_U8, RO_REPORT)
ZB_ZCL_SET_ATTR_DESC_M(ZB_ZCL_ATTR_POWER_CONFIG_BATTERY_SIZE_ID, &dev.bat_size,
		       ZB_ZCL_ATTR_TYPE_8BIT_ENUM, ZB_ZCL_ATTR_ACCESS_READ_ONLY)
ZB_ZCL_SET_ATTR_DESC_M(ZB_ZCL_ATTR_POWER_CONFIG_BATTERY_QUANTITY_ID, &dev.bat_quantity,
		       ZB_ZCL_ATTR_TYPE_U8, ZB_ZCL_ATTR_ACCESS_READ_ONLY)
ZB_ZCL_SET_ATTR_DESC_M(ZB_ZCL_ATTR_POWER_CONFIG_BATTERY_RATED_VOLTAGE_ID, &dev.bat_rated_voltage,
		       ZB_ZCL_ATTR_TYPE_U8, ZB_ZCL_ATTR_ACCESS_READ_ONLY)
ZB_ZCL_SET_ATTR_DESC_M(ZB_ZCL_ATTR_POWER_CONFIG_BATTERY_ALARM_STATE_ID, &dev.bat_alarm_state,
		       ZB_ZCL_ATTR_TYPE_32BITMAP, RO_REPORT)
ZB_ZCL_FINISH_DECLARE_ATTRIB_LIST;

#define DECLARE_METERING_LIST(name, a)                                                   \
	ZB_ZCL_DECLARE_METERING_ATTRIB_LIST_EXT(name, &(a).summ_delivered, &(a).status,    \
		&(a).unit_of_measure, &(a).summation_formatting, &(a).device_type,         \
		&(a).instantaneous_demand, &(a).demand_formatting,                         \
		&(a).historical_formatting, &(a).multiplier, &(a).divisor)

DECLARE_METERING_LIST(metering_attr_list_1, ea[0]);
DECLARE_METERING_LIST(metering_attr_list_2, ea[1]);

#define RW ZB_ZCL_ATTR_ACCESS_READ_WRITE
#define RO ZB_ZCL_ATTR_ACCESS_READ_ONLY
#define DECLARE_CONFIG_LIST(name, a)                                                          \
	ZB_ZCL_START_DECLARE_ATTRIB_LIST(name)                                                \
	ZB_ZCL_SET_ATTR_DESC_M(WC_CONFIG_ATTR_ROLE, &(a).role, ZB_ZCL_ATTR_TYPE_8BIT_ENUM, RW) \
	ZB_ZCL_SET_ATTR_DESC_M(WC_CONFIG_ATTR_PULSE_VALUE, &(a).pulse_value,                  \
			       ZB_ZCL_ATTR_TYPE_U32, RW)                                      \
	ZB_ZCL_SET_ATTR_DESC_M(WC_CONFIG_ATTR_METER_READING, &(a).meter_reading,              \
			       ZB_ZCL_ATTR_TYPE_U48, RW)                                      \
	ZB_ZCL_SET_ATTR_DESC_M(WC_CONFIG_ATTR_RELEASE_MS, &(a).release_ms,                    \
			       ZB_ZCL_ATTR_TYPE_U16, RW)                                      \
	ZB_ZCL_SET_ATTR_DESC_M(WC_CONFIG_ATTR_PULSE_COUNT, &(a).pulse_count,                  \
			       ZB_ZCL_ATTR_TYPE_U32, RO)                                      \
	ZB_ZCL_FINISH_DECLARE_ATTRIB_LIST

DECLARE_CONFIG_LIST(config_attr_list_1, ea[0]);
DECLARE_CONFIG_LIST(config_attr_list_2, ea[1]);

/* ZB_ZCL_CLUSTER_DESC pastes <cluster id token>_SERVER_ROLE_INIT, so the cluster
 * id must be passed as the bare token (not through another macro layer). */

static zb_zcl_cluster_desc_t ep1_clusters[] = {
	ZB_ZCL_CLUSTER_DESC(ZB_ZCL_CLUSTER_ID_BASIC, ZB_ZCL_ARRAY_SIZE(basic_attr_list, zb_zcl_attr_t),
			    (basic_attr_list), ZB_ZCL_CLUSTER_SERVER_ROLE, ZB_ZCL_MANUF_CODE_INVALID),
	ZB_ZCL_CLUSTER_DESC(ZB_ZCL_CLUSTER_ID_IDENTIFY,
			    ZB_ZCL_ARRAY_SIZE(identify_attr_list, zb_zcl_attr_t),
			    (identify_attr_list), ZB_ZCL_CLUSTER_SERVER_ROLE, ZB_ZCL_MANUF_CODE_INVALID),
	ZB_ZCL_CLUSTER_DESC(ZB_ZCL_CLUSTER_ID_POWER_CONFIG,
			    ZB_ZCL_ARRAY_SIZE(power_config_attr_list, zb_zcl_attr_t),
			    (power_config_attr_list), ZB_ZCL_CLUSTER_SERVER_ROLE, ZB_ZCL_MANUF_CODE_INVALID),
	ZB_ZCL_CLUSTER_DESC(ZB_ZCL_CLUSTER_ID_METERING,
			    ZB_ZCL_ARRAY_SIZE(metering_attr_list_1, zb_zcl_attr_t),
			    (metering_attr_list_1), ZB_ZCL_CLUSTER_SERVER_ROLE, ZB_ZCL_MANUF_CODE_INVALID),
	ZB_ZCL_CLUSTER_DESC(ZB_ZCL_CLUSTER_ID_WC_CONFIG,
			    ZB_ZCL_ARRAY_SIZE(config_attr_list_1, zb_zcl_attr_t),
			    (config_attr_list_1), ZB_ZCL_CLUSTER_SERVER_ROLE, ZB_ZCL_MANUF_CODE_INVALID),
};

static zb_zcl_cluster_desc_t ep2_clusters[] = {
	ZB_ZCL_CLUSTER_DESC(ZB_ZCL_CLUSTER_ID_METERING,
			    ZB_ZCL_ARRAY_SIZE(metering_attr_list_2, zb_zcl_attr_t),
			    (metering_attr_list_2), ZB_ZCL_CLUSTER_SERVER_ROLE, ZB_ZCL_MANUF_CODE_INVALID),
	ZB_ZCL_CLUSTER_DESC(ZB_ZCL_CLUSTER_ID_WC_CONFIG,
			    ZB_ZCL_ARRAY_SIZE(config_attr_list_2, zb_zcl_attr_t),
			    (config_attr_list_2), ZB_ZCL_CLUSTER_SERVER_ROLE, ZB_ZCL_MANUF_CODE_INVALID),
};

/* The ZBOSS macros token-paste their arguments: literal cluster counts. */
ZB_DECLARE_SIMPLE_DESC(5, 0);
ZB_AF_SIMPLE_DESC_TYPE(5, 0) simple_desc_ep1 = {
	EP_IN1, ZB_AF_HA_PROFILE_ID, WC_DEVICE_ID, WC_DEVICE_VERSION, 0, 5, 0,
	{ ZB_ZCL_CLUSTER_ID_BASIC, ZB_ZCL_CLUSTER_ID_IDENTIFY, ZB_ZCL_CLUSTER_ID_POWER_CONFIG,
	  ZB_ZCL_CLUSTER_ID_METERING, WC_CONFIG_CLUSTER_ID },
};

ZB_DECLARE_SIMPLE_DESC(2, 0);
ZB_AF_SIMPLE_DESC_TYPE(2, 0) simple_desc_ep2 = {
	EP_IN2, ZB_AF_HA_PROFILE_ID, WC_DEVICE_ID, WC_DEVICE_VERSION, 0, 2, 0,
	{ ZB_ZCL_CLUSTER_ID_METERING, WC_CONFIG_CLUSTER_ID },
};

BUILD_ASSERT(ARRAY_SIZE(ep1_clusters) == 5 && ARRAY_SIZE(ep2_clusters) == 2,
	     "update the simple descriptors");

/* EP 1 reports Metering + battery voltage / percentage / alarm state */
#define EP1_REPORT_ATTR_COUNT (ZB_ZCL_METERING_REPORT_ATTR_COUNT + 3)
static zb_zcl_reporting_info_t ep1_reporting[EP1_REPORT_ATTR_COUNT];
static zb_zcl_reporting_info_t ep2_reporting[ZB_ZCL_METERING_REPORT_ATTR_COUNT];

ZB_AF_DECLARE_ENDPOINT_DESC(wc_ep1, EP_IN1, ZB_AF_HA_PROFILE_ID, 0, NULL,
			    ZB_ZCL_ARRAY_SIZE(ep1_clusters, zb_zcl_cluster_desc_t), ep1_clusters,
			    (zb_af_simple_desc_1_1_t *)&simple_desc_ep1,
			    EP1_REPORT_ATTR_COUNT, ep1_reporting, 0, NULL);

ZB_AF_DECLARE_ENDPOINT_DESC(wc_ep2, EP_IN2, ZB_AF_HA_PROFILE_ID, 0, NULL,
			    ZB_ZCL_ARRAY_SIZE(ep2_clusters, zb_zcl_cluster_desc_t), ep2_clusters,
			    (zb_af_simple_desc_1_1_t *)&simple_desc_ep2,
			    ZB_ZCL_METERING_REPORT_ATTR_COUNT, ep2_reporting, 0, NULL);

#ifdef CONFIG_ZIGBEE_FOTA
BUILD_ASSERT(CONFIG_ZIGBEE_FOTA_ENDPOINT != EP_IN1 && CONFIG_ZIGBEE_FOTA_ENDPOINT != EP_IN2,
	     "OTA needs its own endpoint");
extern zb_af_endpoint_desc_t zigbee_fota_client_ep;
ZBOSS_DECLARE_DEVICE_CTX_3_EP(wc_ctx, wc_ep1, wc_ep2, zigbee_fota_client_ep);
#else
ZBOSS_DECLARE_DEVICE_CTX_2_EP(wc_ctx, wc_ep1, wc_ep2);
#endif

/* ------------------------------------------------------------ 24/48-bit helpers */

static void u48_set(zb_uint48_t *dst, uint64_t v)
{
	dst->low = (zb_uint32_t)(v & 0xFFFFFFFFu);
	dst->high = (zb_uint16_t)((v >> 32) & 0xFFFFu);
}

static uint64_t u48_get(const zb_uint48_t *src)
{
	return ((uint64_t)src->high << 32) | src->low;
}

static void u24_set(zb_uint24_t *dst, uint32_t v)
{
	dst->low = (zb_uint16_t)(v & 0xFFFFu);
	dst->high = (zb_uint8_t)((v >> 16) & 0xFFu);
}

/* ------------------------------------------------------------ channel <-> attributes */

static void set_zcl_str(zb_char_t *dst, const char *src)
{
	size_t len = MIN(strlen(src), 32);

	ZB_ZCL_SET_STRING_VAL(dst, src, len);
}

static void basic_attrs_init(void)
{
	dev.zcl_version = ZB_ZCL_VERSION;
	dev.app_version = (APP_VERSION_MAJOR << 4) | (APP_VERSION_MINOR & 0x0f);
	dev.stack_version = 0;
	dev.hw_version = WC_HW_VERSION;
	dev.power_source = ZB_ZCL_BASIC_POWER_SOURCE_BATTERY;
	dev.ph_env = ZB_ZCL_BASIC_ENV_UNSPECIFIED;
	set_zcl_str(dev.mf_name, WC_MANUFACTURER);
	set_zcl_str(dev.model_id, WC_MODEL);
	set_zcl_str(dev.date_code, __DATE__);
	set_zcl_str(dev.location_id, "");
	set_zcl_str(dev.sw_build_id, APP_VERSION_STRING);
	dev.identify_time = ZB_ZCL_IDENTIFY_IDENTIFY_TIME_DEFAULT_VALUE;

	dev.bat_voltage = 0xFF;                      /* unknown until first measurement */
	dev.bat_pct_remaining = 0xFF;
	dev.bat_size = ZB_ZCL_POWER_CONFIG_BATTERY_SIZE_OTHER;   /* CR2450: not in the ZCL list */
	dev.bat_quantity = 1;
	dev.bat_rated_voltage = 30;                  /* 3.0 V */
}

/* ------------------------------------------------------------ battery */

static atomic_t bat_pending;   /* (mv << 1) | low */

static void battery_cb(zb_uint8_t unused)
{
	ARG_UNUSED(unused);
	atomic_val_t v = atomic_get(&bat_pending);
	uint16_t mv = (uint16_t)(v >> 1);
	bool low = v & 1;
	zb_uint8_t volt = battery_voltage_zcl(mv);
	zb_uint8_t pct = battery_pct_x2(mv);
	zb_uint32_t alarm = low ? 0x00000001 : 0;   /* BatteryVoltageMinThreshold reached */

	ZB_ZCL_SET_ATTRIBUTE(EP_IN1, ZB_ZCL_CLUSTER_ID_POWER_CONFIG, ZB_ZCL_CLUSTER_SERVER_ROLE,
			     ZB_ZCL_ATTR_POWER_CONFIG_BATTERY_VOLTAGE_ID, &volt, ZB_FALSE);
	ZB_ZCL_SET_ATTRIBUTE(EP_IN1, ZB_ZCL_CLUSTER_ID_POWER_CONFIG, ZB_ZCL_CLUSTER_SERVER_ROLE,
			     ZB_ZCL_ATTR_POWER_CONFIG_BATTERY_PERCENTAGE_REMAINING_ID, &pct, ZB_FALSE);
	ZB_ZCL_SET_ATTRIBUTE(EP_IN1, ZB_ZCL_CLUSTER_ID_POWER_CONFIG, ZB_ZCL_CLUSTER_SERVER_ROLE,
			     ZB_ZCL_ATTR_POWER_CONFIG_BATTERY_ALARM_STATE_ID, (zb_uint8_t *)&alarm, ZB_FALSE);
}

void zb_device_set_battery(uint16_t mv, bool low)
{
	atomic_set(&bat_pending, ((atomic_val_t)mv << 1) | (low ? 1 : 0));
	ZB_SCHEDULE_APP_CALLBACK(battery_cb, 0);
}

static void flow_reset(uint8_t ch);

/* Copy cfg -> config + metering attributes, arm the input. ZBOSS thread only. */
static void apply_channel(uint8_t ch)
{
	struct ep_attrs *a = &ea[ch];
	struct ch_metering m = ch_metering(cfg[ch].role);

	a->role = cfg[ch].role;
	a->pulse_value = cfg[ch].pulse_value;
	a->release_ms = cfg[ch].release_ms;
	a->unit_of_measure = m.unit_of_measure;
	a->device_type = m.device_type;
	u24_set(&a->multiplier, m.multiplier);
	u24_set(&a->divisor, m.divisor);
	a->summation_formatting = m.summation_formatting;
	a->demand_formatting = m.summation_formatting;
	a->historical_formatting = m.summation_formatting;

	/* Re-arming restarts the debounce and could drop a pulse being confirmed,
	 * so only do it when the input settings really changed. */
	static struct { bool valid, enabled; uint16_t release_ms; } armed[CH_COUNT];
	bool enabled = cfg[ch].role != CH_ROLE_DISABLED;

	if (!armed[ch].valid || armed[ch].enabled != enabled ||
	    armed[ch].release_ms != cfg[ch].release_ms) {
		if (pulse_configure(ch, enabled, cfg[ch].release_ms) == 0) {
			armed[ch].valid = true;
			armed[ch].enabled = enabled;
			armed[ch].release_ms = cfg[ch].release_ms;
		}
	}
	flow_reset(ch);   /* a new role or pulse value makes the old interval meaningless */
	LOG_INF("IN%u: role %s, pulse value %u, release %u ms", ch + 1,
		ch_role_name(cfg[ch].role), cfg[ch].pulse_value, cfg[ch].release_ms);
}

/* Recompute the total and set CurrentSummationDelivered (triggers reporting). */
static void update_total(uint8_t ch)
{
	uint32_t pulses = pulse_count(ch);
	uint64_t total = ch_total(&cfg[ch], pulses);
	zb_uint48_t total48;

	u48_set(&total48, total);
	ea[ch].pulse_count = pulses;
	ea[ch].meter_reading = total48;
	if (cfg[ch].role == CH_ROLE_DISABLED) {
		return;
	}
	ZB_ZCL_SET_ATTRIBUTE(EP_OF(ch), ZB_ZCL_CLUSTER_ID_METERING, ZB_ZCL_CLUSTER_SERVER_ROLE,
			     ZB_ZCL_ATTR_METERING_CURRENT_SUMMATION_DELIVERED_ID,
			     (zb_uint8_t *)&total48, ZB_FALSE);
	LOG_INF("IN%u total %llu (%u pulses)", ch + 1, (unsigned long long)total, pulses);
}

/*
 * Flow: Metering InstantaneousDemand in base units per hour (L/h; W for heat),
 * from the time between the last two pulses. With 10 L pulses it is the average
 * over the last 10 L. The first pulse after a pause only starts the clock; zero
 * is reported when the next pulse is overdue (ch_flow_zero_after_ms).
 */
#define FLOW_MAX_GAP_MS (CONFIG_APP_FLOW_MAX_GAP_S * 1000U)

static atomic_t pulse_ms[CH_COUNT];      /* uptime of the newest pulse, set at the input */
static uint32_t flow_last_ms[CH_COUNT];
static bool flow_have_last[CH_COUNT];
static uint32_t flow_now[CH_COUNT];      /* value in the attribute */
static struct k_work_delayable flow_zero_work[CH_COUNT];

static void set_flow(uint8_t ch, uint32_t per_hour)
{
	zb_int24_t v = { .low = (zb_uint16_t)(per_hour & 0xFFFFu),
			 .high = (zb_int8_t)((per_hour >> 16) & 0x7Fu) };

	if (flow_now[ch] == per_hour || cfg[ch].role == CH_ROLE_DISABLED) {
		return;
	}
	flow_now[ch] = per_hour;
	ZB_ZCL_SET_ATTRIBUTE(EP_OF(ch), ZB_ZCL_CLUSTER_ID_METERING, ZB_ZCL_CLUSTER_SERVER_ROLE,
			     ZB_ZCL_ATTR_METERING_INSTANTANEOUS_DEMAND_ID, (zb_uint8_t *)&v, ZB_FALSE);
	LOG_INF("IN%u flow %u /h", ch + 1, per_hour);
}

static void flow_zero_cb(zb_uint8_t ch)
{
	flow_have_last[ch] = false;
	set_flow(ch, 0);
}

static void flow_zero_handler(struct k_work *w)
{
	struct k_work_delayable *d = k_work_delayable_from_work(w);

	ZB_SCHEDULE_APP_CALLBACK(flow_zero_cb, (zb_uint8_t)(d - flow_zero_work));
}

static void flow_reset(uint8_t ch)
{
	k_work_cancel_delayable(&flow_zero_work[ch]);
	flow_have_last[ch] = false;
	set_flow(ch, 0);
}

static void flow_on_pulse(uint8_t ch, uint32_t t)
{
	uint32_t wait = FLOW_MAX_GAP_MS;

	if (flow_have_last[ch]) {
		uint32_t dt = t - flow_last_ms[ch];

		set_flow(ch, ch_flow_per_hour(cfg[ch].pulse_value, dt, FLOW_MAX_GAP_MS));
		wait = ch_flow_zero_after_ms(dt, FLOW_MAX_GAP_MS);
	}
	flow_last_ms[ch] = t;
	flow_have_last[ch] = true;
	k_work_reschedule(&flow_zero_work[ch], K_MSEC(wait));
}

static void pulse_cb(zb_uint8_t ch)
{
	update_total(ch);
	flow_on_pulse(ch, (uint32_t)atomic_get(&pulse_ms[ch]));
}

void zb_device_pulse(uint8_t ch)
{
	if (ch < CH_COUNT) {
		atomic_set(&pulse_ms[ch], (atomic_val_t)k_uptime_get_32());
		ZB_SCHEDULE_APP_CALLBACK(pulse_cb, ch);
	}
}

static void refresh_all_cb(zb_uint8_t unused)
{
	ARG_UNUSED(unused);
	for (uint8_t ch = 0; ch < CH_COUNT; ch++) {
		apply_channel(ch);
		update_total(ch);
	}
}

void zb_device_refresh_all(void)
{
	ZB_SCHEDULE_APP_CALLBACK(refresh_all_cb, 0);
}

static void config_defaults_cb(zb_uint8_t unused)
{
	for (uint8_t ch = 0; ch < CH_COUNT; ch++) {
		ch_defaults(ch, &cfg[ch]);
	}
	refresh_all_cb(unused);
}

void zb_device_config_defaults(void)
{
	ZB_SCHEDULE_APP_CALLBACK(config_defaults_cb, 0);
}

/* ------------------------------------------------------------ config cluster handlers */

static zb_ret_t config_check_value(zb_uint16_t attr_id, zb_uint8_t endpoint, zb_uint8_t *value)
{
	if (endpoint < EP_IN1 || endpoint > EP_IN2) {
		return RET_ERROR;
	}
	switch (attr_id) {
	case WC_CONFIG_ATTR_ROLE:
		return ch_role_valid(*value) ? RET_OK : RET_OUT_OF_RANGE;
	case WC_CONFIG_ATTR_PULSE_VALUE: {
		uint32_t v;

		memcpy(&v, value, sizeof(v));
		return ch_pulse_value_valid(v) ? RET_OK : RET_OUT_OF_RANGE;
	}
	case WC_CONFIG_ATTR_RELEASE_MS: {
		uint16_t v;

		memcpy(&v, value, sizeof(v));
		return ch_release_valid(v) ? RET_OK : RET_OUT_OF_RANGE;
	}
	case WC_CONFIG_ATTR_METER_READING:
		return RET_OK;   /* any uint48 */
	default:
		return RET_ERROR;
	}
}

/*
 * Written values are copied in the write hook and applied afterwards. They must
 * not be read back from the attribute storage: a pulse (update_total) or another
 * write in the same frame (apply_channel) would overwrite it first.
 * Hook and callback both run in the ZBOSS thread.
 */
static struct {
	uint8_t mask;   /* BIT(attr id) */
	uint8_t role;
	uint32_t pulse_value;
	uint64_t meter_reading;
	uint16_t release_ms;
} pending[CH_COUNT];

static void config_apply_cb(zb_uint8_t ch)
{
	uint8_t mask = pending[ch].mask;
	uint32_t pulses = pulse_count(ch);

	pending[ch].mask = 0;
	if (mask == 0) {
		return;   /* already applied together with an earlier write */
	}
	/* role first: it may reset pulse value and offset */
	if (mask & BIT(WC_CONFIG_ATTR_ROLE)) {
		ch_set_role(&cfg[ch], pending[ch].role);
	}
	if (mask & BIT(WC_CONFIG_ATTR_PULSE_VALUE)) {
		ch_set_pulse_value(&cfg[ch], pulses, pending[ch].pulse_value);
	}
	if (mask & BIT(WC_CONFIG_ATTR_METER_READING)) {
		ch_set_reading(&cfg[ch], pulses, pending[ch].meter_reading);
	}
	if (mask & BIT(WC_CONFIG_ATTR_RELEASE_MS)) {
		cfg[ch].release_ms = pending[ch].release_ms;
	}
	LOG_INF("IN%u: config written (mask 0x%02x)", ch + 1, mask);
	apply_channel(ch);
	update_total(ch);
	storage_save_cfg(ch, &cfg[ch]);
}

static void config_write_hook(zb_uint8_t endpoint, zb_uint16_t attr_id, zb_uint8_t *new_value,
			      zb_uint16_t manuf_code)
{
	ARG_UNUSED(manuf_code);

	if (endpoint < EP_IN1 || endpoint > EP_IN2) {
		return;
	}
	uint8_t ch = endpoint - 1;

	switch (attr_id) {
	case WC_CONFIG_ATTR_ROLE:
		pending[ch].role = *new_value;
		break;
	case WC_CONFIG_ATTR_PULSE_VALUE:
		memcpy(&pending[ch].pulse_value, new_value, sizeof(uint32_t));
		break;
	case WC_CONFIG_ATTR_METER_READING: {
		zb_uint48_t v;

		memcpy(&v, new_value, sizeof(v));
		pending[ch].meter_reading = u48_get(&v);
		break;
	}
	case WC_CONFIG_ATTR_RELEASE_MS:
		memcpy(&pending[ch].release_ms, new_value, sizeof(uint16_t));
		break;
	default:
		return;
	}
	pending[ch].mask |= BIT(attr_id);
	ZB_SCHEDULE_APP_CALLBACK(config_apply_cb, ch);
}

static void wc_config_init_server(void)
{
	/* called once per endpoint that has the cluster; the second call returns
	 * RET_ALREADY_EXISTS, which is fine */
	(void)zb_zcl_add_cluster_handlers(WC_CONFIG_CLUSTER_ID, ZB_ZCL_CLUSTER_SERVER_ROLE,
					  config_check_value, config_write_hook, NULL);
}

/* ------------------------------------------------------------ network state */

static atomic_t net_state = ATOMIC_INIT(ZB_NET_IDLE);
static zb_state_cb_t state_cb;
static zb_identify_cb_t identify_cb;

static void set_state(enum zb_net_state s)
{
	if (atomic_set(&net_state, s) != s) {
		static const char *const names[] = { "idle", "joining", "joined" };

		LOG_INF("network: %s", names[s]);
		if (state_cb) {
			state_cb(s);
		}
	}
}

enum zb_net_state zb_device_state(void)
{
	return (enum zb_net_state)atomic_get(&net_state);
}

/* Joining timed out: an attempt that was still running may end later, and must
 * not look like a new one. Cleared by anything that really starts joining. */
static atomic_t gave_up;

bool zb_device_radio_busy(void)
{
	return zb_device_state() == ZB_NET_JOINING || zb_trans_is_active() == ZB_TRUE;
}

static void joining_started(void);

/*
 * Rejoin retry: zigbee_app_utils gives up after CONFIG_ZIGBEE_DEV_REJOIN_TIMEOUT_MS
 * and then waits for user input. Unattended at the meter nobody presses the
 * button, and a coordinator that was away longer than that (restart, update,
 * dongle replugged) would lose the device for good. A device that has a network
 * tries again by itself, with a growing delay. A factory-new one (never joined,
 * or left on purpose) keeps waiting for the button, so it never joins a
 * stranger's open network on its own.
 */
static uint32_t retry_delay_s = CONFIG_APP_ZB_REJOIN_RETRY_FIRST_S;

static void rejoin_retry_cb(zb_uint8_t param)
{
	ARG_UNUSED(param);

	if (ZB_JOINED() || !atomic_get(&gave_up) || zb_bdb_is_factory_new()) {
		return;
	}
	LOG_INF("rejoin retry (next in %u s if it fails)",
		MIN(retry_delay_s * 2U, CONFIG_APP_ZB_REJOIN_RETRY_MAX_S));
	retry_delay_s = MIN(retry_delay_s * 2U, CONFIG_APP_ZB_REJOIN_RETRY_MAX_S);
	user_input_indicate();
	joining_started();
}

static void rejoin_retry_handler(struct k_work *w)
{
	ZB_SCHEDULE_APP_CALLBACK(rejoin_retry_cb, 0);
}
static K_WORK_DELAYABLE_DEFINE(rejoin_retry, rejoin_retry_handler);

static void join_timeout_handler(struct k_work *w)
{
	if (zb_device_state() == ZB_NET_JOINING) {
		LOG_WRN("joining timed out - retry in %u s if there is a network, "
			"else press the button", retry_delay_s);
		atomic_set(&gave_up, 1);
		set_state(ZB_NET_IDLE);
		k_work_reschedule(&rejoin_retry, K_SECONDS(retry_delay_s));
	}
}
static K_WORK_DELAYABLE_DEFINE(join_timeout, join_timeout_handler);

static void joining_started(void)
{
	atomic_set(&gave_up, 0);
	k_work_cancel_delayable(&rejoin_retry);
	set_state(ZB_NET_JOINING);
	k_work_reschedule(&join_timeout, K_MSEC(CONFIG_ZIGBEE_DEV_REJOIN_TIMEOUT_MS));
}

/*
 * ZBOSS leaves the receiver on (about 5 mA) after a failed join attempt, also when
 * RxOnWhenIdle is off, and it stays on until the next successful join. Switch it
 * off; the next scan switches it back on.
 *
 * Runs once per failed attempt, 200 ms after it: the next one starts at least 1 s
 * after it (zigbee_app_utils' back-off), so this never cuts into a scan.
 */
#define RADIO_OFF_DELAY_MS 200
#define RADIO_OFF_TRIES    3

static void radio_off_cb(zb_uint8_t tries_left)
{
	if (zb_device_state() == ZB_NET_JOINED) {
		return;
	}
	zb_trans_enter_sleep();
	if (nrf_802154_sleep_if_idle() == NRF_802154_SLEEP_ERROR_NONE) {
		LOG_DBG("radio off until the next attempt");
	} else if (tries_left > 1) {
		ZB_SCHEDULE_APP_ALARM(radio_off_cb, tries_left - 1,
				      ZB_MILLISECONDS_TO_BEACON_INTERVAL(RADIO_OFF_DELAY_MS));
	} else {
		LOG_WRN("radio busy, left on");
	}
}

static void join_attempt_failed(void)
{
	ZB_SCHEDULE_APP_ALARM_CANCEL(radio_off_cb, ZB_ALARM_ANY_PARAM);
	ZB_SCHEDULE_APP_ALARM(radio_off_cb, RADIO_OFF_TRIES,
			      ZB_MILLISECONDS_TO_BEACON_INTERVAL(RADIO_OFF_DELAY_MS));
	if (!atomic_get(&gave_up) && zb_device_state() != ZB_NET_JOINING) {
		joining_started();
	}
}

static void poll_fast(zb_uint16_t seconds)
{
	zb_zdo_pim_start_turbo_poll_continuous((zb_time_t)seconds * 1000U);
	/* The continuous mode only takes over after the pending long poll (up to
	 * 30 s), but the parent keeps a queued frame for only ~7.7 s: a request
	 * sent right after the press expired before the first poll. Poll now.
	 */
	zb_zdo_pim_start_turbo_poll_packets(1);
}

/* ------------------------------------------------------------ over-the-air update */

#ifdef CONFIG_ZIGBEE_FOTA

/* Settings writes are asynchronous: give them time before the reset. */
static void reboot_handler(struct k_work *w)
{
	if (IS_ENABLED(CONFIG_RAM_POWER_DOWN_LIBRARY)) {
		power_up_unused_ram();   /* MCUboot needs the RAM banks we switched off */
	}
	sys_reboot(SYS_REBOOT_COLD);
}
static K_WORK_DELAYABLE_DEFINE(reboot_work, reboot_handler);

static void reboot_soon(void)
{
	storage_save_counts_now();
	k_work_reschedule(&reboot_work, K_SECONDS(3));
}

static void ota_evt_handler(const struct zigbee_fota_evt *evt)
{
	switch (evt->id) {
	case ZIGBEE_FOTA_EVT_PROGRESS: {
		static int last_step = -1;
		int step = evt->dl.progress / 10;

		if (step != last_step) {      /* every 10 %: see how the battery copes */
			last_step = step;
			LOG_INF("OTA %d %%", evt->dl.progress);
			battery_check_load();
		}
		break;
	}
	case ZIGBEE_FOTA_EVT_FINISHED:
		LOG_INF("OTA downloaded, rebooting into MCUboot");
		reboot_soon();
		break;
	case ZIGBEE_FOTA_EVT_ERROR:
		LOG_ERR("OTA transfer failed");
		break;
	}
}

/* Decline an update the battery may not survive, stop one that drains it. Declining
 * is how Nordic's library refuses a downgrade; stopping is how it reports a bad block. */
static bool ota_refused(zb_zcl_device_callback_param_t *p)
{
	zb_zcl_ota_upgrade_value_param_t *ota = &p->cb_param.ota_value_param;
	uint16_t mv = battery_mv();

	switch (ota->upgrade_status) {
	case ZB_ZCL_OTA_UPGRADE_STATUS_START:
		if (ota_battery_ok(mv, CONFIG_APP_OTA_MIN_BATTERY_MV)) {
			return false;
		}
		LOG_WRN("update declined: battery %u mV, need %u", mv, CONFIG_APP_OTA_MIN_BATTERY_MV);
		ota->upgrade_status = ZB_ZCL_OTA_UPGRADE_STATUS_ABORT;
		break;
	case ZB_ZCL_OTA_UPGRADE_STATUS_RECEIVE:
		if (!battery_low() && !battery_load_low()) {
			return false;
		}
		LOG_WRN("update stopped: battery low (%u mV)", mv);
		zigbee_fota_abort();     /* also drops the stored resume position */
		ota->upgrade_status = ZB_ZCL_OTA_UPGRADE_STATUS_ERROR;
		break;
	default:
		return false;
	}
	p->status = RET_OK;
	return true;
}

static void zcl_device_cb(zb_bufid_t bufid)
{
	zb_zcl_device_callback_param_t *p = ZB_BUF_GET_PARAM(bufid, zb_zcl_device_callback_param_t);

	if (p->device_cb_id == ZB_ZCL_OTA_UPGRADE_VALUE_CB_ID) {
		if (!ota_refused(p)) {
			zigbee_fota_zcl_cb(bufid);
		}
	} else {
		p->status = RET_NOT_IMPLEMENTED;
	}
}

/*
 * A new image is only confirmed once it is back on the network: that is what
 * makes another update possible. If it does not get there in time, reboot
 * unconfirmed and MCUboot swaps the previous image back.
 */
static void unconfirmed_handler(struct k_work *w)
{
	if (!boot_is_img_confirmed()) {
		LOG_ERR("new image did not rejoin in time: reverting");
		reboot_soon();
	}
}
static K_WORK_DELAYABLE_DEFINE(unconfirmed_work, unconfirmed_handler);

static void ota_confirm(void)
{
	k_work_cancel_delayable(&unconfirmed_work);
	if (!boot_is_img_confirmed()) {
		int err = boot_write_img_confirmed();

		LOG_INF("image confirmed: %d", err);
	}
}
#endif /* CONFIG_ZIGBEE_FOTA */

static void joined(void)
{
#ifdef CONFIG_ZIGBEE_FOTA
	ota_confirm();
#endif
	k_work_cancel_delayable(&join_timeout);
	k_work_cancel_delayable(&rejoin_retry);
	retry_delay_s = CONFIG_APP_ZB_REJOIN_RETRY_FIRST_S;
	zb_zdo_pim_set_long_poll_interval(CONFIG_APP_ZB_LONG_POLL_MS);
	poll_fast(CONFIG_APP_ZB_TURBO_POLL_AFTER_JOIN_SEC);
	set_state(ZB_NET_JOINED);
	/* make sure the coordinator gets current totals */
	for (uint8_t ch = 0; ch < CH_COUNT; ch++) {
		update_total(ch);
	}
}

static void identify_handler(zb_bufid_t bufid)
{
	LOG_INF("identify %s", bufid ? "start" : "stop");
	if (identify_cb) {
		identify_cb(bufid != 0);
	}
}

void zboss_signal_handler(zb_bufid_t bufid)
{
	zb_zdo_app_signal_hdr_t *hdr = NULL;
	zb_zdo_app_signal_type_t sig = zb_get_app_signal(bufid, &hdr);
	zb_ret_t status = ZB_GET_APP_SIGNAL_STATUS(bufid);

#ifdef CONFIG_ZIGBEE_FOTA
	zigbee_fota_signal_handler(bufid);
#endif

	switch (sig) {
	case ZB_BDB_SIGNAL_DEVICE_FIRST_START:
		ZB_ERROR_CHECK(zigbee_default_signal_handler(bufid));
		joining_started();
		break;

	case ZB_BDB_SIGNAL_DEVICE_REBOOT:
	case ZB_BDB_SIGNAL_STEERING:
	case ZB_BDB_SIGNAL_TC_REJOIN_DONE:
		ZB_ERROR_CHECK(zigbee_default_signal_handler(bufid));
		if (status == RET_OK) {
			joined();
		} else {
			join_attempt_failed();
		}
		break;

	case ZB_BDB_SIGNAL_STEERING_CANCELLED:
		ZB_ERROR_CHECK(zigbee_default_signal_handler(bufid));
		join_attempt_failed();
		break;

	case ZB_ZDO_SIGNAL_LEAVE:
		ZB_ERROR_CHECK(zigbee_default_signal_handler(bufid));
		if (status == RET_OK) {
			LOG_INF("left the network");
			joining_started();
		}
		break;

	default:
		ZB_ERROR_CHECK(zigbee_default_signal_handler(bufid));
		break;
	}

	if (bufid) {
		zb_buf_free(bufid);
	}
}

/* ------------------------------------------------------------ user actions */

static void user_action_cb(zb_uint8_t param)
{
	ARG_UNUSED(param);

	if (ZB_JOINED()) {
		LOG_INF("user action: report totals, fast poll %d s",
			CONFIG_APP_ZB_TURBO_POLL_ON_PRESS_SEC);
		poll_fast(CONFIG_APP_ZB_TURBO_POLL_ON_PRESS_SEC);
		for (uint8_t ch = 0; ch < CH_COUNT; ch++) {
			update_total(ch);
		}
	} else {
		LOG_INF("user action: start joining");
		user_input_indicate();
		joining_started();
	}
}

void zb_device_user_action(void)
{
	ZB_SCHEDULE_APP_CALLBACK(user_action_cb, 0);
}

static void leave_cb(zb_uint8_t param)
{
	LOG_INF("leaving network (local reset)");
	zb_bdb_reset_via_local_action(param);
}

void zb_device_leave(void)
{
	ZB_SCHEDULE_APP_CALLBACK(leave_cb, 0);
}

/* ------------------------------------------------------------ liveness */

static void (*ping_cb)(void);

static void ping_handler(zb_uint8_t unused)
{
	ARG_UNUSED(unused);
	ping_cb();
}

void zb_device_ping(void (*cb)(void))
{
	ping_cb = cb;
	ZB_SCHEDULE_APP_CALLBACK(ping_handler, 0);
}

/* ------------------------------------------------------------ start */

int zb_device_start(zb_state_cb_t on_state, zb_identify_cb_t on_identify)
{
	state_cb = on_state;
	identify_cb = on_identify;

	zigbee_erase_persistent_storage(ZB_FALSE);
	zb_set_ed_timeout(ED_AGING_TIMEOUT_64MIN);
	zb_set_keepalive_timeout(ZB_MILLISECONDS_TO_BEACON_INTERVAL(CONFIG_APP_ZB_LONG_POLL_MS));
	zigbee_configure_sleepy_behavior(true);

	if (IS_ENABLED(CONFIG_RAM_POWER_DOWN_LIBRARY)) {
		power_down_unused_ram();
	}

	for (uint8_t ch = 0; ch < CH_COUNT; ch++) {
		k_work_init_delayable(&flow_zero_work[ch], flow_zero_handler);
	}

	/* channel configuration: from flash, or defaults */
	for (uint8_t ch = 0; ch < CH_COUNT; ch++) {
		if (!storage_loaded_cfg(ch, &cfg[ch])) {
			ch_defaults(ch, &cfg[ch]);
		}
	}

#ifdef CONFIG_ZIGBEE_FOTA
	if (!boot_is_img_confirmed()) {
		k_work_reschedule(&unconfirmed_work, K_MINUTES(CONFIG_APP_OTA_CONFIRM_MIN));
	}
	zigbee_fota_init(ota_evt_handler);
	ZB_ZCL_REGISTER_DEVICE_CB(zcl_device_cb);
#endif

	ZB_AF_REGISTER_DEVICE_CTX(&wc_ctx);
	basic_attrs_init();
	ZB_AF_SET_IDENTIFY_NOTIFICATION_HANDLER(EP_IN1, identify_handler);

	zigbee_enable();
	zb_device_refresh_all();

	LOG_INF("Zigbee started: SED, model \"%s\", sw %s, long poll %d ms",
		WC_MODEL, APP_VERSION_STRING, CONFIG_APP_ZB_LONG_POLL_MS);
	return 0;
}
