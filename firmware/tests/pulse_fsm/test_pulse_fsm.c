/*
 * Host unit tests for the pulse state machine (firmware/app/src/pulse_fsm.c).
 * Run:  make -C firmware/tests/pulse_fsm
 *
 * A tiny simulator replays a list of level changes with timestamps, delivers
 * edges to the FSM, runs its single timer in virtual time, and counts pulses.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../app/src/pulse_fsm.h"

#define CONFIRM_MS 30
#define RELEASE_MS 500

struct step {
	uint32_t t_ms;   /* time of the level change */
	int active;      /* level after the change: 1 = closed */
};

struct sim_result {
	int counts;
	int releases;
	enum pf_state final_state;
};

static struct sim_result simulate(const struct step *steps, size_t n, int initial_active,
				  uint32_t end_ms)
{
	struct pulse_fsm f;
	struct sim_result r = { 0 };
	int level = initial_active;
	int timer_on = 0;
	uint32_t timer_at = 0;

	pf_init(&f, CONFIRM_MS, RELEASE_MS, initial_active);

	for (size_t i = 0; i <= n; i++) {
		uint32_t next_t = (i < n) ? steps[i].t_ms : end_ms;

		/* fire the timer if it expires before the next level change */
		while (timer_on && timer_at <= next_t) {
			timer_on = 0;
			struct pf_out o = pf_timeout(&f, level);

			r.counts += o.count;
			r.releases += o.released;
			if (o.timer == PF_TIMER_START) {
				timer_on = 1;
				timer_at = timer_at + o.timer_ms;
			} else if (o.timer == PF_TIMER_CANCEL) {
				timer_on = 0;
			}
		}
		if (i == n) {
			break;
		}
		if (steps[i].active == level) {
			continue;   /* not an edge */
		}
		level = steps[i].active;
		struct pf_out o = pf_edge(&f, level);

		r.counts += o.count;
		r.releases += o.released;
		if (o.timer == PF_TIMER_START) {
			timer_on = 1;
			timer_at = steps[i].t_ms + o.timer_ms;
		} else if (o.timer == PF_TIMER_CANCEL) {
			timer_on = 0;
		}
	}
	r.final_state = f.state;
	return r;
}

/* ---- helpers to build scenarios ---------------------------------------- */

#define MAX_STEPS 4096
static struct step buf[MAX_STEPS];
static size_t nbuf;

static void add(uint32_t t, int active)
{
	if (nbuf < MAX_STEPS) {
		buf[nbuf++] = (struct step){ t, active };
	}
}

/* closure at t with closing bounce, held for hold_ms, then a slow release
 * that chatters for chatter_ms (toggling every period_ms) */
static void pulse(uint32_t t, uint32_t hold_ms, uint32_t chatter_ms, uint32_t period_ms)
{
	/* closing bounce: 3 quick toggles within 2 ms */
	add(t, 1);
	add(t + 1, 0);
	add(t + 2, 1);
	uint32_t open_t = t + hold_ms;

	add(open_t, 0);
	for (uint32_t c = period_ms; period_ms && c < chatter_ms; c += 2 * period_ms) {
		add(open_t + c, 1);
		add(open_t + c + period_ms, 0);
	}
}

static int failures;

static void expect(const char *name, struct sim_result r, int counts, enum pf_state st)
{
	int ok = (r.counts == counts) && (r.final_state == st);

	printf("%-58s %s  (counts %d, expected %d; end %s)\n", name, ok ? "PASS" : "FAIL",
	       r.counts, counts, pf_state_name(r.final_state));
	failures += !ok;
}

int main(void)
{
	struct sim_result r;

	nbuf = 0;
	add(1000, 1);
	add(3000, 0);
	r = simulate(buf, nbuf, 0, 10000);
	expect("clean pulse", r, 1, PF_IDLE);

	nbuf = 0;
	pulse(1000, 2000, 300, 20);
	r = simulate(buf, nbuf, 0, 10000);
	expect("closing bounce + 300 ms release chatter", r, 1, PF_IDLE);

	nbuf = 0;
	for (int i = 0; i < 100; i++) {
		pulse(1000 + i * 6000, 1500, 350, 15);
	}
	r = simulate(buf, nbuf, 0, 1000 + 100 * 6000 + 5000);
	expect("100 pulses, each with bounce and chatter", r, 100, PF_IDLE);

	nbuf = 0;
	add(1000, 1);
	add(1005, 0);
	r = simulate(buf, nbuf, 0, 5000);
	expect("5 ms spike is rejected", r, 0, PF_IDLE);

	nbuf = 0;
	add(1000, 1);
	add(1000 + CONFIRM_MS - 1, 0);
	r = simulate(buf, nbuf, 0, 5000);
	expect("closure just shorter than confirm window is rejected", r, 0, PF_IDLE);

	nbuf = 0;
	add(1000, 1);
	add(1000 + CONFIRM_MS + 5, 0);
	r = simulate(buf, nbuf, 0, 5000);
	expect("closure just longer than confirm window is counted", r, 1, PF_IDLE);

	nbuf = 0;
	add(1000, 0);           /* reed was closed at boot */
	add(5000, 1);
	add(7000, 0);
	r = simulate(buf, nbuf, 1, 10000);
	expect("closed at boot: not counted; next closure counted", r, 1, PF_IDLE);

	nbuf = 0;
	add(1000, 1);
	add(3000, 0);
	add(3400, 1);           /* re-closes 400 ms after opening (< release window) */
	add(3410, 0);
	r = simulate(buf, nbuf, 0, 10000);
	expect("re-closure inside release window = same pulse", r, 1, PF_IDLE);

	nbuf = 0;
	add(1000, 1);
	add(3000, 0);
	add(3000 + RELEASE_MS + 100, 1);   /* stable open for > release window */
	add(6000, 0);
	r = simulate(buf, nbuf, 0, 10000);
	expect("two closures separated by > release window = 2 pulses", r, 2, PF_IDLE);

	nbuf = 0;
	for (int i = 0; i < 20; i++) {    /* heat meter style: 50 ms pulses every 2 s */
		add(1000 + i * 2000, 1);
		add(1000 + i * 2000 + 50, 0);
	}
	r = simulate(buf, nbuf, 0, 1000 + 20 * 2000 + 2000);
	expect("20 x 50 ms open-collector pulses, 2 s apart", r, 20, PF_IDLE);

	nbuf = 0;
	add(1000, 1);   /* meter stops with the magnet on the reed */
	r = simulate(buf, nbuf, 0, 600000);
	expect("reed held closed for 10 min = 1 pulse, stays CLOSED", r, 1, PF_CLOSED);

	nbuf = 0;
	pulse(1000, 2000, 2000, 10);      /* pathological: 2 s of release chatter */
	r = simulate(buf, nbuf, 0, 10000);
	expect("2 s of release chatter still = 1 pulse", r, 1, PF_IDLE);

	printf("\n%s: %d failure(s)\n", failures ? "FAILED" : "ALL PASSED", failures);
	return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
