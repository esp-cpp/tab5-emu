// The PC core's stand-in for ESP-IDF's driver/uart.h, which tiny386's misc.c
// includes in an ESP32 build (BUILD_ESP32): its serial port's keyboard side
// reads the console UART, which a core has no driver of its own for. Nothing
// comes in (the guest's serial output still goes to the console).
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"

static inline int uart_read_bytes(int port, void *buf, uint32_t length, uint32_t ticks) {
  (void)port, (void)buf, (void)length, (void)ticks;
  return 0;
}

static inline esp_err_t uart_get_buffered_data_len(int port, size_t *size) {
  (void)port;
  *size = 0;
  return ESP_OK;
}
