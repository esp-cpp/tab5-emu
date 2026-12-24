#pragma once

#include <cstdint>

#include <esp_system.h>
#include <hal/rwdt_ll.h>
#include <hal/wdt_hal.h>
#include <soc/rtc.h>

/// The chip's always-on (RTC) watchdog around the two moments nothing else
/// watches: a restart that does not come to its end (a shutdown handler that
/// waits for a lock a hung game holds) and a start that does not come up (a
/// card or an I2C device the last run left in the middle of something). It
/// counts on through both and then resets the chip, which starts over; a new
/// firmware that hangs at its first start is so rolled back by the bootloader.
///
/// While the emulator runs it is off: there the interrupt watchdog
/// (CONFIG_ESP_INT_WDT) restarts a CPU that is stuck for good.
namespace boot_guard {

/// Reset the chip in `ms`, unless disarm() (or arm() again) comes first
inline void arm(uint32_t ms) {
  wdt_hal_context_t rwdt = RWDT_HAL_CONTEXT_DEFAULT();
  wdt_hal_init(&rwdt, WDT_RWDT, 0, false);
  const auto ticks = static_cast<uint32_t>(static_cast<uint64_t>(ms) * rtc_clk_slow_freq_get_hz() / 1000);
  wdt_hal_write_protect_disable(&rwdt);
  wdt_hal_config_stage(&rwdt, WDT_STAGE0, ticks, WDT_STAGE_ACTION_RESET_RTC);
  wdt_hal_enable(&rwdt);
  wdt_hal_write_protect_enable(&rwdt);
}

inline void disarm() {
  wdt_hal_context_t rwdt = RWDT_HAL_CONTEXT_DEFAULT();
  wdt_hal_write_protect_disable(&rwdt);
  wdt_hal_disable(&rwdt);
  wdt_hal_write_protect_enable(&rwdt);
}

/// Up and running: no reset any more; from here on each restart is watched
/// (its handlers run last registered first, so call this late)
inline esp_err_t started() {
  disarm();
  return esp_register_shutdown_handler([] { arm(10000); });
}

} // namespace boot_guard
