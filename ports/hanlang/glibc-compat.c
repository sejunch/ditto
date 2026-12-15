/*
 * For linking hanlang's bootstrap assembly with musl: that assembly was
 * compiled against glibc, whose headers send strtoll to its C23 name.
 * Only the first, throwaway hanc uses this; the hanc for Ditto is
 * compiled again with musl's headers and does not need it.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdlib.h>

long long __isoc23_strtoll(const char *s, char **end, int base)
{
    return strtoll(s, end, base);
}
