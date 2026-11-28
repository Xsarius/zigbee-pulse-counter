/* Hardware watchdog: resets the chip when the system work queue or ZBOSS hangs. */
#pragma once

/* Start it. Call first thing in main(): a hang during start-up must also reset. */
int watchdog_start(void);

/* Begin the liveness checks. Call after zb_device_start(). */
void watchdog_run_checks(void);
