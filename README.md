# Door and window contact sensor: open firmware and printable parts

Open-source basic firmware and printable casing for a battery-powered door/window contact sensor.
The boards sold by homespec run the full firmware, which is not part of this repository.

## What is here

| Path | Contents | Licence |
|------|----------|---------|
| `firmware/` | Basic firmware: contact sensing, pairing and reporting over Matter or Zigbee (ESP-IDF) | GNU GPL v3.0 (`LICENSE`) |
| `hardware/stl/` | Printable parts for the casing (STL) | CERN-OHL-S v2.0 (`LICENSE-HARDWARE`) |
| `NOTICE` | Third-party components used by the firmware and their licences | as listed |

The circuit board design (schematic and layout) is not published. Only the finished boards are sold.

## Firmware

- Combined Matter and Zigbee build (`firmware/dual`): ESP-IDF v6.2 with esp-matter (main branch).
- Matter-only build (`firmware/matter`): ESP-IDF v5.3.6.
- Target chip: ESP32-H2 (to be confirmed per build).
- Not included in this version: radio power tuning, over-the-air update, factory and calibration tools, and the extra features on the sold boards.

## Printable parts (STL)

| File | What it is |
|------|------------|
| `dws_case_base_v6.stl` | Base of the casing |
| `dws_case_plate_v4.stl` | Mounting plate |
| `dws_case_plate_v4_riser_2mm.stl` | 2 mm riser for the plate |

Source: release 2026-12-07 (slide mount base v6, plate v4). Print settings and material are to be added once checked.

## Licences

- Firmware: GNU General Public License v3.0 (see `LICENSE`).
- Printable hardware files: CERN Open Hardware Licence Strongly Reciprocal v2.0 (see `LICENSE-HARDWARE`).
- Third-party components keep their own licences, listed in `NOTICE`.

## Trademarks

Matter and Zigbee are trademarks of their owners. This project is not certified by the Connectivity Standards Alliance or the Zigbee Alliance.
