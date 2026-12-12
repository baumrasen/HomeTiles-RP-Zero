#pragma once

#include <freertos/FreeRTOS.h>

#include <mutex>

struct LinuxSemaphore {
  std::recursive_mutex mtx;
};

using SemaphoreHandle_t = LinuxSemaphore*;
using StaticSemaphore_t = LinuxSemaphore;

inline SemaphoreHandle_t xSemaphoreCreateMutex() { return new LinuxSemaphore(); }
inline SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t* buf) { return buf; }
inline SemaphoreHandle_t xSemaphoreCreateRecursiveMutex() { return new LinuxSemaphore(); }

inline void vSemaphoreDelete(SemaphoreHandle_t sem) { delete sem; }

inline BaseType_t xSemaphoreTake(SemaphoreHandle_t sem, TickType_t) {
  if (!sem) return pdFALSE;
  sem->mtx.lock();
  return pdTRUE;
}

inline BaseType_t xSemaphoreGive(SemaphoreHandle_t sem) {
  if (!sem) return pdFALSE;
  sem->mtx.unlock();
  return pdTRUE;
}

inline BaseType_t xSemaphoreTakeRecursive(SemaphoreHandle_t sem, TickType_t ticks) {
  return xSemaphoreTake(sem, ticks);
}

inline BaseType_t xSemaphoreGiveRecursive(SemaphoreHandle_t sem) {
  return xSemaphoreGive(sem);
}
