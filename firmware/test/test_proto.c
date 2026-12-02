// SPDX-License-Identifier: GPL-3.0-only
// The protocol module on a PC, from firmware/:
// cc -std=c11 -Wall -Wextra -Imain test/test_proto.c main/z906_proto.c -o test_proto && ./test_proto
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "z906_proto.h"

static z906_state_t state(void) {
    z906_state_t s = {.volume = 10, .rear = 20, .center = 20, .bass = 20, .input = 3, .effect = 0x35};
    return s;
}

static int feed(z906_parser_t *p, z906_state_t *s, const uint8_t *bytes, size_t len, uint8_t *out, size_t *out_len) {
    int ev = Z906_EV_NONE;  // all bytes in; what came out, the last event that wasn't none
    *out_len = 0;
    for (size_t i = 0; i < len; i++) {
        size_t n;
        int e = z906_from_amp(p, s, bytes[i], out + *out_len, &n);
        *out_len += n;
        if (e != Z906_EV_NONE) ev = e;
    }
    return ev;
}

static void test_echoes_follow_the_state_and_go_on(void) {
    z906_parser_t p = {0};
    z906_state_t s = state();
    uint8_t out[8];
    size_t n;
    assert(z906_from_amp(&p, &s, 0x08, out, &n) == Z906_EV_NONE && n == 1 && out[0] == 0x08);
    assert(s.volume == 11 && s.changed);
    z906_from_amp(&p, &s, 0x09, out, &n);
    z906_from_amp(&p, &s, 0x09, out, &n);
    assert(s.volume == 9);
    z906_from_amp(&p, &s, 0x0A, out, &n);  // bass up
    z906_from_amp(&p, &s, 0x0D, out, &n);  // centre down
    z906_from_amp(&p, &s, 0x0E, out, &n);  // rear up
    assert(s.bass == 21 && s.center == 19 && s.rear == 21);
    z906_from_amp(&p, &s, 0x07, out, &n);  // input 6's command
    assert(s.input == 6);
    z906_from_amp(&p, &s, 0x05, out, &n);  // input 2's
    assert(s.input == 2);
    z906_from_amp(&p, &s, 0x16, out, &n);  // 2.1
    assert(s.effect == 0x16);
}

static void test_levels_stop_at_0_and_43(void) {
    z906_parser_t p = {0};
    z906_state_t s = state();
    s.volume = 0;
    s.bass = Z906_MAX_LEVEL;
    uint8_t out[8];
    size_t n;
    z906_from_amp(&p, &s, 0x09, out, &n);
    z906_from_amp(&p, &s, 0x0A, out, &n);
    assert(s.volume == 0 && s.bass == Z906_MAX_LEVEL && !s.changed);
    assert(n == 1 && out[0] == 0x0A);  // (still passed on: the console shows it)
}

static void test_power_on_echo_is_an_event(void) {
    z906_parser_t p = {0};
    z906_state_t s = state();
    uint8_t out[8];
    size_t n;
    assert(z906_from_amp(&p, &s, 0x11, out, &n) == Z906_EV_POWER_ON && n == 1);
    assert(z906_from_amp(&p, &s, 0x30, out, &n) == Z906_EV_NONE && n == 1 && out[0] == 0x30 && !s.changed);
}

static size_t message(const uint8_t *body, size_t len, uint8_t *msg) {  // AA, the body, its checksum
    uint8_t sum = 0;
    msg[0] = 0xAA;
    for (size_t i = 0; i < len; i++) {
        msg[1 + i] = body[i];
        sum += body[i];
    }
    msg[1 + len] = (uint8_t)(0x100 - sum);
    return len + 2;
}

static size_t status_message(uint8_t *msg) {  // volume 12, rear 21, centre 22, bass 23, input 6, its effect 2.1
    const uint8_t body[] = {0x0A, 0x14, 12, 21, 22, 23, 5, 0,
                            3, 3, 0, 1, 0, 3,  // effects in the amp's order: inputs 4 5 2 6 1 3 (input 6: 1 = 2.1)
                            0, 0x00, 0x01, 0x05, 0x04, 0, 0, 0};
    return message(body, sizeof body, msg);
}

static void test_status_goes_on_whole_and_sets_everything(void) {
    z906_parser_t p = {0};
    z906_state_t s = state();
    uint8_t msg[32], out[64];
    size_t len = status_message(msg), n;
    for (size_t i = 0; i + 1 < len; i++) {
        assert(z906_from_amp(&p, &s, msg[i], out, &n) == Z906_EV_NONE && n == 0);
    }
    assert(z906_from_amp(&p, &s, msg[len - 1], out, &n) == Z906_EV_STATUS);
    assert(n == len && !memcmp(out, msg, len));
    assert(s.volume == 12 && s.rear == 21 && s.center == 22 && s.bass == 23 && s.input == 6 && s.effect == 0x16);
    assert(s.changed);
    assert(z906_from_amp(&p, &s, 0x08, out, &n) == Z906_EV_NONE && n == 1 && s.volume == 13);  // (single again)
}

static void test_status_with_a_bad_checksum_goes_on_but_changes_nothing(void) {
    z906_parser_t p = {0};
    z906_state_t s = state();
    uint8_t msg[32], out[64];
    size_t len = status_message(msg), n;
    msg[len - 1] ^= 0x01;
    assert(feed(&p, &s, msg, len, out, &n) == Z906_EV_MESSAGE);
    assert(n == len && !memcmp(out, msg, len) && s.volume == 10 && s.input == 3 && !s.changed);
}

static void test_other_messages_go_on_whole(void) {
    z906_parser_t p = {0};
    z906_state_t s = state();
    const uint8_t idle[] = {0x0F, 0x03, 0x00, 0x06, 0x1C};  // idle time
    uint8_t msg[16], out[16];
    size_t len = message(idle, sizeof idle, msg), n;
    assert(feed(&p, &s, msg, len, out, &n) == Z906_EV_MESSAGE);
    assert(n == len && !memcmp(out, msg, len) && !s.changed);
}

static void test_an_impossible_length_is_noise(void) {
    z906_parser_t p = {0};
    z906_state_t s = state();
    const uint8_t noise[] = {0xAA, 0x0A, 0xF0, 0x08};
    uint8_t out[16];
    size_t n;
    feed(&p, &s, noise, sizeof noise, out, &n);
    assert(n == 4 && !memcmp(out, noise, 4) && s.volume == 11);  // (passed on as it came; the 08 counted again)
}

static void test_flush_gives_up_an_incomplete_message(void) {
    z906_parser_t p = {0};
    z906_state_t s = state();
    const uint8_t part[] = {0xAA, 0x0A, 0x14, 0x01, 0x02};
    uint8_t out[16];
    size_t n;
    feed(&p, &s, part, sizeof part, out, &n);
    assert(n == 0);
    assert(z906_flush(&p, &s, out) == 5 && !memcmp(out, part, 5) && !s.changed);  // (a status cut short: as it came)
    assert(z906_flush(&p, &s, out) == 0);
    assert(z906_from_amp(&p, &s, 0x08, out, &n) == Z906_EV_NONE && n == 1 && s.volume == 11);
}

static void test_input_goes_out_between_volume_down_and_up(void) {
    z906_state_t s = state();  // volume 10
    s.effect = 0x14;           // 3D
    uint8_t out[128];
    size_t n = z906_select_input(&s, 6, -1, out);
    assert(n == 22);
    for (int i = 0; i < 10; i++) assert(out[i] == 0x09 && out[12 + i] == 0x08);
    assert(out[10] == 0x07 && out[11] == 0x14);  // input 6, its effect
    n = z906_select_input(&s, 3, 9, out);         // a digital input: no effect; back up to 9, not 10
    assert(n == 21 && out[10] == 0x03 && out[11] == 0x35);
    for (int i = 12; i < 21; i++) assert(out[i] == 0x08);
    n = z906_select_input(&s, 1, 50, out);        // (never past 43)
    assert(n == 10 + 2 + Z906_MAX_LEVEL && out[10] == 0x02);
}

static void test_level_steps_between_idle_resets(void) {
    uint8_t out[64];
    const uint8_t up2[] = {0x30, 0x0A, 0x30, 0x30, 0x0A, 0x30};
    assert(z906_set_level(20, 22, 0x0A, out) == 6 && !memcmp(out, up2, 6));  // bass up twice
    const uint8_t down1[] = {0x30, 0x09, 0x30};
    assert(z906_set_level(10, 9, 0x08, out) == 3 && !memcmp(out, down1, 3));  // volume down once
    assert(z906_set_level(9, 9, 0x08, out) == 0);
    assert(z906_set_level(42, 50, 0x08, out) == 3);  // (to 43 only)
}

static void test_percent_and_steps(void) {
    assert(z906_steps(21) == 9 && z906_steps(26) == 11 && z906_steps(100) == 43 && z906_steps(0) == 0);
    assert(z906_steps(-5) == 0 && z906_steps(120) == 43);
    assert(z906_percent(9) == 21 && z906_percent(11) == 26 && z906_percent(43) == 100 && z906_percent(0) == 0);
}

static void test_names(void) {
    assert(z906_input_number("Input 6") == 6 && z906_input_number("Input 1") == 1);
    assert(z906_input_number("Input 7") == 0 && z906_input_number("Aux") == 0);
    assert(!strcmp(z906_input_name(4), "Input 4"));
    assert(z906_effect_code("3D") == 0x14 && z906_effect_code("2.1") == 0x16 && z906_effect_code("4.1") == 0x15);
    assert(z906_effect_code("Off") == 0x35 && z906_effect_code("5.1") == 0);
    assert(!strcmp(z906_effect_name(0x16), "2.1") && !strcmp(z906_effect_name(0x35), "Off"));
}

static void test_requests(void) {
    assert(z906_is_request(0x34) && z906_is_request(0x31) && z906_is_request(0x2F) && z906_is_request(0x25));
    assert(!z906_is_request(0x08) && !z906_is_request(0x30) && !z906_is_request(0x36));
}

static void test_input_codes(void) {
    assert(z906_input_code(1) == 0x02 && z906_input_code(2) == 0x05 && z906_input_code(6) == 0x07);
    assert(z906_input_from_code(0x07) == 6 && z906_input_from_code(0x03) == 3 && z906_input_from_code(0x09) == 0);
}

static void test_decode_state_tells_the_signal(void) {
    z906_parser_t p = {0};
    z906_state_t s = state();  // (on input 3, an optical one)
    uint8_t out[8];
    size_t n;
    assert(!strcmp(z906_signal_name(s.signal, s.input), "Unknown"));  // (nothing heard yet)
    assert(z906_from_amp(&p, &s, 0x17, out, &n) == Z906_EV_NONE && n == 1 && out[0] == 0x17 && s.changed);
    assert(!strcmp(z906_signal_name(s.signal, s.input), "5.1"));
    z906_from_amp(&p, &s, 0x1E, out, &n);
    assert(!strcmp(z906_signal_name(s.signal, s.input), "2.0"));
    z906_from_amp(&p, &s, 0x18, out, &n);
    assert(!strcmp(z906_signal_name(s.signal, s.input), "No signal"));
    assert(!strcmp(z906_signal_name(s.signal, 6), "Analog"));  // (inputs 1, 2 and 6 aren't digital)
}

static void test_an_input_gets_its_own_effect_back(void) {
    // The amp keeps an effect for each input and the status lists them all: going to an input sends that input's,
    // not the one of the input being left.
    z906_parser_t p = {0};
    z906_state_t s = state();
    uint8_t msg[32], out[64];
    size_t n, len = status_message(msg);  // on input 6 (2.1); input 1 has 3D, input 2 has 3D
    feed(&p, &s, msg, len, out, &n);
    z906_from_amp(&p, &s, 0x03, out, &n);  // to input 3, digital ...
    z906_from_amp(&p, &s, 0x35, out, &n);  // ... which has none
    n = z906_select_input(&s, 6, -1, out);
    assert(out[s.volume] == 0x07 && out[s.volume + 1] == 0x16);  // back to input 6: its 2.1
    n = z906_select_input(&s, 1, -1, out);
    assert(out[s.volume] == 0x02 && out[s.volume + 1] == 0x14);  // input 1: its 3D
    // an effect chosen on an input is that input's from then on
    z906_from_amp(&p, &s, 0x07, out, &n);
    z906_from_amp(&p, &s, 0x15, out, &n);  // 4.1 on input 6
    z906_from_amp(&p, &s, 0x02, out, &n);
    z906_from_amp(&p, &s, 0x14, out, &n);
    n = z906_select_input(&s, 6, -1, out);
    assert(out[s.volume + 1] == 0x15);
}

static void test_a_message_of_an_unknown_kind_goes_on_whole(void) {
    // Another amplifier may send messages the protocol notes don't list: one with a right checksum goes on whole and
    // nothing is read into it, though its data look like volume and input commands.
    z906_parser_t p = {0};
    z906_state_t s = state();
    const uint8_t unknown[] = {0x21, 0x04, 0x08, 0x08, 0x07, 0x0A};
    uint8_t msg[16], out[Z906_MSG_MAX];
    size_t len = message(unknown, sizeof unknown, msg), n;
    for (size_t i = 0; i + 1 < len; i++) {  // (held until it is whole)
        assert(z906_from_amp(&p, &s, msg[i], out, &n) == Z906_EV_NONE && n == 0);
    }
    assert(z906_from_amp(&p, &s, msg[len - 1], out, &n) == Z906_EV_MESSAGE);
    assert(n == len && !memcmp(out, msg, len) && s.volume == 10 && s.input == 3 && s.bass == 20 && !s.changed);
}

static void test_a_stray_start_byte_does_not_swallow_what_follows(void) {
    // An AA that begins no message (noise as the amp wakes): what follows it fails as a message's checksum, the AA
    // goes on as it came and the echoes behind it still count.
    z906_parser_t p = {0};
    z906_state_t s = state();
    uint8_t bytes[13] = {0xAA}, out[Z906_MSG_MAX];
    memset(bytes + 1, 0x08, 12);  // volume up twelve times
    size_t n;
    feed(&p, &s, bytes, sizeof bytes, out, &n);
    assert(n == sizeof bytes && !memcmp(out, bytes, n) && s.volume == 22);
    // ... when the amp goes quiet before that shows, giving up reads them too
    z906_parser_t q = {0};
    z906_state_t t = state();
    const uint8_t few[] = {0xAA, 0x08, 0x08, 0x08, 0x0A};  // volume up three times, bass up
    feed(&q, &t, few, sizeof few, out, &n);
    assert(n == 0);
    assert(z906_flush(&q, &t, out) == sizeof few && !memcmp(out, few, sizeof few) && t.volume == 13 && t.bass == 21);
    // ... and a real message right behind the stray byte is still read as one
    z906_parser_t r = {0};
    z906_state_t u = state();
    uint8_t msg[32], both[40], passed[Z906_MSG_MAX];
    size_t len = status_message(msg), total = 0;
    both[0] = 0xAA;
    memcpy(both + 1, msg, len);
    int event = Z906_EV_NONE;
    for (size_t i = 0; i < len + 1; i++) {
        uint8_t part[Z906_MSG_MAX];
        int e = z906_from_amp(&r, &u, both[i], part, &n);
        memcpy(passed + total, part, n);
        total += n;
        if (e != Z906_EV_NONE) event = e;
    }
    assert(event == Z906_EV_STATUS && total == len + 1 && !memcmp(passed, both, total) && u.volume == 12 && u.input == 6);
}

static void test_kept_effects_replace_the_amps_in_a_status(void) {
    // The amp forgets each input's effect over standby and lists 3D again: the status goes on to the console with
    // the kept ones instead, still a valid message, and the state has them too.
    z906_parser_t p = {0};
    z906_state_t s = state();
    uint8_t msg[32], out[64];
    size_t n, len = status_message(msg);            // the amp's: input 6 2.1, input 1 3D, input 2 3D
    assert(feed(&p, &s, msg, len, out, &n) == Z906_EV_STATUS);
    const uint8_t kept[7] = {0, 0x15, 0, 0, 0, 0, 0x14};  // input 1 4.1, input 6 3D; nothing kept for the others
    z906_keep_effects(out + p.status, &s, kept);
    assert(s.effects[1] == 0x15 && s.effects[6] == 0x14 && s.effects[2] == 0x14 && s.effect == 0x14);
    z906_parser_t again = {0};
    z906_state_t console = state();
    uint8_t passed[64];
    assert(feed(&again, &console, out, n, passed, &len) == Z906_EV_STATUS);  // (its checksum is right again)
    assert(console.effects[1] == 0x15 && console.effects[6] == 0x14 && console.effects[2] == 0x14);
    assert(console.volume == 12 && console.input == 6);  // (the rest as the amp said it)
}

static void test_kept_effects_go_into_a_status_found_amid_noise(void) {
    // A stray AA with bytes behind it that pass for a long message's start, the real status among them: once the
    // checksum fails, all of it is read again and comes out at once. The kept effects go into the status alone.
    z906_parser_t p = {0};
    z906_state_t s = state();
    uint8_t msg[32], noisy[40] = {0xAA, 0x77, 0x1C}, out[64], before[64];
    size_t n, len = status_message(msg);
    memcpy(noisy + 3, msg, len);
    const uint8_t behind[] = {0x30, 0x30, 0x08, 0x30, 0x30};
    memcpy(noisy + 3 + len, behind, sizeof behind);
    assert(feed(&p, &s, noisy, 3 + len + sizeof behind, out, &n) == Z906_EV_STATUS && n == 3 + len + sizeof behind);
    memcpy(before, out, n);
    const uint8_t kept[7] = {0, 0x15, 0, 0, 0, 0, 0x14};  // input 1 4.1, input 6 3D
    z906_keep_effects(out + p.status, &s, kept);
    assert(!memcmp(out, before, 3) && !memcmp(out + 3 + len, behind, sizeof behind));  // what is around it stays
    z906_parser_t again = {0};
    z906_state_t console = state();
    uint8_t passed[64];
    size_t m;
    assert(feed(&again, &console, out + 3, len, passed, &m) == Z906_EV_STATUS);  // still a valid status
    assert(console.effects[1] == 0x15 && console.effects[6] == 0x14 && console.volume == 12);
}

static void test_a_woken_amp_gets_its_volume_and_levels_back(void) {
    z906_state_t s = state();  // woken on Input 1 at its own volume and levels; left on Input 6 at others
    s.input = 1;
    s.volume = 11;
    s.rear = s.center = s.bass = 22;
    const uint8_t left[4] = {30, 20, 25, 17};  // volume, rear, centre, bass
    uint8_t seq[Z906_RESTORE_MAX], out[Z906_RESTORE_MAX];
    size_t n = z906_restore(&s, 6, left, seq), m;
    z906_parser_t p = {0};
    feed(&p, &s, seq, n, out, &m);  // (the amp echoes each byte)
    assert(s.input == 6 && s.volume == 30 && s.rear == 20 && s.center == 25 && s.bass == 17);
    assert(z906_restore(&s, 6, left, seq) == 0);  // as it was left: nothing to send

    s.bass = 22;  // one level off: its steps alone, the sound isn't interrupted
    n = z906_restore(&s, 6, left, seq);
    assert(n > 0);
    for (size_t i = 0; i < n; i++) assert(seq[i] != 0x07 && seq[i] != 0x09);
    feed(&p, &s, seq, n, out, &m);
    assert(s.bass == 17 && s.volume == 30);

    const uint8_t nothing[4] = {255, 255, 255, 255};  // nothing kept: the amp's own stay
    s.volume = 11;
    s.rear = 22;
    assert(z906_restore(&s, 6, nothing, seq) == 0);
    n = z906_restore(&s, 2, nothing, seq);  // (the input still goes back)
    feed(&p, &s, seq, n, out, &m);
    assert(s.input == 2 && s.volume == 11 && s.rear == 22);
}

// The console turning the volume up to `want` steps, as mine does it: three steps at a time, again and again until it
// has heard as many echoes, from the amp (which echoes what gets through to it; the bridge passes that on) or from
// the bridge itself. Then it rests. deaf: how many of the bridge's own answers it misses on the way.
// Returns the volume the console shows afterwards: what it heard up, less the steps down it was told at the end.
static int console_turns_up(z906_volumes_t *v, z906_state_t *s, int want, int64_t at, int deaf) {
    z906_parser_t p = {0};
    uint8_t answer[Z906_MAX_LEVEL + 2 * 3], echoes[8];
    size_t m, k;
    int heard = 0;
    for (int rounds = 0; heard < want; rounds++, at += 22) {
        assert(rounds < 100);  // (it never hears enough: it would go on for ever, showing the old volume)
        uint8_t steps[3] = {8, 8, 8};
        size_t n = z906_from_console(v, s, steps, want - heard < 3 ? want - heard : 3, at, answer, &m);
        feed(&p, s, steps, n, echoes, &k);
        for (size_t i = 0; i < k; i++) heard += echoes[i] == 0x08;
        for (size_t i = 0; i < m; i++) {
            assert(answer[i] == 0x08);  // (no steps down while it is still turning up)
            if (deaf) deaf--;
            else heard++;
        }
    }
    assert(z906_from_console(v, s, NULL, 0, at + 1000, answer, &m) == 0);
    for (size_t i = 0; i < m && heard; i++) heard -= answer[i] == 0x09;  // (it shows no less than 0)
    return heard;
}

static void console_says(z906_volumes_t *v, z906_state_t *s, const uint8_t *bytes, size_t len, int64_t at) {
    uint8_t passed[32], answer[Z906_MAX_LEVEL + 2 * 32], out[32];  // all of it goes on, nothing is answered
    size_t m, k;
    z906_parser_t p = {0};
    memcpy(passed, bytes, len);
    assert(z906_from_console(v, s, passed, len, at, answer, &m) == len && m == 0);
    feed(&p, s, passed, len, out, &k);
}

static void test_each_input_keeps_its_own_volume(void) {
    z906_volumes_t v = {0};    // nothing kept yet
    z906_state_t s = state();  // on Input 3 at volume 10
    assert(z906_input_volume(&v, &s) == -1);
    s.input = 6;  // an input never used takes the volume it's found at
    assert(z906_input_volume(&v, &s) == -1);
    s.volume = 13;  // turned up there
    assert(z906_input_volume(&v, &s) == -1);
    s.input = 3;  // back on 3: its own
    assert(z906_input_volume(&v, &s) == 10);
    s.volume = 10;
    assert(z906_input_volume(&v, &s) == -1);  // (there now)
    s.input = 6;
    assert(z906_input_volume(&v, &s) == 13);
}

static void test_a_muted_input_keeps_its_volume(void) {
    z906_volumes_t v = {0};
    z906_state_t s = state();
    z906_input_volume(&v, &s);  // 3 keeps 10
    s.input = 6;
    s.volume = 13;
    z906_input_volume(&v, &s);  // 6 keeps 13
    s.volume = 0;  // muted (the console turns the volume to 0), and to Input 3 meanwhile: it stays silent
    assert(z906_input_volume(&v, &s) == -1);
    s.input = 3;
    assert(z906_input_volume(&v, &s) == -1);
    assert(console_turns_up(&v, &s, 13, 5000, 0) == 10);  // unmuted at the console, which had 13: 3's own, and it shows it
    assert(s.volume == 10 && z906_input_volume(&v, &s) == -1);
    s.input = 6;  // and 6 still has its 13, not the 0
    assert(z906_input_volume(&v, &s) == 13);
}

static void test_the_consoles_way_to_a_quieter_input_stops_at_its_volume(void) {
    z906_volumes_t v = {0};
    z906_state_t s = state();
    s.volume = 4;
    z906_input_volume(&v, &s);  // 3 keeps 4
    s.input = 6;
    s.volume = 10;
    z906_input_volume(&v, &s);  // 6 keeps 10
    // at the console, from 6 to 3: the volume down to 0, the input and its effect; later it turns back up to its 10
    const uint8_t to_3[] = {9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 0x03, 0x35};
    console_says(&v, &s, to_3, sizeof to_3, 1000);
    assert(console_turns_up(&v, &s, 10, 1700, 0) == 4);  // the console shows 3's own volume
    assert(s.input == 3 && s.volume == 4);            // and the amp was never louder than that
    const uint8_t by_hand[] = {8};  // turned up by hand after: that goes on
    console_says(&v, &s, by_hand, 1, 9000);
    assert(s.volume == 5);
}

static void test_a_console_that_misses_answers_still_comes_to_rest(void) {
    z906_volumes_t v = {0};
    z906_state_t s = state();
    s.volume = 1;
    z906_input_volume(&v, &s);  // 3 keeps 1
    s.input = 6;
    s.volume = Z906_MAX_LEVEL;
    z906_input_volume(&v, &s);  // 6 is at the top
    s.volume = 0;               // the console on its way from 6 to 3: down, the input; now up to its 43
    s.input = 3;
    console_turns_up(&v, &s, Z906_MAX_LEVEL, 1700, 2);  // (it asks again for the two it missed, and gets them)
    assert(s.volume == 1);
}

static void test_the_consoles_way_to_a_louder_input_goes_on_whole(void) {
    z906_volumes_t v = {0};
    z906_state_t s = state();
    z906_input_volume(&v, &s);  // 3 keeps 10
    s.input = 6;
    s.volume = 4;
    z906_input_volume(&v, &s);  // 6 keeps 4
    const uint8_t to_3[] = {9, 9, 9, 9, 0x03, 0x35};
    console_says(&v, &s, to_3, sizeof to_3, 1000);
    assert(console_turns_up(&v, &s, 4, 1700, 0) == 4 && s.volume == 4);  // as far as the console had it
    assert(z906_input_volume(&v, &s) == 10);                          // the rest of the way to 3's own
    const uint8_t to_5[] = {9, 9, 9, 9, 0x06, 0x35};  // and to an input with none kept: the console's volume stays
    console_says(&v, &s, to_5, sizeof to_5, 20000);
    assert(console_turns_up(&v, &s, 4, 20700, 0) == 4 && s.volume == 4 && z906_input_volume(&v, &s) == -1);
}

static void test_unmuting_goes_on_whole(void) {
    z906_volumes_t v = {0};
    z906_state_t s = state();
    z906_input_volume(&v, &s);  // 3 keeps 10
    s.volume = 0;               // muted at the console, which turns back up to more than that later
    assert(console_turns_up(&v, &s, 12, 5000, 0) == 12 && s.volume == 12);
}

static void test_headphones_follow_the_consoles_commands(void) {
    z906_parser_t p = {0};
    z906_state_t s = state();
    uint8_t out[8];
    size_t n;
    z906_from_amp(&p, &s, 0x10, out, &n);  // plugged in: the amp's echo of the console's 10
    assert(s.headphones && s.changed && n == 1 && out[0] == 0x10);
    z906_from_amp(&p, &s, 0x11, out, &n);  // pulled out (or switched on without): its power-on
    assert(!s.headphones);
}

int main(void) {
    test_the_consoles_way_to_a_quieter_input_stops_at_its_volume();
    test_the_consoles_way_to_a_louder_input_goes_on_whole();
    test_a_console_that_misses_answers_still_comes_to_rest();
    test_unmuting_goes_on_whole();
    test_headphones_follow_the_consoles_commands();
    test_each_input_keeps_its_own_volume();
    test_a_muted_input_keeps_its_volume();
    test_a_woken_amp_gets_its_volume_and_levels_back();
    test_kept_effects_replace_the_amps_in_a_status();
    test_kept_effects_go_into_a_status_found_amid_noise();
    test_an_input_gets_its_own_effect_back();
    test_a_stray_start_byte_does_not_swallow_what_follows();
    test_a_message_of_an_unknown_kind_goes_on_whole();
    test_input_codes();
    test_input_goes_out_between_volume_down_and_up();
    test_level_steps_between_idle_resets();
    test_percent_and_steps();
    test_names();
    test_requests();
    test_status_goes_on_whole_and_sets_everything();
    test_status_with_a_bad_checksum_goes_on_but_changes_nothing();
    test_other_messages_go_on_whole();
    test_an_impossible_length_is_noise();
    test_flush_gives_up_an_incomplete_message();
    test_echoes_follow_the_state_and_go_on();
    test_levels_stop_at_0_and_43();
    test_power_on_echo_is_an_event();
    test_decode_state_tells_the_signal();
    puts("all passed");
    return 0;
}
