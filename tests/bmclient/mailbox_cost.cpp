// Makes mailboxes cheap for all tests of this program, before the first of them runs. It does not
// stand in main.cpp, which programs that know nothing of mailboxes share.
#include "mailbox_cost.h"

namespace {
struct Cheap {
    Cheap() {
        fake::cheapMailboxes();
    }
} cheap;
} // namespace
