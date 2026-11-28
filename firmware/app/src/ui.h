/* Status LED and button. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

enum ui_pattern {
	UI_FLASH,        /* one 20 ms flash */
	UI_OK,           /* 3 quick flashes */
	UI_LONG,         /* one 300 ms flash */
	UI_BOOT,         /* boot greeting */
	UI_ERROR,        /* 5 fast flashes */
};

enum ui_press {
	UI_PRESS_SHORT,  /* < 5 s */
	UI_PRESS_LONG,   /* 5..15 s : leave network */
	UI_PRESS_VERY_LONG, /* >= 15 s : factory reset */
};

/* Called on button release, from the system work queue. */
typedef void (*ui_button_cb_t)(enum ui_press press, uint32_t held_ms);

int ui_init(ui_button_cb_t cb);
void ui_show(enum ui_pattern pattern);

/* Background patterns (lowest priority, interrupted by ui_show) */
void ui_set_joining(bool on);    /* 1 flash every second */
void ui_set_identify(bool on);   /* 2 Hz blink */

/* True for CONFIG_APP_PULSE_LED_WINDOW_MIN minutes after boot or after the
 * last button press: flash the LED on every pulse to check the wiring. */
bool ui_pulse_feedback_active(void);
