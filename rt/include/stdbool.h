/* MiniOS MiniCC shared runtime - freestanding <stdbool.h>
 * 100% original MIT code.
 */
#ifndef MINICC_RT_STDBOOL_H
#define MINICC_RT_STDBOOL_H

#ifndef __cplusplus
#ifndef __MINICC__
#define bool _Bool
#define true 1
#define false 0
#endif
#endif

#define __bool_true_false_are_defined 1

#endif /* MINICC_RT_STDBOOL_H */
