/* MiniOS MiniCC shared runtime - freestanding <locale.h> (ISO C23 7.11).
 * 100% original MIT code.
 *
 * MiniOS ships exactly one locale: the standard "C" locale.  setlocale()
 * accepts NULL (query), "C" and "" (the native environment, which is also
 * "C") and rejects every other name; localeconv() describes the static "C"
 * monetary/numeric formatting rules from N3220 7.11.2.1.
 */
#ifndef MINICC_RT_LOCALE_H
#define MINICC_RT_LOCALE_H

#ifdef __cplusplus
extern "C" {
#endif


#define __STDC_VERSION_LOCALE_H__ 202311L

#ifndef NULL
#ifdef __cplusplus
#define NULL 0 /* C++: void* does not convert to T* implicitly */
#else
#define NULL ((void *)0)
#endif
#endif

#define LC_ALL      0
#define LC_COLLATE  1
#define LC_CTYPE    2
#define LC_MONETARY 3
#define LC_NUMERIC  4
#define LC_TIME     5

struct lconv {
    char *decimal_point;
    char *thousands_sep;
    char *grouping;
    char *mon_decimal_point;
    char *mon_thousands_sep;
    char *mon_grouping;
    char *positive_sign;
    char *negative_sign;
    char *currency_symbol;
    char frac_digits;
    char p_cs_precedes;
    char n_cs_precedes;
    char p_sep_by_space;
    char n_sep_by_space;
    char p_sign_posn;
    char n_sign_posn;
    char *int_curr_symbol;
    char int_frac_digits;
    char int_p_cs_precedes;
    char int_n_cs_precedes;
    char int_p_sep_by_space;
    char int_n_sep_by_space;
    char int_p_sign_posn;
    char int_n_sign_posn;
};

char *setlocale(int category, const char *locale);
struct lconv *localeconv(void);

#ifdef __cplusplus
}
#endif

#endif /* MINICC_RT_LOCALE_H */
