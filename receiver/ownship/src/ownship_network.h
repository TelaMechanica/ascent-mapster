#ifndef ASCENT_OWNSHIP_NETWORK_H
#define ASCENT_OWNSHIP_NETWORK_H
#include "ownship_fanout.h"
/* Discover live IPv4 multicast-capable interfaces and send once per address. */
int ownship_network_send(const void *, size_t, ownship_fanout_result *);
#endif
