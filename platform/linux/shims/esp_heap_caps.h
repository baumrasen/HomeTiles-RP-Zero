#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdlib>

#define MALLOC_CAP_EXEC     (1U << 0)
#define MALLOC_CAP_32BIT    (1U << 1)
#define MALLOC_CAP_8BIT     (1U << 2)
#define MALLOC_CAP_DMA      (1U << 3)
#define MALLOC_CAP_SPIRAM   (1U << 10)
#define MALLOC_CAP_INTERNAL (1U << 11)
#define MALLOC_CAP_DEFAULT  (1U << 12)

inline void* heap_caps_malloc(size_t size, uint32_t) { return std::malloc(size); }
inline void* heap_caps_aligned_alloc(size_t alignment, size_t size, uint32_t) {
  if (alignment < sizeof(void*)) alignment = sizeof(void*);
  void* ptr = nullptr;
  if (::posix_memalign(&ptr, alignment, size ? size : 1) != 0) return nullptr;
  return ptr;
}
inline void* heap_caps_calloc(size_t n, size_t size, uint32_t) { return std::calloc(n, size); }
inline void* heap_caps_realloc(void* ptr, size_t size, uint32_t) { return std::realloc(ptr, size); }
inline void heap_caps_free(void* ptr) { std::free(ptr); }

// Report ample memory on Linux so ESP32 low-RAM guards stay inactive.
inline size_t heap_caps_get_free_size(uint32_t) { return 64U * 1024U * 1024U; }
inline size_t heap_caps_get_total_size(uint32_t) { return 128U * 1024U * 1024U; }
inline size_t heap_caps_get_largest_free_block(uint32_t) { return 32U * 1024U * 1024U; }
inline size_t heap_caps_get_minimum_free_size(uint32_t) { return 64U * 1024U * 1024U; }
inline void heap_caps_malloc_extmem_enable(size_t) {}

inline void* ps_malloc(size_t size) { return std::malloc(size); }
inline void* ps_calloc(size_t n, size_t size) { return std::calloc(n, size); }
inline void* ps_realloc(void* ptr, size_t size) { return std::realloc(ptr, size); }
