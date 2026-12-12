#pragma once

#include <FS.h>
#include "src/devices/device.h"

// Map Arduino's global LittleFS object to Device::storageFS() on Linux.
#define LittleFS (Device::storageFS())
