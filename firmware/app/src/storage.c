/*
 * Counters and channel configuration in flash (Zephyr settings / NVS).
 *
 * Keys:  wc/cfg<n>  struct stored_cfg (versioned)
 *        wc/cnt<n>  uint32_t pulse count
 * Counter writes follow policy.c: every CONFIG_APP_SAVE_EVERY_PULSES pulses or
 * CONFIG_APP_SAVE_MAX_INTERVAL_MIN after the first unsaved pulse.
 */
#include "storage.h"
#include "policy.h"
#include "pulse.h"

#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>
#include <zephyr/sys/atomic.h>

LOG_MODULE_REGISTER(storage, LOG_LEVEL_INF);

#define CFG_VERSION 1

struct stored_cfg {
	uint8_t version;
	uint8_t role;
	uint16_t release_ms;
	uint32_t pulse_value;
	int64_t offset;
} __packed;

static struct ch_cfg loaded_cfg[CH_COUNT];
static bool loaded_cfg_ok[CH_COUNT];
static uint32_t loaded_cnt[CH_COUNT];

static uint32_t saved_cnt[CH_COUNT];
static uint32_t last_save_s;

static const struct save_policy policy = {
	.every_pulses = CONFIG_APP_SAVE_EVERY_PULSES,
	.max_interval_s = CONFIG_APP_SAVE_MAX_INTERVAL_MIN * 60U,
};

static uint32_t now_s(void)
{
	return (uint32_t)(k_uptime_get() / 1000);
}

/* ------------------------------------------------------------ loading */

static int wc_set(const char *name, size_t len, settings_read_cb read_cb, void *cb_arg)
{
	const char *next;
	int ch;

	if (settings_name_steq(name, "cfg0", &next) && !next) {
		ch = 0;
	} else if (settings_name_steq(name, "cfg1", &next) && !next) {
		ch = 1;
	} else if (settings_name_steq(name, "cnt0", &next) && !next) {
		ch = 2;
	} else if (settings_name_steq(name, "cnt1", &next) && !next) {
		ch = 3;
	} else {
		return -ENOENT;
	}

	if (ch < 2) {
		struct stored_cfg s;

		if (len != sizeof(s) || read_cb(cb_arg, &s, sizeof(s)) != sizeof(s) ||
		    s.version != CFG_VERSION) {
			LOG_WRN("cfg%d: ignoring stored record (len %u)", ch, len);
			return 0;
		}
		struct ch_cfg c = { .role = s.role, .pulse_value = s.pulse_value,
				    .offset = s.offset, .release_ms = s.release_ms };

		if (ch_cfg_valid(&c)) {
			loaded_cfg[ch] = c;
			loaded_cfg_ok[ch] = true;
		} else {
			LOG_WRN("cfg%d: stored record invalid, using defaults", ch);
		}
	} else {
		uint32_t v;

		if (len == sizeof(v) && read_cb(cb_arg, &v, sizeof(v)) == sizeof(v)) {
			loaded_cnt[ch - 2] = v;
		}
	}
	return 0;
}

SETTINGS_STATIC_HANDLER_DEFINE(wc, "wc", NULL, wc_set, NULL, NULL);

int storage_init(void)
{
	int err = settings_subsys_init();

	if (err) {
		LOG_ERR("settings init: %d", err);
		return err;
	}
	err = settings_load_subtree("wc");
	if (err) {
		LOG_ERR("settings load: %d", err);
	}
	for (int ch = 0; ch < CH_COUNT; ch++) {
		saved_cnt[ch] = loaded_cnt[ch];
		LOG_INF("IN%d: stored count %u, config %s", ch + 1, loaded_cnt[ch],
			loaded_cfg_ok[ch] ? "restored" : "defaults");
	}
	last_save_s = now_s();
	return err;
}

bool storage_loaded_cfg(uint8_t ch, struct ch_cfg *out)
{
	if (ch >= CH_COUNT || !loaded_cfg_ok[ch]) {
		return false;
	}
	*out = loaded_cfg[ch];
	return true;
}

uint32_t storage_loaded_count(uint8_t ch)
{
	return ch < CH_COUNT ? loaded_cnt[ch] : 0;
}

/* ------------------------------------------------------------ saving (work queue) */

static struct ch_cfg pending_cfg[CH_COUNT];
static atomic_t cfg_dirty;           /* bit n = channel n */
static atomic_t counts_dirty;
static atomic_t reset_pending;

static void save_counts(void)
{
	for (int ch = 0; ch < CH_COUNT; ch++) {
		uint32_t v = pulse_count(ch);
		char key[8] = "wc/cnt0";

		key[6] = (char)('0' + ch);
		if (v != saved_cnt[ch]) {
			int err = settings_save_one(key, &v, sizeof(v));

			if (err) {
				LOG_ERR("save %s: %d", key, err);
			} else {
				saved_cnt[ch] = v;
			}
		}
	}
	last_save_s = now_s();
	LOG_INF("counters saved (%u, %u)", saved_cnt[0], saved_cnt[1]);
}

static void save_cfg(int ch)
{
	struct stored_cfg s = {
		.version = CFG_VERSION,
		.role = pending_cfg[ch].role,
		.release_ms = pending_cfg[ch].release_ms,
		.pulse_value = pending_cfg[ch].pulse_value,
		.offset = pending_cfg[ch].offset,
	};
	char key[8] = "wc/cfg0";

	key[6] = (char)('0' + ch);
	int err = settings_save_one(key, &s, sizeof(s));

	if (err) {
		LOG_ERR("save %s: %d", key, err);
	} else {
		LOG_INF("IN%d config saved", ch + 1);
	}
}

static void save_handler(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(save_work, save_handler);

static void save_handler(struct k_work *work)
{
	if (atomic_cas(&reset_pending, 1, 0)) {
		const char *keys[] = { "wc/cfg0", "wc/cfg1", "wc/cnt0", "wc/cnt1" };

		for (size_t i = 0; i < ARRAY_SIZE(keys); i++) {
			(void)settings_delete(keys[i]);
		}
		memset(saved_cnt, 0, sizeof(saved_cnt));
		atomic_clear(&cfg_dirty);
		atomic_clear(&counts_dirty);
		LOG_INF("storage cleared (factory reset)");
		return;
	}

	atomic_val_t dirty = atomic_clear(&cfg_dirty);

	for (int ch = 0; ch < CH_COUNT; ch++) {
		if (dirty & BIT(ch)) {
			save_cfg(ch);
		}
	}
	if (atomic_clear(&counts_dirty)) {
		save_counts();
	}
}

void storage_save_cfg(uint8_t ch, const struct ch_cfg *c)
{
	if (ch >= CH_COUNT) {
		return;
	}
	pending_cfg[ch] = *c;
	atomic_or(&cfg_dirty, BIT(ch));
	/* the offset follows the counters: save both together */
	atomic_set(&counts_dirty, 1);
	k_work_reschedule(&save_work, K_MSEC(200));   /* coalesce bursts of writes */
}

static uint32_t unsaved_pulses(void)
{
	uint32_t n = 0;

	for (int ch = 0; ch < CH_COUNT; ch++) {
		uint32_t v = pulse_count(ch);

		n += (v >= saved_cnt[ch]) ? (v - saved_cnt[ch]) : 1;   /* reset counts as change */
	}
	return n;
}

void storage_counts_changed(void)
{
	uint32_t unsaved = unsaved_pulses();
	uint32_t now = now_s();

	if (save_due(&policy, unsaved, now, last_save_s)) {
		atomic_set(&counts_dirty, 1);
		k_work_reschedule(&save_work, K_NO_WAIT);
	} else if (unsaved > 0) {
		/* arm (or keep) the time-based save; don't push it further out */
		atomic_set(&counts_dirty, 1);
		k_work_schedule(&save_work, K_SECONDS(save_delay_s(&policy, now, last_save_s)));
	}
}

void storage_save_counts_now(void)
{
	atomic_set(&counts_dirty, 1);
	k_work_reschedule(&save_work, K_NO_WAIT);
}

void storage_factory_reset(void)
{
	atomic_set(&reset_pending, 1);
	k_work_reschedule(&save_work, K_NO_WAIT);
}
