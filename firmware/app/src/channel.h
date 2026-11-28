/*
 * Channel configuration and totals - pure C, no Zephyr / ZBOSS (unit-tested on the host).
 *
 * A channel = one physical input (IN1 / IN2) + its configuration:
 *   role         what is connected (water hot / cold, heat, generic, disabled)
 *   pulse_value  value of one pulse in the role's base unit (L, Wh, or count)
 *   offset       added to pulses * pulse_value so the total matches the real meter
 *   release_ms   debounce release window
 *
 * Totals are reported through the ZCL Metering cluster as uint48 in base units;
 * Multiplier / Divisor turn them into m3 or kWh.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define CH_COUNT 2

enum ch_role {
	CH_ROLE_DISABLED = 0,
	CH_ROLE_WATER_HOT = 1,
	CH_ROLE_WATER_COLD = 2,
	CH_ROLE_HEAT = 3,
	CH_ROLE_GENERIC = 4,
	CH_ROLE_COUNT
};

/* Unit family: values are only comparable within one family */
enum ch_family {
	CH_FAMILY_NONE,
	CH_FAMILY_WATER,   /* litres */
	CH_FAMILY_HEAT,    /* Wh */
	CH_FAMILY_COUNT,   /* raw pulses */
};

struct ch_cfg {
	uint8_t role;
	uint32_t pulse_value;
	int64_t offset;
	uint16_t release_ms;
};

/* ZCL Metering representation for a role */
struct ch_metering {
	uint8_t unit_of_measure;   /* 0x01 m3, 0x00 kWh, 0x0B unitless */
	uint8_t device_type;       /* 2 water, 5 heat */
	uint32_t multiplier;
	uint32_t divisor;
	uint8_t summation_formatting;
};

#define CH_TOTAL_MAX            0xFFFFFFFFFFFFull   /* uint48 */
#define CH_PULSE_VALUE_MAX      1000000u
#define CH_RELEASE_MS_MIN       10u
#define CH_RELEASE_MS_MAX       10000u
#define CH_RELEASE_MS_DEFAULT   500u

void ch_defaults(uint8_t ch, struct ch_cfg *c);
uint32_t ch_default_pulse_value(uint8_t role);
enum ch_family ch_family(uint8_t role);

/* Whole-record check for configuration loaded from flash. */
bool ch_cfg_valid(const struct ch_cfg *c);

bool ch_role_valid(uint8_t role);
bool ch_pulse_value_valid(uint32_t v);
bool ch_release_valid(uint16_t ms);

/* Change role. Within the same unit family (hot <-> cold) pulse value and
 * offset are kept; across families they reset to the new role's defaults. */
void ch_set_role(struct ch_cfg *c, uint8_t role);

/* Change pulse value keeping the current total unchanged. */
void ch_set_pulse_value(struct ch_cfg *c, uint32_t pulses, uint32_t pulse_value);

/* Total in base units: offset + pulses * pulse_value, clamped to [0, uint48]. */
uint64_t ch_total(const struct ch_cfg *c, uint32_t pulses);

/* Make the total equal `reading` (base units) at the current pulse count. */
void ch_set_reading(struct ch_cfg *c, uint32_t pulses, uint64_t reading);

/*
 * Flow (Metering InstantaneousDemand) from the time between two pulses, in base
 * units per hour (L/h, or W for heat). 0 when dt_ms is 0 or longer than
 * max_gap_ms; clamped to the int24 range of the attribute.
 */
#define CH_FLOW_MAX       0x7FFFFFu
#define CH_FLOW_ZERO_MIN_MS 20000u
uint32_t ch_flow_per_hour(uint32_t pulse_value, uint32_t dt_ms, uint32_t max_gap_ms);

/* How long to wait for the next pulse before reporting zero flow: twice the last
 * interval, at least CH_FLOW_ZERO_MIN_MS, at most max_gap_ms. */
uint32_t ch_flow_zero_after_ms(uint32_t dt_ms, uint32_t max_gap_ms);

struct ch_metering ch_metering(uint8_t role);
const char *ch_role_name(uint8_t role);
