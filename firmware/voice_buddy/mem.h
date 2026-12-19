#pragma once
// Internal-DRAM helpers. Task stacks that never write NVS/SPI flash can live in
// PSRAM on ESP-IDF 5.x / Arduino ESP32 3.3.10 (CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM).
#include <Arduino.h>
#include "esp_heap_caps.h"
#include "freertos/idf_additions.h"

static inline void memLog(const char *why) {
  Serial.printf("heap: %s internal free %u largest %u dma %u psram %u\n",
                why ? why : "state",
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA),
                (unsigned)ESP.getFreePsram());
}

static inline bool startTaskPsram(TaskFunction_t fn, const char *name, uint32_t stack,
                                  UBaseType_t prio, BaseType_t core) {
  BaseType_t ok = xTaskCreatePinnedToCoreWithCaps(
      fn, name, stack, nullptr, prio, nullptr, core,
      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (ok == pdPASS) {
    Serial.printf("task: %s stack %u in PSRAM\n", name, (unsigned)stack);
    return true;
  }
  Serial.printf("task: %s PSRAM stack failed, using internal\n", name);
  return xTaskCreatePinnedToCore(fn, name, stack, nullptr, prio, nullptr, core) == pdPASS;
}
