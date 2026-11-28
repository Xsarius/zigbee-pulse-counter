#include "channel.h"

/* SummationFormatting: bit7 suppress leading zeros, bits 6..3 digits left of
 * the point, bits 2..0 digits right of the point -> 5.3 */
#define FMT_5_3 (0x80 | (5 << 3) | 3)
#define FMT_8_0 (0x80 | (8 << 3) | 0)

void ch_defaults(uint8_t ch, struct ch_cfg *c)
{
	c->role = (ch == 0) ? CH_ROLE_WATER_HOT : CH_ROLE_WATER_COLD;
	c->pulse_value = ch_default_pulse_value(c->role);
	c->offset = 0;
	c->release_ms = CH_RELEASE_MS_DEFAULT;
}

uint32_t ch_default_pulse_value(uint8_t role)
{
	switch (ch_family(role)) {
	case CH_FAMILY_WATER: return 10;      /* 10 L per pulse (meter's reed pulser) */
	case CH_FAMILY_HEAT:  return 1000;    /* 1 kWh per pulse */
	default:              return 1;
	}
}

enum ch_family ch_family(uint8_t role)
{
	switch (role) {
	case CH_ROLE_WATER_HOT:
	case CH_ROLE_WATER_COLD: return CH_FAMILY_WATER;
	case CH_ROLE_HEAT:       return CH_FAMILY_HEAT;
	case CH_ROLE_GENERIC:    return CH_FAMILY_COUNT;
	default:                 return CH_FAMILY_NONE;
	}
}

bool ch_cfg_valid(const struct ch_cfg *c)
{
	return ch_role_valid(c->role) && ch_pulse_value_valid(c->pulse_value) &&
	       ch_release_valid(c->release_ms) &&
	       c->offset >= -(int64_t)CH_TOTAL_MAX && c->offset <= (int64_t)CH_TOTAL_MAX;
}

bool ch_role_valid(uint8_t role)
{
	return role < CH_ROLE_COUNT;
}

bool ch_pulse_value_valid(uint32_t v)
{
	return v >= 1 && v <= CH_PULSE_VALUE_MAX;
}

bool ch_release_valid(uint16_t ms)
{
	return ms >= CH_RELEASE_MS_MIN && ms <= CH_RELEASE_MS_MAX;
}

void ch_set_role(struct ch_cfg *c, uint8_t role)
{
	if (!ch_role_valid(role) || role == c->role) {
		return;
	}
	if (ch_family(role) != ch_family(c->role)) {
		c->pulse_value = ch_default_pulse_value(role);
		c->offset = 0;
	}
	c->role = role;
}

static int64_t raw(const struct ch_cfg *c, uint32_t pulses)
{
	return (int64_t)pulses * (int64_t)c->pulse_value;
}

void ch_set_pulse_value(struct ch_cfg *c, uint32_t pulses, uint32_t pulse_value)
{
	if (!ch_pulse_value_valid(pulse_value) || pulse_value == c->pulse_value) {
		return;
	}
	uint64_t total = ch_total(c, pulses);

	c->pulse_value = pulse_value;
	ch_set_reading(c, pulses, total);
}

uint64_t ch_total(const struct ch_cfg *c, uint32_t pulses)
{
	int64_t t = c->offset + raw(c, pulses);

	if (t < 0) {
		return 0;
	}
	if ((uint64_t)t > CH_TOTAL_MAX) {
		return CH_TOTAL_MAX;
	}
	return (uint64_t)t;
}

void ch_set_reading(struct ch_cfg *c, uint32_t pulses, uint64_t reading)
{
	if (reading > CH_TOTAL_MAX) {
		reading = CH_TOTAL_MAX;
	}
	c->offset = (int64_t)reading - raw(c, pulses);
}

uint32_t ch_flow_per_hour(uint32_t pulse_value, uint32_t dt_ms, uint32_t max_gap_ms)
{
	if (dt_ms == 0 || dt_ms > max_gap_ms) {
		return 0;
	}
	uint64_t v = ((uint64_t)pulse_value * 3600000u + dt_ms / 2) / dt_ms;

	return v > CH_FLOW_MAX ? CH_FLOW_MAX : (uint32_t)v;
}

uint32_t ch_flow_zero_after_ms(uint32_t dt_ms, uint32_t max_gap_ms)
{
	uint64_t t = (uint64_t)dt_ms * 2;

	if (t < CH_FLOW_ZERO_MIN_MS) {
		t = CH_FLOW_ZERO_MIN_MS;
	}
	if (t > max_gap_ms) {
		t = max_gap_ms;
	}
	return (uint32_t)t;
}

struct ch_metering ch_metering(uint8_t role)
{
	switch (ch_family(role)) {
	case CH_FAMILY_WATER:
		return (struct ch_metering){ .unit_of_measure = 0x01, .device_type = 2,
					     .multiplier = 1, .divisor = 1000,
					     .summation_formatting = FMT_5_3 };
	case CH_FAMILY_HEAT:
		return (struct ch_metering){ .unit_of_measure = 0x00, .device_type = 5,
					     .multiplier = 1, .divisor = 1000,
					     .summation_formatting = FMT_5_3 };
	default:
		return (struct ch_metering){ .unit_of_measure = 0x0B, .device_type = 2,
					     .multiplier = 1, .divisor = 1,
					     .summation_formatting = FMT_8_0 };
	}
}

const char *ch_role_name(uint8_t role)
{
	static const char *const names[CH_ROLE_COUNT] = {
		"disabled", "water_hot", "water_cold", "heat", "generic",
	};

	return ch_role_valid(role) ? names[role] : "?";
}
