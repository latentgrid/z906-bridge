# Credits

The firmware is written from scratch in C on ESP-IDF, but the project stands on others' work:

- **[nomis/logitech-z906](https://github.com/nomis/logitech-z906)**: the reverse-engineered
  [protocol](https://github.com/nomis/logitech-z906/blob/main/protocol.rst) and
  [interface](https://github.com/nomis/logitech-z906/blob/main/interface.rst) notes: the byte codes, what each pin
  does and the layout of the status message.
- **[Jupsi/logi_z906_wifi](https://github.com/Jupsi/logi_z906_wifi)**: the Arduino firmware that first put an ESP32
  between the console and the amplifier and brought the Z906 to Home Assistant over MQTT.
- **[oollie-g/logi_z906_HA](https://github.com/oollie-g/logi_z906_HA)** (OllieeeChap's, where this project started):
  a fork of Jupsi's firmware that adds the console's power button to Home Assistant.

From them come the hardware idea (an ESP32 between console and amplifier on two DE-15 breakout boards), the protocol
facts (the byte codes, the order in which the status message lists the inputs' effects, and that effects only apply to
inputs 1, 2 and 6) and the interface (the MQTT topic layout and the entity ids). None of their code is in here.

## Licence

GNU General Public License, version 3 only (`GPL-3.0-only`), see [LICENSE](../LICENSE). The code is new, but it stays
GPL-3.0 because it grew out of the GPL-3.0 firmware above (Jupsi's and OllieeeChap's) and keeps its interface. nomis'
notes are CC0.

Built on [ESP-IDF](https://github.com/espressif/esp-idf) (Apache 2.0), not included.
