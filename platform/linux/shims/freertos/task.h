#pragma once

#include <freertos/FreeRTOS.h>

#include <chrono>
#include <thread>

constexpr UBaseType_t tskIDLE_PRIORITY = 0;

inline void vTaskDelay(TickType_t ticks) {
  std::this_thread::sleep_for(std::chrono::milliseconds(ticks));
}

inline TaskHandle_t xTaskGetCurrentTaskHandle() {
  return nullptr;
}
