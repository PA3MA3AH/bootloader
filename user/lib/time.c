#include <time.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdio.h>
#include <string.h>

/* UTC Gregorian calendar, years 1..9999. */
static long before_year(long y) {
    --y;
    return 365*y + y/4 - y/100 + y/400;
}
static int days(int year, int month) {
    static const char lengths[] = {31,28,31,30,31,30,31,31,30,31,30,31};
    return lengths[month] + (month == 1 && !(year%4) && (year%100 || !(year%400)));
}

struct tm *gmtime_r(const time_t *value, struct tm *tm) {
    long day = *value / 86400, rest = *value % 86400;
    if (rest < 0) { rest += 86400; --day; }
    long absolute = day + before_year(1970);
    if (absolute < 0 || absolute >= before_year(10000)) { errno = ERANGE; return NULL; }
    int lo = 1, hi = 10000;
    while (hi-lo > 1) {
        int mid = (lo+hi)/2;
        if (before_year(mid) <= absolute) lo = mid;
        else hi = mid;
    }
    int yday = absolute - before_year(lo), date = yday, month = 0;
    while (date >= days(lo, month)) { date -= days(lo, month); ++month; }
    *tm = (struct tm){rest%60, rest/60%60, rest/3600, date+1, month, lo-1900,
                     (absolute+1)%7, yday, 0};
    return tm;
}
struct tm *gmtime(const time_t *value) {
    static struct tm result;
    return gmtime_r(value, &result);
}
struct tm *localtime(const time_t *value) { return gmtime(value); }
struct tm *localtime_r(const time_t *value, struct tm *tm) { return gmtime_r(value, tm); }
double difftime(time_t end, time_t start) { return (double)end - (double)start; }
clock_t clock(void) { return (clock_t)cfos_gettime_ms(); }

time_t mktime(struct tm *tm) {
    long year = (long)tm->tm_year + 1900 + tm->tm_mon / 12;
    int month = tm->tm_mon % 12;
    if (month < 0) { --year; month += 12; }
    if (year < 1 || year > 9999) { errno = ERANGE; return -1; }
    long day = before_year(year) - before_year(1970) + tm->tm_mday - 1;
    for (int i = 0; i < month; ++i) day += days(year, i);
    time_t result = day*86400 + tm->tm_hour*3600L + tm->tm_min*60L + tm->tm_sec;
    return gmtime_r(&result, tm) ? result : -1;
}

time_t time(time_t *out) {
    int fd = open("/proc/rtc", O_RDONLY);
    time_t result = -1;
    if (fd >= 0) {
        char text[32];
        ssize_t n = read(fd, text, sizeof(text)-1);
        close(fd);
        if (n > 0) {
            text[n] = 0;
            struct tm t = {0};
            if (sscanf(text, "%4d-%2d-%2d %2d:%2d:%2d", &t.tm_year, &t.tm_mon,
                       &t.tm_mday, &t.tm_hour, &t.tm_min, &t.tm_sec) == 6) {
                t.tm_year -= 1900;
                --t.tm_mon;
                result = mktime(&t);
            }
        }
        if (result == -1) errno = EIO;
    }
    if (out) *out = result;
    return result;
}

size_t strftime(char *dst, size_t cap, const char *fmt, const struct tm *t) {
    static const char *const weekdays[] = {"Sun","Mon","Tue","Wed","Thu","Fri","Sat"};
    static const char *const months[] = {"Jan","Feb","Mar","Apr","May","Jun","Jul","Aug","Sep","Oct","Nov","Dec"};
    size_t used = 0;
    if (!cap) return 0;
    while (*fmt) {
        if (*fmt != '%') {
            if (used == cap-1) return 0;
            dst[used++] = *fmt++;
            continue;
        }
        ++fmt;
        char part[48];
        int len;
        switch (*fmt++) {
        case '%': part[0] = '%'; len = 1; break;
        case 'Y': len = snprintf(part, sizeof part, "%04ld", t->tm_year+1900L); break;
        case 'y': len = snprintf(part, sizeof part, "%02ld", (t->tm_year+1900L)%100); break;
        case 'm': len = snprintf(part, sizeof part, "%02ld", t->tm_mon+1L); break;
        case 'd': len = snprintf(part, sizeof part, "%02d", t->tm_mday); break;
        case 'e': len = snprintf(part, sizeof part, "%2d", t->tm_mday); break;
        case 'H': len = snprintf(part, sizeof part, "%02d", t->tm_hour); break;
        case 'M': len = snprintf(part, sizeof part, "%02d", t->tm_min); break;
        case 'S': len = snprintf(part, sizeof part, "%02d", t->tm_sec); break;
        case 'j': len = snprintf(part, sizeof part, "%03ld", t->tm_yday+1L); break;
        case 'w': len = snprintf(part, sizeof part, "%d", t->tm_wday); break;
        case 'a':
            if ((unsigned)t->tm_wday >= 7) return 0;
            memcpy(part, weekdays[t->tm_wday], 3); len = 3; break;
        case 'b':
            if ((unsigned)t->tm_mon >= 12) return 0;
            memcpy(part, months[t->tm_mon], 3); len = 3; break;
        case 'F': len = strftime(part, sizeof part, "%Y-%m-%d", t); break;
        case 'T': len = strftime(part, sizeof part, "%H:%M:%S", t); break;
        case 'Z': memcpy(part, "UTC", 3); len = 3; break;
        case 'z': memcpy(part, "+0000", 5); len = 5; break;
        default: return 0;
        }
        if (len <= 0 || (size_t)len >= sizeof part || (size_t)len >= cap-used) return 0;
        memcpy(dst+used, part, len);
        used += len;
    }
    dst[used] = 0;
    return used;
}
char *asctime(const struct tm *t) {
    static char buf[32];
    return strftime(buf, sizeof buf, "%a %b %e %T %Y\n", t) ? buf : NULL;
}
char *ctime(const time_t *t) {
    struct tm tm;
    return localtime_r(t, &tm) ? asctime(&tm) : NULL;
}
