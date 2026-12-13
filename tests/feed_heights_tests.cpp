// The row index of the feed's virtual list (src/feed_heights.h): heights, where each row starts,
// which row holds a y, and the estimate that stands in for rows not measured yet. No Qt.
#include "feed_heights.h"
#include <algorithm>
#include <cstdio>
#include <random>
#include <vector>

static int failures = 0;
static void check(bool ok, const char *what, int line) {
    if (!ok) {
        ++failures;
        std::printf("FAIL line %d: %s\n", line, what);
    }
}
#define CHECK(cond) check((cond), #cond, __LINE__)

using bm::FeedHeights;

static void anEmptyIndexHasNoRows() {
    FeedHeights h;
    CHECK(h.empty() && h.count() == 0 && h.total() == 0);
    CHECK(h.indexAt(0) == -1 && h.indexAt(-5) == -1 && h.indexAt(500) == -1);
    CHECK(h.top(0) == 0);
    CHECK(h.estimate() == FeedHeights::kInitialEstimate);
}

static void rowsNotMeasuredTakeTheEstimate() {
    FeedHeights h;
    h.append(3);
    CHECK(h.count() == 3 && !h.measured(0) && h.height(0) == 150);
    CHECK(h.top(0) == 0 && h.top(1) == 150 && h.top(2) == 300 && h.top(3) == 450);
    CHECK(h.total() == 450);
    h.setHeight(1, 100);
    CHECK(h.measured(1) && !h.measured(0) && h.height(1) == 100);
    CHECK(h.top(1) == 150 && h.top(2) == 250 && h.total() == 400);
    // A row's own measure again, shorter: the rows below follow.
    h.setHeight(0, 40);
    CHECK(h.top(1) == 40 && h.top(2) == 140 && h.total() == 290);
}

static void aYIsHeldByTheRowThatCoversIt() {
    FeedHeights h;
    h.append(3);
    h.setHeight(1, 100); // rows: 150, 100, 150
    CHECK(h.indexAt(0) == 0 && h.indexAt(149) == 0);
    CHECK(h.indexAt(150) == 1 && h.indexAt(249) == 1);
    CHECK(h.indexAt(250) == 2 && h.indexAt(399) == 2);
    CHECK(h.indexAt(400) == 2 && h.indexAt(100000) == 2); // past the end: the last row
    CHECK(h.indexAt(-5) == 0);                            // before the start: the first
}

static void rowsComeAndGoAtEitherEnd() {
    FeedHeights h;
    h.append(3);
    h.setHeight(1, 100);
    h.prepend(2); // new rows on top, the measured one is now the fourth
    CHECK(h.count() == 5 && !h.measured(0) && !h.measured(1) && !h.measured(2));
    CHECK(h.measured(3) && h.height(3) == 100);
    CHECK(h.top(3) == 450 && h.top(4) == 550 && h.total() == 700);
    h.removeAt(3);
    CHECK(h.count() == 4 && h.total() == 600 && !h.measured(3));
    h.removeAt(0);
    h.removeAt(0);
    h.removeAt(0);
    h.removeAt(0);
    CHECK(h.empty() && h.total() == 0 && h.indexAt(0) == -1);
    h.append(2);
    CHECK(h.total() == 300);
}

static void theEstimateIsTheMeanOfWhatWasMeasured() {
    FeedHeights h;
    h.append(40);
    for (int i = 0; i < 7; ++i)
        h.setHeight(i, 100);
    CHECK(h.estimate() == 150); // too few to say
    h.setHeight(7, 100);
    CHECK(h.estimate() == 100); // the eighth: the mean
    CHECK(h.height(20) == 100 && h.top(10) == 8 * 100 + 2 * 100);
    for (int i = 8; i < 23; ++i)
        h.setHeight(i, 200);
    CHECK(h.estimate() == 100); // fifteen more do not move it
    h.setHeight(23, 200);
    CHECK(h.estimate() == 167); // the sixteenth does: (8*100 + 16*200) / 24, rounded
    CHECK(h.height(30) == 167);
    // A row measured again does not count twice.
    h.setHeight(0, 300);
    CHECK(h.estimate() == 167);
}

static void aWidthChangeForgetsHeightsAndKeepsTheEstimate() {
    FeedHeights h;
    h.append(30);
    for (int i = 0; i < 24; ++i)
        h.setHeight(i, i < 8 ? 100 : 200);
    CHECK(h.estimate() == 167);
    h.forgetMeasured();
    CHECK(h.count() == 30 && !h.measured(0) && !h.measured(23));
    CHECK(h.estimate() == 167 && h.top(3) == 3 * 167 && h.total() == 30 * 167);
    // Measuring starts over: eight rows, then the mean of the new width.
    for (int i = 0; i < 8; ++i)
        h.setHeight(i, 300);
    CHECK(h.estimate() == 300);
}

static void clearStartsFromScratch() {
    FeedHeights h;
    h.append(20);
    for (int i = 0; i < 20; ++i)
        h.setHeight(i, 400);
    CHECK(h.estimate() == 400);
    h.clear();
    CHECK(h.empty() && h.total() == 0 && h.estimate() == FeedHeights::kInitialEstimate);
}

// A head: room above the first row, for what the list shows before its rows (the box to write a
// post). Rows start under it, and a y in it is held by the first row.
static void aHeadSitsAboveTheRows() {
    FeedHeights h;
    CHECK(h.head() == 0);
    h.setHead(60);
    CHECK(h.head() == 60 && h.empty() && h.count() == 0);
    CHECK(h.total() == 60 && h.top(0) == 60);
    CHECK(h.indexAt(0) == -1 && h.indexAt(500) == -1); // no rows: no row holds anything
    h.append(3);
    h.setHeight(1, 100); // rows: 150, 100, 150
    CHECK(h.top(0) == 60 && h.top(1) == 210 && h.top(2) == 310 && h.top(3) == 460);
    CHECK(h.total() == 460);
    CHECK(h.indexAt(0) == 0 && h.indexAt(59) == 0 && h.indexAt(60) == 0); // the head: the first row
    CHECK(h.indexAt(209) == 0 && h.indexAt(210) == 1 && h.indexAt(309) == 1);
    CHECK(h.indexAt(310) == 2 && h.indexAt(459) == 2 && h.indexAt(100000) == 2);
    CHECK(h.indexAt(-5) == 0);
    // A taller or a shorter head moves every row; their heights stay.
    h.setHead(200);
    CHECK(h.top(0) == 200 && h.top(1) == 350 && h.top(3) == 600 && h.total() == 600);
    CHECK(h.measured(1) && h.height(1) == 100 && h.height(0) == 150);
    CHECK(h.indexAt(199) == 0 && h.indexAt(349) == 0 && h.indexAt(350) == 1);
    h.setHead(0);
    CHECK(h.top(0) == 0 && h.top(1) == 150 && h.total() == 400 && h.indexAt(150) == 1);
    h.setHead(-7); // no negative head
    CHECK(h.head() == 0 && h.total() == 400);
}

static void theHeadStaysWhateverHappensToTheRows() {
    FeedHeights h;
    h.setHead(40);
    h.append(3);
    h.setHeight(1, 100);
    h.prepend(2); // rows: 150, 150, 150, 100, 150
    CHECK(h.head() == 40 && h.top(0) == 40 && h.top(3) == 490 && h.total() == 740);
    h.removeAt(3);
    CHECK(h.head() == 40 && h.total() == 640 && h.indexAt(39) == 0);
    h.forgetMeasured();
    CHECK(h.head() == 40 && h.top(1) == 40 + 150);
    h.clear(); // rows and estimate start over, the head is not a row's
    CHECK(h.empty() && h.head() == 40 && h.total() == 40 && h.top(0) == 40);
    CHECK(h.estimate() == FeedHeights::kInitialEstimate);
    h.append(1);
    CHECK(h.top(0) == 40 && h.total() == 190 && h.indexAt(10) == 0);
    for (int i = 0; i < 20; ++i)
        h.removeAt(0);
    CHECK(h.empty() && h.head() == 40 && h.total() == 40);
}

// What the index must say about `model` (0: not measured), found by a plain scan: every height,
// the total, where rows start and which row holds a y. `queries` rows and ys are tried, or every
// row when it is 0.
static void agrees(const FeedHeights &h, const std::vector<int> &model, std::mt19937 &random,
                   int queries, const char *when) {
    const auto below = [&](int n) { return int(random() % unsigned(n)); };
    const int estimate = h.estimate();
    const int head = h.head();
    bool same = h.count() == int(model.size());
    long long top = head;
    std::vector<long long> tops{head};
    for (int i = 0; i < int(model.size()) && same; ++i) {
        same = h.measured(i) == (model[size_t(i)] > 0) &&
               h.height(i) == (model[size_t(i)] > 0 ? model[size_t(i)] : estimate);
        top += model[size_t(i)] > 0 ? model[size_t(i)] : estimate;
        tops.push_back(top);
    }
    check(same, when, __LINE__);
    if (!same)
        return;
    check(h.total() == top, "the total is the sum of the heights", __LINE__);
    const int rows = int(model.size());
    for (int k = 0; k < (queries ? queries : rows) && rows > 0; ++k) {
        const int row = queries ? below(rows) : k;
        check(h.top(row) == tops[size_t(row)], "a row starts where the rows above end", __LINE__);
        const int y = queries ? below(int(top)) : int(std::min<long long>(top - 1, k * 7));
        const int at = h.indexAt(y);
        if (y < head)
            check(at == 0, "a y in the head is the first row's", __LINE__);
        else
            check(at >= 0 && h.top(at) <= y && y < h.top(at + 1),
                  "indexAt gives the row that covers the y", __LINE__);
    }
}

// One random change to the index and to the plain model of it.
static void changeAtRandom(FeedHeights &h, std::vector<int> &model, std::mt19937 &random) {
    const auto below = [&](int n) { return int(random() % unsigned(n)); };
    const int kind = below(100);
    if (kind < 60 && !model.empty()) {
        const int row = below(int(model.size())), height = 1 + below(400);
        h.setHeight(row, height);
        model[size_t(row)] = height;
    } else if (kind < 75 && !model.empty()) {
        const int row = below(int(model.size()));
        h.removeAt(row);
        model.erase(model.begin() + row);
    } else if (kind < 90) {
        const int n = 1 + below(3);
        h.prepend(n);
        model.insert(model.begin(), size_t(n), 0);
    } else {
        const int n = 1 + below(5);
        h.append(n);
        model.insert(model.end(), size_t(n), 0);
    }
}

// A long run of random changes to a big list, looked at now and then.
static void aBigListFollowsAPlainScanThroughRandomChanges() {
    std::mt19937 random(20261211);
    FeedHeights h;
    h.append(100000);
    std::vector<int> model(100000, 0);
    agrees(h, model, random, 400, "at the start");
    for (int step = 1; step <= 3000; ++step) {
        changeAtRandom(h, model, random);
        if (step % 600 == 0)
            agrees(h, model, random, 400, "after a run of changes");
    }
    h.forgetMeasured();
    std::fill(model.begin(), model.end(), 0);
    agrees(h, model, random, 400, "after forgetting");
}

// A small list looked at after every single change, which is what a view that asks for a row's
// place after each measure does: an offset that was read must not go stale.
static void aSmallListFollowsAPlainScanAfterEveryChange() {
    std::mt19937 random(7);
    FeedHeights h;
    h.append(40);
    std::vector<int> model(40, 0);
    for (int step = 1; step <= 4000; ++step) {
        changeAtRandom(h, model, random);
        agrees(h, model, random, 0, "after one change");
    }
}

// The same with a head that changes now and then, looked at after every change.
static void aListWithAHeadFollowsAPlainScanAfterEveryChange() {
    std::mt19937 random(11);
    FeedHeights h;
    h.setHead(57);
    h.append(40);
    std::vector<int> model(40, 0);
    for (int step = 1; step <= 3000; ++step) {
        if (random() % 10 == 0)
            h.setHead(int(random() % 400));
        else
            changeAtRandom(h, model, random);
        agrees(h, model, random, 0, "after one change, with a head");
    }
    h.forgetMeasured();
    std::fill(model.begin(), model.end(), 0);
    agrees(h, model, random, 0, "after forgetting, with a head");
}

int main() {
    anEmptyIndexHasNoRows();
    rowsNotMeasuredTakeTheEstimate();
    aYIsHeldByTheRowThatCoversIt();
    rowsComeAndGoAtEitherEnd();
    theEstimateIsTheMeanOfWhatWasMeasured();
    aWidthChangeForgetsHeightsAndKeepsTheEstimate();
    clearStartsFromScratch();
    aBigListFollowsAPlainScanThroughRandomChanges();
    aSmallListFollowsAPlainScanAfterEveryChange();
    aHeadSitsAboveTheRows();
    theHeadStaysWhateverHappensToTheRows();
    aListWithAHeadFollowsAPlainScanAfterEveryChange();
    std::printf(failures ? "%d failed\n" : "all passed\n", failures);
    return failures ? 1 : 0;
}
