// SPDX-License-Identifier: GPL-3.0-only
// The Z906's console <-> amp protocol without the hardware: what the amp's bytes mean for the state, what goes on to
// the console, and the byte sequences for Home Assistant's commands. Tested on a PC: test/test_proto.c.
// The protocol: https://github.com/nomis/logitech-z906/blob/main/protocol.rst
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define Z906_MAX_LEVEL 43
#define Z906_MSG_MAX 48  // the longest multi-byte message passed on whole (the status is 24 bytes)

typedef struct {
    uint8_t volume, rear, center, bass;  // 0..43
    uint8_t input;                       // 1..6
    uint8_t effect;                      // its command: 0x14 3D, 0x15 4.1, 0x16 2.1, 0x35 none
    uint8_t effects[7];                  // each input's own effect, [1..6], as the amp keeps them (0: not heard yet)
    uint8_t signal;                      // the amp's decode state on a digital input, 0x17..0x1F (0: none heard yet)
    bool headphones;                     // plugged into the console (it tells the amp: 10, and 11 when pulled out)
    bool changed;                        // something above changed (the caller clears it once it's published)
} z906_state_t;

typedef struct {  // a multi-byte message from the amp being collected (AA type length data... checksum)
    uint8_t msg[Z906_MSG_MAX];
    size_t len;
    size_t status;  // where in z906_from_amp's `out` the status begins, when it returned Z906_EV_STATUS
} z906_parser_t;

enum { Z906_EV_NONE, Z906_EV_POWER_ON, Z906_EV_MESSAGE, Z906_EV_STATUS };  // (a status is a message too)

// One byte from the amp: the state follows it, out gets what goes on to the console (*n bytes, Z906_MSG_MAX at
// most: the byte itself; nothing while a multi-byte message is being collected, then all of it; or, when an AA
// turns out to have begun no message, the AA and what the bytes behind it come to, read again). Returns an event.
int z906_from_amp(z906_parser_t *p, z906_state_t *s, uint8_t b, uint8_t *out, size_t *n);

// A status message on its way to the console (msg: where z906_from_amp put it, `out` + the parser's `status`) with
// each input's kept effect ([1..6], 0: none kept) in place of the amp's, which forgets them over standby; the state too.
void z906_keep_effects(uint8_t *msg, z906_state_t *s, const uint8_t kept[7]);

// An incomplete multi-byte message given up (the amp went quiet in the middle): its bytes, to pass on (read again
// if it was a stray AA with single bytes behind it).
size_t z906_flush(z906_parser_t *p, z906_state_t *s, uint8_t *out);

// A command the amp answers with a multi-byte message (status, idle time, input volume, temperature): nothing may go
// to the amp until that reply is through.
bool z906_is_request(uint8_t b);

// To an input: the volume down to 0, the input, its effect (that input's own on inputs 1, 2 and 6, as the console
// does it; the current one while the amp's haven't been heard; none on the digital 3-5), the volume back up: to
// where it was, or to volume_after (>= 0). Returns its length.
size_t z906_select_input(const z906_state_t *s, uint8_t input, int volume_after, uint8_t *out);

// A level from one step to another: each step its up command (or the down one: up + 1) between two idle resets.
size_t z906_set_level(uint8_t from, uint8_t to, uint8_t up, uint8_t *out);

// A woken amp back to how it was left: to the input (as z906_select_input does it, with the volume) if it's on
// another one or at another volume, then each level's steps. want: volume, rear, centre, bass (over 43: none kept,
// the amp's own stays). Returns the length, Z906_RESTORE_MAX at most; 0: the amp is there already.
#define Z906_RESTORE_MAX (2 * Z906_MAX_LEVEL + 2 + 3 * 3 * Z906_MAX_LEVEL)
size_t z906_restore(const z906_state_t *s, uint8_t input, const uint8_t want[4], uint8_t *out);

// ---- Volume per Input: each input its own volume, on an amp that has one for all.
// of[] keeps the volume each input was last at. An input is newly chosen while it differs from `input`, the one the
// volume was last followed on, and gets its own volume one of three ways: Home Assistant's choice goes there in
// z906_select_input's ramp (the caller passes of[]), the console's own turn-up is stopped there
// (z906_from_console), and whatever else chose it is caught by z906_input_volume.
typedef struct {
    uint8_t of[7];     // [1..6]: the volume each input was last at (0: none kept yet, it takes the one it's found at)
    uint8_t input;     // the input the volume was last followed on (0: none yet)
    bool turning_up;   // z906_from_console's: the console is turning up onto a newly chosen input;
    uint8_t pass;      // of its steps, how many still go on to the amp;
    uint8_t answered;  // how many were answered in the amp's place (the console is that far above the amp);
    int64_t at;        // and when its last step came (ms)
} z906_volumes_t;

// The state, while input and volume hold still: it keeps the volume for the input it's on, and on a newly chosen
// input returns that input's own to go to (-1: nothing to do). At volume 0 nothing is kept and nothing returned:
// that's muted, or the console's ramp around an input change; the input's own follows once the volume is back up.
int z906_input_volume(z906_volumes_t *v, const z906_state_t *s);

// What the console says, on its way to the amp. Onto another input the console turns the volume down to 0, sends
// the input and, half a second later, turns back up to the volume it had: it repeats its steps up, a few at a time,
// until it has heard as many echoes, and shows the volume it has heard. Onto an input whose own volume is lower,
// only that many steps go on to the amp, which is never louder than the input was left; the rest are answered
// here, in the amp's place, and once the console rests (no step for Z906_RAMP_GAP_MS, or it turns down or changes
// the input) it hears as many steps down: it shows the amp's volume again. The same when it unmutes onto an input
// chosen meanwhile. If the input's own volume is higher, z906_input_volume gives the rest of the way.
// bytes: n of them (0 when it said nothing: called all the same, for that ending), changed in place; returns how
// many go on. answer, *m: what the console is to hear from here; room for Z906_MAX_LEVEL + 2 * n bytes.
#define Z906_RAMP_GAP_MS 150  // (mine sends three steps every 22 ms; one by hand comes later than this)
size_t z906_from_console(z906_volumes_t *v, const z906_state_t *s, uint8_t *bytes, size_t n, int64_t now_ms,
                         uint8_t *answer, size_t *m);

uint8_t z906_steps(int percent);  // Home Assistant's 0-100 % <-> the amp's 0-43
int z906_percent(uint8_t steps);
int z906_input_number(const char *name);  // "Input 1".."Input 6" -> 1..6 (0: not an input)
const char *z906_input_name(uint8_t input);
uint8_t z906_effect_code(const char *name);  // "3D", "2.1", "4.1", "Off" -> its command (0: not an effect)
const char *z906_effect_name(uint8_t code);
const char *z906_signal_name(uint8_t signal, uint8_t input);  // "5.1", "2.0", "No signal" ..., "Analog" on 1, 2, 6

// An input's command (02 05 03 04 06 07 for inputs 1-6: NVS keeps the input as this) and back.
uint8_t z906_input_code(uint8_t input);
uint8_t z906_input_from_code(uint8_t code);  // (0: not an input's)
