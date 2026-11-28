#pragma once
#include "microlink.h"
inline int64_t esp_timer_get_time() {
  FakeLink::clock += 100;
  return FakeLink::clock;
}
