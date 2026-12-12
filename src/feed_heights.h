#pragma once
// The row index of the Subscriptions feed's virtual list: one row for every post that has been
// read from the mailbox, however many cards exist. It knows how tall each row is, where each
// starts and which row holds a y, so the view can place the few cards that are on screen and size
// the scroll bar for all of them. A head, a height above the first row, holds what comes before
// the rows (the Feed's box to write a post).
//
// A row's height is known only once its card has been laid out. Until then it counts as the
// estimate, the mean of the rows measured so far, so the scroll bar is about right from the start
// and is corrected as rows are met. Offsets are kept as prefix sums, rebuilt lazily from the first
// row that changed; a row's place is found by binary search.
#include <algorithm>
#include <vector>

namespace bm {
class FeedHeights {
  public:
    // What an unmeasured row counts as, until enough rows have been measured to say.
    static constexpr int kInitialEstimate = 150;

    // Room above the first row, for what the list shows before its rows (the box to write a
    // post). The rows start under it: top() and total() count it, and a y inside it is the first
    // row's. It is not a row's: clear() leaves it, and removing every row does too.
    void setHead(int head) {
        head_ = std::max(0, head);
    }
    int head() const {
        return head_;
    }

    int count() const {
        return int(heights_.size());
    }
    bool empty() const {
        return heights_.empty();
    }
    // No rows, and the estimate starts over.
    void clear() {
        heights_.clear();
        tops_.assign(1, 0);
        valid_ = 0;
        measuredCount_ = 0;
        measuredSum_ = 0;
        estimate_ = kInitialEstimate;
    }
    // `n` rows below the last, not measured.
    void append(int n) {
        if (n <= 0)
            return;
        heights_.insert(heights_.end(), size_t(n), 0);
        tops_.resize(heights_.size() + 1);
    }
    // `n` rows above the first, not measured: every offset moves.
    void prepend(int n) {
        if (n <= 0)
            return;
        heights_.insert(heights_.begin(), size_t(n), 0);
        tops_.resize(heights_.size() + 1);
        valid_ = 0;
    }
    void removeAt(int row) {
        if (row < 0 || row >= count())
            return;
        if (const int h = heights_[size_t(row)]; h > 0) {
            --measuredCount_;
            measuredSum_ -= h;
        }
        heights_.erase(heights_.begin() + row);
        tops_.resize(heights_.size() + 1);
        valid_ = std::min(valid_, row);
    }
    // The row's card was laid out and is `h` pixels high, the gap to the next card included.
    void setHeight(int row, int h) {
        if (row < 0 || row >= count())
            return;
        h = std::max(1, h);
        int &slot = heights_[size_t(row)];
        if (slot == h)
            return;
        const bool first = slot == 0;
        if (first)
            ++measuredCount_;
        measuredSum_ += h - slot;
        slot = h;
        valid_ = std::min(valid_, row);
        // The estimate follows the first eight rows measured, then every sixteen more: often
        // enough to be near, seldom enough that the rows below do not shift at every card.
        if (first && (measuredCount_ == 8 || (measuredCount_ > 8 && (measuredCount_ - 8) % 16 == 0))) {
            const int mean = int((measuredSum_ + measuredCount_ / 2) / measuredCount_);
            if (mean != estimate_) {
                estimate_ = std::max(1, mean);
                valid_ = 0; // every row that is not measured has a new height
            }
        }
    }
    bool measured(int row) const {
        return row >= 0 && row < count() && heights_[size_t(row)] > 0;
    }
    // The height of the row: measured, or the estimate.
    int height(int row) const {
        return heights_[size_t(row)] > 0 ? heights_[size_t(row)] : estimate_;
    }
    // Where the row starts. `row` may be count(): the end of the last. With no rows it is the
    // head's end.
    int top(int row) const {
        rebuild();
        return tops_[size_t(row)] + head_;
    }
    int total() const {
        return top(count());
    }
    // The row that holds the y (0 is the top of the list: the head's, then the first row's). Before
    // the first row, the head included, it is the first row, past the end the last; -1 when there
    // are no rows.
    int indexAt(int y) const {
        if (heights_.empty())
            return -1;
        rebuild();
        const auto end = tops_.begin() + count() + 1;
        const auto after = std::upper_bound(tops_.begin(), end, y - head_);
        return std::clamp(int(after - tops_.begin()) - 1, 0, count() - 1);
    }
    // What a row that is not measured counts as.
    int estimate() const {
        return estimate_;
    }
    // The width changed, so every height is out of date: the rows keep their place, none is
    // measured, and the estimate stays (cards of the new width are about as tall as the last).
    void forgetMeasured() {
        std::fill(heights_.begin(), heights_.end(), 0);
        measuredCount_ = 0;
        measuredSum_ = 0;
        valid_ = 0;
    }

  private:
    // Brings the offsets up to date: tops_[i] is right for every i up to valid_.
    void rebuild() const {
        const int n = count();
        if (valid_ >= n)
            return;
        for (int i = valid_; i < n; ++i)
            tops_[size_t(i) + 1] = tops_[size_t(i)] + height(i);
        valid_ = n;
    }

    int head_ = 0;
    std::vector<int> heights_;           // 0: not measured
    mutable std::vector<int> tops_{0};   // count() + 1 offsets, valid up to index valid_
    mutable int valid_ = 0;
    long long measuredSum_ = 0;
    int measuredCount_ = 0;
    int estimate_ = kInitialEstimate;
};
} // namespace bm
