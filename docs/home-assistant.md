# Home Assistant and MQTT

The bridge shows up through MQTT discovery as the device "Z906":

| Entity | What |
|---|---|
| `binary_sensor.z906_power` | the speakers are on |
| `binary_sensor.z906_headphones` | headphones are plugged into the console (off while the speakers are off) |
| `button.z906_power_button` | presses the console's power button |
| `button.z906_console_restart` | switches the speakers off, cuts the console's power for 1.5 s, restores (under Diagnostic) |
| `select.z906_input` | Input 1 … Input 6 |
| `select.z906_effect` | 3D, 2.1, 4.1, Off (only on inputs 1, 2 and 6); each keeps its own over power-off |
| `sensor.z906_signal` | what arrives on a digital input (3–5): 5.1, 2.0, No signal ...; Analog on 1, 2 and 6 |
| `number.z906_volume`, `_volume_bass`, `_volume_center`, `_volume_rear` | levels in % |
| `switch.z906_volume_per_input` | on: each input keeps the volume it was last at; off (the default): one volume for all inputs |
| `sensor.z906_firmware` | the running build (the start of its ELF's SHA-256) |
| `sensor.z906_status` | how it last started: `ok`, `crashed` or `rolled back`, with the reason and backtrace as attributes |

<img src="home-assistant.jpg" width="360" alt="The Z906 device in Home Assistant: Effect, Input, Power Button and the four levels; the Headphones, Power and Signal sensors; the Volume per Input switch; under Diagnostic, Console Restart, Firmware and Status">

## MQTT topics

Each entity's state is on `homeassistant/<kind>/z906/<name>/state`, and what can be set takes commands on `.../set`:

| Topic | Payload |
|---|---|
| `homeassistant/select/z906/input/set` | `Input 1` … `Input 6` |
| `homeassistant/select/z906/effect/set` | `3D`, `2.1`, `4.1` or `Off` |
| `homeassistant/number/z906/volume/set`, `.../volume/bass/set`, `.../volume/center/set`, `.../volume/rear/set` | 0 to 100 |
| `homeassistant/button/z906/power_button/set`, `.../console_restart/set` | `PRESS`, not retained |
| `homeassistant/switch/z906/volume_per_input/set` | `ON` / `OFF` |
| `homeassistant/binary_sensor/z906/power/state`, `.../headphones/state` | `ON` / `OFF` |
| `homeassistant/sensor/z906/signal/state` | as the Signal sensor shows it |
| `z906/version`, `z906/status`, `z906/status/attributes`, `z906/availability`, `z906/ip` | build, start state and its details, `online` / `offline`, its address |
| `z906/debug` | the sense pins and the bytes both ways while the console starts |

The entity ids are fixed, so it's one Z906 per broker.
