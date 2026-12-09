# Door/window contact sensor: basic firmware

Firmware for the `dws_main` v1.0 board (ESP32-H2-MINI-1-H4S, DRV5032FA Hall switch, two CR2450 cells).

What it does, and all it does:

- reports **open / closed** when the magnet moves away from or back to the Hall switch;
- reports the **battery level** of the two cells (every 4 hours by default, and on a short button press);
- speaks **Matter over Thread** or **Zigbee 3.0**, chosen by the slide switch when the board starts
  (up = Matter, down = Zigbee). Each protocol keeps its own pairing;
- sleeps between events (light sleep, sleepy end device in both protocols).

There is no update over the air, no radio power tuning, no set-up page and no Wi-Fi in this firmware.

## Using it

| Action | What happens |
|---|---|
| Slide switch up, start | Matter over Thread. Unpaired: pairing over Bluetooth LE is open. |
| Slide switch down, start | Zigbee. Unpaired: the board searches for a network that allows joining, every few seconds. |
| Short button press | LED blinks; contact state and battery are reported again. |
| Button held 10 s | Factory reset of the protocol the switch selects; the board restarts unpaired. |
| Door opens / closes | One short LED blink and a report. |

**Zigbee:** the device is an IAS Zone contact switch (model `DWS-H2-dual`, manufacturer `DIY`) with a Power
Configuration cluster. The firmware sends the battery voltage and percentage to the coordinator itself (a Report
Attributes frame) at every measurement; no reporting set-up by the coordinator is needed.

**Matter:** endpoint 1 is a Contact Sensor (Boolean State: true = closed) with a Power Source cluster.
This build uses the SDK's **test** vendor ID 0xFFF1, test product ID 0x8010, the SDK's test certificates and the SDK's
default test set-up code (passcode 20202021, discriminator 3840, the same on every unit). That is fine for your own
home and nothing more: it is not a certified Matter product, and some ecosystems warn about or refuse test devices.

## Building

Needs **ESP-IDF release/v6.2** and **esp-matter (main branch)**, both installed with their own install scripts.

```
export IDF_PATH=/path/to/esp-idf-v6.2
export ESP_MATTER=/path/to/esp-matter
./build.sh
```

The first run sets the target to `esp32h2`. Flash through the board's test pads (UART or USB) with `idf.py flash`.
Flash layout: bootloader 0x0, partition table 0xC000, application 0x20000 (single `factory` partition).

## Settings

Defaults are in the table in `main/settings.c`. Each value can be overridden by a number stored in the NVS namespace
`dws` under the same name (see `main/settings.h` for what each one means). There is no interface for changing them
at run time in this firmware.

## Status

The same sensor code runs on five boards in daily use as part of a larger development firmware. **This reduced
version has been built but not yet run on a board.** The battery report sent by the firmware over Zigbee is new in
this version and has not run on any board. Battery life has not been measured.

## Files

- `main/app_main.cpp`: start-up, protocol choice, Matter side, battery task
- `main/app_zigbee.cpp`: Zigbee side
- `main/drivers.c`: Hall switch, button, LED, battery measurement
- `main/settings.c`, `main/settings.h`: tunables
- `main/board.h`: pin map of board v1.0
