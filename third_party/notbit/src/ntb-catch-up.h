#ifndef NTB_CATCH_UP_H
#define NTB_CATCH_UP_H
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* Whether the node has caught up with the network: whether what was there to be
 * had when it connected has come. A connection does not say that much: it only
 * says that somebody can be talked to, and right after a start nothing has been
 * read from anybody.
 *
 * So the node counts the outgoing peers that have told what they have, and how
 * much of what they named is still to come. It has caught up when three have
 * told, or two minutes after the first did, and either nothing is left or what
 * is left has not gone down for a minute, which is an object that nobody is
 * going to deliver. It stays so until the count starts again: what is new after
 * that comes by itself. Only outgoing peers count, with their lists and with
 * what they named: anybody can connect to the node.
 *
 * Shared pure policy; timestamps are monotonic microseconds. */

/* This many lists are enough. */
#define NTB_CATCH_UP_LISTS 3
/* How long lists are waited for: a peer that has sent none this long after it
 * was connected has nothing to tell, and this long after the first list no more
 * of them are waited for. */
#define NTB_CATCH_UP_PATIENCE_US (120 * UINT64_C(1000000))
/* What has not gone down for this long is not coming. */
#define NTB_CATCH_UP_STALL_US (60 * UINT64_C(1000000))

struct ntb_catch_up {
        unsigned lists;     /* outgoing peers that have told what they have */
        uint64_t first_us;  /* when the first of them had */
        int lowest;         /* the least that was left to download */
        uint64_t lowest_us; /* since when it has been that little */
        bool done;          /* caught up, until the count starts again */
};

/* A peer tells what it has with its first inv. One with nothing to tell sends
 * none at all, so silence says the same after a while. */
static inline bool
ntb_peer_told(uint64_t now, uint64_t connected_us, bool sent_inv)
{
        return sent_inv || (now >= connected_us &&
                            now - connected_us >= NTB_CATCH_UP_PATIENCE_US);
}

/* The count starts again: what it rested on is gone. */
static inline void
ntb_catch_up_reset(struct ntb_catch_up *c)
{
        memset(c, 0, sizeof *c);
}

/* One more outgoing peer has told what it has. */
static inline void
ntb_catch_up_list(struct ntb_catch_up *c, uint64_t now)
{
        if (c->lists == 0)
                c->first_us = now;
        /* Each of the first three lists starts the minute again: what it names
         * has only just begun to come. A later one does not, or peers that come
         * and go would put the end off for ever. */
        if (c->lists < NTB_CATCH_UP_LISTS)
                c->lowest = INT_MAX;
        c->lists++;
}

/* Looked at once a second. "left" is what the outgoing peers named that is
 * still to download, and what has come but is not in the store yet. Only
 * "nothing" and "less than before" are read from it. */
static inline void
ntb_catch_up_judge(struct ntb_catch_up *c, uint64_t now, int left)
{
        if (c->done || c->lists == 0)
                return;
        if (left < c->lowest) {
                c->lowest = left;
                c->lowest_us = now;
        }
        if ((c->lists >= NTB_CATCH_UP_LISTS ||
             now - c->first_us >= NTB_CATCH_UP_PATIENCE_US) &&
            (left <= 0 || now - c->lowest_us >= NTB_CATCH_UP_STALL_US))
                c->done = true;
}
#endif
