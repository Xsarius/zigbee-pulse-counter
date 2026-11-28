/*
 * Zigbee sleepy end device: endpoints, clusters, commissioning, polling.
 * All functions may be called from any thread; work is handed to the ZBOSS thread.
 *
 * Endpoints (see README, "How it works"):
 *   EP 1 = input IN1: Basic, Identify, Metering, Counter config (0xFC10)
 *   EP 2 = input IN2: Metering, Counter config (0xFC10)
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

enum zb_net_state {
	ZB_NET_IDLE,      /* not joined, not trying */
	ZB_NET_JOINING,   /* network steering / rejoin in progress */
	ZB_NET_JOINED,
};

/* Counter config cluster (manufacturer-specific range, no manufacturer code) */
#define WC_CONFIG_CLUSTER_ID          0xFC10
#define WC_CONFIG_ATTR_ROLE           0x0000  /* enum8  rw: enum ch_role */
#define WC_CONFIG_ATTR_PULSE_VALUE    0x0001  /* uint32 rw: base units per pulse */
#define WC_CONFIG_ATTR_METER_READING  0x0002  /* uint48 rw: total in base units */
#define WC_CONFIG_ATTR_RELEASE_MS     0x0003  /* uint16 rw: debounce release window */
#define WC_CONFIG_ATTR_PULSE_COUNT    0x0004  /* uint32 ro: raw pulses since reset */

/* Called on state changes (from the ZBOSS thread). */
typedef void (*zb_state_cb_t)(enum zb_net_state state);
/* Called when Identify starts (true) or stops (false). */
typedef void (*zb_identify_cb_t)(bool active);

int zb_device_start(zb_state_cb_t state_cb, zb_identify_cb_t identify_cb);

/* A pulse was counted on input `ch`: update and report its total. */
void zb_device_pulse(uint8_t ch);

/* New battery measurement: update Power Configuration attributes (reported). */
void zb_device_set_battery(uint16_t mv, bool low);

/* Re-apply all channel settings / totals (e.g. after counters were reset). */
void zb_device_refresh_all(void);

/* Restore channel configuration defaults (factory reset). */
void zb_device_config_defaults(void);

/* Short button press: joined -> fast-poll for a while (lets Z2M reach us);
 * not joined -> (re)start joining. */
void zb_device_user_action(void);

/* Leave the network and clear Zigbee network data (hold 5 s). */
void zb_device_leave(void);

enum zb_net_state zb_device_state(void);

/* Call `cb` from the ZBOSS thread (watchdog: proves that thread is running). */
void zb_device_ping(void (*cb)(void));

/* Joining, or the radio is on (a join attempt may outlast the joining state). */
bool zb_device_radio_busy(void);
