/* MiniOS MiniCC shared runtime - freestanding <time.h> (ISO C23 7.27).
 * 100% original MIT code.
 *
 * Wall clock time is backed by the CMOS RTC via SYS_SYS_CTL(10) (with a
 * fallback epoch at 1700000000 if unavailable).  All calendar conversions
 * are proleptic Gregorian and UTC (localtime() is identical to gmtime()).
 */
#ifndef MINICC_RT_TIME_H
#define MINICC_RT_TIME_H

#ifdef __cplusplus
extern "C" {
#endif


#define __STDC_VERSION_TIME_H__ 202311L

#include <stddef.h>

#ifndef NULL
#ifdef __cplusplus
#define NULL 0 /* C++: void* does not convert to T* implicitly */
#else
#define NULL ((void *)0)
#endif
#endif

typedef long long time_t;
typedef long clock_t;

#define CLOCKS_PER_SEC 1000L

/* ISO C23 7.27.1: calendar time bases for timespec_get(). */
#define TIME_UTC       1
#define TIME_MONOTONIC 2

struct timespec {
    time_t tv_sec;
    long tv_nsec;
};

struct tm {
    int tm_sec;
    int tm_min;
    int tm_hour;
    int tm_mday;
    int tm_mon;
    int tm_year;
    int tm_wday;
    int tm_yday;
    int tm_isdst;
};

clock_t clock(void);
time_t time(time_t *tloc);
int timespec_get(struct timespec *ts, int base);
int timespec_getres(struct timespec *ts, int base);
double difftime(time_t t1, time_t t0);

struct tm *gmtime_r(const time_t *timer, struct tm *buf);
struct tm *gmtime(const time_t *timer);
struct tm *localtime_r(const time_t *timer, struct tm *buf);
struct tm *localtime(const time_t *timer);

time_t mktime(struct tm *tm);
time_t timegm(struct tm *tm);

size_t strftime(char *dst, size_t max, const char *fmt, const struct tm *tm);

char *asctime(const struct tm *tm);
char *ctime(const time_t *timer);

#ifdef __cplusplus
}
#endif

#endif /* MINICC_RT_TIME_H */
