/*
 * Host unit tests for channel configuration (firmware/app/src/channel.c).
 * Run:  make -C firmware/tests/channel
 */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>

#include "../../app/src/channel.h"

static int failures;

#define CHECK(cond, ...) do {                                             \
	if (cond) { printf("PASS  "); } else { printf("FAIL  "); failures++; } \
	printf(__VA_ARGS__); printf("\n");                                \
} while (0)

int main(void)
{
	struct ch_cfg c;

	/* defaults */
	ch_defaults(0, &c);
	CHECK(c.role == CH_ROLE_WATER_HOT && c.pulse_value == 10 && c.offset == 0 &&
	      c.release_ms == 500, "IN1 default = water_hot, 10 L, offset 0, 500 ms");
	ch_defaults(1, &c);
	CHECK(c.role == CH_ROLE_WATER_COLD && c.pulse_value == 10, "IN2 default = water_cold, 10 L");

	/* totals */
	ch_defaults(0, &c);
	CHECK(ch_total(&c, 0) == 0, "0 pulses -> 0 L");
	CHECK(ch_total(&c, 123) == 1230, "123 pulses -> 1230 L");

	/* meter reading: physical meter shows 245.678 m3 = 245678 L, 50 pulses counted so far */
	ch_set_reading(&c, 50, 245678);
	CHECK(ch_total(&c, 50) == 245678, "set reading 245678 L at 50 pulses -> total 245678");
	CHECK(ch_total(&c, 51) == 245688, "one more pulse -> +10 L");

	/* reading lower than what was counted: offset negative, still exact */
	ch_defaults(0, &c);
	ch_set_reading(&c, 1000, 500);
	CHECK(ch_total(&c, 1000) == 500 && ch_total(&c, 1001) == 510,
	      "reading below counted pulses works (negative offset)");

	/* clamping */
	ch_defaults(0, &c);
	c.offset = -100;
	CHECK(ch_total(&c, 5) == 0, "total never below 0");
	ch_set_reading(&c, 0, CH_TOTAL_MAX);
	CHECK(ch_total(&c, 1000) == CH_TOTAL_MAX, "total clamped to uint48 max");

	/* hot <-> cold swap keeps value and offset (same unit family) */
	ch_defaults(0, &c);
	c.pulse_value = 1;      /* e.g. 1 L pulser */
	ch_set_reading(&c, 10, 99999);
	ch_set_role(&c, CH_ROLE_WATER_COLD);
	CHECK(c.role == CH_ROLE_WATER_COLD && c.pulse_value == 1 && ch_total(&c, 10) == 99999,
	      "water_hot -> water_cold keeps pulse value and reading");

	/* water -> heat resets to heat defaults */
	ch_set_role(&c, CH_ROLE_HEAT);
	CHECK(c.role == CH_ROLE_HEAT && c.pulse_value == 1000 && c.offset == 0,
	      "water -> heat resets pulse value to 1000 Wh and offset to 0");
	CHECK(ch_total(&c, 3) == 3000, "heat: 3 pulses -> 3000 Wh");

	/* invalid role ignored */
	ch_set_role(&c, 99);
	CHECK(c.role == CH_ROLE_HEAT, "invalid role ignored");

	/* change pulse value keeps the total */
	ch_defaults(0, &c);
	ch_set_reading(&c, 100, 50000);
	ch_set_pulse_value(&c, 100, 1);
	CHECK(c.pulse_value == 1 && ch_total(&c, 100) == 50000 && ch_total(&c, 101) == 50001,
	      "pulse value 10 -> 1 keeps total, then counts 1 L per pulse");
	ch_set_pulse_value(&c, 100, 0);
	CHECK(c.pulse_value == 1, "pulse value 0 rejected");
	ch_set_pulse_value(&c, 100, CH_PULSE_VALUE_MAX + 1);
	CHECK(c.pulse_value == 1, "pulse value above max rejected");

	/* validation */
	CHECK(ch_release_valid(500) && !ch_release_valid(5) && !ch_release_valid(20000),
	      "release_ms range 10..10000");
	CHECK(ch_role_valid(CH_ROLE_DISABLED) && ch_role_valid(CH_ROLE_GENERIC) &&
	      !ch_role_valid(CH_ROLE_COUNT), "role range");

	/* metering representation */
	struct ch_metering w = ch_metering(CH_ROLE_WATER_HOT);
	struct ch_metering h = ch_metering(CH_ROLE_HEAT);
	struct ch_metering g = ch_metering(CH_ROLE_GENERIC);

	CHECK(w.unit_of_measure == 0x01 && w.device_type == 2 && w.divisor == 1000,
	      "water: m3 (0x01), device type 2, divisor 1000 (raw = litres)");
	CHECK(h.unit_of_measure == 0x00 && h.device_type == 5 && h.divisor == 1000,
	      "heat: kWh (0x00), device type 5, divisor 1000 (raw = Wh)");
	CHECK(g.unit_of_measure == 0x0B && g.divisor == 1, "generic: unitless, divisor 1");

	/* realistic: heat meter at 42.049 GJ = 11680.28 kWh = 11680278 Wh */
	ch_defaults(0, &c);
	ch_set_role(&c, CH_ROLE_HEAT);
	ch_set_reading(&c, 0, 11680278);
	CHECK(ch_total(&c, 1) == 11681278, "heat meter 42.049 GJ + 1 pulse (1 kWh)");

	/* flow from the pulse interval (base units per hour) */
	CHECK(ch_flow_per_hour(10, 75000, 900000) == 480, "10 L in 75 s -> 480 L/h (8 L/min)");
	CHECK(ch_flow_per_hour(10, 600000, 900000) == 60, "10 L in 10 min -> 60 L/h");
	CHECK(ch_flow_per_hour(10, 900001, 900000) == 0, "gap longer than the limit -> 0");
	CHECK(ch_flow_per_hour(10, 0, 900000) == 0, "dt 0 -> 0, no division by zero");
	CHECK(ch_flow_per_hour(1000, 3600000, 3600000) == 1000, "heat: 1 kWh in 1 h -> 1000 W");
	CHECK(ch_flow_per_hour(1000000, 1, 900000) == CH_FLOW_MAX, "clamped to int24");
	CHECK(ch_flow_per_hour(10, 7, 900000) == 5142857, "very short interval rounds correctly");
	CHECK(ch_flow_zero_after_ms(75000, 900000) == 150000, "zero after 2 x interval");
	CHECK(ch_flow_zero_after_ms(3000, 900000) == CH_FLOW_ZERO_MIN_MS, "at least 20 s");
	CHECK(ch_flow_zero_after_ms(600000, 900000) == 900000, "at most the gap limit");
	CHECK(ch_flow_zero_after_ms(UINT32_MAX, 900000) == 900000, "no overflow");

	printf("\n%s: %d failure(s)\n", failures ? "FAILED" : "ALL PASSED", failures);
	return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
