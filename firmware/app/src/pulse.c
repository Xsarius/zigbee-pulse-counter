/*
 * Pulse inputs: Zephyr glue around pulse_fsm.
 *
 *  - Both edges wake the CPU via the pin SENSE mechanism (sense-edge-mask in
 *    the board DTS), so waiting costs ~0 uA.
 *  - The ISR only reads the level and feeds the FSM; timing runs on a
 *    delayable work item per channel (system work queue).
 *  - For tuning the debounce on real hardware, each pulse cycle logs how long
 *    the input was closed and how many raw edges it produced.
 */
#include "pulse.h"
#include "pulse_fsm.h"

#include <zephyr/kernel.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>

LOG_MODULE_REGISTER(pulse, LOG_LEVEL_INF);

#define USER_NODE DT_PATH(zephyr_user)

struct channel {
	const char *name;
	struct gpio_dt_spec gpio;
	struct gpio_callback cb;
	struct k_work_delayable timer;
	struct k_spinlock lock;
	struct pulse_fsm fsm;
	atomic_t count;
	/* diagnostics for the current pulse cycle */
	uint32_t edges;
	int64_t closed_at;
};

static struct channel channels[PULSE_CHANNELS] = {
	{ .name = "IN1", .gpio = GPIO_DT_SPEC_GET(USER_NODE, reed_hot_gpios) },
	{ .name = "IN2", .gpio = GPIO_DT_SPEC_GET(USER_NODE, reed_cold_gpios) },
};

static pulse_cb_t user_cb;

static void apply_timer(struct channel *c, const struct pf_out *o)
{
	if (o->timer == PF_TIMER_START) {
		k_work_reschedule(&c->timer, K_MSEC(o->timer_ms));
	} else if (o->timer == PF_TIMER_CANCEL) {
		k_work_cancel_delayable(&c->timer);
	}
}

static void finish(struct channel *c, const struct pf_out *o)
{
	if (o->count) {
		struct pulse_event ev = {
			.ch = (uint8_t)(c - channels),
			.count = (uint32_t)atomic_inc(&c->count) + 1,
		};

		c->closed_at = k_uptime_get();
		LOG_INF("%s pulse #%u", c->name, ev.count);
		if (user_cb) {
			user_cb(&ev);
		}
	}
	if (o->released) {
		if (c->closed_at) {
			LOG_INF("%s released after %lld ms, %u raw edges", c->name,
				k_uptime_get() - c->closed_at, c->edges);
		} else {
			LOG_DBG("%s spike ignored (%u edges)", c->name, c->edges);
		}
		c->edges = 0;
		c->closed_at = 0;
	}
}

static void timer_handler(struct k_work *work)
{
	struct k_work_delayable *dw = k_work_delayable_from_work(work);
	struct channel *c = CONTAINER_OF(dw, struct channel, timer);
	k_spinlock_key_t key = k_spin_lock(&c->lock);
	bool active = gpio_pin_get_dt(&c->gpio) > 0;
	struct pf_out o = pf_timeout(&c->fsm, active);

	apply_timer(c, &o);
	k_spin_unlock(&c->lock, key);

	finish(c, &o);
}

static void edge_isr(const struct device *dev, struct gpio_callback *cb, uint32_t pins)
{
	struct channel *c = CONTAINER_OF(cb, struct channel, cb);
	k_spinlock_key_t key = k_spin_lock(&c->lock);
	bool active = gpio_pin_get_dt(&c->gpio) > 0;
	struct pf_out o = pf_edge(&c->fsm, active);

	c->edges++;
	apply_timer(c, &o);
	k_spin_unlock(&c->lock, key);
	/* pf_edge never confirms a pulse by itself (only the timer does) */
}

/* The level may have changed between the FSM's initial read and arming the
 * interrupt; feed the current level once so that edge is not lost. */
static void resync(struct channel *c)
{
	k_spinlock_key_t key = k_spin_lock(&c->lock);
	struct pf_out o = pf_edge(&c->fsm, gpio_pin_get_dt(&c->gpio) > 0);

	apply_timer(c, &o);
	k_spin_unlock(&c->lock, key);
}

int pulse_init(pulse_cb_t cb)
{
	user_cb = cb;

	for (size_t i = 0; i < PULSE_CHANNELS; i++) {
		struct channel *c = &channels[i];
		int err;

		if (!gpio_is_ready_dt(&c->gpio)) {
			return -ENODEV;
		}
		err = gpio_pin_configure_dt(&c->gpio, GPIO_INPUT);
		if (err) {
			return err;
		}
		k_work_init_delayable(&c->timer, timer_handler);

		bool active = gpio_pin_get_dt(&c->gpio) > 0;

		pf_init(&c->fsm, CONFIG_APP_PULSE_CONFIRM_MS, CONFIG_APP_PULSE_RELEASE_MS, active);

		gpio_init_callback(&c->cb, edge_isr, BIT(c->gpio.pin));
		err = gpio_add_callback(c->gpio.port, &c->cb);
		if (err) {
			return err;
		}
		err = gpio_pin_interrupt_configure_dt(&c->gpio, GPIO_INT_EDGE_BOTH);
		if (err) {
			return err;
		}
		resync(c);
		LOG_INF("%s on %s.%u: %s at start (confirm %u ms, release %u ms)", c->name,
			c->gpio.port->name, c->gpio.pin, active ? "CLOSED (not counted)" : "open",
			CONFIG_APP_PULSE_CONFIRM_MS, CONFIG_APP_PULSE_RELEASE_MS);
	}
	return 0;
}

int pulse_configure(uint8_t ch, bool enabled, uint16_t release_ms)
{
	if (ch >= PULSE_CHANNELS) {
		return -EINVAL;
	}
	struct channel *c = &channels[ch];
	int err;

	/* stop edges and timer, then re-arm from the current level */
	err = gpio_pin_interrupt_configure_dt(&c->gpio, GPIO_INT_DISABLE);
	if (err) {
		return err;
	}
	k_work_cancel_delayable(&c->timer);

	k_spinlock_key_t key = k_spin_lock(&c->lock);
	bool active = gpio_pin_get_dt(&c->gpio) > 0;

	pf_init(&c->fsm, CONFIG_APP_PULSE_CONFIRM_MS, release_ms, active);
	c->edges = 0;
	c->closed_at = 0;
	k_spin_unlock(&c->lock, key);

	if (enabled) {
		err = gpio_pin_interrupt_configure_dt(&c->gpio, GPIO_INT_EDGE_BOTH);
		resync(c);
	}
	LOG_INF("%s %s, release %u ms", c->name, enabled ? "armed" : "disabled", release_ms);
	return err;
}

uint32_t pulse_count(uint8_t ch)
{
	return ch < PULSE_CHANNELS ? (uint32_t)atomic_get(&channels[ch].count) : 0;
}

void pulse_set_count(uint8_t ch, uint32_t count)
{
	if (ch < PULSE_CHANNELS) {
		atomic_set(&channels[ch].count, (atomic_val_t)count);
	}
}

const char *pulse_name(uint8_t ch)
{
	return ch < PULSE_CHANNELS ? channels[ch].name : "?";
}
