/*
 * Pulse counting on the two physical inputs (IN1 = J1 pin 1, IN2 = J1 pin 3).
 * Counters are kept per physical input (see README, "How it works").
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define PULSE_CHANNELS 2

struct pulse_event {
	uint8_t ch;           /* 0 = IN1, 1 = IN2 */
	uint32_t count;       /* total after this pulse */
};

/* Called from the system work queue when a pulse is confirmed. */
typedef void (*pulse_cb_t)(const struct pulse_event *ev);

int pulse_init(pulse_cb_t cb);

/* Arm / disarm an input and set its release window. A disabled input has its
 * interrupt off (no wake-ups); its counter is kept. Safe from any thread. */
int pulse_configure(uint8_t ch, bool enabled, uint16_t release_ms);
uint32_t pulse_count(uint8_t ch);
void pulse_set_count(uint8_t ch, uint32_t count);   /* restore from flash (v0.5) */
const char *pulse_name(uint8_t ch);
