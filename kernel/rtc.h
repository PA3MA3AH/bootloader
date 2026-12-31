#ifndef CFOS_RTC_H
#define CFOS_RTC_H
#include <stdint.h>
/* PC CMOS wall clock, firmware time zone, years 2000..2099. */
typedef struct { unsigned year, month, day, hour, minute, second; } rtc_time_t;
int rtc_read(rtc_time_t *out);
#endif
