// SPDX-License-Identifier: GPL-3.0-only
// Logitech Z906 from Home Assistant: a classic ESP32 between the console and the amplifier. The DE-15's serial lines
// run through it (everything passed on, the state followed), and it switches the console's power and presses its
// power button. Updates come over Wi-Fi (../flash.sh pushes the image over HTTP with UPDATE_PASSWORD); a new version
// that doesn't reach MQTT on its first start is rolled back by the bootloader. How it last started is the sensor
// "Status" (ok, crashed or rolled back). What the protocol's bytes mean and the commands'
// sequences: z906_proto.c (tested on a PC: test/).
//
// Home Assistant (MQTT discovery):
// power (binary_sensor: the console active, by its sense pins), input and effect (selects), volume and the bass,
// centre and rear levels (numbers, %), its power button and Console Restart (buttons), the digital input's
// Signal (5.1, 2.0, ...), Headphones (plugged into the console), firmware and Status (sensors), and Volume per Input
// (switch: each input its own volume).
//
// The sense pins (nomis' interface notes): 8, the amp's 3.3 V for 500 ms at comms start and 100 ms after they stop;
// 9, the console's 3.3 V while powered (through the S8550 a little lower, 2.98-3.30 V); 15, the console's 0 V while
// comms are active (the amp powers the speakers only then, and drops their power at once when it rises: cutting the
// console's power while they play clicks loudly). Active: pin 8 <= 0.5 V, pin 9 >= 2.0 V, pin 15 <= 0.1 V; failing for
// 300 ms before it counts as off (a single noisy reading made the input go out again and the console's lights wake).
// After power-on the amp is on Input 1 whatever it had (the console's power-on doesn't carry the input): the input
// goes out again 2 s after the amp's echo of the console's power-on 11, the status read first (the volume ramp around
// it by the real volume). After the ESP's own start or a Console Restart it had cut the console's power: the
// remembered input and volume go back. What's on, the input, the volume and levels, each input's effect and (with
// Volume per Input on) volume are kept in NVS (namespace "z906").
// Wi-Fi, MQTT and the update password: secrets.h (git-ignored; see secrets.example.h).
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_core_dump.h"
#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "hal/uart_ll.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "mqtt_client.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "secrets.h"
#include "z906_proto.h"

#define HOST "z906"
#define CONSOLE UART_NUM_1                     // console board pins 13 (its Tx) and 12 (its Rx)
#define PIN_CONSOLE_RX 4
#define PIN_CONSOLE_TX 17
#define AMP UART_NUM_2                         // amp board pins 12 (its Tx) and 13 (its Rx)
#define PIN_AMP_RX 27
#define PIN_AMP_TX 23
#define PIN_BUTTON 25          // console board pin 10, the power button's 3.3 V leg: pulled to ground = pressed
#define PIN_CONSOLE_POWER 18   // the S8550's base via 1 kOhm: driven low = the console powered, let go = off
#define SENSE_8 ADC_CHANNEL_4  // GPIO 32, DE-15 pin 8
#define SENSE_9 ADC_CHANNEL_6  // GPIO 34, pin 9
#define SENSE_15 ADC_CHANNEL_0 // GPIO 36, pin 15

static const char *TAG = "z906";
static esp_mqtt_client_handle_t mqtt;
static volatile bool mqtt_up, confirmed, updating;
// a planned restart of the ESP (an update): the z906 task switches the speakers off first (see soft_off_at)
static volatile bool restart_wanted, restart_ready;
static QueueHandle_t commands;   // Home Assistant's commands, for the z906 task (it alone touches the state)
static const char *status = "ok";        // how it last started: ok, crashed or rolled back
static char status_details[480];         // why, where it crashed, which version failed (JSON)
static adc_oneshot_unit_handle_t adc;
static bool on_trial;                    // a new version's first start: confirmed once it's on MQTT

enum { CMD_VOLUME, CMD_REAR, CMD_CENTER, CMD_BASS, CMD_INPUT, CMD_EFFECT, CMD_PRESS, CMD_RESTART, CMD_PUBLISH,
       CMD_PER_INPUT };
typedef struct {
    uint8_t kind, value;
} command_t;

static int64_t ms(void) { return esp_timer_get_time() / 1000; }

static void pub(const char *topic, const char *data, bool retain) {
    // (queued: fine from any task; QoS 0: an unacknowledged QoS 1 state came again after a reconnect, after the
    // fresh one)
    if (mqtt_up) esp_mqtt_client_enqueue(mqtt, topic, data, 0, 0, retain, true);
}

// What the z906 task has to tell goes out from a task of its own: the MQTT client holds its lock while it writes to
// a stalled network (up to 10 s), and the relay waiting for that would stop passing bytes and let go of a pressed
// button late. A full queue drops what comes (Home Assistant gets the state again when MQTT reconnects).
typedef struct {
    char topic[56], data[424];  // (the longest: a traced read of 128 bytes in hex)
    bool retain;
} said_t;
static QueueHandle_t said;

static bool say(const char *topic, const char *data, bool retain) {  // (from the z906 task only: one item, kept)
    static said_t item;
    strlcpy(item.topic, topic, sizeof item.topic);
    strlcpy(item.data, data, sizeof item.data);
    item.retain = retain;
    return xQueueSend(said, &item, 0) == pdTRUE;
}

static void say_task(void *arg) {
    static said_t item;
    for (;;)
        if (xQueueReceive(said, &item, portMAX_DELAY)) pub(item.topic, item.data, item.retain);
}

static void debug(const char *fmt, ...) {  // diagnostics on z906/debug (no entity uses it)
    char msg[sizeof ((said_t *)0)->data];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    say("z906/debug", msg, false);
}

static void trace(int64_t at, const char *who, const uint8_t *b, int n) {  // bytes as they came, in hex
    char line[sizeof ((said_t *)0)->data];
    int k = snprintf(line, sizeof line, "%lld %s:", at, who);
    for (int i = 0; i < n && k < (int)sizeof line - 4; i++) k += snprintf(line + k, sizeof line - k, " %02x", b[i]);
    say("z906/debug", line, false);
}

// ---- the console and the amp

static z906_state_t st = {.volume = 9, .rear = 9, .center = 9, .bass = 9, .input = 1, .effect = 0x14};
static z906_parser_t parser;
static bool active;                      // the console active (its sense pins), relaying
static int64_t amp_busy_until;           // a multi-byte reply asked for (500 ms at most)
static int64_t echoes_until;             // what was sent to the amp still coming back (its echoes set the levels)
static uint8_t to_amp_later[512];        // what waits while the amp replies
static size_t to_amp_later_n;

static bool amp_replying(void) { return amp_busy_until || parser.len; }  // (asked for or not: the amp can't take
                                                                         // anything while it sends a long reply)
static void to_amp(const uint8_t *b, size_t n) {
    size_t sent = 0;
    if (!amp_replying() && !to_amp_later_n) {  // straight out, up to and with the first request
        while (sent < n && !amp_busy_until)
            if (z906_is_request(b[sent++])) amp_busy_until = ms() + 500;
        if (sent) uart_write_bytes(AMP, b, sent);
    }
    size_t rest = n - sent, room = sizeof to_amp_later - to_amp_later_n;  // the rest behind what waits already
    if (rest > room) rest = room;                                         // (more than fits: dropped)
    memmove(to_amp_later + to_amp_later_n, b + sent, rest);               // (b may be to_amp_later itself: amp_free)
    to_amp_later_n += rest;
    int64_t until = ms() + 50 + sent / 4;  // (a byte takes 0.19 ms each way, the amp a moment)
    if (sent && until > echoes_until) echoes_until = until;
}

static void ask_status(void) { to_amp((const uint8_t[]){0x34}, 1); }

// To an input at a lower volume. The amp fades its volume over a fraction of a second: sent in one go (down to 0, the
// input, back up) the new input began while the old volume was still fading, loud for that long. So what follows the
// steps down (seq's first `down` bytes) waits until the amp is silent, as the console does it. down 0: all at once.
#define FADE_MS 400  // (by ear the fade takes a quarter second)
static uint8_t held[Z906_RESTORE_MAX];
static size_t held_n;
static int64_t held_until;

static void to_amp_fading(const uint8_t *seq, size_t down, size_t len) {
    if (held_n) to_amp(held, held_n);  // (what was held before goes first)
    held_n = 0;
    to_amp(seq, down ? down : len);
    if (!down) return;
    held_n = len - down;
    memcpy(held, seq + down, held_n);
    held_until = ms() + FADE_MS;
}

static void amp_free(void) {  // what waited goes now (up to the next request in it)
    size_t n = to_amp_later_n;
    to_amp_later_n = 0;
    to_amp(to_amp_later, n);
}

static float volts(adc_channel_t ch) {  // (raw, uncalibrated: the sense limits were measured on this scale)
    int raw = 0;
    adc_oneshot_read(adc, ch, &raw);
    return raw * 3.3f / 4095;
}

// (pin 8 low, not just below 3.3 V: woken by a press, the amp holds it at 1.45 V for 250 ms before its 3.3 V pulse and
// sends noise meanwhile, bytes such as 05, 04 and 09 that would switch the input and the volume and confuse the console)
// The link is up while pin 8 is low, pin 9 high and pin 15 low. The limits lie mid-way between what each pin read on
// my unit in that state and in every other (z906/debug shows them when the console starts):
#define SENSE_8_MAX 0.5f    // 0 V while up; about 1.5 V in standby, 3.3 V with the console off, 0.9 V in passing
#define SENSE_9_MIN 1.7f    // the console's supply behind the transistor: 2.9 to 3.3 V; under 0.5 V when it is off
#define SENSE_15_MAX 0.25f  // 0 V while the console talks; about 0.5 V otherwise
static bool sense_active(void) {
    return volts(SENSE_8) <= SENSE_8_MAX && volts(SENSE_9) >= SENSE_9_MIN && volts(SENSE_15) <= SENSE_15_MAX;
}

static void console_power(bool on) {
    if (on) {
        uart_set_pin(CONSOLE, PIN_CONSOLE_TX, PIN_CONSOLE_RX, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
        uart_flush_input(CONSOLE);
        gpio_set_level(PIN_CONSOLE_POWER, 0);
        gpio_set_direction(PIN_CONSOLE_POWER, GPIO_MODE_OUTPUT);
    } else {
        gpio_set_direction(PIN_CONSOLE_POWER, GPIO_MODE_INPUT);  // (let go: its base resistor switches it off)
        gpio_reset_pin(PIN_CONSOLE_TX);                           // (and no 3.3 V into it through its Rx)
        gpio_set_level(PIN_CONSOLE_TX, 0);
        gpio_set_direction(PIN_CONSOLE_TX, GPIO_MODE_OUTPUT);
    }
}

static void button(bool pressed) {  // (never driven high: a real press would short it)
    gpio_set_level(PIN_BUTTON, 0);
    gpio_set_direction(PIN_BUTTON, pressed ? GPIO_MODE_OUTPUT : GPIO_MODE_INPUT);
}

#define PER_INPUT_STATE "homeassistant/switch/z906/volume_per_input/state"
#define HEADPHONES_STATE "homeassistant/binary_sensor/z906/headphones/state"

static bool publish_state(void) {  // false: not all of it was taken (the sender is behind): once more later
    static const char *topics[] = {"homeassistant/number/z906/volume/state", "homeassistant/number/z906/volume/rear/state",
                                   "homeassistant/number/z906/volume/center/state",
                                   "homeassistant/number/z906/volume/bass/state"};
    const uint8_t levels[] = {st.volume, st.rear, st.center, st.bass};
    bool all = true;
    for (int i = 0; i < 4; i++) {
        char v[8];
        snprintf(v, sizeof v, "%d", z906_percent(levels[i]));
        all &= say(topics[i], v, true);
    }
    all &= say("homeassistant/select/z906/input/state", z906_input_name(st.input), true);
    all &= say("homeassistant/select/z906/effect/state", z906_effect_name(st.effect), true);
    all &= say("homeassistant/sensor/z906/signal/state", z906_signal_name(st.signal, st.input), true);
    return all & say(HEADPHONES_STATE, st.headphones ? "ON" : "OFF", true);
}

static bool remember(nvs_handle_t h, const char *key, uint8_t value) {
    return h && nvs_set_u8(h, key, value) == ESP_OK && nvs_commit(h) == ESP_OK;
}

static bool remember_blob(nvs_handle_t h, const char *key, const void *data, size_t len) {
    return h && nvs_set_blob(h, key, data, len) == ESP_OK && nvs_commit(h) == ESP_OK;
}

static void z906_task(void *arg) {
    nvs_handle_t h = 0;
    esp_err_t err = nvs_open("z906", NVS_READWRITE, &h);
    if (err == ESP_ERR_NVS_NOT_ENOUGH_SPACE) {
        err = nvs_flash_erase();
        if (err == ESP_OK) err = nvs_flash_init();
        if (err == ESP_OK) err = nvs_open("z906", NVS_READWRITE, &h);
    }
    if (err != ESP_OK) h = 0;  // (without storage: keep working, nothing remembered)
    uint8_t saved_power = 0, saved_input = 0;         // (nothing kept yet: off, the amp's input)
    uint8_t saved[4] = {255, 255, 255, 255};          // volume, rear, centre, bass (255: not kept yet, the amp's)
    // Volume per Input (Home Assistant's switch; off: one volume for all, as the amp has it): each input's own
    uint8_t per_input = 0, volumes_saved[6];
    z906_volumes_t volumes = {0};  // (none kept yet)
    if (h) {
        size_t three = 3, six = 6;
        nvs_get_u8(h, "power", &saved_power);
        nvs_get_u8(h, "input", &saved_input);
        nvs_get_u8(h, "volume", &saved[0]);
        nvs_get_blob(h, "levels", saved + 1, &three);
        nvs_get_u8(h, "per_input", &per_input);
        if (per_input) nvs_get_blob(h, "volumes", volumes.of + 1, &six);
    }
    for (int i = 1; i <= 6; i++)
        if (volumes.of[i] > Z906_MAX_LEVEL) volumes.of[i] = 0;
    memcpy(volumes_saved, volumes.of + 1, 6);
    if (z906_input_from_code(saved_input)) st.input = z906_input_from_code(saved_input);
    // each analog input's effect as it was last chosen (on the digital 3-5 the console picks by the signal it gets):
    // an amp that forgets them over standby lists 3D again, so they are kept here and go back with the status the
    // console reads its own from. Nothing kept for an input: the amp's own is left alone.
    uint8_t kept[7] = {0};
    size_t kept_len = 6;
    if (!h || nvs_get_blob(h, "effects", kept + 1, &kept_len) != ESP_OK || kept_len != 6) memset(kept, 0, sizeof kept);
    for (int i = 1; i <= 6; i++)
        if (i == 3 || i == 4 || i == 5 || z906_effect_code(z906_effect_name(kept[i])) != kept[i]) kept[i] = 0;

    // the console off until the ESP is ready, then on (and its power button pressed if the speakers were on); the
    // input from before goes back at the next power-on (a cold console takes the amp's Input 1 from its status)
    bool press_after_on = saved_power, has_before = z906_input_from_code(saved_input);
    // the volume and levels a restore puts back (255: the amp's own): an amp that forgets its input over standby
    // wakes with its own of these too. After a power cut the kept ones; otherwise how it was left, noted with the
    // input when the speakers go off (has_before: noted, and not put back yet)
    uint8_t want[4], seen[5] = {255, 255, 255, 255, 255};
    memcpy(want, saved, sizeof want);
    uint8_t before_input = st.input, restore_target = st.input;
    int64_t console_on_at = ms() + 1500, press_at = 0, press_until = 0, restore_at = 0, restore_send_at = 0;
    int64_t failing_since = 0, last_amp_byte = 0, published_at = 0, power_seen_at = 0, power_said_at = 0;
    int64_t seen_at = 0, active_since = 0, released_at = 0, console_powered_at = 0;
    int64_t status_at = 0, restore_asked_at = 0;
    int restore_attempts = 0;
    int presses = 0;  // (power button presses waiting: each pressed whole, one after the other)
    bool starting = false, started = false, standby_asked = false;  // (a console the ESP has just powered: see settled)
    bool power_seen = false, power_said = false;
    // planned restarts (an update, Console Restart) switch the speakers off first, by their power button, and the
    // console's power or the ESP only then (cut off while they played, the amp clicked loudly); what's on is kept
    int64_t soft_off_at = 0, trace_until = 0, amp_off_at = 0;  // (amp_off_at: its echo of 36, speakers off and saved)
    bool console_restart_wanted = false, keep_on = false;
    console_power(false);

    for (;;) {
        int64_t now = ms();
        // a console the ESP has just powered comes up lit 1.1 s later by itself (it asks for the status, and gets it)
        // but doesn't switch the speakers on (no 11); a second status reply puts it in standby (35 ms later), and from
        // there a press switches them on properly. So: the status asked 1.5 s after it came up, then, if the speakers
        // were on, the press. Till then nothing is restored, said to Home Assistant or kept (a restore in it used up
        // the remembered volume; Home Assistant saw on, off, on)
        bool settled = !console_on_at && !starting;
        // Home Assistant's commands (to the amp also while the console isn't active); one to the amp waits in the
        // queue while the amp replies or what was sent before still echoes: a level's steps are counted from the
        // echoed one (two at once overshot). (Behind bytes still waiting for an active console it waits in
        // to_amp_later, the queue not blocked.)
        command_t c;
        while (xQueuePeek(commands, &c, 0) == pdTRUE) {
            if (c.kind <= CMD_EFFECT && (amp_replying() || now < echoes_until || held_n)) break;
            // (nor into the console's own way onto another input: it has heard steps the amp hasn't taken, until
            // they are taken back)
            if ((c.kind <= CMD_EFFECT || c.kind == CMD_PER_INPUT) && volumes.turning_up) break;
            xQueueReceive(commands, &c, 0);
            uint8_t seq[256];
            if (c.kind <= CMD_BASS) {  // a level: its steps from the current one
                uint8_t *levels[] = {&st.volume, &st.rear, &st.center, &st.bass};
                static const uint8_t UP[] = {0x08, 0x0E, 0x0C, 0x0A};
                to_amp(seq, z906_set_level(*levels[c.kind], c.value, UP[c.kind], seq));
                // (a volume set here is this input's from now on, also on one chosen while muted)
                if (c.kind == CMD_VOLUME && c.value) volumes.input = st.input;
            } else if (c.kind == CMD_INPUT && (!active || restore_at || restore_send_at)) {
                // (the speakers off, or just on: the restore still to come goes there instead; with nothing noted
                // of how they were left, with the amp's own volume and levels)
                before_input = restore_target = c.value;
                if (!active && !has_before) {
                    has_before = true;
                    memset(want, 255, sizeof want);
                }
                // (shown at once; not once the restore's status is in: the state's input is the amp's then, which
                // the restore goes by)
                if (!(restore_send_at && status_at > restore_asked_at)) {
                    st.input = c.value;
                    st.changed = true;
                }
            } else if (c.kind == CMD_INPUT) {
                // (its own volume, if it has one; from 0 it stays there: muted. The one it leaves keeps what was set
                // a moment ago, as a script does it)
                if (per_input && st.volume && volumes.input == st.input) volumes.of[st.input] = st.volume;
                uint8_t own = per_input && st.volume ? volumes.of[c.value] : 0;
                size_t len = z906_select_input(&st, c.value, own ? own : -1, seq);
                to_amp_fading(seq, own && own < st.volume ? st.volume : 0, len);
                if (st.volume) volumes.input = c.value;  // (no longer newly chosen: its volume is on its way)
                st.input = c.value;  // (its echo says so too, unless it's lost)
                st.changed = true;
            } else if (c.kind == CMD_EFFECT) {
                to_amp(&c.value, 1);
            } else if (c.kind == CMD_PRESS) {
                if (!restart_ready) presses++;  // (not once the ESP restarts: it'd cut them on)
            } else if (c.kind == CMD_RESTART) {  // its power off 1.5 s and on (then back on, if the speakers were)
                console_restart_wanted = true;
            } else if (c.kind == CMD_PUBLISH) {  // (MQTT (re)connected)
                if (active && settled && !publish_state()) st.changed = true;
                say("homeassistant/binary_sensor/z906/power/state", active && settled ? "ON" : "OFF", true);
                say(PER_INPUT_STATE, per_input ? "ON" : "OFF", true);
            } else if (c.kind == CMD_PER_INPUT) {  // (off: one volume for all again, the inputs' own forgotten)
                if (c.value && !per_input && active && settled && status_at && st.volume) {
                    volumes.of[st.input] = st.volume;  // (on: the input it is on keeps the volume it has)
                    volumes.input = st.input;
                }
                per_input = c.value;
                if (!per_input) {
                    volumes = (z906_volumes_t){0};
                    memset(volumes_saved, 0, sizeof volumes_saved);
                    if (h) nvs_erase_key(h, "volumes");
                }
                remember(h, "per_input", per_input);  // (commits that too)
                say(PER_INPUT_STATE, per_input ? "ON" : "OFF", true);
            }
        }

        if ((console_restart_wanted || restart_wanted) && !soft_off_at && !restart_ready) {
            soft_off_at = now;
            keep_on = active && settled;
            presses = keep_on;  // (its own press alone: any still waiting would switch them back on)
        }
        static bool sent_off;  // (the press not taken in 2 s, as it happens: the console's own switch-off to the amp)
        if (!soft_off_at) sent_off = false;
        bool amp_off = amp_off_at > soft_off_at;
        if (soft_off_at && keep_on && active && !amp_off && !sent_off && !presses && !press_until &&
            now - soft_off_at > 2000) {
            sent_off = true;
            static const uint8_t OFF[] = {0x30, 0x37, 0x36};
            to_amp(OFF, sizeof OFF);
            debug("the press wasn't taken: 30 37 36 to the amp");
        }
        // (done once the amp has its speakers off: its 36 echoed, 0.3 s on; it doesn't always signal the console's
        // standby after it then. Or in standby, or after 5 s; at once if there was nothing to switch off)
        if (soft_off_at && !presses && !press_until &&
            (!keep_on || !active || (amp_off && now - amp_off_at > 300) || now - soft_off_at > 5000)) {
            soft_off_at = 0;
            debug("speakers %s for a restart", keep_on ? "switched off" : "were off");
            if (console_restart_wanted) {
                console_restart_wanted = false;
                press_after_on = keep_on || press_after_on;  // (or still to come, from a start-up not yet over)
                console_power(false);
                console_on_at = now + 1500;
            }
            if (restart_wanted) restart_ready = true;  // (the update task restarts the ESP now)
        }

        if (console_on_at && now > console_on_at) {
            console_on_at = 0;
            console_power(true);
            console_powered_at = now;
            trace_until = now + 15000;
            starting = true;
            started = standby_asked = false;
        }
        if (press_at && now > press_at) {
            press_at = 0;
            // (in standby, as it should be by then: pressed on. Not into a restart: the ESP would go down with the
            // button held, or just after it switched the speakers on)
            if (!active && !soft_off_at && !restart_ready) presses++;
        }
        if (presses && !press_until && now - released_at > 100) {  // pressed 300 ms, then let go (100 ms at least)
            presses--;
            debug("power button pressed, %lld ms after the console's power-on", now - console_powered_at);
            trace_until = now + 15000;
            button(true);
            press_until = now + 300;
        }
        if (press_until && now > press_until) {
            press_until = 0;
            button(false);
            released_at = now;
        }

        bool ok = sense_active();
        static bool ok_before;
        if ((starting || now < trace_until) && ok != ok_before)  // (the pins as they change: start-up, presses)
            debug("%lld ms: pins %s (8: %.2f V, 9: %.2f V, 15: %.2f V)", now - console_powered_at, ok ? "ok" : "not ok",
                  volts(SENSE_8), volts(SENSE_9), volts(SENSE_15));
        ok_before = ok;
        if (ok) failing_since = 0;
        else if (!failing_since) failing_since = now;
        // (not while the ESP has it switched off: its unpowered Tx line is noise; nor in its first 0.8 s: it pulls
        // pin 15 down at once (comms start), the amp answers on pin 8 at 170 ms, and the pins passed for 14 ms: taken
        // for its start-up, over before it had begun, at 1.1 s)
        bool now_active = !console_on_at && now - console_powered_at > 800 &&
                          (ok || (active && now - failing_since < 300));
        if (now_active && !active) {  // (the input again 2 s after the amp's echo of the console's power-on 11; this if
            restore_at = now + 6000;  // that's lost in a starting console's noise: not sooner, a status reply before
                                      // the console's 11 left it lit at its power button only)
            active_since = now;
            trace_until = now + 15000;
        }
        if (now_active != active)
            debug("%lld ms after the console's power-on: %s", now - console_powered_at, now_active ? "active" : "inactive");
        // (what the console had waiting for the amp goes nowhere once it's inactive: sent at the next power-on it
        // was stale, and Home Assistant's commands queued up behind it till then)
        if (active && !now_active) {
            // (what was held for a fade counts as done: left at the volume 0 of its middle, the next power-on
            // restored that silence. The amp forgets it in standby anyway, the restore puts it back)
            z906_parser_t none = {0};
            uint8_t unused[Z906_MSG_MAX];
            size_t k;
            for (size_t i = 0; i < held_n; i++) z906_from_amp(&none, &st, held[i], unused, &k);
            to_amp_later_n = held_n = volumes.answered = 0;
            volumes.turning_up = false;
            // how it was left, for the restore at the next power-on (not from a start-up, nor over one not put
            // back yet; nor before any status has said how it is)
            if (settled && status_at && !has_before) {
                has_before = true;
                before_input = st.input;
                memcpy(want, (uint8_t[]){st.volume, st.rear, st.center, st.bass}, sizeof want);
            }
        }
        if (!now_active) st.headphones = false;  // (the console says so again when it switches on)
        active = now_active;
        if (!active) restore_send_at = 0;  // (not at the next power-on, before the console's own: it restores anew)
        if (starting) {  // its start-up over once it's in standby, or after 10 s
            if (active) started = true;
            if (active && !standby_asked && now - active_since > 1500) {
                standby_asked = true;
                ask_status();
                debug("%lld ms: status asked (into standby)", now - console_powered_at);
            }
            if ((started && !active) || now - console_powered_at > 10000) {
                starting = false;
                debug("%lld ms: start-up over (%s, %s)", now - console_powered_at, active ? "active" : "in standby",
                      press_after_on ? "speakers were on" : "speakers were off");
                if (press_after_on && !active) press_at = now + 500;
                press_after_on = false;
            }
        }

        uint8_t in[128], out[128];
        int n = uart_read_bytes(AMP, in, sizeof in, pdMS_TO_TICKS(5));
        // while the console isn't active the bytes both ways are undefined: dropped (a reply already begun is
        // finished). (Not kept for later: the console says nothing then but noise, 00 or 0c, and a 0c to the waking
        // amp left the console deaf to its power button, muted.)
        if (!active) uart_flush_input(CONSOLE);
        bool tracing = now < trace_until;  // (15 s after the console's power-on, or after it's active: its bytes on
                                           // z906/debug, both ways)
        bool zeros = true;  // (the amp's line is low while it's off or waking: a stream of 00s, not traced)
        for (int i = 0; i < n; i++) zeros = zeros && !in[i];
        if (tracing && n > 0 && !zeros && (active || parser.len))
            trace(now - console_powered_at, active ? "amp" : "amp (dropped)", in, n);
        for (int i = 0; i < n; i++) {
            if (!active && !parser.len) continue;
            size_t m;
            int ev = z906_from_amp(&parser, &st, in[i], out, &m);
            if (ev == Z906_EV_STATUS) {
                // (an amp found on another input than the one it was left on has forgotten: what it lists for that
                // input is the effect the console sent at power-on, meant for the other one. 3D then, an amp's own
                // start, unless one is kept)
                uint8_t use[7];
                memcpy(use, kept, sizeof use);
                bool analog = st.input == 1 || st.input == 2 || st.input == 6;
                if (restore_send_at && st.input != restore_target && analog && !use[st.input]) use[st.input] = 0x14;
                z906_keep_effects(out + parser.status, &st, use);
            }
            if (m) uart_write_bytes(CONSOLE, out, m);
            if (ev == Z906_EV_MESSAGE || ev == Z906_EV_STATUS) amp_busy_until = 0;  // (a multi-byte reply through)
            if (ev == Z906_EV_POWER_ON) restore_at = now + 2000;  // (the amp woke on Input 1: the input again)
            if (ev == Z906_EV_STATUS) status_at = now;
            if (m == 1 && out[0] == 0x36) amp_off_at = now;
            last_amp_byte = now;
        }
        if (parser.len && now - last_amp_byte > 200) {  // (the amp went quiet in the middle of a message)
            size_t m = z906_flush(&parser, &st, out);
            uart_write_bytes(CONSOLE, out, m);
            amp_busy_until = 0;
        }
        if (amp_busy_until && now > amp_busy_until) amp_busy_until = 0;  // (no reply in 500 ms)
        // (what waited; while the console isn't active that's Home Assistant's alone: the console's was dropped
        // above and nothing of it is read)
        if (to_amp_later_n && !amp_replying()) amp_free();
        if (held_n && now > held_until) {
            to_amp(held, held_n);
            held_n = 0;
        }
        if (active) {
            n = uart_read_bytes(CONSOLE, in, sizeof in, 0);
            // (what it said before it was active, and during its start-up: on z906/debug)
            if (n > 0 && (tracing || now - active_since < 20)) trace(now - console_powered_at, "console", in, n);
            // (onto another input the console turns back up to the volume it had: only as far as that input's own
            // goes on; the rest it hears from here, and as many steps down once it rests)
            static uint8_t answer[Z906_MAX_LEVEL + 2 * sizeof in];
            size_t answered = 0;
            if (n < 0) n = 0;
            if (per_input) n = z906_from_console(&volumes, &st, in, n, now, answer, &answered);
            if (answered) uart_write_bytes(CONSOLE, answer, answered);
            int back = 0;  // (the steps down that end it)
            for (size_t i = 0; i < answered; i++) back += answer[i] == 0x09;
            if (back) debug("the console onto input %d: %d steps up answered here and taken back", st.input, back);
            if (n > 0) to_amp(in, n);
        }

        // the input again: the status asked for first (its volume for the ramp; it waits behind the reply anyway),
        // the input then (the status has set the amp's: Input 1 after power-on)
        if (restore_at && now > restore_at && active && settled) {
            restore_at = 0;
            restore_target = has_before ? before_input : st.input;
            // (nothing noted: a power-on echo while it stayed active, as when headphones are pulled out. Nothing was
            // forgotten, the amp's own are left alone)
            if (!has_before) memset(want, 255, sizeof want);
            ask_status();
            debug("%lld restore: status asked", now - console_powered_at);
            restore_asked_at = now;
            restore_attempts = 1;
            restore_send_at = now + 300;
        }
        if (restore_send_at && now > restore_send_at && active && !amp_replying()) {  // (the status through first)
            bool fresh = status_at > restore_asked_at;
            if (!fresh && restore_attempts < 3) {  // (none yet: asked again, twice)
                ask_status();
                restore_asked_at = now;
                restore_attempts++;
                restore_send_at = now + 300;
            } else {
                restore_send_at = 0;
                has_before = false;
                // (without a fresh status the input goes blind and the volume and levels stay; an amp that kept
                // everything needs nothing: no second of silence for it)
                if (!fresh) debug("restore: no fresh status, the volume and levels left alone");
                // (each input its own volume: to another input than it was left on, chosen meanwhile, that one's)
                uint8_t own = per_input && want[0] && want[0] <= Z906_MAX_LEVEL && restore_target != volumes.input
                                  ? volumes.of[restore_target] : 0;
                if (own) want[0] = own;
                uint8_t seq[Z906_RESTORE_MAX];
                size_t len = fresh ? z906_restore(&st, restore_target, want, seq)
                                   : z906_select_input(&st, restore_target, own ? own : -1, seq);
                const uint8_t is[4] = {st.volume, st.rear, st.center, st.bass};
                uint8_t to[4];
                for (int i = 0; i < 4; i++) to[i] = fresh && want[i] <= Z906_MAX_LEVEL ? want[i] : is[i];
                if (own) to[0] = own;
                if (!len) {
                    debug("%lld restore: the amp is on input %d already", now - console_powered_at, restore_target);
                } else {
                    debug("%lld restore: input %d -> %d; volume, rear, centre, bass %d %d %d %d -> %d %d %d %d",
                          now - console_powered_at, st.input, restore_target, is[0], is[1], is[2], is[3], to[0],
                          to[1], to[2], to[3]);
                    to_amp_fading(seq, restore_target != st.input && to[0] < is[0] ? is[0] : 0, len);
                    st.input = restore_target;
                    st.changed = true;
                }
            }
        }

        // what's on, kept (not while the console is switched off and on, nor for a restart; console_on_at: set in this
        // round by a Console Restart, settled is the round's start)
        if (settled && !console_on_at && !press_at && !soft_off_at && !restart_ready) {
            if (!presses && !press_until && now - released_at > 3000 && active != saved_power &&
                remember(h, "power", active)) saved_power = active;
            // (the input: where a restore still to come goes, if one is, not the woken amp's own. The volume and
            // levels not while the remembered ones are still to go back)
            bool restoring = has_before || restore_send_at;
            uint8_t stays = z906_input_code(restore_send_at ? restore_target : has_before ? before_input : st.input);
            if (stays != saved_input && remember(h, "input", stays)) saved_input = stays;
            // (an effect chosen, in Home Assistant or at the console, is its input's from then on; not around a
            // power-on: the console sends its last one then, while the amp is on Input 1)
            uint8_t chosen = st.effects[st.input];
            bool analog = st.input == 1 || st.input == 2 || st.input == 6;
            if (active && analog && !restoring && !restore_at && chosen && chosen != kept[st.input]) {
                kept[st.input] = chosen;
                remember_blob(h, "effects", kept + 1, 6);
            }
            const uint8_t levels[5] = {st.volume, st.rear, st.center, st.bass, st.input};
            if (memcmp(levels, seen, 5)) {
                memcpy(seen, levels, 5);
                seen_at = now;
            }
            // each input its own volume: followed once input and volume have held 0.3 s with nothing on its way to
            // the amp, and set on an input chosen since that isn't there yet (the console's own way to it ends at
            // the volume the console had, if that is lower). Not around a power-on: the woken amp's Input 1 isn't
            // a choice
            if (per_input && active && !restoring && !restore_at && status_at && now - seen_at > 300 &&
                now > echoes_until && !amp_replying() && !to_amp_later_n && !held_n) {
                int to = z906_input_volume(&volumes, &st);
                if (to >= 0) {
                    uint8_t steps[3 * Z906_MAX_LEVEL];
                    debug("input %d: its own volume, %d -> %d", st.input, st.volume, to);
                    to_amp(steps, z906_set_level(st.volume, to, 0x08, steps));
                }
            }
            if (active && !restoring && status_at && now - seen_at > 5000) {  // (the amp's, once they've held 5 s)
                if (levels[0] != saved[0] && remember(h, "volume", levels[0])) saved[0] = levels[0];
                if (memcmp(levels + 1, saved + 1, 3) && remember_blob(h, "levels", levels + 1, 3))
                    memcpy(saved + 1, levels + 1, 3);
                if (memcmp(volumes.of + 1, volumes_saved, 6) && remember_blob(h, "volumes", volumes.of + 1, 6))
                    memcpy(volumes_saved, volumes.of + 1, 6);
            }
        }

        if (st.changed && active && settled && now - published_at > 250) {
            published_at = now;
            st.changed = !publish_state();
        }
        if ((active && settled) != power_seen) {  // the power once it's held 1 s, and every 15 s (Home Assistant
            power_seen = active && settled;         // lets it expire after 30)
            power_seen_at = now;
        }
        bool turned = power_seen != power_said && now - power_seen_at > 1000;
        if (turned) power_said = power_seen;
        if (turned || now - power_said_at > 15000) {
            power_said_at = now;
            say("homeassistant/binary_sensor/z906/power/state", power_said ? "ON" : "OFF", true);
            if (!power_seen) say(HEADPHONES_STATE, "OFF", true);
        }

        // a new version not on MQTT within 2 minutes: restart, the bootloader goes back to the one before
        // (the speakers off first, like every planned restart: cut off while they played, the amp clicked loudly)
        // (once decided it restarts, also if MQTT is reached while the speakers go off: left half-way, nothing
        // was pressed, restarted or kept any more)
        static bool giving_up;
        if (on_trial && !confirmed && now > 120000) giving_up = restart_wanted = true;
        if (giving_up && restart_ready) esp_restart();
    }
}

static void hardware_start(void) {
    uart_config_t cfg = {.baud_rate = 57600, .data_bits = UART_DATA_8_BITS, .parity = UART_PARITY_ODD,
                         .stop_bits = UART_STOP_BITS_1, .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
                         .source_clk = UART_SCLK_DEFAULT};
    ESP_ERROR_CHECK(uart_driver_install(AMP, 1024, 1024, 0, NULL, 0));
    ESP_ERROR_CHECK(uart_param_config(AMP, &cfg));
    ESP_ERROR_CHECK(uart_set_pin(AMP, PIN_AMP_TX, PIN_AMP_RX, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
    ESP_ERROR_CHECK(uart_driver_install(CONSOLE, 1024, 1024, 0, NULL, 0));
    ESP_ERROR_CHECK(uart_param_config(CONSOLE, &cfg));
    // a byte with a parity or framing error isn't kept: passed on, it went out to the other side with a right parity
    // and counted as a command there (the console's line as it wakes gave 00, 0c, 04: the amp went to Input 4, the
    // console deaf to its power button); also the amp's low line while it's off, read as a stream of 00s
    uart_ll_discard_error_data(UART_LL_GET_HW(AMP), true);
    uart_ll_discard_error_data(UART_LL_GET_HW(CONSOLE), true);
    gpio_config_t io = {.pin_bit_mask = (1ULL << PIN_BUTTON) | (1ULL << PIN_CONSOLE_POWER), .mode = GPIO_MODE_INPUT,
                        .pull_up_en = GPIO_PULLUP_DISABLE, .pull_down_en = GPIO_PULLDOWN_DISABLE};
    gpio_config(&io);
    adc_oneshot_unit_init_cfg_t unit = {.unit_id = ADC_UNIT_1};
    ESP_ERROR_CHECK(adc_oneshot_new_unit(&unit, &adc));
    adc_oneshot_chan_cfg_t ch = {.atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_12};
    adc_oneshot_config_channel(adc, SENSE_8, &ch);
    adc_oneshot_config_channel(adc, SENSE_9, &ch);
    adc_oneshot_config_channel(adc, SENSE_15, &ch);
}

// ---- updates: ../flash.sh pushes the image to http://<host>/update with UPDATE_PASSWORD; /version is the running build

#ifndef UPDATE_PASSWORD
#define UPDATE_PASSWORD MQTT_PASSWORD  // (secrets.h may leave it out: the MQTT password then)
#endif

static esp_err_t version_get(httpd_req_t *r) {  // the build, " trial" until this new version has reached MQTT
    char v[24];
    esp_app_get_elf_sha256(v, 17);
    if (on_trial && !confirmed) strcat(v, " trial");
    return httpd_resp_sendstr(r, v);
}

static esp_err_t update_post(httpd_req_t *r) {
    char auth[96];
    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    if (!UPDATE_PASSWORD[0] || httpd_req_get_hdr_value_str(r, "Authorization", auth, sizeof auth) != ESP_OK ||
        strcmp(auth, "Bearer " UPDATE_PASSWORD)) {
        httpd_resp_set_status(r, "401 Unauthorized");
        return httpd_resp_sendstr(r, "wrong password\n");
    }
    if (updating || !part || !r->content_len || r->content_len > part->size) {
        httpd_resp_set_status(r, "400 Bad Request");
        return httpd_resp_sendstr(r, updating ? "an update is running\n" : "no image, or too big\n");
    }
    updating = true;
    esp_ota_handle_t ota;
    esp_err_t err = esp_ota_begin(part, OTA_WITH_SEQUENTIAL_WRITES, &ota);
    bool begun = err == ESP_OK;
    static char buf[1024];
    for (size_t left = r->content_len, stalls = 0; err == ESP_OK && left;) {
        int n = httpd_req_recv(r, buf, left < sizeof buf ? left : sizeof buf);
        if (n == HTTPD_SOCK_ERR_TIMEOUT && ++stalls < 6) continue;  // (5 s each: given up after 30 s without data)
        if (n <= 0) {
            err = ESP_ERR_TIMEOUT;
        } else {
            stalls = 0;
            left -= n;
            err = esp_ota_write(ota, buf, n);
        }
    }
    if (begun && err != ESP_OK) esp_ota_abort(ota);
    else if (begun) err = esp_ota_end(ota);  // (checks the image)
    if (err == ESP_OK) {
        nvs_handle_t h;  // (a new trial: if it fails, that is told again, also for a version that failed before)
        if (nvs_open("z906", NVS_READWRITE, &h) == ESP_OK) {
            nvs_erase_key(h, "failed");
            nvs_commit(h);
            nvs_close(h);
        }
        err = esp_ota_set_boot_partition(part);
    }
    if (err != ESP_OK) httpd_resp_set_status(r, "500 Internal Server Error");
    httpd_resp_sendstr(r, err == ESP_OK ? "done: restarting\n" : esp_err_to_name(err));
    if (err == ESP_OK) {
        restart_wanted = true;  // (the speakers off first: 6 s at most)
        for (int i = 0; i < 60 && !restart_ready; i++) vTaskDelay(pdMS_TO_TICKS(100));
        esp_restart();
    }
    updating = false;
    return ESP_OK;
}

static void update_server_start(void) {
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.max_open_sockets = 1;  // (one client: flash.sh)
    cfg.lru_purge_enable = true;
    httpd_handle_t server;
    if (httpd_start(&server, &cfg) != ESP_OK) return;  // (no updates over Wi-Fi then; USB still works)
    httpd_uri_t version = {.uri = "/version", .method = HTTP_GET, .handler = version_get};
    httpd_uri_t update = {.uri = "/update", .method = HTTP_POST, .handler = update_post};
    httpd_register_uri_handler(server, &version);
    httpd_register_uri_handler(server, &update);
}

// ---- MQTT and Home Assistant

static void discovery(const char *kind, const char *object, const char *fields) {
    char topic[80], msg[640];
    snprintf(topic, sizeof topic, "homeassistant/%s/z906/%s/config", kind, object);
    snprintf(msg, sizeof msg,
             "{%s,\"availability_topic\":\"z906/availability\",\"device\":{\"name\":\"Z906\",\"model\":\"Z906\","
             "\"manufacturer\":\"Logitech\",\"identifiers\":[\"Z906\"]}}", fields);
    pub(topic, msg, true);
}

static void level_discovery(const char *object, const char *name, const char *id, const char *path) {
    char fields[320];
    snprintf(fields, sizeof fields,
             "\"name\":\"%s\",\"unique_id\":\"%s\",\"unit_of_measurement\":\"%%\","
             "\"state_topic\":\"homeassistant/number/z906/%s/state\",\"command_topic\":\"homeassistant/number/z906/%s/set\"",
             name, id, path, path);
    discovery("number", object, fields);
}

static void mqtt_connected(void) {
    level_discovery("volume", "Volume", "Z906_Volume", "volume");
    level_discovery("volume_bass", "Volume/Bass", "Z906_Volume_Bass", "volume/bass");
    level_discovery("volume_center", "Volume/Center", "Z906_Volume_Center", "volume/center");
    level_discovery("volume_rear", "Volume/Rear", "Z906_Volume_Rear", "volume/rear");
    discovery("binary_sensor", "power",
              "\"name\":\"Power\",\"unique_id\":\"Z906_Power\",\"expire_after\":30,"
              "\"state_topic\":\"homeassistant/binary_sensor/z906/power/state\"");
    discovery("binary_sensor", "headphones",
              "\"name\":\"Headphones\",\"unique_id\":\"Z906_Headphones\",\"icon\":\"mdi:headphones\","
              "\"state_topic\":\"" HEADPHONES_STATE "\"");
    discovery("button", "power_button",
              "\"name\":\"Power Button\",\"unique_id\":\"Z906_Power_Button\","
              "\"command_topic\":\"homeassistant/button/z906/power_button/set\"");
    discovery("button", "console_restart",
              "\"name\":\"Console Restart\",\"unique_id\":\"Z906_Console_Restart\",\"entity_category\":\"diagnostic\","
              "\"command_topic\":\"homeassistant/button/z906/console_restart/set\"");
    discovery("select", "input",
              "\"name\":\"Input\",\"unique_id\":\"Z906_Input\",\"state_topic\":\"homeassistant/select/z906/input/state\","
              "\"command_topic\":\"homeassistant/select/z906/input/set\","
              "\"options\":[\"Input 1\",\"Input 2\",\"Input 3\",\"Input 4\",\"Input 5\",\"Input 6\"]");
    discovery("select", "effect",
              "\"name\":\"Effect\",\"unique_id\":\"Z906_Effect\",\"state_topic\":\"homeassistant/select/z906/effect/state\","
              "\"command_topic\":\"homeassistant/select/z906/effect/set\",\"options\":[\"3D\",\"2.1\",\"4.1\",\"Off\"]");
    discovery("switch", "volume_per_input",
              "\"name\":\"Volume per Input\",\"unique_id\":\"Z906_Volume_Per_Input\",\"icon\":\"mdi:tune-vertical\","
              "\"entity_category\":\"config\",\"state_topic\":\"" PER_INPUT_STATE "\","
              "\"command_topic\":\"homeassistant/switch/z906/volume_per_input/set\"");
    discovery("sensor", "signal",
              "\"name\":\"Signal\",\"unique_id\":\"Z906_Signal\",\"icon\":\"mdi:surround-sound\","
              "\"state_topic\":\"homeassistant/sensor/z906/signal/state\"");
    discovery("sensor", "firmware",
              "\"name\":\"Firmware\",\"unique_id\":\"Z906_Firmware\",\"icon\":\"mdi:chip\","
              "\"entity_category\":\"diagnostic\",\"state_topic\":\"z906/version\"");
    discovery("sensor", "status",
              "\"name\":\"Status\",\"unique_id\":\"Z906_Status\",\"icon\":\"mdi:heart-pulse\","
              "\"entity_category\":\"diagnostic\",\"state_topic\":\"z906/status\","
              "\"json_attributes_topic\":\"z906/status/attributes\"");
    pub("z906/availability", "online", true);
    esp_netif_ip_info_t ip;
    char addr[16];
    esp_netif_get_ip_info(esp_netif_get_handle_from_ifkey("WIFI_STA_DEF"), &ip);
    snprintf(addr, sizeof addr, IPSTR, IP2STR(&ip.ip));
    pub("z906/ip", addr, true);
    pub("z906/status", status, true);
    pub("z906/status/attributes", status_details, true);
    char version[17];  // (the start of its ELF's SHA-256, 9 characters: flash.sh knows the build it sent by it)
    esp_app_get_elf_sha256(version, sizeof version);
    pub("z906/version", version, true);
    static const char *subscriptions[] = {"homeassistant/number/z906/volume/set", "homeassistant/number/z906/volume/rear/set",
                                          "homeassistant/number/z906/volume/center/set",
                                          "homeassistant/number/z906/volume/bass/set", "homeassistant/select/z906/input/set",
                                          "homeassistant/select/z906/effect/set", "homeassistant/button/z906/power_button/set",
                                          "homeassistant/button/z906/console_restart/set",
                                          "homeassistant/switch/z906/volume_per_input/set"};
    for (size_t i = 0; i < sizeof subscriptions / sizeof *subscriptions; i++)
        esp_mqtt_client_subscribe(mqtt, subscriptions[i], 1);
    command_t c = {.kind = CMD_PUBLISH};
    xQueueSend(commands, &c, 0);
    if (on_trial && !confirmed && esp_ota_mark_app_valid_cancel_rollback() == ESP_OK)
        confirmed = true;  // (this trial version got this far: it stays)
}

static void mqtt_cb(void *arg, esp_event_base_t base, int32_t id, void *data) {
    esp_mqtt_event_handle_t e = data;
    if (id == MQTT_EVENT_CONNECTED) {
        mqtt_up = true;
        mqtt_connected();
        return;
    }
    if (id == MQTT_EVENT_DISCONNECTED) mqtt_up = false;
    if (id != MQTT_EVENT_DATA || e->current_data_offset != 0 || e->data_len != e->total_data_len ||
        e->topic_len >= 64 || e->data_len >= 200) return;
    char topic[64], msg[200];
    memcpy(topic, e->topic, e->topic_len);
    topic[e->topic_len] = 0;
    memcpy(msg, e->data, e->data_len);
    msg[e->data_len] = 0;
    static const char *levels[] = {"homeassistant/number/z906/volume/set", "homeassistant/number/z906/volume/rear/set",
                                   "homeassistant/number/z906/volume/center/set",
                                   "homeassistant/number/z906/volume/bass/set"};
    command_t c = {.kind = 255};
    for (int i = 0; i < 4; i++) {
        if (strcmp(topic, levels[i])) continue;
        char *end;
        long level = strtol(msg, &end, 10);
        if (e->data_len && strspn(msg, "0123456789") == (size_t)e->data_len && end == msg + e->data_len &&
            level >= 0 && level <= 100)
            c = (command_t){.kind = CMD_VOLUME + i, .value = z906_steps(level)};
    }
    if (!strcmp(topic, "homeassistant/select/z906/input/set") && z906_input_number(msg))
        c = (command_t){.kind = CMD_INPUT, .value = z906_input_number(msg)};
    if (!strcmp(topic, "homeassistant/select/z906/effect/set") && z906_effect_code(msg))
        c = (command_t){.kind = CMD_EFFECT, .value = z906_effect_code(msg)};
    if (!strcmp(topic, "homeassistant/switch/z906/volume_per_input/set") && (!strcmp(msg, "ON") || !strcmp(msg, "OFF")))
        c = (command_t){.kind = CMD_PER_INPUT, .value = !strcmp(msg, "ON")};
    if (!e->retain && e->data_len == 5 && !memcmp(msg, "PRESS", 5)) {
        if (!strcmp(topic, "homeassistant/button/z906/power_button/set")) c = (command_t){.kind = CMD_PRESS};
        if (!strcmp(topic, "homeassistant/button/z906/console_restart/set")) c = (command_t){.kind = CMD_RESTART};
    }
    // (16 waiting already: dropped. Not waited for: this runs under the MQTT client's lock, which the z906 task's
    // own messages need to get out)
    if (c.kind != 255) xQueueSend(commands, &c, 0);
}

// ---- Wi-Fi

static void wifi_cb(void *arg, esp_event_base_t base, int32_t id, void *data) {
    static bool mqtt_started;
    if (base == WIFI_EVENT && (id == WIFI_EVENT_STA_START || id == WIFI_EVENT_STA_DISCONNECTED)) {
        esp_wifi_connect();  // (and again after every drop)
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP && !mqtt_started) {
        mqtt_started = esp_mqtt_client_start(mqtt) == ESP_OK;  // (it reconnects by itself from now on)
    }
}

static void wifi_start(void) {
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_t *netif = esp_netif_create_default_wifi_sta();
    esp_netif_set_hostname(netif, HOST);
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_cb, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_cb, NULL);
    esp_mqtt_client_config_t mcfg = {
        .broker.address.uri = MQTT_BROKER,
        .credentials = {.username = MQTT_USER, .client_id = HOST, .authentication.password = MQTT_PASSWORD},
        .session = {.keepalive = 15,
                    .last_will = {.topic = "z906/availability", .msg = "offline", .qos = 1, .retain = 1}},
        .buffer.size = 1024,
    };
    mqtt = esp_mqtt_client_init(&mcfg);
    esp_mqtt_client_register_event(mqtt, ESP_EVENT_ANY_ID, mqtt_cb, NULL);
    wifi_config_t wcfg = {.sta = {.ssid = WIFI_SSID, .password = WIFI_PASSWORD}};
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wcfg));
    ESP_ERROR_CHECK(esp_wifi_start());
    esp_wifi_set_ps(WIFI_PS_NONE);  // (no Bluetooth here: Wi-Fi awake, commands at once)
}

static void read_last_start(void) {
    esp_reset_reason_t r = esp_reset_reason();
    bool crashed = r == ESP_RST_PANIC || r == ESP_RST_BROWNOUT || r == ESP_RST_INT_WDT || r == ESP_RST_TASK_WDT ||
                   r == ESP_RST_WDT;
    const char *why = r == ESP_RST_POWERON ? "power on" : r == ESP_RST_SW ? "restart (update)"
                      : r == ESP_RST_PANIC ? "crash" : r == ESP_RST_BROWNOUT ? "brownout"
                      : crashed ? "watchdog" : "other";
    if (crashed) status = "crashed";
    char crash[320] = "";  // (the summary of the core dump ESP-IDF writes to flash on a crash)
    esp_core_dump_summary_t *sum = malloc(sizeof *sum);
    if (sum && esp_core_dump_image_check() == ESP_OK && esp_core_dump_get_summary(sum) == ESP_OK) {
        int n = snprintf(crash, sizeof crash, "task %s, pc 0x%lx, backtrace", sum->exc_task, (unsigned long)sum->exc_pc);
        for (uint32_t i = 0; i < sum->exc_bt_info.depth && n < (int)sizeof crash - 12; i++)
            n += snprintf(crash + n, sizeof crash - n, " 0x%lx", (unsigned long)sum->exc_bt_info.bt[i]);
        esp_core_dump_image_erase();
    }
    free(sum);
    esp_ota_img_states_t state;
    on_trial = esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) == ESP_OK &&
               state == ESP_OTA_IMG_PENDING_VERIFY;
    // a new version that didn't come up stays on record until an update replaces it, but the status is "rolled back"
    // only on the start that followed: which failure was told already is kept, and forgotten when an update installs
    // a new version
    char failed[10] = "", told[10] = "";
    const esp_partition_t *bad = esp_ota_get_last_invalid_partition();
    esp_app_desc_t desc;
    if (bad && esp_ota_get_partition_description(bad, &desc) == ESP_OK) {
        for (int i = 0; i < 4; i++) snprintf(failed + 2 * i, 3, "%02x", desc.app_elf_sha256[i]);
        snprintf(failed + 8, 2, "%x", desc.app_elf_sha256[4] >> 4);
    }
    nvs_handle_t h;
    if (nvs_open("z906", NVS_READWRITE, &h) == ESP_OK) {
        size_t len = sizeof told;
        nvs_get_str(h, "failed", told, &len);
        if (!on_trial && failed[0] && strcmp(failed, told)) {
            status = "rolled back";
            nvs_set_str(h, "failed", failed);
        }
        nvs_commit(h);
        nvs_close(h);
    }
    snprintf(status_details, sizeof status_details, "{\"start\":\"%s\",\"crash\":\"%s\",\"failed_version\":\"%s\"}",
             why, crash, failed);
}

void app_main(void) {
    esp_err_t nvs = nvs_flash_init();
    if (nvs == ESP_ERR_NVS_NO_FREE_PAGES || nvs == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();  // (what's on is lost, but it starts: else it never got on Wi-Fi, reachable over USB only)
        nvs = nvs_flash_init();
    }
    ESP_ERROR_CHECK(nvs);
    read_last_start();
    commands = xQueueCreate(16, sizeof(command_t));
    said = xQueueCreate(12, sizeof(said_t));
    if (!commands || !said) esp_restart();
    hardware_start();
    if (xTaskCreate(say_task, "say", 3072, NULL, 3, NULL) != pdPASS ||
        xTaskCreatePinnedToCore(z906_task, "z906", 8192, NULL, configMAX_PRIORITIES - 3, NULL, 1) != pdPASS)
        esp_restart();
    wifi_start();
    update_server_start();
    ESP_LOGW(TAG, "started: %s %s", status, status_details);
}
