// memlog.h — relevé de la mémoire utilisable par malloc.
//
// ESP.getFreeHeap() / getMaxAllocHeap() comptent aussi l'IRAM libre, que l'on
// ne peut lire que par mots de 32 bits : malloc ne s'en sert pas. Seule la
// mémoire MALLOC_CAP_8BIT compte pour LVGL, la carte SD et les miniatures.
#pragma once

#include <Arduino.h>
#include <esp_heap_caps.h>

inline size_t mem_free8()  { return heap_caps_get_free_size(MALLOC_CAP_8BIT); }
inline size_t mem_block8() { return heap_caps_get_largest_free_block(MALLOC_CAP_8BIT); }

inline void mem_log(const char* where) {
  Serial.printf("MEM %s : libre %u o, plus grand bloc %u o\n", where,
                (unsigned)mem_free8(), (unsigned)mem_block8());
}
