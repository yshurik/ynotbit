#ifndef NTB_CATCH_UP_H
#define NTB_CATCH_UP_H
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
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
 * Shared pure policy; timestamps are monotonic microseconds, and what a clock
 * shows is in seconds since 1970. */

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

/* What a group signs has a time, and a state made by a clock far ahead is taken
 * by nobody and stops the group until that time has come. Only the others can
 * tell which of two clocks is wrong, so the node does not say that it has caught
 * up while its own is far from theirs. Theirs are the times in the versions of
 * the outgoing peers that have told what they have, as for the rest. What was
 * counted stays for when the clock is right again. */

/* Further apart than this, either way, and this clock is wrong. Not an hour: a
 * computer whose time zone is wrong is most often out by just that, and would be
 * right and wrong in turn. The programs of a group allow three hours. */
#define NTB_CLOCK_WRONG_SECONDS 5400
/* A peer can send any number as its time. From 0 to this no sum or difference
 * with it can overflow. */
#define NTB_PEER_TIME_MAX (INT64_C(1) << 40)

/* What the clock of a peer would show when the monotonic clock is at 0, from the
 * time in its version. Kept like that, a clock that is set back while the node
 * runs shows at once. One set forward by more than a minute looks like a sleep:
 * all connections are made anew, and the new ones tell. */
static inline int64_t
ntb_peer_clock(int64_t timestamp, uint64_t now_us)
{
        if (timestamp < 0)
                timestamp = 0;
        else if (timestamp > NTB_PEER_TIME_MAX)
                timestamp = NTB_PEER_TIME_MAX;
        return timestamp - (int64_t) (now_us / 1000000);
}

static inline int
ntb_compare_clocks(const void *a, const void *b)
{
        const int64_t x = *(const int64_t *) a, y = *(const int64_t *) b;

        return (x > y) - (x < y);
}

/* How far this computer's clock is ahead of those of n peers, in seconds
 * (negative: behind), 0 of none. May change their order.
 *
 * It is the one in the middle. Of an even number it is, of the two in the
 * middle, the one nearer to 0, and 0 when they lie on both sides of it. So one
 * peer that is wrong, or lies, cannot make a right clock look wrong while
 * another one says that it is right. */
static inline int64_t
ntb_clock_off(int64_t *clocks, unsigned n, uint64_t now_us, int64_t wall_now)
{
        const int64_t here = wall_now - (int64_t) (now_us / 1000000);
        int64_t least, most;

        if (n == 0)
                return 0;
        qsort(clocks, n, sizeof *clocks, ntb_compare_clocks);
        /* The two in the middle, which of an odd number are one and the same.
         * This clock is least ahead of the later of the two. */
        least = here - clocks[n / 2];
        most = here - clocks[(n - 1) / 2];
        if (least > 0)
                return least;
        return most < 0 ? most : 0;
}

/* Whether that is more than an hour and a half, either way. */
static inline bool
ntb_clock_wrong(int64_t off)
{
        return off > NTB_CLOCK_WRONG_SECONDS ||
               off < -NTB_CLOCK_WRONG_SECONDS;
}
#endif
