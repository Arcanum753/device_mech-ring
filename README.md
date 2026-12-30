# device_mech-ring

Опциональное устройство механических часов с боем для [EspModular-Core](https://github.com/Arcanum753/EspModular-Core) (ESP32).
/ Optional mechanical chiming clock device for EspModular-Core (ESP32).

## Features

- Chiming mechanism (hammer/bell wheel): homing by sensor mark, step calibration, rotation by N full turns with configurable pauses.
- At the start of a new hour (within `time_begin..time_end`) strikes the current hour count.
- Uses `core_sys.timeNow()` as the time source; supports DEBUG/WORK modes via `enable_status`.
- Global `busy` integration: holds the `ring` lease (60 s, renewed during the strike sequence), manual moves `home/cnt/trn` are rejected with `Busy: <owner>` when occupied.
- Default pins: STEP=17, EN=16, SENS=32 (`INPUT_PULLUP`, active LOW), SENS_LED=27, DS3231 SQW/INT#=`DS3231_SQW_PIN` (13 in env).
- Board: ESP32 (`esp32_clock-mech_ring`).
- Requires `module_udp`, `module_otaclient`, `module_ds3231` and `device_clock-mech`.

### Required components

| Component | Purpose |
|---|---|
| `module_udp` | UDP discovery/telemetry |
| `module_otaclient` | OTA updates |
| `module_ds3231` | RTC time source |
| `device_clock-mech` | Shared clock mechanism/base dependency |

## Resources (`core_state`)

Does not publish `core_state` resources.

## Configuration

`/config_ring-mech.json`:

| Field | Description |
|---|---|
| `enable_status` | `0` = DEBUG, `1` = WORK |
| `stepsPerRevolution` | Steps per full revolution (calibration, default `152`) |
| `pollInterval` | Time polling interval, seconds |
| `errorLimitSteps` | Maximum allowed positioning error, steps |
| `ringPauseOne`, `ringPauseTwo` | Strike sequence pauses |
| `firstPosition` | Initial strike mechanism position |
| `time_begin`, `time_end` | Allowed strike window hours (`time_begin..time_end`) |

Saving is performed only by the web Save handler or `ring save`.

## Web & Terminal

Web page: `ring-mech.html` (`web/_menu.html`).

HTTP endpoints:

- `POST /ring-mech/save` — save configuration;
- `GET /ring-mech/info` — CVT status;
- `/ring-mech/turn`, `/ring-mech/en`, `/ring-mech/sens`, `/ring-mech/home`, `/ring-mech/count`, `/ring-mech/status`, `/ring-mech/reset`, `/ring-mech/ver` — debug/diagnostics and mechanism control.

Terminal command `ring` (`ring help`):

- `show`, `en`, `sens`, `home`, `cnt`, `mode`, `trn`, `time`, `save`;
- hidden aliases `r-enc`, `r-sens`, `r-home`, `r-cnt`, `r-mode`, `r-stat`, `r-save`, `r-trn`, `r-time`.

## Installation

1. Clone this device and its required components into `src/` (`device_mech-ring`, `device_clock-mech`, `module_ds3231`, `module_udp`, `module_otaclient`), or run `python python/fetch_modules.py --env esp32_clock-mech_ring`.
2. Add `+<device_mech-ring/>` and the required components to the env `src_filter` (as in `device_mech-ring.ini`).
3. Add `src/device_mech-ring/device_mech-ring.ini` and the required components' `.ini` files to `extra_configs` in `platformio.ini`.
4. Build the env; the device is registered via `[registry]`.

```bash
pio run -e esp32_clock-mech_ring
```

See [`AGENTS.md`](AGENTS.md) for architecture, pinout and acceptance details.

## License / Лицензия

[MIT License](LICENSE) — распространяется в виде **«как есть» (as-is)** без гарантий и ответственности автора. При использовании в производных проектах приветствуется ссылка на репозиторий и автора: **Фарсиев Ш. А. (псевдоним — Самуил Германович Арканум, [Arcanum753](https://github.com/Arcanum753))**.
