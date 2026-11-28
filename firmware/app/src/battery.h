/* Battery (VDD) measurement via the SAADC internal VDD input. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Called from the system work queue after each measurement. */
typedef void (*battery_cb_t)(uint16_t mv, bool low);

/* `radio_busy` = do not measure now (joining). May be NULL. */
typedef bool (*battery_busy_t)(void);

/* Measure now (call before the radio starts) and then every CONFIG_APP_BATTERY_PERIOD_H hours. */
int battery_init(battery_cb_t cb, battery_busy_t radio_busy);

/* Measure once the cell has rested: CONFIG_APP_BATTERY_QUIET_S from now. Call when the
 * radio has been or will be busy (joined, button press); calling again starts over. */
void battery_measure_rested(void);

/* During an update: measure right away, under load. Not reported and not used for the
 * low-battery alarm, only for battery_load_low(). */
void battery_check_load(void);
bool battery_load_low(void);

uint16_t battery_mv(void);   /* last value, 0 = not measured yet */
bool battery_low(void);
