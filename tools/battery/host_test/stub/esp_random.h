#include "idf_stub.h"
inline uint32_t esp_random() { static uint32_t n = 0x1234abc0; return n += 0x9e3779b9; }
