// The switches of the proof of work that are for tests, as guards: each is off again when its guard
// goes out of scope, however that happens, so that the next test does not run with it.
#pragma once
#include <bmc/pow.h>

namespace fake {
// The searches keep their place and try no nonce.
struct HeldWork {
    HeldWork() {
        bmc::ProofOfWork::holdForTesting(true);
    }
    ~HeldWork() {
        bmc::ProofOfWork::holdForTesting(false);
    }
};
// Every search has its answer at once, and any nonce is taken.
struct EasyWork {
    EasyWork() {
        bmc::ProofOfWork::easyForTesting(true);
    }
    ~EasyWork() {
        bmc::ProofOfWork::easyForTesting(false);
    }
};
} // namespace fake
