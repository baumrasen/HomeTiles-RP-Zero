#pragma once

#include <Arduino.h>
#include <IPAddress.h>
#include <cstdint>

enum wl_status_t {
  WL_IDLE_STATUS = 0,
  WL_NO_SSID_AVAIL = 1,
  WL_SCAN_COMPLETED = 2,
  WL_CONNECTED = 3,
  WL_CONNECT_FAILED = 4,
  WL_CONNECTION_LOST = 5,
  WL_DISCONNECTED = 6,
};

enum wifi_mode_t {
  WIFI_OFF = 0,
  WIFI_STA = 1,
  WIFI_AP = 2,
  WIFI_AP_STA = 3,
};

// Minimal WiFi shim for Linux WebAdmin HTML/status rendering.
class WiFiClass {
 public:
  wl_status_t status() const { return WL_CONNECTED; }
  wifi_mode_t getMode() const { return WIFI_STA; }
  String SSID() const { return String("Linux Network"); }
  int32_t RSSI() const { return -50; }
  IPAddress localIP() const { return IPAddress(127, 0, 0, 1); }
  IPAddress gatewayIP() const { return IPAddress(0, 0, 0, 0); }
  IPAddress subnetMask() const { return IPAddress(255, 255, 255, 0); }
  String macAddress() const { return String("00:00:00:00:00:00"); }
  String softAPIPString() const { return String("0.0.0.0"); }
  IPAddress softAPIP() const { return IPAddress(0, 0, 0, 0); }
  int softAPgetStationNum() const { return 0; }
};

extern WiFiClass WiFi;
