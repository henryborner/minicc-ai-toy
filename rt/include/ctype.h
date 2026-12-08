/* MiniOS MiniCC shared runtime - freestanding <ctype.h>
 * 100% original MIT code.
 */
#ifndef MINICC_RT_CTYPE_H
#define MINICC_RT_CTYPE_H

#ifdef __cplusplus
extern "C" {
#endif


int isspace(int c);
int isblank(int c);
int isdigit(int c);
int isalpha(int c);
int isalnum(int c);
int isxdigit(int c);
int isupper(int c);
int islower(int c);
int isprint(int c);
int isgraph(int c);
int ispunct(int c);
int iscntrl(int c);
int toupper(int c);
int tolower(int c);

#ifdef __cplusplus
}
#endif

#endif /* MINICC_RT_CTYPE_H */
