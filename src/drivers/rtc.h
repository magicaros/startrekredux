#ifndef STAR_TREK_DRIVERS_RTC_H
#define STAR_TREK_DRIVERS_RTC_H

#include <stdint.h>

typedef struct {
    uint16_t year;
    uint8_t  month;
    uint8_t  day;
    uint8_t  hour;
    uint8_t  minute;
    uint8_t  second;
} rtc_datetime_t;

void rtc_read_datetime(rtc_datetime_t *out);

/* Convert calendar date/time to Mac epoch seconds (since 1904-01-01 00:00:00) */
uint32_t rtc_to_mac_epoch(const rtc_datetime_t *dt);

/* Read CMOS RTC, log date/time, and return Mac 1904-epoch seconds */
uint32_t rtc_init_mac_time(void);

/* Quietly read live CMOS RTC and return Mac 1904-epoch seconds */
uint32_t rtc_get_mac_time(void);

#endif /* STAR_TREK_DRIVERS_RTC_H */
