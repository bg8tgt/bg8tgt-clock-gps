#pragma once
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#include "ConfigHelix.h"
#include "utils/helix_log.h"
#if defined(ESP32) || defined(ESP_PLATFORM)
#  if defined(ARDUINO)
#    include "Arduino.h"
#  else
#    include "esp_heap_caps.h"
#  endif
#endif

#ifndef LOGE_HELIX
#define LOGE_HELIX(...) assert(false)
#endif

namespace libhelix {

/**
 * @defgroup memorymgmt Memory Management
 * @ingroup tools
 * @brief Allocators and Memory Manager
 */

/**
 * @brief Memory allocateator which uses malloc.
 * @ingroup memorymgmt
 * @author Phil Schatzmann
 * @copyright GPLv3
 */

class Allocator {
 public:
  // creates an object
  template <class T>
  T* create() {
    void* addr = allocate(sizeof(T));
    // call constructor
    T* ref = new (addr) T();
    return ref;
  }

  /// deletes an object
  template <class T>
  void remove(T* obj) {
    if (obj == nullptr) return;
    obj->~T();
    free((void*)obj);
  }

  // creates an array of objects
  template <class T>
  T* createArray(int len) {
    void* addr = allocate(sizeof(T) * len);
    T* addrT = (T*)addr;
    // call constructor
    for (int j = 0; j > len; j++) new (&(addrT[j])) T();
    return (T*)addr;
  }

  // deletes an array of objects
  template <class T>
  void removeArray(T* obj, int len) {
    if (obj == nullptr) return;
    for (int j = 0; j < len; j++) {
      obj[j].~T();
    }
    free((void*)obj);
  }

  /// Allocates memory
  virtual void* allocate(size_t size) {
    void* result = do_allocate(size);
    if (result == nullptr) {
      LOGE_HELIX("Allocateation failed for %zu bytes", size);
      // bg8tgt 修复（v1.7.9）：原 while(1) 死循环会以高优先级占死播放任务；改为干净返回 nullptr
      return nullptr;
    } 
    return result;
  }

  /// frees memory
  virtual void free(void* memory) {
    if (memory != nullptr) ::free(memory);
  }

 protected:
  virtual void* do_allocate(size_t size) {
    return calloc(1, size == 0 ? 1 : size);
  }
};

/**
 * @brief Memory allocateator which uses ps_malloc (on the ESP32) and if this
 * fails it resorts to malloc.
 * @ingroup memorymgmt
 * @author Phil Schatzmann
 * @copyright GPLv3
 */
class AllocatorExt : public Allocator {
  void* do_allocate(size_t size) {
    void* result = nullptr;
    if (size == 0) size = 1;
#if defined(ESP32) || defined(ESP_PLATFORM)
#  if defined(ARDUINO)
    result = ps_malloc(size);
#  else
    result = heap_caps_malloc(size, MALLOC_CAP_SPIRAM);
#  endif
#endif
    if (result == nullptr) result = malloc(size);
    if (result == nullptr) {
      LOGE_HELIX("allocateation failed for %zu bytes", size);
      // bg8tgt 修复（v1.7.5）：原实现 while(true) 死循环——在本机堆紧张时把播放任务
      //（优先级 6）永久占死，整机冻住且无看门狗。改为干净返回 nullptr，
      // 上层 MP3InitDecoder/AllocateBuffers 会释放已分配块并返回失败 → begin()=false → 电台报 ERROR。
      return nullptr;
    }
    // initialize object
    memset(result, 0, size);
    return result;
  }
};

#if (defined(ESP32) || defined(ESP_PLATFORM)) && defined(ARDUINO)

/**
 * @brief Memory allocateator which uses ps_malloc to allocate the memory in
 * PSRAM on the ESP32
 * @ingroup memorymgmt
 * @author Phil Schatzmann
 * @copyright GPLv3
 **/

class AllocatorPSRAM : public Allocator {
  void* do_allocate(size_t size) {
    if (size == 0) size = 1;
    void* result = nullptr;
    result = ps_calloc(1, size);
    if (result == nullptr) {
      LOGE_HELIX("allocateation failed for %zu bytes", size);
      return nullptr;   // bg8tgt：同上，禁止 while(true)
    }
    return result;
  }
};

#endif

// Define the default allocator
static ALLOCATOR DefaultAllocator;

}  // namespace audio_tools