// SPDX-License-Identifier: GPL-3.0-only
#include <string.h>
#include "z906_proto.h"

static const uint8_t INPUT_CODES[] = {0, 0x02, 0x05, 0x03, 0x04, 0x06, 0x07};  // input 1..6's commands

static void level(z906_state_t *s, uint8_t *l, int step) {
    int to = *l + step;
    if (to < 0 || to > Z906_MAX_LEVEL) return;  // (the amp ignores it there too)
    *l = (uint8_t)to;
    s->changed = true;
}

static void single(z906_state_t *s, uint8_t b) {
    uint8_t input = z906_input_from_code(b);
    if (input) {
        s->input = input;
        s->changed = true;
        return;
    }
    switch (b) {
        case 0x10: case 0x11:  // (headphones in; out, or the power-on, which is the same command)
            s->changed = s->changed || s->headphones != (b == 0x10);
            s->headphones = b == 0x10;
            break;
        case 0x08: level(s, &s->volume, 1); break;
        case 0x09: level(s, &s->volume, -1); break;
        case 0x0A: level(s, &s->bass, 1); break;
        case 0x0B: level(s, &s->bass, -1); break;
        case 0x0C: level(s, &s->center, 1); break;
        case 0x0D: level(s, &s->center, -1); break;
        case 0x0E: level(s, &s->rear, 1); break;
        case 0x0F: level(s, &s->rear, -1); break;
        case 0x17: case 0x18: case 0x19: case 0x1A: case 0x1B: case 0x1C: case 0x1D: case 0x1E: case 0x1F:
            s->signal = b;  // (the decode state: the amp tells the console when a digital input's signal changes)
            s->changed = true;
            break;
        case 0x14: case 0x15: case 0x16: case 0x35:
            s->effect = b;
            if (s->input >= 1 && s->input <= 6) s->effects[s->input] = b;
            s->changed = true;
            break;
    }
}

static const uint8_t ORDER[] = {4, 5, 2, 6, 1, 3};          // the status lists the effects in this order of inputs
static const uint8_t EFFECTS[] = {0x14, 0x16, 0x15, 0x35};  // (0 3D, 1 2.1, 2 4.1, 3 none: as their commands)

static void status(z906_state_t *s, const uint8_t *d) {  // the status message's data: levels, input, effects
    uint8_t *levels[] = {&s->volume, &s->rear, &s->center, &s->bass};
    for (int i = 0; i < 4; i++) *levels[i] = d[i] > Z906_MAX_LEVEL ? Z906_MAX_LEVEL : d[i];
    if (d[4] < 6) s->input = d[4] + 1;
    for (int i = 0; i < 6; i++)
        if (d[6 + i] < 4) s->effects[ORDER[i]] = EFFECTS[d[6 + i]];
    if (s->effects[s->input]) s->effect = s->effects[s->input];
    s->changed = true;
}

// The amp's multi-byte messages the protocol notes list, by type and data length: the status (0A, 20; at least its
// 12 used bytes), the idle time (0F, 3), an input's volume (08, 3), the temperature (0C, 5) and its answer to a
// reset (FF, 1).
static bool known_message(uint8_t type, uint8_t length) {
    return (type == 0x0A && length >= 12 && 4 + (size_t)length <= Z906_MSG_MAX) || (type == 0x0F && length == 3) ||
           (type == 0x08 && length == 3) || (type == 0x0C && length == 5) || (type == 0xFF && length == 1);
}

// AA type length data... checksum: collected and passed on once it's whole. One the notes list is taken at its
// word from its first three bytes; any other counts as a message if its checksum is right (another amplifier may
// send ones the notes don't have). What isn't one was a stray AA (noise as the amp wakes): the AA goes on as it
// came and the bytes collected behind it are read again, or the echoes among them were lost and the levels drifted.
int z906_from_amp(z906_parser_t *p, z906_state_t *s, uint8_t b, uint8_t *out, size_t *n) {
    uint8_t todo[Z906_MSG_MAX + 1] = {b};  // still to read: the byte, then what a stray AA gives back (48 at most:
    size_t count = 1;                      // every byte is either collected or waiting here, and each stray AA
    int event = Z906_EV_NONE;              // leaves for good)
    *n = 0;
    while (count) {
        uint8_t c = todo[0];
        memmove(todo, todo + 1, --count);
        if (p->len == 0 && c != 0xAA) {  // a single byte (an echo, mostly)
            single(s, c);
            out[(*n)++] = c;
            if (c == 0x11) event = Z906_EV_POWER_ON;  // (the amp's echo of the console's power-on)
            continue;
        }
        p->msg[p->len++] = c;
        if (p->len < 3) continue;
        bool known = known_message(p->msg[1], p->msg[2]);
        size_t whole = 4 + (size_t)p->msg[2];
        bool stray = !known && whole > Z906_MSG_MAX;  // (no message is that long)
        if (!stray && p->len < whole) continue;
        if (!stray) {
            uint8_t sum = 0;  // (type, length, data and checksum add up to 0)
            for (size_t i = 1; i < whole; i++) sum += p->msg[i];
            if (known || sum == 0) {  // (a listed one also with a wrong checksum: passed on, nothing read into it)
                bool is_status = sum == 0 && p->msg[1] == 0x0A && p->msg[2] >= 12;
                if (is_status) status(s, p->msg + 3);
                if (is_status) p->status = *n;
                memcpy(out + *n, p->msg, p->len);
                *n += p->len;
                p->len = 0;
                event = is_status ? Z906_EV_STATUS : event == Z906_EV_NONE ? Z906_EV_MESSAGE : event;
                continue;
            }
        }
        size_t rest = p->len - 1;
        out[(*n)++] = 0xAA;
        memmove(todo + rest, todo, count);
        memcpy(todo, p->msg + 1, rest);
        count += rest;
        p->len = 0;
    }
    return event;
}

void z906_keep_effects(uint8_t *msg, z906_state_t *s, const uint8_t kept[7]) {
    uint8_t *checksum = msg + 3 + msg[2];  // (AA, type, length, the data, the checksum: all of it adds up to 0)
    for (int i = 0; i < 6; i++)
        for (uint8_t code = 0; code < 4; code++)
            if (kept[ORDER[i]] == EFFECTS[code]) {
                *checksum += msg[9 + i] - code;
                msg[9 + i] = code;  // (the data's 7th byte on: the effects)
                s->effects[ORDER[i]] = EFFECTS[code];
            }
    if (s->effects[s->input]) s->effect = s->effects[s->input];
    s->changed = true;
}

size_t z906_flush(z906_parser_t *p, z906_state_t *s, uint8_t *out) {
    size_t n = p->len;
    if (n < 3 || known_message(p->msg[1], p->msg[2])) {  // (a listed message cut short: as it came)
        memcpy(out, p->msg, n);
        p->len = 0;
        return n;
    }
    uint8_t rest[Z906_MSG_MAX];  // a stray AA: it goes on as it came, what followed is read again
    memcpy(rest, p->msg + 1, n - 1);
    p->len = 0;
    out[0] = 0xAA;
    size_t total = 1;
    for (size_t i = 0; i + 1 < n; i++) {
        size_t m;
        z906_from_amp(p, s, rest[i], out + total, &m);
        total += m;
    }
    return total;
}

bool z906_is_request(uint8_t b) { return b == 0x34 || b == 0x31 || b == 0x2F || b == 0x25; }

size_t z906_select_input(const z906_state_t *s, uint8_t input, int volume_after, uint8_t *out) {
    size_t n = 0;
    for (int i = 0; i < s->volume; i++) out[n++] = 0x09;
    out[n++] = INPUT_CODES[input];
    bool analog = input == 1 || input == 2 || input == 6;
    out[n++] = !analog ? 0x35 : s->effects[input] ? s->effects[input] : s->effect;
    int up = volume_after < 0 ? s->volume : volume_after > Z906_MAX_LEVEL ? Z906_MAX_LEVEL : volume_after;
    for (int i = 0; i < up; i++) out[n++] = 0x08;
    return n;
}

size_t z906_set_level(uint8_t from, uint8_t to, uint8_t up, uint8_t *out) {
    if (to > Z906_MAX_LEVEL) to = Z906_MAX_LEVEL;
    size_t n = 0;
    for (; from != to; from += from < to ? 1 : -1) {
        out[n++] = 0x30;
        out[n++] = from < to ? up : (uint8_t)(up + 1);
        out[n++] = 0x30;
    }
    return n;
}

size_t z906_restore(const z906_state_t *s, uint8_t input, const uint8_t want[4], uint8_t *out) {
    size_t n = 0;
    bool volume = want[0] <= Z906_MAX_LEVEL && want[0] != s->volume;
    if (input != s->input || volume) n = z906_select_input(s, input, volume ? want[0] : -1, out);
    const uint8_t now[] = {s->rear, s->center, s->bass}, UP[] = {0x0E, 0x0C, 0x0A};
    for (int i = 0; i < 3; i++)
        if (want[1 + i] <= Z906_MAX_LEVEL) n += z906_set_level(now[i], want[1 + i], UP[i], out + n);
    return n;
}

int z906_input_volume(z906_volumes_t *v, const z906_state_t *s) {
    if (!s->volume) return -1;
    uint8_t *own = &v->of[s->input];
    bool chosen = v->input != s->input;
    v->input = s->input;
    if (chosen && *own && *own != s->volume) return *own;
    *own = s->volume;
    return -1;
}

static size_t rest(z906_volumes_t *v, uint8_t *answer) {  // the console's turn-up is over: back down to the amp's
    size_t n = v->answered;
    memset(answer, 0x09, n);
    v->turning_up = false;
    v->answered = 0;
    return n;
}

size_t z906_from_console(z906_volumes_t *v, const z906_state_t *s, uint8_t *bytes, size_t n, int64_t now_ms,
                         uint8_t *answer, size_t *m) {
    *m = v->turning_up && now_ms - v->at > Z906_RAMP_GAP_MS ? rest(v, answer) : 0;
    size_t kept = 0;
    for (size_t i = 0; i < n; i++) {
        uint8_t b = bytes[i];
        if (b != 0x08) {
            if (v->turning_up && (b == 0x09 || z906_input_from_code(b))) *m += rest(v, answer + *m);
            bytes[kept++] = b;
            continue;
        }
        // a first step up from silence on a newly chosen input that has a volume of its own: the turn-up onto it
        if (!v->turning_up && !s->volume && v->input != s->input && v->of[s->input]) {
            v->turning_up = true;
            v->pass = v->of[s->input];
        }
        if (!v->turning_up) {
            bytes[kept++] = b;
            continue;
        }
        v->at = now_ms;
        if (v->pass) {
            v->pass--;
            bytes[kept++] = b;
        } else {  // (always answered: left without, the console repeats the step for ever)
            if (v->answered < Z906_MAX_LEVEL) v->answered++;  // (it shows no more than that, whatever it asked)
            answer[(*m)++] = 0x08;
        }
    }
    return kept;
}

uint8_t z906_steps(int percent) {
    if (percent <= 0) return 0;
    if (percent >= 100) return Z906_MAX_LEVEL;
    return (uint8_t)((percent * Z906_MAX_LEVEL + 50) / 100);  // (rounded)
}

int z906_percent(uint8_t steps) { return (steps * 100 + Z906_MAX_LEVEL / 2) / Z906_MAX_LEVEL; }

static const char *INPUT_NAMES[] = {"", "Input 1", "Input 2", "Input 3", "Input 4", "Input 5", "Input 6"};

int z906_input_number(const char *name) {
    for (int i = 1; i <= 6; i++)
        if (!strcmp(name, INPUT_NAMES[i])) return i;
    return 0;
}

const char *z906_input_name(uint8_t input) { return input >= 1 && input <= 6 ? INPUT_NAMES[input] : ""; }

static const struct { const char *name; uint8_t code; } EFFECT_NAMES[] = {
    {"3D", 0x14}, {"2.1", 0x16}, {"4.1", 0x15}, {"Off", 0x35}};

uint8_t z906_effect_code(const char *name) {
    for (int i = 0; i < 4; i++)
        if (!strcmp(name, EFFECT_NAMES[i].name)) return EFFECT_NAMES[i].code;
    return 0;
}

const char *z906_effect_name(uint8_t code) {
    for (int i = 0; i < 4; i++)
        if (code == EFFECT_NAMES[i].code) return EFFECT_NAMES[i].name;
    return "Off";
}

const char *z906_signal_name(uint8_t signal, uint8_t input) {
    static const char *NAMES[] = {"5.1", "No signal", "4.1", "3.1", "2.1", "2.0", "Digital", "2.0", "Unknown"};
    if (input < 3 || input > 5) return "Analog";
    return signal >= 0x17 && signal <= 0x1F ? NAMES[signal - 0x17] : "Unknown";
}

uint8_t z906_input_code(uint8_t input) { return input >= 1 && input <= 6 ? INPUT_CODES[input] : 0; }

uint8_t z906_input_from_code(uint8_t code) {
    for (uint8_t i = 1; i <= 6; i++)
        if (code == INPUT_CODES[i]) return i;
    return 0;
}
