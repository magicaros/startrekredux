#include "drivers/rtc.h"

#include <stdbool.h>
#include <stdint.h>

#include "drivers/io.h"
#include "drivers/serial.h"

#define CMOS_ADDR 0x70U
#define CMOS_DATA 0x71U

static uint8_t cmos_read(uint8_t reg) {
    outb(CMOS_ADDR, reg);
    io_wait();
    return inb(CMOS_DATA);
}

static bool cmos_update_in_progress(void) {
    return (cmos_read(0x0AU) & 0x80U) != 0U;
}

static uint8_t bcd_to_bin(uint8_t val) {
    return (uint8_t)(((val >> 4) * 10U) + (val & 0x0FU));
}

void rtc_read_datetime(rtc_datetime_t *out) {
    uint8_t sec, min, hour, day, mon, yr, reg_b;
    uint8_t sec2, min2, hour2, day2, mon2, yr2;

    /* Read twice until values match and no update is in progress */
    for (uint32_t tries = 0; tries < 100U; tries++) {
        for (uint32_t w = 0; w < 100000U && cmos_update_in_progress(); w++) {
        }
        sec  = cmos_read(0x00U);
        min  = cmos_read(0x02U);
        hour = cmos_read(0x04U);
        day  = cmos_read(0x07U);
        mon  = cmos_read(0x08U);
        yr   = cmos_read(0x09U);

        for (uint32_t w = 0; w < 100000U && cmos_update_in_progress(); w++) {
        }
        sec2  = cmos_read(0x00U);
        min2  = cmos_read(0x02U);
        hour2 = cmos_read(0x04U);
        day2  = cmos_read(0x07U);
        mon2  = cmos_read(0x08U);
        yr2   = cmos_read(0x09U);

        if (sec == sec2 && min == min2 && hour == hour2 &&
            day == day2 && mon == mon2 && yr == yr2) {
            break;
        }
    }

    reg_b = cmos_read(0x0BU);
    bool is_bcd = (reg_b & 0x04U) == 0U;
    bool is_24h = (reg_b & 0x02U) != 0U;

    bool pm = (hour & 0x80U) != 0U;
    hour &= 0x7FU;

    if (is_bcd) {
        sec  = bcd_to_bin(sec);
        min  = bcd_to_bin(min);
        hour = bcd_to_bin(hour);
        day  = bcd_to_bin(day);
        mon  = bcd_to_bin(mon);
        yr   = bcd_to_bin(yr);
    }

    if (!is_24h) {
        if (pm && hour < 12U) {
            hour = (uint8_t)(hour + 12U);
        } else if (!pm && hour == 12U) {
            hour = 0U;
        }
    }

    uint16_t full_year = (uint16_t)(2000U + yr);
    if (yr >= 90U) {
        full_year = (uint16_t)(1900U + yr);
    }

    if (mon < 1U || mon > 12U) mon = 1U;
    if (day < 1U || day > 31U) day = 1U;

    out->year   = full_year;
    out->month  = mon;
    out->day    = day;
    out->hour   = hour;
    out->minute = min;
    out->second = sec;
}

static bool is_leap_year(uint32_t y) {
    return ((y % 4U) == 0U && (y % 100U) != 0U) || ((y % 400U) == 0U);
}

uint32_t rtc_to_mac_epoch(const rtc_datetime_t *dt) {
    static const uint16_t mdays[12] = {
        31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31
    };

    uint32_t days = 0;
    for (uint32_t y = 1904U; y < dt->year; y++) {
        days += is_leap_year(y) ? 366U : 365U;
    }
    for (uint32_t m = 1U; m < dt->month; m++) {
        days += mdays[m - 1U];
        if (m == 2U && is_leap_year(dt->year)) {
            days += 1U;
        }
    }
    days += (uint32_t)(dt->day - 1U);

    uint64_t secs = (uint64_t)days * 86400ULL
                  + (uint64_t)dt->hour * 3600ULL
                  + (uint64_t)dt->minute * 60ULL
                  + (uint64_t)dt->second;
    return (uint32_t)secs;
}

uint32_t rtc_get_mac_time(void) {
    rtc_datetime_t dt;
    rtc_read_datetime(&dt);
    return rtc_to_mac_epoch(&dt);
}

uint32_t rtc_init_mac_time(void) {
    rtc_datetime_t dt;
    rtc_read_datetime(&dt);
    uint32_t mac_secs = rtc_to_mac_epoch(&dt);

    kprintf("[RTC] CMOS Date/Time: %04u-%02u-%02u %02u:%02u:%02u -> Mac 1904-epoch: 0x%08X (%u s)\n",
            (uint32_t)dt.year, (uint32_t)dt.month, (uint32_t)dt.day,
            (uint32_t)dt.hour, (uint32_t)dt.minute, (uint32_t)dt.second,
            mac_secs, mac_secs);
    return mac_secs;
}
