/* D1077 H8: co-op client guard-damage fences.
 *
 * This header (and netchr.c) also holds the R2 guard serializer
 * (not yet written). */
#ifndef PORT_NET_NETCHR_H
#define PORT_NET_NETCHR_H

#ifdef GE_ONLINE

int netCoopClientNoChrDamage(void); /* D1077 H8: 1 on a live co-op client */

#endif /* GE_ONLINE */
#endif /* PORT_NET_NETCHR_H */
