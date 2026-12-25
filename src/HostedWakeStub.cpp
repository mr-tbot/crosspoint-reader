// Wake from deep sleep on the boards whose only wake key is BOOT, when the firmware runs under a boot manager
// (bmorcelli's Launcher): LilyGo T5 S3 and T-Deck Pro V1.0.
//
// BOOT (GPIO0) is also the key that sends the boot manager's bootloader to the Launcher instead of the selected
// firmware: it looks at the key right after the reset. A wake IS a reset, and the finger that woke the chip is still
// on the key a few milliseconds later, so every wake ended in the Launcher.
//
// The chip runs this stub from RTC memory before any bootloader. It waits until BOOT is released (at most three
// seconds, so holding the key still reaches the Launcher on purpose), and only then lets the boot go on: the
// bootloader sees a released key and starts the reader.
#if CROSSPOINT_HOSTED_APP && (FREEINK_DEVICE_LILYGO || FREEINK_DEVICE_TDECK_PRO_V10)
#include <esp_attr.h>
#include <esp_sleep.h>
#include <rom/ets_sys.h>
#include <soc/rtc_cntl_reg.h>
#include <soc/rtc_io_reg.h>
#include <soc/soc.h>

void RTC_IRAM_ATTR esp_wake_deep_sleep(void) {
  esp_default_wake_deep_sleep();
  for (int ms = 0; ms < 3000; ++ms) {
    if (REG_GET_FIELD(RTC_GPIO_IN_REG, RTC_GPIO_IN_NEXT) & 1u) break;  // GPIO0 is RTC GPIO 0: high = released
    REG_WRITE(RTC_CNTL_WDTWPROTECT_REG, 0x50D83AA1u);  // the watchdog key: the RTC watchdog runs during the stub
    REG_SET_BIT(RTC_CNTL_WDTFEED_REG, RTC_CNTL_WDT_FEED);
    REG_WRITE(RTC_CNTL_WDTWPROTECT_REG, 0);
    ets_delay_us(1000);
  }
  ets_delay_us(30000);  // contact bounce of the release
}
#endif
