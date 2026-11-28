/*
 * Zigbee pulse counter - firmware
 *
 *  - two pulse inputs (IN1 = J1 pin 1, IN2 = J1 pin 3), counters + channel config in flash
 *  - battery (VDD) measured every few hours, reported via Power Configuration
 *  - Zigbee SED: Metering + config cluster on EP 1 / EP 2, joins Zigbee2MQTT
 *  - button: short = join / fast poll, 5 s = leave, 15 s = factory reset
 *  - LED: joining blink, identify blink, OK / error patterns, per-pulse flash
 *    for a while after boot or a button press
 *
 * See README.md.
 */
#include <zephyr/kernel.h>
#include <zephyr/drivers/hwinfo.h>
#include <zephyr/logging/log.h>
#include <app_version.h>

#include "ui.h"
#include "pulse.h"
#include "zb_device.h"
#include "storage.h"
#include "battery.h"
#include "watchdog.h"

LOG_MODULE_REGISTER(main, LOG_LEVEL_INF);

static void log_reset_cause(void)
{
	uint32_t cause = 0;

	if (hwinfo_get_reset_cause(&cause) == 0) {
		LOG_INF("reset cause 0x%08x%s%s%s%s", cause,
			(cause & RESET_POR) ? " power-on" : "",
			(cause & RESET_PIN) ? " pin" : "",
			(cause & RESET_SOFTWARE) ? " software" : "",
			(cause & RESET_WATCHDOG) ? " watchdog" : "");
		hwinfo_clear_reset_cause();
	}
}

static void on_pulse(const struct pulse_event *ev)
{
	zb_device_pulse(ev->ch);    /* update + report the total */
	storage_counts_changed();   /* save every N pulses / after max interval */
	if (ui_pulse_feedback_active()) {
		ui_show(UI_FLASH);
	}
}

static void on_button(enum ui_press press, uint32_t held_ms)
{
	switch (press) {
	case UI_PRESS_SHORT:
		zb_device_user_action();
		battery_measure_rested();
		if (battery_low()) {
			ui_show(UI_ERROR);          /* 5 fast flashes: replace the battery */
		} else if (zb_device_state() == ZB_NET_JOINED) {
			ui_show(UI_OK);
		}
		break;
	case UI_PRESS_LONG:
		LOG_INF("leave network (counters and config kept)");
		storage_save_counts_now();
		zb_device_leave();
		break;
	case UI_PRESS_VERY_LONG:
		LOG_INF("factory reset: channel defaults, clear counters, leave network");
		for (uint8_t ch = 0; ch < PULSE_CHANNELS; ch++) {
			pulse_set_count(ch, 0);
		}
		storage_factory_reset();       /* delete stored counters + config */
		zb_device_config_defaults();
		zb_device_leave();
		break;
	}
}

static void on_net_state(enum zb_net_state state)
{
	ui_set_joining(state == ZB_NET_JOINING);
	if (state == ZB_NET_JOINED) {
		ui_show(UI_OK);
		battery_measure_rested();
	}
}

static void on_battery(uint16_t mv, bool low)
{
	static bool was_low;

	zb_device_set_battery(mv, low);
	if (low && !was_low) {
		LOG_WRN("battery low (%u mV): saving counters", mv);
		storage_save_counts_now();
	}
	was_low = low;
}

static void on_identify(bool active)
{
	ui_set_identify(active);
}

int main(void)
{
	int err;

	LOG_INF("water counter fw v%s (%s)", APP_VERSION_STRING, CONFIG_BOARD);
	log_reset_cause();

	err = watchdog_start();
	if (err) {
		LOG_ERR("watchdog_start: %d", err);
	}
	err = ui_init(on_button);
	if (err) {
		LOG_ERR("ui_init: %d", err);
	}
	err = storage_init();
	if (err) {
		LOG_ERR("storage_init: %d (counting continues, not persisted)", err);
	}
	err = pulse_init(on_pulse);
	if (err) {
		LOG_ERR("pulse_init: %d", err);
	}
	for (uint8_t ch = 0; ch < PULSE_CHANNELS; ch++) {
		pulse_set_count(ch, storage_loaded_count(ch));
	}
	err = battery_init(on_battery, zb_device_radio_busy);
	if (err) {
		LOG_ERR("battery_init: %d", err);
	}

	ui_show(UI_BOOT);

	err = zb_device_start(on_net_state, on_identify);
	if (err) {
		LOG_ERR("zb_device_start: %d", err);
		ui_show(UI_ERROR);
	}
	watchdog_run_checks();

	/* Everything else is interrupt / work-queue / ZBOSS-thread driven. */
	return 0;
}
