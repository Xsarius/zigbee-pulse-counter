/*
 * CR2450 voltage = VDD (no regulator in between), read with the SAADC's
 * internal VDD input (gain 1/6, internal 0.6 V reference -> 0..3.6 V range).
 * The ADC is only powered during the conversion; between measurements it
 * costs nothing.
 *
 * A CR2450 sags while the radio is on and recovers slowly: measured on the board,
 * 120-165 mV, i.e. 30-40 % shown instead of 75 %. So a reading is only taken at boot
 * before the radio starts, and otherwise after the radio has been quiet for a while.
 */
#include "battery.h"

#include <zephyr/kernel.h>
#include <zephyr/drivers/adc.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(battery, LOG_LEVEL_INF);

static const struct adc_dt_spec vdd = ADC_DT_SPEC_GET_BY_IDX(DT_PATH(zephyr_user), 0);

static battery_cb_t user_cb;
static battery_busy_t radio_busy;
static uint16_t last_mv;
static bool low;

static int measure(uint16_t *mv_out)
{
	int16_t sample;
	struct adc_sequence seq = {
		.buffer = &sample,
		.buffer_size = sizeof(sample),
	};
	int err = adc_sequence_init_dt(&vdd, &seq);

	if (err) {
		return err;
	}
	err = adc_read_dt(&vdd, &seq);
	if (err) {
		return err;
	}
	int32_t mv = sample;

	err = adc_raw_to_millivolts_dt(&vdd, &mv);
	if (err) {
		return err;
	}
	*mv_out = (uint16_t)CLAMP(mv, 0, 65535);
	return 0;
}

static void measure_handler(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(measure_work, measure_handler);

static void measure_handler(struct k_work *work)
{
	uint16_t mv;

	if (radio_busy && radio_busy()) {
		battery_measure_rested();
		return;
	}
	int err = measure(&mv);

	if (err) {
		LOG_ERR("VDD measurement failed: %d", err);
	} else {
		bool was_low = low;

		last_mv = mv;
		/* hysteresis: low below the threshold, ok again 100 mV above it */
		low = was_low ? (mv < CONFIG_APP_BATTERY_LOW_MV + 100) : (mv < CONFIG_APP_BATTERY_LOW_MV);
		LOG_INF("battery %u mV%s", mv, low ? " (LOW)" : "");
		if (user_cb) {
			user_cb(mv, low);
		}
	}
	k_work_reschedule(&measure_work, K_HOURS(CONFIG_APP_BATTERY_PERIOD_H));
}

int battery_init(battery_cb_t cb, battery_busy_t busy)
{
	user_cb = cb;
	radio_busy = busy;
	if (!adc_is_ready_dt(&vdd)) {
		LOG_ERR("ADC not ready");
		return -ENODEV;
	}
	int err = adc_channel_setup_dt(&vdd);

	if (err) {
		LOG_ERR("ADC channel setup: %d", err);
		return err;
	}
	k_work_reschedule(&measure_work, K_NO_WAIT);
	return 0;
}

void battery_measure_rested(void)
{
	k_work_reschedule(&measure_work, K_SECONDS(CONFIG_APP_BATTERY_QUIET_S));
}

static bool load_low;

static void load_handler(struct k_work *work)
{
	uint16_t mv;

	if (measure(&mv) == 0) {
		load_low = mv < CONFIG_APP_BATTERY_LOW_MV;
		LOG_INF("battery %u mV under load%s", mv, load_low ? " (LOW)" : "");
	}
}
static K_WORK_DEFINE(load_work, load_handler);

void battery_check_load(void)
{
	k_work_submit(&load_work);
}

bool battery_load_low(void)
{
	return load_low;
}

uint16_t battery_mv(void)
{
	return last_mv;
}

bool battery_low(void)
{
	return low;
}
