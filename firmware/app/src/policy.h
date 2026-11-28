/*
 * Small pure-C policies (unit-tested on the host): battery percentage from
 * voltage, and when to write counters to flash.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/* CR2450 (Li-MnO2) remaining capacity estimate from loaded voltage.
 * Returns ZCL BatteryPercentageRemaining units: 0..200 = 0..100 % in 0.5 % steps. */
uint8_t battery_pct_x2(uint16_t mv);

/* ZCL BatteryVoltage: 100 mV units, rounded. */
uint8_t battery_voltage_zcl(uint16_t mv);

/* May an update run at this voltage? 0 = not measured: allowed, otherwise an update
 * could not fix a broken measurement. */
bool ota_battery_ok(uint16_t mv, uint16_t min_mv);

/* Counter save policy.
 *   unsaved_pulses  pulses counted since the last save (all channels)
 *   now_s / last_save_s  seconds (monotonic)
 * Save when enough pulses accumulated, or when at least one is unsaved and
 * the max interval has passed. */
struct save_policy {
	uint16_t every_pulses;   /* e.g. 10 */
	uint32_t max_interval_s; /* e.g. 900 = 15 min */
};

bool save_due(const struct save_policy *p, uint32_t unsaved_pulses, uint32_t now_s,
	      uint32_t last_save_s);

/* Seconds until a time-based save is due (for arming a timer); 0 = now. */
uint32_t save_delay_s(const struct save_policy *p, uint32_t now_s, uint32_t last_save_s);
