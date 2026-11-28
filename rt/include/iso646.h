/* MiniOS MiniCC shared runtime - freestanding <iso646.h> (ISO C23 7.9).
 * 100% original MIT code.
 *
 * N3220 7.9: alternative spellings for the ISO C operators.  This header is
 * part of the freestanding subset, so it is always present.
 */
#ifndef MINICC_RT_ISO646_H
#define MINICC_RT_ISO646_H

#define __STDC_VERSION_ISO646_H__ 202311L

#define and    &&
#define and_eq &=
#define bitand &
#define bitor  |
#define compl  ~
#define not    !
#define not_eq !=
#define or     ||
#define or_eq  |=
#define xor    ^
#define xor_eq ^=

#endif /* MINICC_RT_ISO646_H */
