# Updates and troubleshooting

## Updates

After the first flash over USB, `./flash.sh` updates the bridge over Wi-Fi (on Windows, update over USB as in the
build guide). It sends the image to
`http://z906/update` (set `DEVICE` to the ESP32's address if your network doesn't resolve the name). The ESP32 writes
it, switches the speakers off, restarts, and they come back as they were. `flash.sh` waits until the new build runs
and has reached MQTT. A build that doesn't make it within 2 minutes is rolled back, and `sensor.z906_status` says
`rolled back`. If `flash.sh` was interrupted, run it again: it sees the build that's already there.

The update password is `UPDATE_PASSWORD` from `secrets.h`, or the MQTT password if that isn't set. `flash.sh` reads
it from there too, while the ESP32 still expects the one it was built with: a build that changes it goes over USB
(`./flash.sh --usb`).

## Troubleshooting

- **The ESP32 lost power on its own and doesn't come back when plugged in:** unplug it and plug it in again, or
  press EN. Without its own power the console half powers it through GPIO 18, and it misses its reset.
- **The console switches off by itself after a while:** that's its automatic standby. Hold Level for 5 s to turn
  the automatic standby off.
- **The console switches inputs or effects by itself:** in standby, hold Input for 8 s. That resets all its settings.
- **Power stays off in Home Assistant although the speakers play:** the bridge tells the link from three pins, and
  `z906/debug` shows their voltages whenever the console starts. With the speakers on they should read about 0 V, 3 V
  and 0 V (pins 8, 9 and 15). If yours differ, move the `SENSE_` limits at the top of `firmware/main/main.c`.
- **Something odd while the console starts:** watch `z906/debug`.
- **`flash.sh` can't reach the ESP32:** set `DEVICE` to its address (MQTT has it on `z906/ip`). A wrong password
  gets "wrong password".
- **"ESP-IDF isn't set up"** from `flash.sh`: your system's Python is probably newer than the one ESP-IDF was
  installed with. Set `IDF_PYTHON_ENV_PATH` to ESP-IDF's own environment under `~/.espressif/python_env/` and try
  again.

## Known limits

- No case. The boards just lie next to the amplifier.
- For a few seconds after the speakers come on, the bridge puts the input, volume and levels back to what they were.
  What is chosen with the remote in those seconds can be undone.
- With my wiring, headphones on the console's socket have a constant background noise, also with nothing playing;
  without the bridge it is gone. The headphone signal comes from the amplifier on pins 1 and 2, with its ground on
  pin 3, and my pass-through wires are loose, 20 to 30 cm long and run around the ESP32. A short shielded lead for
  those three (the shield on pin 3), or the three twisted together and kept away from the ESP32 and the subwoofer,
  should cure it. I haven't tried: I don't use the socket.
- MQTT and updates aren't encrypted, and the image isn't signed: an update needs the password, nothing more.
