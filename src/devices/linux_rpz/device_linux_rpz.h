#pragma once

#include <FS.h>
#include <string>

#include "src/devices/device_types.h"

namespace DeviceLinuxRPZ {

// Native Full-HD profile (Option B): 1920x1080, Classic 8x5 grid, Head-bar 7x4.
// At boot, runtime configuration may switch the shown screen to 1280x720 (Option A)
// for hardware-scaled rendering on single-core Raspberry Pi Zero 1 boards.
inline constexpr Device::Profile kProfile{
    "linux_rpz",
    "Raspberry Pi Zero (Linux)",
    1920,
    1080,
    8,
    5,
    16,
    16,
    222,
    196,
    4,
    1,
    Device::RotationStepMode::QuarterTurns,
    0,
    2,
    Device::Capabilities{false, false, false, false, false, true, false},
    Device::HardwareIoProfile{},
};

// Configure the root directory for Linux LittleFS/SD storage before initLittleFS().
void setStorageRoot(const std::string& data_dir);

bool init();
void update();

void displayPushPixels(int32_t x, int32_t y, int32_t w, int32_t h,
                       const uint16_t* data);
void displayPushPixelsDMA(int32_t x, int32_t y, int32_t w, int32_t h,
                          const uint16_t* data);
bool displayTryFullFramePreview(int32_t x, int32_t y, int32_t w, int32_t h,
                                int32_t source_stride,
                                const uint16_t* data, size_t data_size,
                                bool byte_swap);
void displayWaitDMA();
void displayFillScreen(uint16_t color);
void displaySetRotation(uint8_t rotation);

void setBrightness(uint8_t value);
uint8_t getBrightness();

bool getTouch(int16_t& x, int16_t& y);

void displaySleep();
void displayWake();
void displayPowerSaveOn();
void displayPowerSaveOff();
void displayWaitDisplay();
void prepareForRestart();

bool initSDCard();
bool storageReady();
fs::FS& storageFS();
bool sdReady();
fs::FS& sdFS();
bool suspendSDCardForNetworkTransition();
bool resumeSDCardAfterNetworkTransition();

bool initLittleFS();
void migrateStorageFromSD();

}  // namespace DeviceLinuxRPZ
