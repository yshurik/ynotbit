#include <stdio.h>
#include "ntb-catch-up.h"
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); return 1; } } while (0)
/* Seconds as the microseconds the judgement is made in. */
#define S(n) ((uint64_t) (n) * UINT64_C(1000000))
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
    return 0;
}
