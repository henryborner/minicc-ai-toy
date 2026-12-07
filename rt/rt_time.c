/* MiniOS MiniCC shared runtime - freestanding <time.h> (ISO C23 7.27).
 * 100% original MIT code.
 *
 * Wall clock time reads the real hardware CMOS RTC via SYS_SYS_CTL(10),
 * falling back to 1700000000 + uptime only if RTC is unavailable.
 * Calendar conversions use the proleptic Gregorian calendar and are always
 * UTC, so localtime() == gmtime().
 */
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#include "rt_syscall.h"

#define RT_SECS_PER_DAY 86400LL
#define RT_EPOCH_BASE   1700000000LL

/* ------------------------------------------------------------------------- */
/* calendar arithmetic (proleptic Gregorian, valid for any year)             */
/* ------------------------------------------------------------------------- */

/* Floor division / modulo: C truncates toward zero, but civil calendar
 * arithmetic needs the mathematical floor so pre-1970 timestamps work. */
static long long rt_floor_div(long long a, long long b) {
    long long q = a / b;
    if (a % b != 0 && ((a < 0) != (b < 0)))
        q--;
    return q;
}

static long long rt_floor_mod(long long a, long long b) {
    return a - rt_floor_div(a, b) * b;
}

/* Days since 1970-01-01 for a civil date; month is 1..12. */
static long long rt_days_from_civil(long long y, int m, int d) {
    long long era, yoe, doy, doe;

    y -= (m <= 2);
    era = rt_floor_div(y, 400);
    yoe = y - era * 400;                       /* [0, 399] */
    doy = (153LL * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1; /* [0, 365] */
    doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

/* Inverse of rt_days_from_civil: returns year and 1..12 month. */
static void rt_civil_from_days(long long z, long long *year, int *mon,
                               int *mday) {
    long long era, doe, yoe, y, doy, mp;

    z += 719468;
    era = (z >= 0 ? z : z - 146096) / 146097;
    doe = z - era * 146097;                    /* [0, 146096] */
    yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    y = yoe + era * 400;
    doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    mp = (5 * doy + 2) / 153;
    *mday = (int)(doy - (153 * mp + 2) / 5 + 1);
    *mon = (int)(mp + (mp < 10 ? 3 : -9));     /* [1, 12] */
    *year = y + (*mon <= 2);
}

/* Fill every struct tm field for a count of seconds since the epoch. */
static void rt_fill_tm(long long secs, struct tm *out) {
    long long days = rt_floor_div(secs, RT_SECS_PER_DAY);
    long long rem = secs - days * RT_SECS_PER_DAY;
    long long year;
    int mon, mday;

    rt_civil_from_days(days, &year, &mon, &mday);
    out->tm_sec = (int)(rem % 60);
    out->tm_min = (int)((rem / 60) % 60);
    out->tm_hour = (int)(rem / 3600);
    out->tm_mday = mday;
    out->tm_mon = mon - 1;
    out->tm_year = (int)(year - 1900);
    out->tm_wday = (int)rt_floor_mod(days + 4, 7); /* 1970-01-01 was Thursday */
    out->tm_yday = (int)(days - rt_days_from_civil(year, 1, 1));
    out->tm_isdst = 0;
}

/* ------------------------------------------------------------------------- */
/* clocks                                                                    */
/* ------------------------------------------------------------------------- */

static time_t rt_wall_seconds(void) {
    struct minios_rtc r;

    if (sys_rtc_get(&r) == 0 &&
        r.year >= 1970u && r.year <= 2099u &&
        r.month >= 1u && r.month <= 12u &&
        r.day >= 1u && r.day <= 31u &&
        r.hour < 24u && r.minute < 60u && r.second < 60u) {
        long long days = rt_days_from_civil((long long)r.year,
                                            (int)r.month, (int)r.day);
        return (time_t)(days * RT_SECS_PER_DAY +
                        (long long)r.hour * 3600LL +
                        (long long)r.minute * 60LL +
                        (long long)r.second);
    }
    return RT_EPOCH_BASE + (time_t)(sys_ticks_ms() / 1000u);
}

clock_t clock(void) {
    return (clock_t)sys_ticks_ms();
}

time_t time(time_t *tloc) {
    time_t now = rt_wall_seconds();

    if (tloc)
        *tloc = now;
    return now;
}

int timespec_get(struct timespec *ts, int base) {
    static time_t anchor_sec = 0;
    static uint32_t anchor_ms = 0u;
    static int have_anchor = 0;
    uint32_t ms;

    if (!ts)
        return 0;
    ms = sys_ticks_ms();
    if (base == TIME_UTC) {
        time_t sec = rt_wall_seconds();
        uint32_t elapsed;
        time_t est;
        uint32_t sub_ms;
        if (!have_anchor) {
            anchor_sec = sec;
            anchor_ms = ms;
            have_anchor = 1;
        }
        elapsed = ms - anchor_ms;
        est = anchor_sec + (time_t)(elapsed / 1000u);
        if (sec > est || sec < est - 1) {
            /* Re-anchor when the RTC second ticks ahead of our tick estimate
             * (aligning sub-second phase once) or on a backwards wall jump. */
            anchor_sec = sec;
            anchor_ms = ms;
            sub_ms = 0u;
        } else if (sec < est) {
            /* PIT slightly outpaced RTC by < 1 s: hold at 999 ms of `sec`. */
            sub_ms = 999u;
        } else {
            sub_ms = elapsed % 1000u;
        }
        ts->tv_sec = sec;
        ts->tv_nsec = (long)sub_ms * 1000000L;
        return base;
    } else if (base == TIME_MONOTONIC) {
        ts->tv_sec = (time_t)(ms / 1000u);
        ts->tv_nsec = (long)(ms % 1000u) * 1000000L;
        return base;
    }
    return 0;
}

int timespec_getres(struct timespec *ts, int base) {
    if (base != TIME_UTC && base != TIME_MONOTONIC)
        return 0;
    if (ts) {
        ts->tv_sec = 0;
        ts->tv_nsec = 10000000L; /* the MiniOS tick is 10 ms */
    }
    return base;
}

double difftime(time_t t1, time_t t0) {
    return (double)t1 - (double)t0;
}

/* ------------------------------------------------------------------------- */
/* broken-down time                                                          */
/* ------------------------------------------------------------------------- */

struct tm *gmtime_r(const time_t *timer, struct tm *buf) {
    if (!timer || !buf)
        return NULL;
    rt_fill_tm(*timer, buf);
    return buf;
}

static struct tm rt_gmtime_buf;

struct tm *gmtime(const time_t *timer) {
    return gmtime_r(timer, &rt_gmtime_buf);
}

struct tm *localtime_r(const time_t *timer, struct tm *buf) {
    /* No time zone database in MiniOS: local time is UTC. */
    return gmtime_r(timer, buf);
}

static struct tm rt_localtime_buf;

struct tm *localtime(const time_t *timer) {
    return localtime_r(timer, &rt_localtime_buf);
}

/* Shared core of mktime()/timegm(): normalises every out-of-range field,
 * recomputes tm_wday/tm_yday and returns the exact time_t. */
time_t timegm(struct tm *tm) {
    long long year, mon, days, secs;

    if (!tm)
        return (time_t)-1;
    year = (long long)tm->tm_year + 1900;
    mon = tm->tm_mon;
    year += rt_floor_div(mon, 12);
    mon = rt_floor_mod(mon, 12);
    days = rt_days_from_civil(year, (int)mon + 1, 1) + (tm->tm_mday - 1);
    secs = days * RT_SECS_PER_DAY + (long long)tm->tm_hour * 3600LL +
           (long long)tm->tm_min * 60LL + (long long)tm->tm_sec;
    rt_fill_tm(secs, tm);
    return (time_t)secs;
}

time_t mktime(struct tm *tm) {
    return timegm(tm);
}

/* ------------------------------------------------------------------------- */
/* strftime / asctime / ctime                                                */
/* ------------------------------------------------------------------------- */

struct rt_sf {
    char *dst;
    size_t max;
    size_t used;
    int overflow;
};

static void rt_sf_putc(struct rt_sf *o, char c) {
    if (o->used + 1 >= o->max) {
        o->overflow = 1;
        return;
    }
    o->dst[o->used++] = c;
}

static void rt_sf_puts(struct rt_sf *o, const char *s) {
    while (*s)
        rt_sf_putc(o, *s++);
}

/* Signed decimal with a minimum width and a padding character. */
static void rt_sf_num(struct rt_sf *o, long long v, int width, char pad) {
    char tmp[24];
    int n = 0;
    unsigned long long uv;

    if (v < 0) {
        uv = (unsigned long long)(-(v + 1)) + 1ULL;
        tmp[n++] = '-';
    } else {
        uv = (unsigned long long)v;
    }
    {
        int digits = n;
        do {
            tmp[n++] = (char)('0' + (int)(uv % 10ULL));
            uv /= 10ULL;
        } while (uv != 0);
        /* Reverse just the digits, keeping a leading '-'. */
        {
            int lo = digits, hi = n - 1;
            while (lo < hi) {
                char t = tmp[lo];
                tmp[lo++] = tmp[hi];
                tmp[hi--] = t;
            }
        }
    }
    while (n < width) {
        /* Insert padding before the digits, but keep any sign leftmost so
         * "-5" with width 4 formats as "-005" (printf-compatible). */
        int start = (tmp[0] == '-') ? 1 : 0;
        int i;
        for (i = n; i > start; i--)
            tmp[i] = tmp[i - 1];
        tmp[start] = pad;
        n++;
    }
    {
        int i;
        for (i = 0; i < n; i++)
            rt_sf_putc(o, tmp[i]);
    }
}

static const char *const rt_wday_abbr[7] = {
    "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"
};
static const char *const rt_wday_full[7] = {
    "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday",
    "Saturday"
};
static const char *const rt_mon_abbr[12] = {
    "Jan", "Feb", "Mar", "Apr", "May", "Jun",
    "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
};
static const char *const rt_mon_full[12] = {
    "January", "February", "March", "April", "May", "June",
    "July", "August", "September", "October", "November", "December"
};

static void rt_sf_date(struct rt_sf *o, const struct tm *tm) {
    rt_sf_num(o, (long long)tm->tm_year + 1900, 4, '0');
    rt_sf_putc(o, '-');
    rt_sf_num(o, tm->tm_mon + 1, 2, '0');
    rt_sf_putc(o, '-');
    rt_sf_num(o, tm->tm_mday, 2, '0');
}

static void rt_sf_time(struct rt_sf *o, const struct tm *tm) {
    rt_sf_num(o, tm->tm_hour, 2, '0');
    rt_sf_putc(o, ':');
    rt_sf_num(o, tm->tm_min, 2, '0');
    rt_sf_putc(o, ':');
    rt_sf_num(o, tm->tm_sec, 2, '0');
}

size_t strftime(char *dst, size_t max, const char *fmt, const struct tm *tm) {
    struct rt_sf o;
    int wday, mon;

    if (!dst || !fmt || !tm || max == 0)
        return 0;
    o.dst = dst;
    o.max = max;
    o.used = 0;
    o.overflow = 0;

    wday = tm->tm_wday;
    if (wday < 0 || wday > 6)
        wday = (int)rt_floor_mod(wday, 7);
    mon = tm->tm_mon;
    if (mon < 0 || mon > 11)
        mon = (int)rt_floor_mod(mon, 12);

    while (*fmt && !o.overflow) {
        char c;

        if (*fmt != '%') {
            rt_sf_putc(&o, *fmt++);
            continue;
        }
        fmt++;
        if (*fmt == '\0') {
            rt_sf_putc(&o, '%');
            break;
        }
        c = *fmt++;
        switch (c) {
        case 'Y':
            rt_sf_num(&o, (long long)tm->tm_year + 1900, 4, '0');
            break;
        case 'y':
            rt_sf_num(&o,
                      rt_floor_mod((long long)tm->tm_year + 1900, 100), 2,
                      '0');
            break;
        case 'm':
            rt_sf_num(&o, tm->tm_mon + 1, 2, '0');
            break;
        case 'd':
            rt_sf_num(&o, tm->tm_mday, 2, '0');
            break;
        case 'H':
            rt_sf_num(&o, tm->tm_hour, 2, '0');
            break;
        case 'M':
            rt_sf_num(&o, tm->tm_min, 2, '0');
            break;
        case 'S':
            rt_sf_num(&o, tm->tm_sec, 2, '0');
            break;
        case 'F':
            rt_sf_date(&o, tm);
            break;
        case 'T':
            rt_sf_time(&o, tm);
            break;
        case 'a':
            rt_sf_puts(&o, rt_wday_abbr[wday]);
            break;
        case 'A':
            rt_sf_puts(&o, rt_wday_full[wday]);
            break;
        case 'b':
            rt_sf_puts(&o, rt_mon_abbr[mon]);
            break;
        case 'B':
            rt_sf_puts(&o, rt_mon_full[mon]);
            break;
        case 'w':
            rt_sf_num(&o, wday, 0, '0');
            break;
        case 'u':
            rt_sf_num(&o, wday == 0 ? 7 : wday, 0, '0');
            break;
        case 'j':
            rt_sf_num(&o, tm->tm_yday + 1, 3, '0');
            break;
        case 'n':
            rt_sf_putc(&o, '\n');
            break;
        case 't':
            rt_sf_putc(&o, '\t');
            break;
        case '%':
            rt_sf_putc(&o, '%');
            break;
        default:
            rt_sf_putc(&o, '%');
            rt_sf_putc(&o, c);
            break;
        }
    }

    if (o.overflow) {
        dst[0] = '\0';
        return 0;
    }
    dst[o.used] = '\0';
    return o.used;
}

char *asctime(const struct tm *tm) {
    static char rt_asctime_buf[32];
    struct rt_sf o;
    int wday, mon;

    if (!tm)
        return NULL;
    wday = tm->tm_wday;
    if (wday < 0 || wday > 6)
        wday = (int)rt_floor_mod(wday, 7);
    mon = tm->tm_mon;
    if (mon < 0 || mon > 11)
        mon = (int)rt_floor_mod(mon, 12);

    o.dst = rt_asctime_buf;
    o.max = sizeof(rt_asctime_buf);
    o.used = 0;
    o.overflow = 0;

    /* ISO C 7.27.3.1: "Www Mmm dd hh:mm:ss yyyy\n" (26 characters). */
    rt_sf_puts(&o, rt_wday_abbr[wday]);
    rt_sf_putc(&o, ' ');
    rt_sf_puts(&o, rt_mon_abbr[mon]);
    rt_sf_putc(&o, ' ');
    rt_sf_num(&o, tm->tm_mday, 2, ' ');
    rt_sf_putc(&o, ' ');
    rt_sf_time(&o, tm);
    rt_sf_putc(&o, ' ');
    rt_sf_num(&o, (long long)tm->tm_year + 1900, 0, '0');
    rt_sf_putc(&o, '\n');

    if (o.overflow) {
        rt_asctime_buf[0] = '\0';
        return NULL;
    }
    rt_asctime_buf[o.used] = '\0';
    return rt_asctime_buf;
}

char *ctime(const time_t *timer) {
    return asctime(localtime(timer));
}
