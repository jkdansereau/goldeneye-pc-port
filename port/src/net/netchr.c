/* D1077 H8: co-op client guard-damage fences.
 *
 * This file also holds the R2 guard serializer (not yet written). */
#ifdef GE_ONLINE

#include <net/netchr.h>
#include <net/coopmode.h>
#include <net/netplay.h>

int netCoopClientNoChrDamage(void)
{
    return netCoopActive() && !netplayIsHost();
}

#endif /* GE_ONLINE */
