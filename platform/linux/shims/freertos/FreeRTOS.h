#pragma once

#include <cassert>
#include <cstdint>
#include <mutex>

#ifndef configASSERT
#define configASSERT(x) assert(x)
#endif

using BaseType_t = int;
using UBaseType_t = unsigned int;
using TickType_t = uint32_t;
using TaskHandle_t = void*;

constexpr BaseType_t pdTRUE = 1;
constexpr BaseType_t pdFALSE = 0;
constexpr BaseType_t pdPASS = 1;
constexpr BaseType_t pdFAIL = 0;
constexpr TickType_t portMAX_DELAY = 0xFFFFFFFFU;

inline TickType_t pdMS_TO_TICKS(uint32_t ms) { return ms; }

struct portMUX_TYPE {
  std::mutex mtx;
};

#define portMUX_INITIALIZER_UNLOCKED {}
inline void portENTER_CRITICAL(portMUX_TYPE* m) {
  if (m) m->mtx.lock();
}
inline void portEXIT_CRITICAL(portMUX_TYPE* m) {
  if (m) m->mtx.unlock();
}
