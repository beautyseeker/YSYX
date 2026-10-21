#include <arch/SoC.h>
#include <am.h>

void __am_timer_init() {
}

void __am_timer_uptime(AM_TIMER_UPTIME_T *uptime) {
  //先读取高位保证第一次读取IO是4字节对齐的，否则可能会读到错误的值
  uint32_t high = *(volatile uint32_t *)(CLINT_BASE+4);
  uint32_t low = *(volatile uint32_t *)(CLINT_BASE);
  uptime->us = ((uint64_t)high << 32) | low;
}

void __am_timer_rtc(AM_TIMER_RTC_T *rtc) {
  rtc->second = 0;
  rtc->minute = 0;
  rtc->hour   = 0;
  rtc->day    = 0;
  rtc->month  = 0;
  rtc->year   = 2026;
}
