#ifndef NTB_CATCH_UP_H
#define NTB_CATCH_UP_H
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* Whether the node has caught up with the network: whether what was there to be
 * had when it connected has come. A connection does not say that much: it only
 * says that somebody can be talked to, and right after a start nothing has been
 * read from anybody.
 *
 * So the node counts the outgoing peers that have told what they have. When
 * three have, or two minutes after the first did, it writes down what they have
 * named that is not here. It has caught up when all of that has come, or what
 * is left of it has not gone down for two minutes, which is an object that
 * nobody is going to deliver. It stays so until the count starts again. Nothing
 * is added to what was written down: what is named later is new and comes by
 * itself, and it cannot put the end off. Only outgoing peers count, with their
 * lists and with what they named: anybody can connect to the node.
 *
 * Shared pure policy; timestamps are monotonic microseconds. */

/* This many lists are enough; a peer that is dialled again counts again. */
#define NTB_CATCH_UP_LISTS 3
/* How long lists are waited for: a peer that has sent none this long after it
 * was connected has nothing to tell, and this long after the first list no more
 * of them are waited for. */
#define NTB_CATCH_UP_PATIENCE_US (120 * UINT64_C(1000000))
/* What has not gone down for this long is not coming. A minute is too short: a
 * peer that does not answer is given 45 seconds before another one is asked. */
#define NTB_CATCH_UP_STALL_US (120 * UINT64_C(1000000))

struct ntb_catch_up {
        unsigned lists;     /* outgoing peers that have told what they have */
        uint64_t first_us;  /* when the first of them had */
        bool counting;      /* enough have: what is missing is written down */
        int lowest;         /* the least that was missing of it */
        uint64_t lowest_us; /* since when it has been that little */
        bool done;          /* caught up, until the count starts again */
};

/* A peer has told what it has with its first inv that is not a full piece of a
 * longer list: one that ends with a full piece counts with the peer's next inv.
 * A peer with nothing to tell sends none at all, so silence says the same after
 * a while. */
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

/* Whether enough peers have told for the node to know what to wait for. */
static inline bool
ntb_catch_up_enough(const struct ntb_catch_up *c, uint64_t now)
{
        return c->lists >= NTB_CATCH_UP_LISTS ||
               (c->lists > 0 && now - c->first_us >= NTB_CATCH_UP_PATIENCE_US);
}

/* One more outgoing peer has told what it has. */
static inline void
ntb_catch_up_list(struct ntb_catch_up *c, uint64_t now)
{
        if (c->lists == 0)
                c->first_us = now;
        c->lists++;
}

/* Looked at once a second. Before enough have told there is nothing to judge.
 * "left" is what is still missing of what was written down, and what has come
 * but is not in the store yet. Only "nothing" and "less than before" are read
 * from it. */
static inline void
ntb_catch_up_judge(struct ntb_catch_up *c, uint64_t now, int left)
{
        if (c->done || !ntb_catch_up_enough(c, now))
                return;
        if (!c->counting || left < c->lowest) {
                c->counting = true;
                c->lowest = left;
                c->lowest_us = now;
        }
        if (left <= 0 || now - c->lowest_us >= NTB_CATCH_UP_STALL_US)
                c->done = true;
}
#endif
