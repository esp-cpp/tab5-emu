// The PC core's stand-in for ESP-IDF's sdmmc_cmd.h, which tiny386's ide.c
// includes in an ESP32 build (BUILD_ESP32) for the SD card as a raw disk
// ("/dev/mmcblk0"). A core has no SD card driver of its own: that disk can't
// be read or written here (the ini's disks are image files).
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

typedef struct {
  struct {
    int sector_size;
    int64_t capacity;
  } csd;
} sdmmc_card_t;

static inline esp_err_t sdmmc_read_sectors(sdmmc_card_t *card, void *dst, size_t start, size_t count) {
  (void)card, (void)dst, (void)start, (void)count;
  return -1;
}

static inline esp_err_t sdmmc_write_sectors(sdmmc_card_t *card, const void *src, size_t start, size_t count) {
  (void)card, (void)src, (void)start, (void)count;
  return -1;
}
