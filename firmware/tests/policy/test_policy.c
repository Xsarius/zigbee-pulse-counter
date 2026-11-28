/*
 * Host unit tests for policy.c (battery curve, save policy) and ch_cfg_valid().
 * Run:  make -C firmware/tests/policy
 */
#include <stdio.h>
#include <stdlib.h>

#include "../../app/src/policy.h"
#include "../../app/src/channel.h"

static int failures;

#define CHECK(cond, ...) do {                                             \
	if (cond) { printf("PASS  "); } else { printf("FAIL  "); failures++; } \
	printf(__VA_ARGS__); printf("\n");                                \
} while (0)

int main(void)
{
	/* battery curve (0.5 % units) */
	CHECK(battery_pct_x2(3300) == 200, "3.3 V (fresh, unloaded) -> 100 %%");
	CHECK(battery_pct_x2(3000) == 200, "3.0 V -> 100 %%");
	CHECK(battery_pct_x2(2950) == 190, "2.95 V -> 95 %%");
	CHECK(battery_pct_x2(2800) == 140, "2.8 V -> 70 %%");
	CHECK(battery_pct_x2(2650) == 60, "2.65 V -> 30 %%");
	CHECK(battery_pct_x2(2400) == 10, "2.4 V (low threshold) -> 5 %%");
	CHECK(battery_pct_x2(2200) == 0 && battery_pct_x2(1800) == 0, "<= 2.2 V -> 0 %%");

	int mono = 1;
	for (uint16_t mv = 1800; mv < 3400; mv += 5) {
		if (battery_pct_x2(mv + 5) < battery_pct_x2(mv)) {
			mono = 0;
		}
	}
	CHECK(mono, "curve is monotonic 1.8..3.4 V");

	CHECK(battery_voltage_zcl(2949) == 29 && battery_voltage_zcl(2950) == 30,
	      "BatteryVoltage rounds to 100 mV");
	CHECK(battery_voltage_zcl(65000) == 0xFE, "BatteryVoltage clamps (0xFF = invalid)");

	/* save policy: every 10 pulses or 15 min */
	struct save_policy p = { .every_pulses = 10, .max_interval_s = 900 };

	CHECK(!save_due(&p, 0, 100000, 0), "nothing unsaved -> no save, however long ago");
	CHECK(!save_due(&p, 3, 100, 0), "3 pulses after 100 s -> wait");
	CHECK(save_due(&p, 10, 100, 0), "10 pulses -> save now");
	CHECK(save_due(&p, 1, 900, 0), "1 pulse, 15 min since last save -> save");
	CHECK(save_delay_s(&p, 300, 0) == 600, "timer: 300 s elapsed -> 600 s to go");
	CHECK(save_delay_s(&p, 2000, 0) == 0, "timer overdue -> 0");
	/* uptime seconds wrap: last save 296 s before the wrap */
	CHECK(!save_due(&p, 1, 5, 4294967000u), "across wrap: 301 s elapsed -> not yet");
	CHECK(save_due(&p, 1, 700, 4294967000u), "across wrap: 996 s elapsed -> save");

	/* worst-case flash wear: 300 L/day per meter, 2 meters = 60 pulses/day -> ~6-100 writes/day */
	CHECK(60 / p.every_pulses + 24 * 3600 / p.max_interval_s <= 110,
	      "<= ~110 counter writes/day (NVS on 8 KB: fine for decades)");

	/* update gate */
	CHECK(ota_battery_ok(2600, 2600), "update allowed at the threshold");
	CHECK(!ota_battery_ok(2599, 2600), "update declined just below it");
	CHECK(ota_battery_ok(0, 2600), "update allowed while the battery is not measured");

	/* config validation */
	struct ch_cfg c;

	ch_defaults(0, &c);
	CHECK(ch_cfg_valid(&c), "defaults are valid");
	c.role = 9;
	CHECK(!ch_cfg_valid(&c), "invalid role rejected");
	ch_defaults(0, &c);
	c.pulse_value = 0;
	CHECK(!ch_cfg_valid(&c), "pulse value 0 rejected");
	ch_defaults(0, &c);
	c.release_ms = 1;
	CHECK(!ch_cfg_valid(&c), "release 1 ms rejected");
	ch_defaults(0, &c);
	c.offset = -5000;
	CHECK(ch_cfg_valid(&c), "negative offset allowed");

	printf("\n%s: %d failure(s)\n", failures ? "FAILED" : "ALL PASSED", failures);
	return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
