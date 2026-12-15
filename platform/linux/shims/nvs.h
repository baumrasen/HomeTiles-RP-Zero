#pragma once
#include <cstddef>
#include <cstdint>

typedef int esp_err_t;
#ifndef ESP_OK
#define ESP_OK 0
#endif

struct nvs_stats_t {
  size_t used_entries = 0;
  size_t free_entries = 1024;
  size_t available_entries = 1024;
  size_t total_entries = 1024;
  size_t namespace_count = 1;
};

using nvs_handle_t = uint32_t;
enum nvs_open_mode_t {
  NVS_READONLY = 0,
  NVS_READWRITE = 1,
};

inline esp_err_t nvs_open(const char* /*name*/, nvs_open_mode_t /*open_mode*/,
                          nvs_handle_t* out_handle) {
  if (out_handle) *out_handle = 1;
  return ESP_OK;
}

inline esp_err_t nvs_get_used_entry_count(nvs_handle_t /*handle*/, size_t* used_entries) {
  if (used_entries) *used_entries = 0;
  return ESP_OK;
}

inline void nvs_close(nvs_handle_t /*handle*/) {}

inline esp_err_t nvs_get_stats(const char* /*part_name*/, nvs_stats_t* nvs_stats) {
  if (nvs_stats) {
    *nvs_stats = nvs_stats_t{};
  }
  return ESP_OK;
}
