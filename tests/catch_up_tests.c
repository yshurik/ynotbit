#include <stdio.h>
#include "ntb-catch-up.h"
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); return 1; } } while (0)
/* Seconds as the microseconds the judgement is made in. */
#define S(n) ((uint64_t) (n) * UINT64_C(1000000))
/* The monotonic clock and this computer's own, when the peers tell their times. */
#define NOW S(1000)
#define WALL INT64_C(1800000000)
#define MOST (INT64_C(1) << 40)
/* What the node makes of peers from whose clocks this one is ahead by these many seconds, in
 * this order. */
static int64_t off_of(const int64_t *ahead, unsigned n) {
    int64_t clocks[4];
    unsigned i;
    for (i = 0; i < n; i++)
        clocks[i] = ntb_peer_clock(WALL - ahead[i], NOW);
    return ntb_clock_off(clocks, n, NOW, WALL);
}
#define OFF(...) off_of((const int64_t[]) {__VA_ARGS__}, \
                        sizeof((const int64_t[]) {__VA_ARGS__}) / sizeof(int64_t))
int main(void) {
    const uint64_t t = S(1000);
    struct ntb_catch_up c = {0};
    int i;

    /* A peer has told what it has when its list has come, or by sending none for two minutes. */
    CHECK(!ntb_peer_told(t, t, false));
    CHECK(ntb_peer_told(t, t, true));
    CHECK(!ntb_peer_told(t + S(119), t, false));
    CHECK(ntb_peer_told(t + S(120), t, false));

    /* Without a list the node does not know what to wait for, however long that lasts. */
    ntb_catch_up_judge(&c, t, 0);
    ntb_catch_up_judge(&c, t + S(600), 0);
    CHECK(!ntb_catch_up_enough(&c, t + S(600)) && !c.counting && !c.done);

    /* Three lists and nothing left: at once. Two are not enough. */
    ntb_catch_up_list(&c, t);
    ntb_catch_up_list(&c, t);
    ntb_catch_up_judge(&c, t, 0);
    CHECK(!c.done && c.lists == 2);
    ntb_catch_up_list(&c, t);
    ntb_catch_up_judge(&c, t, 0);
    CHECK(c.done && c.lists == 3);
    /* It stays so: what is new from now on comes by itself. */
    ntb_catch_up_judge(&c, t + S(1), 500);
    CHECK(c.done);
    /* Until the count starts again. */
    ntb_catch_up_reset(&c);
    CHECK(!c.done && !c.counting && c.lists == 0);

    /* One list: enough two minutes after that list, not after the start. */
    ntb_catch_up_judge(&c, t, 0);
    ntb_catch_up_list(&c, t + S(100));
    CHECK(!ntb_catch_up_enough(&c, t + S(219)));
    ntb_catch_up_judge(&c, t + S(219), 0);
    CHECK(!c.done);
    CHECK(ntb_catch_up_enough(&c, t + S(220)));
    ntb_catch_up_judge(&c, t + S(220), 0);
    CHECK(c.done);

    /* What was written down has to come first, as long as it comes. */
    ntb_catch_up_reset(&c);
    for (i = 0; i < 3; i++)
        ntb_catch_up_list(&c, t);
    for (i = 0; i < 300; i++) {
        ntb_catch_up_judge(&c, t + S(i), 500 - i);
        CHECK(!c.done);
    }
    ntb_catch_up_judge(&c, t + S(418), 201);
    CHECK(!c.done);
    ntb_catch_up_judge(&c, t + S(419), 201);
    CHECK(c.done);

    /* What is not in the store yet comes and goes, and does not hide that the rest
     * cannot be had. */
    ntb_catch_up_reset(&c);
    for (i = 0; i < 3; i++)
        ntb_catch_up_list(&c, t);
    for (i = 0; i < 120; i++) {
        ntb_catch_up_judge(&c, t + S(i), 3 + i % 2);
        CHECK(!c.done);
    }
    ntb_catch_up_judge(&c, t + S(120), 4);
    CHECK(c.done);

    /* The two minutes start when enough have told, not with the first list. */
    ntb_catch_up_reset(&c);
    ntb_catch_up_list(&c, t);
    ntb_catch_up_list(&c, t);
    ntb_catch_up_judge(&c, t + S(50), 300);
    CHECK(!c.counting);
    ntb_catch_up_list(&c, t + S(100));
    ntb_catch_up_judge(&c, t + S(100), 300);
    CHECK(c.counting && !c.done);
    ntb_catch_up_judge(&c, t + S(219), 300);
    CHECK(!c.done);
    ntb_catch_up_judge(&c, t + S(220), 300);
    CHECK(c.done);

    /* A later list changes nothing: what it names was not written down. */
    ntb_catch_up_reset(&c);
    for (i = 0; i < 3; i++)
        ntb_catch_up_list(&c, t);
    ntb_catch_up_judge(&c, t, 5);
    ntb_catch_up_list(&c, t + S(50));
    ntb_catch_up_judge(&c, t + S(119), 5);
    CHECK(!c.done && c.lists == 4);
    ntb_catch_up_judge(&c, t + S(120), 5);
    CHECK(c.done);

    /* How far this clock is ahead of the others: the one in the middle, and nothing when
     * nobody has told. */
    CHECK(off_of(NULL, 0) == 0);
    CHECK(OFF(100) == 100 && OFF(-100) == -100);
    /* Of two on one side, the one nearer to 0, whichever comes first. */
    CHECK(OFF(100, 300) == 100 && OFF(300, 100) == 100);
    CHECK(OFF(-100, -300) == -100 && OFF(-300, -100) == -100);
    /* On both sides of 0: 0. */
    CHECK(OFF(-100, 300) == 0 && OFF(300, -100) == 0);
    /* So one of two cannot say that this clock is wrong. */
    CHECK(OFF(0, 7200) == 0 && OFF(7200, 0) == 0);
    CHECK(OFF(0, -7200) == 0 && OFF(-7200, 0) == 0);
    CHECK(OFF(3, 7200) == 3 && OFF(-7200, -3) == -3);
    /* Three: the middle one, whatever the order. */
    CHECK(OFF(10, 500, 7200) == 500 && OFF(7200, 10, 500) == 500);
    CHECK(OFF(-10, -7200, -500) == -500);
    CHECK(OFF(-10, 7200, 500) == 500);
    CHECK(OFF(0, 7200, 0) == 0 && OFF(-7200, 0, 0) == 0);
    /* Four: by the two in the middle. */
    CHECK(OFF(7200, 1, 7000, 2) == 2);
    CHECK(OFF(-2, -7200, -1, -7000) == -2);
    CHECK(OFF(5, -7200, 7200, -5) == 0);

    /* More than an hour and a half is wrong, either way. A time zone that is one hour out is
     * not. */
    CHECK(!ntb_clock_wrong(0));
    CHECK(!ntb_clock_wrong(3601) && !ntb_clock_wrong(-3601));
    CHECK(!ntb_clock_wrong(5400) && ntb_clock_wrong(5401));
    CHECK(!ntb_clock_wrong(-5400) && ntb_clock_wrong(-5401));
    CHECK(!ntb_clock_wrong(OFF(5400)) && ntb_clock_wrong(OFF(5401)));
    CHECK(!ntb_clock_wrong(OFF(-5400)) && ntb_clock_wrong(OFF(-5401)));

    /* A peer's clock is kept against the monotonic one, so a clock that is set back shows at
     * once: ten minutes on it is as far from theirs as it was, and set two hours back it is two
     * hours behind. One set forward by more than a minute looks like a sleep, and all
     * connections are made anew. */
    {
        int64_t clocks[3];
        for (i = 0; i < 3; i++)
            clocks[i] = ntb_peer_clock(WALL, NOW);
        CHECK(ntb_clock_off(clocks, 3, NOW + S(600), WALL + 600) == 0);
        CHECK(ntb_clock_off(clocks, 3, NOW + S(600), WALL + 600 - 7200) == -7200);
    }

    /* A peer can send any number: below 0 it counts as 0, above 2^40 as 2^40. */
    CHECK(ntb_peer_clock(0, NOW) == -1000);
    CHECK(ntb_peer_clock(-1, NOW) == -1000);
    CHECK(ntb_peer_clock(INT64_MIN, NOW) == -1000);
    CHECK(ntb_peer_clock(MOST - 1, NOW) == MOST - 1001);
    CHECK(ntb_peer_clock(MOST, NOW) == MOST - 1000);
    CHECK(ntb_peer_clock(MOST + 1, NOW) == MOST - 1000);
    CHECK(ntb_peer_clock(INT64_MAX, NOW) == MOST - 1000);
    {
        int64_t clocks[2];
        clocks[0] = ntb_peer_clock(-1, NOW);
        CHECK(ntb_clock_off(clocks, 1, NOW, WALL) == WALL);
        clocks[0] = ntb_peer_clock(INT64_MAX, NOW);
        CHECK(ntb_clock_off(clocks, 1, NOW, WALL) == WALL - MOST);
        clocks[1] = ntb_peer_clock(-1, NOW);
        CHECK(ntb_clock_off(clocks, 2, NOW, WALL) == 0);
    }
    return 0;
}
