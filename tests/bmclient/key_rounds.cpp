// Turns the rounds of the keys down for all tests of this program, before the first of them runs.
// It does not stand in main.cpp, which programs that know nothing of mailboxes share.
#include "key_rounds.h"

namespace {
struct FewRounds {
    FewRounds() {
        fake::setKeyRounds(fake::kFewRounds);
    }
} fewRounds;
} // namespace
