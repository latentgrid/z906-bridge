# Design

The ESP32 sits on the DE-15 cable between the console and the amplifier. It passes both serial links through (57600
baud, 8O1), follows the amplifier's status and sends its own commands when Home Assistant asks. The console and the
remote keep working as before.

The idea and the protocol come from earlier projects ([credits](credits.md)). The firmware is C on ESP-IDF, built
around what the amplifier and the console turned out to do when measured.

## What the Z906 does, and what the firmware does about it

**A waking amplifier sends noise.** For about 250 ms after power-on it holds its sense pin at 1.45 V and sends
garbage. Relayed, that garbage makes the console switch inputs, set the volume to 0 or ignore its power button. So
the relay only runs while the sense pins say the link is up (pin 8 ≤ 0.5 V, pin 9 ≥ 1.7 V, pin 15 ≤ 0.25 V), and
bytes with a parity or framing error are dropped. Passed on, they'd go out with a correct parity, as real commands.
The amplifier's status only counts if its checksum matches.

**The sense pins' levels are not the obvious ones.** The console's supply reads 2.9 to 3.3 V through the transistor,
and pin 15 only moves between 0 V and about 0.5 V. Each limit lies mid-way between what the pin read with the link up
and in every other state on my unit, and the pins have to fail for 300 ms before the console counts as off.

**Some amplifiers forget their settings in standby;** mine does. It wakes on Input 1 at its own volume and levels,
whatever the console shows. The firmware follows these as they change, asks for the status 2 s after the amplifier's
power-on echo and sends what differs from how the amplifier was left: the input, the volume, the three levels. An
amplifier that kept everything is left alone.

**Such an amplifier also forgets each input's effect in standby.** It lists 3D for them again, and the console,
which reads its own from that list, puts 3D back at the next input change. So the firmware keeps the effect last
chosen on each analog input, in Home Assistant or at the console, and writes it into the status on its way to the
console: both then send the right one.

**An amplifier that keeps its settings saves them only when the console switches it off.** After a power cut it
comes back with old ones. The ESP32 keeps power, input, volume and levels in flash (a level once it has held for 5 s)
and puts them back after a power cut, ramping from the amplifier's real volume. On a fresh install, with nothing kept
yet, it leaves the speakers off and the rest alone.

**The amplifier has one volume for all inputs.** With Volume per Input switched on, the firmware keeps the volume each
input was last at and sets it when that input is chosen. From Home Assistant an input change turns the volume down to
0 and back up anyway, and it goes up to the new input's volume. The amplifier fades its volume over about a quarter
second, though: sent in one go, a quieter input started while the old volume was still fading. So to a quieter input
the firmware waits 0.4 s at 0 before it switches. Volume 0 counts as muted: nothing is kept for it, and an input
chosen while muted gets its volume when the sound is back. Switching Volume per Input off forgets the kept volumes.

**At the console, an input change is the console's own.** It turns the volume down to 0, sends the input and, half a
second later, turns back up to the volume it had. It repeats each step until it hears the amplifier's echo, and it
shows the volume it has heard. Onto an input with a lower volume of its own, the firmware passes on only that many
steps and answers the rest in the amplifier's place. Held back without an answer, the console went on repeating them
for as long as it was on, showing the old volume. Once the console rests, the firmware tells it as many steps down,
and it shows what the amplifier plays. An input with a higher volume gets the rest of the way once input and volume
have held for 0.3 s.

**Cutting the console's power while the speakers play makes the amplifier click.** Planned restarts (an update,
Console Restart) switch the speakers off with the power button first and cut the power 0.3 s after the amplifier
confirms.

**A freshly powered console needs its start-up in the right order,** or it stays lit and ignores everything. The
firmware follows the measured order: lit after 1.1 s, status asked, standby after the second reply, then the press.

**State on a timer arrives seconds late.** Every change is published the moment it happens, and MQTT's queue is
checked every 20 ms: 42–64 ms from a volume change to Home Assistant.
