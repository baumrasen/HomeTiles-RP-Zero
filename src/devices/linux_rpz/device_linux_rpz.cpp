#include "src/devices/linux_rpz/device_linux_rpz.h"

#include <Arduino.h>
#include <Preferences.h>

#include <cstdlib>

namespace DeviceLinuxRPZ {

namespace {

fs::FS g_storage_fs;
fs::FS g_sd_fs;
bool g_storage_ready = false;
bool g_sd_ready = false;
uint8_t g_brightness = 255;

std::string defaultDataRoot() {
  if (const char* xdg = std::getenv("XDG_DATA_HOME"); xdg && xdg[0] != '\0') {
    return std::string(xdg) + "/hometiles";
  }
  if (const char* home = std::getenv("HOME"); home && home[0] != '\0') {
    return std::string(home) + "/.local/share/hometiles";
  }
  return "/tmp/hometiles";
}

}  // namespace

void setStorageRoot(const std::string& data_dir) {
  const std::string root = data_dir.empty() ? defaultDataRoot() : data_dir;
  g_storage_fs.setRootDir(root + "/fs");
  g_sd_fs.setRootDir(root + "/sd");
  Preferences::setBaseDir(root + "/nvs");
}

bool init() {
  if (g_storage_fs.rootDir().empty()) {
    setStorageRoot(defaultDataRoot());
  }
  return true;
}

void update() {}

void displayPushPixels(int32_t, int32_t, int32_t, int32_t, const uint16_t*) {}
void displayPushPixelsDMA(int32_t, int32_t, int32_t, int32_t, const uint16_t*) {}

bool displayTryFullFramePreview(int32_t, int32_t, int32_t, int32_t, int32_t,
                                const uint16_t*, size_t, bool) {
  return false;
}

void displayWaitDMA() {}
void displayFillScreen(uint16_t) {}
void displaySetRotation(uint8_t) {}

void setBrightness(uint8_t value) { g_brightness = value; }
uint8_t getBrightness() { return g_brightness; }

bool getTouch(int16_t&, int16_t&) { return false; }

void displaySleep() {}
void displayWake() {}
void displayPowerSaveOn() {}
void displayPowerSaveOff() {}
void displayWaitDisplay() {}
void prepareForRestart() {}

bool initLittleFS() {
  if (g_storage_fs.rootDir().empty()) {
    setStorageRoot(defaultDataRoot());
  }
  g_storage_ready = g_storage_fs.begin(true);
  return g_storage_ready;
}

bool initSDCard() {
  if (g_sd_fs.rootDir().empty()) {
    setStorageRoot(defaultDataRoot());
  }
  g_sd_ready = g_sd_fs.begin(true);
  return g_sd_ready;
}

bool storageReady() { return g_storage_ready; }
fs::FS& storageFS() { return g_storage_fs; }
bool sdReady() { return g_sd_ready; }
fs::FS& sdFS() { return g_sd_fs; }

bool suspendSDCardForNetworkTransition() { return false; }
bool resumeSDCardAfterNetworkTransition() { return g_sd_ready; }
void migrateStorageFromSD() {}

}  // namespace DeviceLinuxRPZ
