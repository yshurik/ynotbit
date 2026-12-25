#ifndef NTB_PEER_STATS_H
#define NTB_PEER_STATS_H
#include <stdbool.h>
#include <stdint.h>
struct ntb_network_peer_stats {
        unsigned established_outgoing, pending_outgoing, established_incoming;
        unsigned known_addresses, eligible_addresses;
        uint64_t attempts, setup_timeouts, rejections;
        /* Outgoing peers that have told what they have, and whether the node
         * has caught up with the network (ntb-catch-up.h). */
        unsigned lists;
        bool caught_up;
        /* How far this computer's clock is ahead of theirs, in seconds
         * (negative: behind), as of the last time some of them had told: 0
         * before. While it is wrong the node has not caught up. */
        int64_t clock_off;
};
/* One connected peer, for the list the app shows. The strings are the network's own,
 * good until its next tick. */
struct ntb_network_peer_info {
        const char *address;    /* IP:port, or name:port of a bootstrap host */
        const char *user_agent; /* from its version, printable ASCII */
        bool outgoing, tls;
        uint64_t connected_seconds;
        uint64_t objects;       /* objects it has sent us */
};
#endif
