/*
 * Pulse input state machine - pure C, no Zephyr dependencies (unit-tested on the host).
 *
 * Input circuit: reed (or open-collector output) to GND, 1M pull-up, 100 nF.
 * Closing is fast (~0.1 ms), releasing is slow (~0.3 s) and may chatter.
 *
 *   IDLE --edge(active)--> ARMING --timeout(still active)--> CLOSED  (count here)
 *     ^                      |  timeout(inactive): spike  -> IDLE
 *     |                      v
 *     +--timeout(inactive)-- RELEASING <--edge(inactive)-- CLOSED
 *                            |  edge(active) -> back to CLOSED
 *                            |  edge(inactive) -> restart release timer (chatter)
 *
 * A pulse is counted exactly once, when the closure has been stable for
 * confirm_ms. The input is considered released only after it has read
 * inactive for release_ms without interruption.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

enum pf_state {
	PF_IDLE,       /* released, waiting for a closure */
	PF_ARMING,     /* closure seen, confirming it is not a spike */
	PF_CLOSED,     /* closure counted, waiting for release */
	PF_RELEASING,  /* line inactive, waiting for it to stay inactive */
};

struct pulse_fsm {
	enum pf_state state;
	uint16_t confirm_ms;
	uint16_t release_ms;
};

/* What the caller must do after feeding an event */
enum pf_timer {
	PF_TIMER_KEEP,     /* leave the timer as it is */
	PF_TIMER_START,    /* (re)start the timer with .timer_ms */
	PF_TIMER_CANCEL,   /* stop the timer */
};

struct pf_out {
	enum pf_timer timer;
	uint16_t timer_ms;
	bool count;        /* a new pulse was confirmed: increment the counter */
	bool released;     /* the input returned to IDLE (end of a pulse cycle) */
};

/* active = input asserted (reed closed / line low). */
void pf_init(struct pulse_fsm *f, uint16_t confirm_ms, uint16_t release_ms, bool active);
struct pf_out pf_edge(struct pulse_fsm *f, bool active);
struct pf_out pf_timeout(struct pulse_fsm *f, bool active);

const char *pf_state_name(enum pf_state s);
