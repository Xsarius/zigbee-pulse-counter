# Zigbee Pulse Counter

<a href="https://buymeacoffee.com/xsarius"><img src="https://img.shields.io/badge/Buy%20me%20a%20coffee-FFDD00?style=for-the-badge&logo=buy-me-a-coffee&logoColor=black" alt="Buy me a coffee"></a>

[![tests](https://github.com/Xsarius/zigbee-pulse-counter/actions/workflows/tests.yml/badge.svg)](https://github.com/Xsarius/zigbee-pulse-counter/actions/workflows/tests.yml)

<p align="center"><img src="docs/images/board-3d.png" width="520" alt="Zigbee pulse counter PCB, 3D view"></p>

A battery-powered, two-channel Zigbee pulse counter for **water meters** (reed output), **heat meters**
(pulse output) and anything else that closes a contact. It runs for years on one CR2450 coin cell, reports
to **Home Assistant through Zigbee2MQTT**, and gets new firmware **over the air**.

- 2 independent inputs, each configurable as hot water, cold water, heat energy, generic pulses or off
- Totals that match the physical meter: set the meter reading once from Home Assistant, the counter continues from there
- **Flow** (L/min) per water input, and **power** (W) for a heat input
- Counters and settings stored in flash: a battery change or reset loses at most a few pulses
- Battery level and low-battery alarm, measured only when the cell has rested
- Signed over-the-air updates through Zigbee2MQTT (MCUboot, two slots, automatic rollback)
- Rejoins by itself after the coordinator was away (restart, update, unplugged dongle)
- Sleepy end device: CPU and radio off between events, inputs wake it through pin SENSE

> **Status:** v1.0.0, in daily use on two water meters (10 L per pulse). Battery life is
> estimated, not yet measured; see [Battery life](#battery-life).

## Installed

The board in a small box next to the meters, with the meters' own reed sensors wired to J1
(cold water on IN1, hot water on IN2):

| | | | |
|---|---|---|---|
| <img src="docs/images/installed-overview-v2.jpg" width="200" alt="Board installed next to the water meters"> | <img src="docs/images/installed-box.jpg" width="200" alt="Enclosure with the reed sensor cables in the J1 terminal"> | <img src="docs/images/installed-cold-meter.jpg" width="200" alt="Cold water meter with reed sensor"> | <img src="docs/images/installed-hot-meter.jpg" width="200" alt="Hot water meter with reed sensor"> |
| Overview | Enclosure and J1 terminal | Cold water meter (10 L per pulse) | Hot water meter (10 L per pulse) |

---

## Hardware

| Part | Notes |
|---|---|
| MCU | Nordic **nRF52840** (QIAA, aQFN73), internal DC/DC on, no 32.768 kHz crystal (internal RC) |
| Power | **CR2450** coin cell straight on VDD (no reverse-polarity protection: insert it the right way) |
| PCB | 4 layers, 2.4 GHz printed antenna |
| Inputs | **J1**: pin 1 = IN1 (P1.15), pin 3 = IN2 (P0.29), pins 2 / 4 = GND. 1 MΩ pull-ups; a reed closes the input to GND |
| Button | **SW1** (P1.06) |
| LED | **D3** (P0.13) |
| Programming | Tag-Connect **TC2030** (SWD). nRESET is not connected: reset over SWD only |

The Gerber and drill files are in [`hardware/gerbers/water_counter-gerbers.zip`](hardware/gerbers/water_counter-gerbers.zip),
ready to upload to a PCB manufacturer.

**Reed held closed:** if a meter stops with its magnet over the reed, about 3 µA flows through the pull-up until
the next litre. That's a property of every reed counter; it's included in the battery estimate.

## Case

A 3D-printable two-part snap-fit case, fitted to the PCB's STEP model (no part collides with it): **56.5 × 57 × 16.2 mm**.

| File | Part | Print orientation |
|---|---|---|
| [`hardware/case/case-base.stl`](hardware/case/case-base.stl) | base with 4 locating pins | as exported, floor on the bed |
| [`hardware/case/case-lid.stl`](hardware/case/case-lid.stl) | lid with LED light pipe and button guide | as exported, top on the bed |
| [`hardware/case/case-button.stl`](hardware/case/case-button.stl) | button plunger | as exported |

No supports needed; PLA or PETG, 0.2 mm layers. Assembly: put the PCB on the four pins with J1 in the wall cutout,
drop the plunger into the lid's button guide, and press the lid on (it snaps on both long sides; pull it off to
change the battery). The reed cables plug into J1 from outside.

<p align="center"><img src="docs/images/case-fit.png" width="380" alt="PCB in the case base"> <img src="docs/images/case-print-layout.png" width="380" alt="Case parts as printed"></p>

## How it works

Each input is one Zigbee endpoint (IN1 = endpoint 1, IN2 = endpoint 2) with the standard **Metering** cluster
(0x0702) and a small configuration cluster (0xFC10). A pulse is counted on the closing edge after 30 ms, and the
input must then stay open for 500 ms before the next pulse can count, which filters the slow, bouncy release of
water-meter reeds.

| Role | Unit per pulse (default) | Home Assistant entities |
|---|---|---|
| `water_hot`, `water_cold` | litres (10) | `water_consumed_inN` (m³, Energy → Water), `flow_inN` (L/min) |
| `heat` | Wh (1000) | `energy_inN` (kWh), `power_inN` (W) |
| `generic` | count (1) | `pulses_inN` |
| `disabled` | – | input switched off |

**Flow** is calculated from the time between the last two pulses, so with 10 L pulses it is the average over the
last 10 L. It goes back to 0 when the next pulse is overdue (twice the last interval, at least 20 s, at most 15 min).

### Button and LED

| Action | Result |
|---|---|
| Short press, not on a network | look for a network for 200 s (LED blinks once a second) |
| Short press, on a network | report totals, stay reachable for 60 s (3 quick flashes) |
| Hold 5 s | leave the network (long flash) |
| Hold 15 s | leave and reset counters and settings to defaults (3 flashes) |
| Boot | 2 flashes when it rejoins its network |
| Pulse | 1 flash per counted pulse for 10 min after boot or a button press (wiring check), then dark |

A factory-new device looks for a network only for 200 s and then waits for the button, so it never joins a
stranger's open network by itself. A device that already has a network retries on its own after 5 min, then with
a doubling wait up to every 2 h.

## Building the firmware

Requirements: **nRF Connect SDK v3.4.0** with the **nRF Connect SDK Zigbee add-on v1.4.0** (ZBOSS), installed
with `nrfutil sdk-manager`, and a J-Link (or an nRF52 DK as a programmer) with a TC2030 cable.

### 1. Create your signing key (once)

Updates are signed, and the bootloader only accepts images signed with the key it was built with. There is
deliberately **no fallback to MCUboot's public demo key**: the build fails without your key.

```bash
mkdir -p ~/.water-counter
python3 <ncs>/bootloader/mcuboot/scripts/imgtool.py keygen -k ~/.water-counter/mcuboot-ec-p256.pem -t ecdsa-p256
chmod 400 ~/.water-counter/mcuboot-ec-p256.pem
```

**Back this file up.** If you lose it, devices in the field can only be updated over SWD again. Never commit it.
Another location can be given with `-DSB_CONFIG_BOOT_SIGNATURE_KEY_FILE='"/path/to/key.pem"'`.

### 2. Build

From your NCS workspace, with `A` pointing to `firmware/app` of this repository:

```bash
# debug build (logs over RTT)
west build -b water_counter -d build/wc $A -- -DBOARD_ROOT=$A
# release build (no logging, lowest current) – use this for real devices
west build -b water_counter -d build/wc-rel $A -- -DBOARD_ROOT=$A -DEXTRA_CONF_FILE=overlay-release.conf
# development on an nRF52840 DK
west build -b nrf52840dk/nrf52840 -d build/dk $A -- -DBOARD_ROOT=$A
```

The build produces the bootloader, the signed application, and a Zigbee OTA file
`127F-5743-<version>-water-counter.zigbee` in the build folder.

### 3. First flash (SWD)

```bash
west flash -d build/wc-rel --erase
```

This writes MCUboot and the application. Every later update can go over the air.

### Unit tests

The counting state machine, channel configuration and battery / save policies are plain C and run on your computer
(and on every push, with gcc and clang, in [GitHub Actions](.github/workflows/tests.yml)):

```bash
make -C firmware/tests/pulse_fsm
make -C firmware/tests/channel
make -C firmware/tests/policy
```

## Zigbee2MQTT and Home Assistant

1. Copy [`firmware/ha/water_counter.mjs`](firmware/ha/water_counter.mjs) to `<zigbee2mqtt data>/external_converters/`
   and restart Zigbee2MQTT.
2. Enable **Permit join**, insert the battery (or short-press the button) and wait for the interview to finish.
3. On the device page, set `role_in1` / `role_in2`, and `meter_reading_in1` / `meter_reading_in2` to the numbers on
   your meters. The device is asleep most of the time: **short-press its button right before changing settings**.
4. In Home Assistant: **Settings → Dashboards → Energy → Water consumption**, add `water_consumed_in1` and `_in2`.

Setting a meter reading makes the total jump. Home Assistant's Energy dashboard counts that jump as consumption;
correct it once under **Developer tools → Statistics** if needed.

### Over-the-air updates

1. Raise the version in [`firmware/app/VERSION`](firmware/app/VERSION) (older versions are refused) and build the release.
2. Make a local update index:
   ```bash
   python3 firmware/ha/make_ota_index.py build/wc-rel/127F-5743-*.zigbee --out ota-out
   ```
3. Copy `ota-out/water_counter_ota.json` and the `ota-out/ota/` folder into the Zigbee2MQTT data folder,
   **as binary files** (Samba, scp, or a file manager's upload button; never paste the image into a text editor).
   Once, in Zigbee2MQTT's `configuration.yaml`:
   ```yaml
   ota:
     zigbee_ota_override_index_location: water_counter_ota.json
   ```
4. On the device's **OTA** page, press **Schedule**. The device asks for updates once an hour and starts the download
   by itself, with no button press. A download takes about 25 minutes, the install about 30 seconds.

The new image must rejoin within 30 minutes, or the bootloader puts the previous version back; a crash or hang
(watchdog, 10 min) does the same. Updates are refused below 2.6 V and stopped when the battery runs low.
Pulses are counted during the download, but not during the 30 s install.

## Battery life

Calculated from datasheet values and a measured radio on-time of about 0.025 %, **not yet measured with a power
analyser**:

| Consumer | Average current |
|---|---|
| Sleep (CPU stopped, RC oscillator, unused RAM off) | ~1.5–3 µA |
| Polls to the parent every 30 s | ~1.2 µA |
| Watchdog checks, hourly update check and reports, battery measurement | ~0.2 µA |
| Reports while water flows (~30 pulses a day) | ~0.1 µA |
| Reed pull-up while a meter stops on the magnet | 0–2 µA |
| **Total** | **~3–6 µA** |

That is roughly 26–53 mAh a year, so a CR2450 (~550 mAh usable) should last many years; in practice the cell's
own ageing is the limit. The poll interval (`CONFIG_APP_ZB_LONG_POLL_MS`) is the main setting to trade
responsiveness for battery life.

## Repository layout

```
firmware/app/        Zephyr / NCS application, board definition, MCUboot configuration
firmware/ha/         Zigbee2MQTT external converter, OTA index script
firmware/tests/      host unit tests
hardware/gerbers/    PCB fabrication files (Gerber + drill)
hardware/case/       3D-printable case (STL)
docs/images/         3D render and installation photos
```

## License

This project is free for **personal, educational and other non-commercial use**. **Commercial use is not
permitted**, including selling devices, boards or kits based on it, or using it in a commercial product or service.

- **Firmware and scripts** (`firmware/`): [PolyForm Noncommercial License 1.0.0](LICENSE.md)
- **Hardware design files, case, documentation and photos** (`hardware/`, `docs/`, this README): [Creative Commons
  Attribution-NonCommercial-ShareAlike 4.0](hardware/LICENSE.txt) (CC BY-NC-SA 4.0)

Required Notice: Copyright (c) 2026 Kuba Jaloszynski (https://github.com/Xsarius/zigbee-pulse-counter)

The firmware builds on the nRF Connect SDK, Zephyr, MCUboot and ZBOSS, which come under their own licenses and are
not part of this repository.

For commercial licensing, open an issue or contact me through GitHub.

If this project saved you a utility bill or a weekend, you can [buy me a coffee](https://buymeacoffee.com/xsarius). Thank you!
