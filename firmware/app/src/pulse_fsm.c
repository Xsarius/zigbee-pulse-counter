#include "pulse_fsm.h"

static struct pf_out start(uint16_t ms)
{
	return (struct pf_out){ .timer = PF_TIMER_START, .timer_ms = ms };
}

static const struct pf_out keep = { .timer = PF_TIMER_KEEP };

void pf_init(struct pulse_fsm *f, uint16_t confirm_ms, uint16_t release_ms, bool active)
{
	f->confirm_ms = confirm_ms;
	f->release_ms = release_ms;
	/* Already closed at start-up (meter stopped on the magnet): don't count it,
	 * just wait for the release. */
	f->state = active ? PF_CLOSED : PF_IDLE;
}

struct pf_out pf_edge(struct pulse_fsm *f, bool active)
{
	switch (f->state) {
	case PF_IDLE:
		if (active) {
			f->state = PF_ARMING;
			return start(f->confirm_ms);
		}
		return keep;

	case PF_ARMING:
		/* Bounce on closing: restart the confirmation window on every
		 * re-closure; an opening is judged when the timer expires. */
		return active ? start(f->confirm_ms) : keep;

	case PF_CLOSED:
		if (!active) {
			f->state = PF_RELEASING;
			return start(f->release_ms);
		}
		return keep;

	case PF_RELEASING:
		if (active) {
			/* still closed (chatter on the slow edge, or the magnet came back) */
			f->state = PF_CLOSED;
			return (struct pf_out){ .timer = PF_TIMER_CANCEL };
		}
		/* inactive again: line must stay inactive for the full window */
		return start(f->release_ms);
	}
	return keep;
}

struct pf_out pf_timeout(struct pulse_fsm *f, bool active)
{
	switch (f->state) {
	case PF_ARMING:
		if (active) {
			f->state = PF_CLOSED;
			return (struct pf_out){ .timer = PF_TIMER_KEEP, .count = true };
		}
		f->state = PF_IDLE;        /* spike shorter than confirm_ms */
		return (struct pf_out){ .timer = PF_TIMER_KEEP, .released = true };

	case PF_RELEASING:
		if (!active) {
			f->state = PF_IDLE;
			return (struct pf_out){ .timer = PF_TIMER_KEEP, .released = true };
		}
		f->state = PF_CLOSED;      /* an edge was missed; line is closed again */
		return keep;

	case PF_IDLE:
	case PF_CLOSED:
		/* stale timer (already cancelled logically): if the level disagrees
		 * with the state because an edge was missed, resynchronise. */
		if (f->state == PF_IDLE && active) {
			f->state = PF_ARMING;
			return start(f->confirm_ms);
		}
		if (f->state == PF_CLOSED && !active) {
			f->state = PF_RELEASING;
			return start(f->release_ms);
		}
		return keep;
	}
	return keep;
}

const char *pf_state_name(enum pf_state s)
{
	switch (s) {
	case PF_IDLE: return "IDLE";
	case PF_ARMING: return "ARMING";
	case PF_CLOSED: return "CLOSED";
	case PF_RELEASING: return "RELEASING";
	}
	return "?";
}
