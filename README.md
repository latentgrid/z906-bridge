# Z906 Bridge

Z906 Bridge is ESP32 firmware that adds MQTT control to the Logitech Z906 speaker system, for use with Home
Assistant. The ESP32 is wired in between the control console and the amplifier and relays their serial link, so the
console and its remote continue to work.

![The bridge from the front, the ESP32 on its board between the two DE-15 plugs, and the board's soldered back](docs/photos/board.jpg)

## Features

- Power, input, effect and the four volume levels in Home Assistant, what signal a digital input receives and
  whether headphones are plugged in.
  Changes show up within 70 ms.
- The console and the remote keep working alongside.
- After a power cut, power, input, volume and levels come back as they were.
- For amplifiers that forget their input, effects, volume and levels in standby: the bridge puts them back.
- Each input can keep a volume of its own (a switch in Home Assistant, off by default).
- Updates over Wi-Fi that roll back if they fail, crash reports, and a console restart from Home Assistant.

How it works: [docs/design.md](docs/design.md). It builds on the work of Jupsi, OllieeeChap and nomis:
[docs/credits.md](docs/credits.md).

Developed and tested on one Z906. Units differ (some keep their input over standby, mine doesn't), so yours may
behave differently somewhere; the firmware assumes as little as it can, and reports are welcome.

## Build

An ESP32, two DE-15 breakout boards, an S8550 transistor and two resistors, plus
[ESP-IDF v5.5.5](https://docs.espressif.com/projects/esp-idf/en/v5.5.5/esp32/get-started/) and an MQTT broker in
Home Assistant. Every step is in the [build guide](docs/build.md); the short version:

```sh
cp firmware/main/secrets.example.h firmware/main/secrets.h   # Wi-Fi and broker
./flash.sh --usb                                             # first time
./flash.sh                                                   # updates over Wi-Fi
```

The speakers show up in Home Assistant as the device "Z906". Entities and topics:
[docs/home-assistant.md](docs/home-assistant.md). Updates and troubleshooting: [docs/maintenance.md](docs/maintenance.md).

## License

[GPL-3.0-only](LICENSE). None of those projects' code is included. Not affiliated with Logitech.

[Contributing](CONTRIBUTING.md) · Built on [ESP-IDF](https://github.com/espressif/esp-idf) (Apache 2.0), not
included.
