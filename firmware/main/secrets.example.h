// SPDX-License-Identifier: GPL-3.0-only
// Copy to secrets.h (git-ignored) and fill in your network's settings.
#define WIFI_SSID "your-wifi"
#define WIFI_PASSWORD "your-wifi-password"
#define MQTT_BROKER "mqtt://192.168.0.10:1883"  // e.g. Home Assistant's Mosquitto add-on
#define MQTT_USER "z906"
#define MQTT_PASSWORD "your-mqtt-password"
// Optional: the password for updates over Wi-Fi. Left out, it is MQTT_PASSWORD; with neither, updates over Wi-Fi are
// refused.
// #define UPDATE_PASSWORD "your-update-password"
