/*
 * Persistent storage of pulse counters and channel configuration
 * (Zephyr settings on NVS, "storage" partition, 8 KB).
 *
 * Writes are done on the system work queue, never in the caller's context,
 * so it is safe to call these from the ZBOSS thread.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "channel.h"

/* Initialise and load everything into RAM. Call before pulse_init(). */
int storage_init(void);

/* Values loaded at boot. Return false if nothing valid was stored. */
bool storage_loaded_cfg(uint8_t ch, struct ch_cfg *out);
uint32_t storage_loaded_count(uint8_t ch);

/* Channel configuration changed: save it (soon, asynchronously). */
void storage_save_cfg(uint8_t ch, const struct ch_cfg *c);

/* A pulse was counted: save counters according to the save policy
 * (every N pulses or after the max interval). */
void storage_counts_changed(void);

/* Save counters now (leave, low battery, before reset). Asynchronous. */
void storage_save_counts_now(void);

/* Factory reset: delete stored counters and configuration. Asynchronous. */
void storage_factory_reset(void);
