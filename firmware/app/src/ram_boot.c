/*
 * Power up all RAM before anything uses it.
 *
 * The application switches unused RAM off (RAM_POWER_DOWN_LIBRARY). Planned
 * reboots switch it back on first, but a watchdog or fatal-error reset does not.
 * If MCUboot then starts an image that uses more RAM than the one that was
 * running, its stacks or data could sit in RAM that is still off.
 * MCUboot itself only uses the first 16 KB, which are never switched off.
 *
 * Runs before the stack is set up: registers only, no calls, no variables.
 */
#include <soc.h>

void soc_early_reset_hook(void)
{
	NRF_POWER->RAM[0].POWERSET = 0xFFFF;
	NRF_POWER->RAM[1].POWERSET = 0xFFFF;
	NRF_POWER->RAM[2].POWERSET = 0xFFFF;
	NRF_POWER->RAM[3].POWERSET = 0xFFFF;
	NRF_POWER->RAM[4].POWERSET = 0xFFFF;
	NRF_POWER->RAM[5].POWERSET = 0xFFFF;
	NRF_POWER->RAM[6].POWERSET = 0xFFFF;
	NRF_POWER->RAM[7].POWERSET = 0xFFFF;
	NRF_POWER->RAM[8].POWERSET = 0xFFFF;
	__DSB();
}
