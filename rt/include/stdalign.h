/* MiniOS C11 <stdalign.h> - 100% original MIT code.
 *
 * C11 7.15: the alignas / alignof convenience macros expand to the
 * `_Alignas` alignment specifier and the `_Alignof` operator, which the
 * MiniCC frontend implements directly (M8b).
 */
#ifndef MINICC_RT_STDALIGN_H
#define MINICC_RT_STDALIGN_H

#ifndef __MINICC__
#define alignas _Alignas
#define alignof _Alignof
#endif

#define __alignas_is_defined 1
#define __alignof_is_defined 1

#endif /* MINICC_RT_STDALIGN_H */
