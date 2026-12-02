# Building and installing the bridge

## What you need

| Part | What I used | Used for |
|---|---|---|
| ESP32 board | [AZDelivery ESP32 NodeMCU Dev Kit C](https://www.amazon.de/dp/B074RG86SR) (38 pins); any classic ESP32 board with the same pins free will do | the firmware |
| DE-15 breakout boards | [CERRXIAN DB15 3-row breakout, male + female](https://www.amazon.de/dp/B07MRH9JD3), with screw terminals | between the amplifier and the console's cable |
| PNP transistor | S8550 (TO-92) | switches the console's supply (pin 11) |
| Resistors | 1 kΩ and 2 kΩ | the S8550's base and base–emitter |
| Perfboard | a small piece | the ESP32, the S8550 and the resistors |
| Wire | any thin hookup wire | |
| USB power supply | any 5 V USB supply and cable | the ESP32 |

You also need a computer with Linux or macOS and Home Assistant on the same network as the bridge. Windows works
too, see [step 5](#5-flash-the-esp32).

## 1. Wire the boards

![Wiring](wiring.svg)

Keep the Z906 unplugged while you wire, and leave the amplifier closed: there's mains voltage in there.

The female board goes onto the amplifier's console socket, the console's cable into the male board.

| DE-15 pin | Console's cable (male board) | Amplifier (female board) | ESP32 |
|---|---|---|---|
| 1–5, 7, 14, 16 (the breakout's terminal for the plug's shell) | straight through | straight through | – |
| 6 (ground) | straight through | straight through | GND |
| 8 (the amp's 3.3 V pulse at comms start/stop) | straight through | straight through | GPIO 32 (sense) |
| 9 (the console's 3.3 V while powered) | straight through | straight through | GPIO 34 (sense) |
| 15 (the console's 0 V while comms are active) | straight through | straight through | GPIO 36 (sense) |
| 10 | the console's power button (its 3.3 V leg) | not connected | GPIO 25: pulled to GND = pressed |
| 11 (the console's supply) | S8550 collector | S8550 emitter | GPIO 18 → 1 kΩ → base; 2 kΩ base–emitter |
| 12 | console's Rx ← GPIO 17 | amp's Tx → GPIO 27 | |
| 13 | console's Tx → GPIO 4 | amp's Rx ← GPIO 23 | |

Mind the S8550's orientation: emitter to the amplifier's side, collector to the console's. The other way round the
console simply stays dead. Pin meanings: [nomis' interface notes](https://github.com/nomis/logitech-z906/blob/main/interface.rst).

If you use the console's headphone socket, keep the wires for pins 1, 2 and 3 short and together: they carry the
headphone signal and its ground. Mine run loose like the rest, and the headphones have a constant background noise
([Known limits](maintenance.md#known-limits)).

![Left, the male DE-15 board with its screw terminals, wired; right, the S8550's board with its 1 kΩ and 2 kΩ resistors](photos/boards-wired.jpg)

**Check:** multimeter on continuity. Every straight-through pin beeps between the two boards; pins 10, 11, 12 and 13
don't.

## 2. Add the power-button wire in the console

The bridge presses the console's power button through pin 10, which the Z906 doesn't need, so inside the console
that wire has to go to the button.

1. Unplug the Z906 and open the console. [This video](https://www.youtube.com/watch?v=9TF8og7Zhb8) shows the
   whole process. [This one](https://www.youtube.com/watch?v=MzMyuozamec) is quicker to follow, but its console had
   been opened before and comes apart much more easily than a fresh one. You can leave the volume knob on. It's hard
   to get open without scratching the shell, so pry from the bottom, where marks don't show. Some consoles are
   reportedly glued inside, and then the front's clips can break.
2. Find the cable's pin-10 wire. In my console it's the violet one, but colours may differ between revisions, so
   measure before you cut anything: multimeter on continuity, one probe on pin 10 of the cable's plug, and find the
   wire that beeps.
3. Find the power button's 3.3 V leg. Plug the console back into the amplifier and the Z906 into the mains: one leg
   measures 3.3 V against pin 6 (ground), the other 0 V.
4. Unplug the Z906 again. Cut the pin-10 wire where it meets the console's board and insulate the stub left on the
   connector, so it can't touch anything. The wire's free end, the one that comes from the cable, is too short to
   reach the button: solder a piece of thin wire from it to that leg (the teal one in the photo).
5. Close the console.

The button still works by hand: the ESP32 only pulls the pin to ground, never drives it high.

![Inside the console: the added wire (teal) to the power button's 3.3 V leg](photos/console-button.jpg)

## 3. Set up MQTT in Home Assistant

Already running a broker? Skip to the last point.

1. **Settings → Add-ons → Add-on store**: install **Mosquitto broker** and start it. (Home Assistant OS; on other
   installs run any MQTT broker.)
2. **Settings → Devices & services**: Home Assistant offers the discovered MQTT integration. Click **Configure**
   and **Submit**.
3. **Settings → People → Users** (only visible with advanced mode on in your profile): add a user called `z906` with
   a password. That's the bridge's MQTT login.
4. Note the broker's address: `mqtt://`, Home Assistant's IP address and `:1883`, for example
   `mqtt://192.168.0.10:1883`.

## 4. Install ESP-IDF and get the code

The firmware is built with ESP-IDF v5.5.5. Install the
[packages it needs](https://docs.espressif.com/projects/esp-idf/en/v5.5.5/esp32/get-started/linux-macos-setup.html#step-1-install-prerequisites)
for your system first, then:

```sh
mkdir -p ~/esp && cd ~/esp
git clone -b v5.5.5 --recursive https://github.com/espressif/esp-idf.git esp-idf-v5.5.5
./esp-idf-v5.5.5/install.sh esp32
cd ~ && git clone https://github.com/latentgrid/z906-bridge.git && cd z906-bridge
```

`flash.sh` looks for ESP-IDF in `~/esp/esp-idf-v5.5.5`. Somewhere else? Set `IDF_PATH`.

Now your settings:

```sh
cp firmware/main/secrets.example.h firmware/main/secrets.h
```

Fill in `firmware/main/secrets.h`: Wi-Fi name and password (2.4 GHz only), the broker's address from step 3 and the
MQTT login. Updates over Wi-Fi use the MQTT password, or `UPDATE_PASSWORD` if you want a separate one. The settings
end up inside the firmware, so don't hand your build around.

## 5. Flash the ESP32

Connect the ESP32 to your computer over USB and run this in the repository's folder:

```sh
./flash.sh --usb
```

The first build takes a few minutes.

- **Linux:** the ESP32 shows up as `/dev/ttyUSB0`. "Permission denied"? Add yourself to the group that owns it
  (`dialout` on Debian and Ubuntu, `uucp` on Arch) and log out and back in.
- **macOS:** the port is called something like `/dev/cu.usbserial-0001`; run `PORT=/dev/cu.usbserial-0001
  ./flash.sh --usb`. Older macOS versions need the board's
  [CP210x driver](https://www.silabs.com/developer/usb-to-uart-bridge-vcp-drivers).
- **Windows:** `flash.sh` doesn't run there. Open the ESP-IDF PowerShell from
  [Espressif's installer](https://docs.espressif.com/projects/esp-idf/en/v5.5.5/esp32/get-started/windows-setup.html)
  and run `idf.py -p COM3 flash` in the `firmware` folder (with your board's COM port).

**Check:** within a minute a new device **Z906** appears in Home Assistant under **Settings → Devices & services →
MQTT**, with Power off. That's all it knows so far, nothing's connected yet.

## 6. Connect it to the Z906

1. Unplug the Z906 from the mains.
2. Put the female board onto the amplifier's console socket and plug the console's cable into the male board.
3. Power the ESP32 from its USB supply, before the Z906, and keep it powered. If the ESP32 has no power of its own,
   the console half powers it and it can hang.
4. Plug the Z906 back in.

**Check:** press **Power Button** in Home Assistant. The console lights up, the speakers come on and Power switches
to on. Turn the volume or change the input on the console, and Home Assistant follows almost instantly.

On a fresh install the bridge changes nothing by itself. Once you use the speakers it remembers power, input,
volume and each input's effect.

## Next

- Entities and MQTT topics: [home-assistant.md](home-assistant.md).
- Later updates go over Wi-Fi with `./flash.sh`: see [updates and troubleshooting](maintenance.md).
