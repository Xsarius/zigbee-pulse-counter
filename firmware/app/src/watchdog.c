/*
 * Every APP_WDT_CHECK_S a work item (system work queue) asks the ZBOSS thread for
 * a sign of life. The watchdog is fed only if the previous request was answered,
 * so both threads have to be running. If either hangs, or pulse counting blocks
 * the work queue, the chip resets after APP_WDT_TIMEOUT_S. An unconfirmed image
 * is then reverted by MCUboot.
 *
 * Counters saved in flash survive the reset; pulses since the last save do not.
 */
#include "watchdog.h"
#include "zb_device.h"

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/watchdog.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>

LOG_MODULE_REGISTER(watchdog, LOG_LEVEL_INF);

/* a lost request must not be enough to reset */
BUILD_ASSERT(CONFIG_APP_WDT_TIMEOUT_S >= 3 * CONFIG_APP_WDT_CHECK_S,
	     "watchdog timeout must cover at least three checks");

static const struct device *const wdt = DEVICE_DT_GET(DT_ALIAS(watchdog0));
static int channel = -1;
static atomic_t zboss_alive;

static void on_zboss_alive(void)
{
	atomic_set(&zboss_alive, 1);
}

static void check_handler(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(check_work, check_handler);

static void check_handler(struct k_work *work)
{
	if (atomic_set(&zboss_alive, 0)) {
		wdt_feed(wdt, channel);
	} else {
		LOG_WRN("no answer from ZBOSS since the last check");
	}
	zb_device_ping(on_zboss_alive);
	k_work_reschedule(&check_work, K_SECONDS(CONFIG_APP_WDT_CHECK_S));
}

int watchdog_start(void)
{
	const struct wdt_timeout_cfg cfg = {
		.window.max = CONFIG_APP_WDT_TIMEOUT_S * MSEC_PER_SEC,
		.flags = WDT_FLAG_RESET_SOC,
	};

	if (!device_is_ready(wdt)) {
		return -ENODEV;
	}
	channel = wdt_install_timeout(wdt, &cfg);
	if (channel < 0) {
		return channel;
	}
	int err = wdt_setup(wdt, WDT_OPT_PAUSE_HALTED_BY_DBG);

	if (err) {
		channel = -1;
		return err;
	}
	/* it may still be running from before a reset: start with a full period */
	wdt_feed(wdt, channel);
	return 0;
}

void watchdog_run_checks(void)
{
	if (channel < 0) {
		return;
	}
	atomic_set(&zboss_alive, 0);
	zb_device_ping(on_zboss_alive);
	k_work_reschedule(&check_work, K_SECONDS(CONFIG_APP_WDT_CHECK_S));
}
