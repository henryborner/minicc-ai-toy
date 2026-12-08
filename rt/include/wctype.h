/* MiniOS MiniCC shared runtime - freestanding <wctype.h> (ISO C23 7.32).
 * 100% original MIT code.
 *
 * Wide-character classification and case mapping for the standard "C"
 * locale.  Only the portable ASCII range (0..127) is classified; every
 * code point above it is neither a letter nor a digit, and towlower() /
 * towupper() return it unchanged.
 */
#ifndef MINICC_RT_WCTYPE_H
#define MINICC_RT_WCTYPE_H

#ifdef __cplusplus
extern "C" {
#endif


#define __STDC_VERSION_WCTYPE_H__ 202311L

#ifndef __MINICC_WINT_T_DEFINED
#define __MINICC_WINT_T_DEFINED
typedef unsigned int wint_t;
#endif

#ifndef WEOF
#define WEOF ((wint_t)-1)
#endif

typedef unsigned int wctype_t;
typedef unsigned int wctrans_t;

int iswalnum(wint_t wc);
int iswalpha(wint_t wc);
int iswblank(wint_t wc);
int iswcntrl(wint_t wc);
int iswdigit(wint_t wc);
int iswgraph(wint_t wc);
int iswlower(wint_t wc);
int iswprint(wint_t wc);
int iswpunct(wint_t wc);
int iswspace(wint_t wc);
int iswupper(wint_t wc);
int iswxdigit(wint_t wc);

wctype_t wctype(const char *name);
int iswctype(wint_t wc, wctype_t desc);

wint_t towlower(wint_t wc);
wint_t towupper(wint_t wc);

wctrans_t wctrans(const char *name);
wint_t towctrans(wint_t wc, wctrans_t desc);

#ifdef __cplusplus
}
#endif

#endif /* MINICC_RT_WCTYPE_H */
