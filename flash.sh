#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Builds the firmware (firmware/, ESP-IDF v5.5.5) and puts it on the ESP32: over Wi-Fi by default, or over USB with
# --usb (PORT, default /dev/ttyUSB0: bootloader, partition table and firmware; the first time, this way).
# Over Wi-Fi the image goes to http://DEVICE/update (DEVICE: default z906, the ESP32's host name) with UPDATE_PASSWORD
# from firmware/main/secrets.h (MQTT_PASSWORD if it isn't set). The ESP32 writes it and restarts: the speakers are
# switched off first, the console's power is cut a moment, and they come back as they were. Done when the ESP32 runs
# the new build and has reached MQTT; a version that doesn't within 2 minutes is rolled back by its bootloader.
# Settings (environment): IDF_PATH (default ~/esp/esp-idf-v5.5.5, skipped if idf.py is already on PATH), DEVICE, PORT.
export IDF_PATH="${IDF_PATH:-$HOME/esp/esp-idf-v5.5.5}" IDF_PATH_FORCE=1
command -v idf.py >/dev/null || . "$IDF_PATH/export.sh" >/dev/null 2>&1  # (before set -eu:
command -v idf.py >/dev/null || { echo "ESP-IDF isn't set up: see Troubleshooting in docs/maintenance.md"; exit 1; }  # it trips them)
set -eu
cd "$(dirname "$0")/firmware"
log=$(mktemp)
trap 'rm -f "$log"' EXIT
idf.py build >"$log" 2>&1 || { tail -30 "$log"; exit 1; }  # (a failed build mustn't send the previous one)
tail -1 "$log"
if [ "${1:-}" = --usb ]; then
  idf.py -p "${PORT:-/dev/ttyUSB0}" flash >"$log" 2>&1 || { tail -30 "$log"; exit 1; }
  tail -1 "$log"
  exit
fi
device=${DEVICE:-z906}
version=$(sha256sum build/z906.elf | cut -c1-9)  # (what the ESP32 reports: its first 9)
running=$(curl -fsS --max-time 10 --retry 5 --retry-connrefused --retry-delay 2 "http://$device/version") ||
  { echo "can't reach $device: set DEVICE to its address"; exit 1; }  # (retried: the ESP32's Wi-Fi sleeps between beacons)
[ "$running" != "$version" ] || { echo "already running build $version"; exit; }
if [ "$running" = "$version trial" ]; then  # (sent before, not on MQTT yet: only waited for)
  echo "waiting for build $version to finish its trial"
else
  secret() { sed -n "s/^#define $1 \"\(.*\)\".*/\1/p" main/secrets.h; }
  password=$(secret UPDATE_PASSWORD)
  [ -n "$password" ] || password=$(secret MQTT_PASSWORD)
  echo "sending build $version to $device (running $running)"
  printf 'Authorization: Bearer %s\n' "$password" |  # (from stdin: not in the process list)
    curl -sS --fail-with-body --max-time 300 -H @- --data-binary @build/z906.bin "http://$device/update"
fi
i=0
while [ "$(curl -fsS --max-time 3 "http://$device/version" 2>/dev/null || true)" != "$version" ]; do
  i=$((i + 1))
  [ $i -lt 60 ] || { echo "not running build $version after 3 minutes (a version that doesn't reach MQTT is rolled back)"; exit 1; }
  sleep 3
done
echo "running build $version"
