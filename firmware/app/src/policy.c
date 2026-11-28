#include "policy.h"

/*
 * CR2450 discharge (light load, room temperature): flat ~3.0 V for most of the
 * capacity, then a knee below ~2.8 V. Piecewise-linear approximation of typical
 * datasheet curves; good enough for a "replace soon" indication.
 */
static const struct {
	uint16_t mv;
	uint8_t pct;
} curve[] = {
	{ 3000, 100 },
	{ 2900, 90 },
	{ 2800, 70 },
	{ 2700, 40 },
	{ 2600, 20 },
	{ 2500, 10 },
	{ 2400, 5 },
	{ 2200, 0 },
};

uint8_t battery_pct_x2(uint16_t mv)
{
	const unsigned n = sizeof(curve) / sizeof(curve[0]);

	if (mv >= curve[0].mv) {
		return 200;
	}
	if (mv <= curve[n - 1].mv) {
		return 0;
	}
	for (unsigned i = 1; i < n; i++) {
		if (mv >= curve[i].mv) {
			uint32_t span_mv = curve[i - 1].mv - curve[i].mv;
			uint32_t span_pct = curve[i - 1].pct - curve[i].pct;
			uint32_t x2 = 2u * curve[i].pct +
				      (2u * span_pct * (uint32_t)(mv - curve[i].mv) + span_mv / 2) / span_mv;

			return (uint8_t)x2;
		}
	}
	return 0;
}

uint8_t battery_voltage_zcl(uint16_t mv)
{
	uint32_t v = (mv + 50u) / 100u;

	return (uint8_t)(v > 0xFE ? 0xFE : v);
}

bool save_due(const struct save_policy *p, uint32_t unsaved_pulses, uint32_t now_s,
	      uint32_t last_save_s)
{
	if (unsaved_pulses == 0) {
		return false;
	}
	if (unsaved_pulses >= p->every_pulses) {
		return true;
	}
	return (now_s - last_save_s) >= p->max_interval_s;
}

uint32_t save_delay_s(const struct save_policy *p, uint32_t now_s, uint32_t last_save_s)
{
	uint32_t elapsed = now_s - last_save_s;

	return elapsed >= p->max_interval_s ? 0 : p->max_interval_s - elapsed;
}

bool ota_battery_ok(uint16_t mv, uint16_t min_mv)
{
	return mv == 0 || mv >= min_mv;
}
