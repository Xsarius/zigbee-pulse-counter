/*
 * Status LED (D3) and button (SW1).
 *
 * LED: one-shot patterns (ui_show) on top of an optional background pattern
 * (joining / identify). Flashes are short so the ~1 mA LED costs little.
 * Button: wakes via pin SENSE; press length decided on release, with LED cues
 * while held (long flash at 5 s, 3 flashes at 15 s).
 */
#include "ui.h"

#include <zephyr/kernel.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(ui, LOG_LEVEL_INF);

static const struct gpio_dt_spec led = GPIO_DT_SPEC_GET(DT_ALIAS(led0), gpios);
static const struct gpio_dt_spec btn = GPIO_DT_SPEC_GET(DT_ALIAS(sw0), gpios);

#define FLASH_MS      20
#define LONG_MS       300
#define GAP_MS        150
#define DEBOUNCE_MS   30
#define LONG_PRESS_MS      5000
#define VERY_LONG_PRESS_MS 15000

/* ---------------------------------------------------------------- LED */

struct blink {
	uint8_t count;   /* flashes left */
	uint16_t on_ms;
	uint16_t off_ms;
	bool on;
};

static struct blink blink;
static bool joining, identifying;

static void blink_handler(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(blink_work, blink_handler);
static void background_handler(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(background_work, background_handler);

static void blink_handler(struct k_work *work)
{
	if (blink.on) {
		gpio_pin_set_dt(&led, 0);
		blink.on = false;
		if (--blink.count > 0) {
			k_work_reschedule(&blink_work, K_MSEC(blink.off_ms));
		}
	} else if (blink.count > 0) {
		gpio_pin_set_dt(&led, 1);
		blink.on = true;
		k_work_reschedule(&blink_work, K_MSEC(blink.on_ms));
	}
}

static void start_blink(uint8_t count, uint16_t on_ms, uint16_t off_ms)
{
	blink = (struct blink){ .count = count, .on_ms = on_ms, .off_ms = off_ms };
	gpio_pin_set_dt(&led, 0);
	k_work_reschedule(&blink_work, K_NO_WAIT);
}

void ui_show(enum ui_pattern pattern)
{
	switch (pattern) {
	case UI_FLASH: start_blink(1, FLASH_MS, GAP_MS); break;
	case UI_OK:    start_blink(3, FLASH_MS, GAP_MS); break;
	case UI_LONG:  start_blink(1, LONG_MS, GAP_MS); break;
	case UI_BOOT:  start_blink(2, 100, 100); break;
	case UI_ERROR: start_blink(5, FLASH_MS, 80); break;
	}
}

static void background_handler(struct k_work *work)
{
	if (identifying) {
		start_blink(1, 250, 0);
		k_work_reschedule(&background_work, K_MSEC(500));
	} else if (joining) {
		start_blink(1, FLASH_MS, 0);
		k_work_reschedule(&background_work, K_SECONDS(1));
	}
}

void ui_set_joining(bool on)
{
	joining = on;
	k_work_reschedule(&background_work, K_NO_WAIT);
}

void ui_set_identify(bool on)
{
	identifying = on;
	k_work_reschedule(&background_work, K_NO_WAIT);
}

/* ------------------------------------------------------------- button */

static ui_button_cb_t button_cb;
static struct gpio_callback btn_cb;
static int64_t pressed_at;
static int64_t feedback_since;   /* boot or last button press */
static uint8_t hold_cues;        /* cues already shown during this press */

bool ui_pulse_feedback_active(void)
{
	if (CONFIG_APP_PULSE_LED_WINDOW_MIN == 0) {
		return false;
	}
	return (k_uptime_get() - feedback_since) < (int64_t)CONFIG_APP_PULSE_LED_WINDOW_MIN * 60000;
}

static void hold_handler(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(hold_work, hold_handler);

static void hold_handler(struct k_work *work)
{
	/* still held: show which action release would trigger */
	if (pressed_at == 0) {
		return;
	}
	if (hold_cues == 0) {
		hold_cues = 1;
		ui_show(UI_LONG);   /* 5 s: release now = leave network */
		k_work_reschedule(&hold_work, K_MSEC(VERY_LONG_PRESS_MS - LONG_PRESS_MS));
	} else if (hold_cues == 1) {
		hold_cues = 2;
		ui_show(UI_OK);     /* 15 s: release now = factory reset */
	}
}

static void btn_handler(struct k_work *work)
{
	/* runs DEBOUNCE_MS after the last edge */
	bool pressed = gpio_pin_get_dt(&btn) > 0;

	if (pressed && pressed_at == 0) {
		pressed_at = k_uptime_get();
		hold_cues = 0;
		k_work_reschedule(&hold_work, K_MSEC(LONG_PRESS_MS));
	} else if (!pressed && pressed_at != 0) {
		uint32_t held = (uint32_t)(k_uptime_get() - pressed_at);
		enum ui_press press = held >= VERY_LONG_PRESS_MS ? UI_PRESS_VERY_LONG :
				      held >= LONG_PRESS_MS ? UI_PRESS_LONG : UI_PRESS_SHORT;

		pressed_at = 0;
		k_work_cancel_delayable(&hold_work);
		feedback_since = k_uptime_get();
		LOG_INF("button released after %u ms", held);
		if (button_cb) {
			button_cb(press, held);
		}
	}
}
static K_WORK_DELAYABLE_DEFINE(btn_work, btn_handler);

static void btn_isr(const struct device *dev, struct gpio_callback *cb, uint32_t pins)
{
	k_work_reschedule(&btn_work, K_MSEC(DEBOUNCE_MS));
}

int ui_init(ui_button_cb_t cb)
{
	int err;

	button_cb = cb;
	feedback_since = k_uptime_get();
	if (!gpio_is_ready_dt(&led) || !gpio_is_ready_dt(&btn)) {
		return -ENODEV;
	}
	err = gpio_pin_configure_dt(&led, GPIO_OUTPUT_INACTIVE);
	if (err) {
		return err;
	}
	err = gpio_pin_configure_dt(&btn, GPIO_INPUT);
	if (err) {
		return err;
	}
	err = gpio_pin_interrupt_configure_dt(&btn, GPIO_INT_EDGE_BOTH);
	if (err) {
		return err;
	}
	gpio_init_callback(&btn_cb, btn_isr, BIT(btn.pin));
	return gpio_add_callback(btn.port, &btn_cb);
}
