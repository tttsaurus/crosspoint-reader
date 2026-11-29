#pragma once
#ifndef SIMULATOR
#error "Host compatibility definitions must not be used by firmware"
#endif
#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#ifndef pdPASS
#define pdPASS pdTRUE
#endif
