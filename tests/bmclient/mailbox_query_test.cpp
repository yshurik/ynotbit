// The mailbox's list queries: the shared filter (search, recipient, unread, anonymous only) as the
// summaries, the count, the hashes and the position use it; the summaries of given hashes; and the
// two bindings a scan keeps (its cache id and the fingerprint of the identities it scanned with).
#include "storage_fixtures.h"
#include <bmc/clock.h>
#include <bmc/mailbox.h>
#include <bmc/test.h>

using bmc::Mailbox;

namespace {
bmc::Secret key32(uint8_t fill = 0x01) {
    bmc::Secret key(32);
    for (int i = 0; i < 32; ++i)
        key.data()[i] = fill;
    return key;
}
std::string aNewMailbox(const char *name = "q.bmmail") {
    return bmc::test::tempDir() + "/" + name;
}
// The letters are stored a second apart on a clock of the test's own, so the list's order is the
// one of `received` and does not depend on how fast the rows were inserted.
int64_t fakeClock = 1'700'000'000'000;
int64_t testClock() {
    return fakeClock;
}
void storeThree(Mailbox &m) {
    m.store("hash-a", "BM-2cAlice", "BM-2cBob", "Subject alpha", "Body one", -1);
    fakeClock += 1000;
    m.store("hash-b", "BM-2cBob", "BM-2cBob", "Subject beta", "Body alpha two", -1);
    fakeClock += 1000;
    m.store("hash-c", "BM-2cCarol", "BM-2cDave", "Third", "Body three", -1, "Archive");
    fakeClock += 1000;
}
} // namespace

TEST(the_list_filters_by_search_recipient_and_unread) {
    const auto path = aNewMailbox();
    auto key = key32();
    Mailbox m;
    m.create(path, "key-1", key);
    bmc::setClockForTesting(testClock);
    storeThree(m);
    // Folder first, then the three flags of the filter.
    CHECK_EQ(m.messageCount("Inbox", ""), 2);
    CHECK_EQ(m.messageCount("Archive", ""), 1);
    CHECK_EQ(m.messageCount("Inbox", "", "BM-2cBob"), 2); // both were sent to Bob
    CHECK_EQ(m.messageCount("Inbox", "", "BM-2cAlice"),
             0); // Alice is the sender, not the recipient
    CHECK_EQ(m.messageCount("Inbox", "", "", false, true), 1); // anonymous: sender==recipient
    CHECK_EQ(m.messageCount("Inbox", "", "", true), 2);
    m.markRead("hash-a");
    CHECK_EQ(m.messageCount("Inbox", "", "", true), 1);
    CHECK_EQ(m.messageCount("Inbox", "", "", true, true), 1);
    // The search looks in the subject, the sender, the recipient and the body, ignoring case.
    CHECK_EQ(m.messageCount("Inbox", "alpha"), 2);
    CHECK_EQ(m.messageCount("Inbox", "ALPHA"), 2);
    CHECK_EQ(m.messageCount("Inbox", "Body one"), 1);
    CHECK_EQ(m.messageCount("Inbox", "BM-2cAlice"), 1);
    CHECK_EQ(m.messageCount("Inbox", "nothing like it"), 0);
    // The same filter, through the summaries, the hashes and the position.
    const auto unread = m.messageSummaries("Inbox", "", 0, 10, "", true);
    CHECK_EQ(unread.size(), size_t(1));
    CHECK_EQ(unread.front().hash, std::string("hash-b"));
    const auto anonymous = m.messageHashes("Inbox", "", false, true);
    CHECK_EQ(anonymous.size(), size_t(1));
    CHECK_EQ(anonymous.front(), std::string("hash-b"));
    CHECK_EQ(m.messagePosition("hash-b", "Inbox"), 0);
    CHECK_EQ(m.messagePosition("hash-a", "Inbox"), 1);
    CHECK_EQ(m.messagePosition("hash-a", "Inbox", "", true), -1); // read: not in the unread list
    CHECK_EQ(m.messagePosition("hash-a", "Inbox", "", false, true), -1); // and not anonymous
    CHECK_EQ(m.messagePosition("hash-b", "Inbox", "", false, true), 0);
    // Newest first, and a window of the list from an offset.
    const auto all = m.messageHashes("Inbox");
    CHECK_EQ(all.size(), size_t(2));
    CHECK_EQ(all.front(), std::string("hash-b"));
    const auto window = m.messageSummaries("Inbox", "", 1, 10);
    CHECK_EQ(window.size(), size_t(1));
    CHECK_EQ(window.front().hash, std::string("hash-a"));
    CHECK_EQ(m.messageSummaries("Inbox", "", 0, 1).size(), size_t(1));
    m.close();
    bmc::setClockForTesting(nullptr);
}

TEST(summaries_by_hash_are_the_rows_the_list_shows) {
    const auto path = aNewMailbox();
    auto key = key32();
    Mailbox m;
    m.create(path, "key-1", key);
    bmc::setClockForTesting(testClock);
    storeThree(m);
    // In the order they were asked for, from any folder, and without the whole body.
    const auto asked = m.messageSummaries({"hash-c", "hash-a"});
    CHECK_EQ(asked.size(), size_t(2));
    CHECK_EQ(asked[0].hash, std::string("hash-c"));
    CHECK_EQ(asked[0].folder, std::string("Archive"));
    CHECK_EQ(asked[1].subject, std::string("Subject alpha"));
    CHECK_EQ(asked[1].from, std::string("BM-2cAlice"));
    CHECK_EQ(asked[1].to, std::string("BM-2cBob"));
    CHECK(asked[1].received > 0);
    // A hash that is not there is skipped, not an error, and a long body is cut where the list
    // cuts it.
    CHECK(m.messageSummaries({"nope"}).empty());
    m.store("hash-long", "BM-2cAlice", "BM-2cBob", std::string(300, 'S'), std::string(300, 'b'),
            -1);
    const auto long_one = m.messageSummaries({"hash-long"});
    CHECK_EQ(long_one.size(), size_t(1));
    CHECK_EQ(long_one.front().subject.size(), size_t(240));
    CHECK_EQ(long_one.front().body.size(), size_t(240));
    m.close();
    bmc::setClockForTesting(nullptr);
}

TEST(a_new_cache_or_identity_set_restarts_the_scan) {
    const auto path = aNewMailbox();
    auto key = key32();
    Mailbox m;
    m.create(path, "key-1", key);
    CHECK_EQ(m.boundIdentities(), std::string(""));
    // The first cache id of all is not the one the checkpoint was reached with (the empty one), so
    // the scan starts over; the same id again leaves the checkpoint alone.
    m.advance(42);
    m.bindCache("cache-1");
    CHECK_EQ(m.checkpoint(), int64_t(0));
    m.advance(42);
    m.bindCache("cache-1");
    CHECK_EQ(m.checkpoint(), int64_t(42));
    m.bindCache("cache-2");
    CHECK_EQ(m.checkpoint(), int64_t(0));
    // The identities fingerprint, the same way, and a relabel (keepCheckpoint) that must not move
    // the scan back.
    m.advance(7);
    m.bindIdentities("fp-1");
    CHECK_EQ(m.boundIdentities(), std::string("fp-1"));
    CHECK_EQ(m.checkpoint(), int64_t(0));
    m.advance(7);
    m.bindIdentities("fp-1");
    CHECK_EQ(m.checkpoint(), int64_t(7)); // unchanged: nothing to write
    m.bindIdentities("fp-1-relabelled", true);
    CHECK_EQ(m.boundIdentities(), std::string("fp-1-relabelled"));
    CHECK_EQ(m.checkpoint(), int64_t(7)); // kept on purpose
    m.bindIdentities("fp-2");
    CHECK_EQ(m.checkpoint(), int64_t(0)); // a different set of identities: scan again
    m.close();
}

TEST(a_closed_mailbox_says_so_and_a_short_key_is_refused) {
    Mailbox closed;
    CHECK_THROWS(closed.store("hash", "BM-2cA", "BM-2cB", "s", "b", -1));
    CHECK_THROWS(closed.backup(aNewMailbox("closed.bmmail"), key32()));
    try {
        bmc::Secret short_key(31);
        closed.create(aNewMailbox(), "key-1", short_key);
        bmc::test::fail(__FILE__, __LINE__, "a key that is not 32 bytes was accepted");
    } catch (const bmc::Error &e) {
        CHECK_EQ(std::string(e.what()), std::string("Invalid mailbox key"));
        CHECK_EQ(int(e.code()), int(bmc::Code::Argument));
    }
    const auto path = aNewMailbox();
    Mailbox m;
    m.create(path, "key-1", key32());
    // A second file while one is open, and a file that is already there.
    CHECK_THROWS(m.create(aNewMailbox("second.bmmail"), "key-2", key32()));
    CHECK_THROWS(m.create(path, "key-3", key32()));
    CHECK_EQ(m.keyId(), std::string("key-1")); // the first one is still the open one
    m.close();
}

TEST(the_same_filter_serves_the_summaries_the_hashes_and_the_position) {
    const auto path = aNewMailbox("filters.bmmail");
    auto key = key32();
    Mailbox m;
    m.create(path, "key-1", key);
    bmc::setClockForTesting(testClock);
    storeThree(m);
    // The summaries' call takes the search and the recipient, the hashes' and the position's the
    // recipient; each binds them into its own query in its own order.
    CHECK_EQ(m.messageSummaries("Inbox", "alpha", 0, 10, "BM-2cBob").size(), size_t(2));
    CHECK_EQ(m.messageSummaries("Inbox", "nothing like it", 0, 10, "BM-2cBob").size(), size_t(0));
    CHECK_EQ(m.messageSummaries("Archive", "", 0, 10, "BM-2cDave").size(), size_t(1));
    CHECK_EQ(m.messageHashes("Inbox", "BM-2cBob").size(), size_t(2));
    CHECK_EQ(m.messageHashes("Inbox", "BM-2cCarol").size(), size_t(0));
    CHECK_EQ(m.messagePosition("hash-a", "Inbox", "BM-2cBob"), 1);
    CHECK_EQ(m.messagePosition("hash-a", "Inbox", "BM-2cCarol"), -1);
    m.close();
    bmc::setClockForTesting(nullptr);
}

TEST(a_closed_mailbox_refuses_the_scan_state_as_well) {
    const auto path = aNewMailbox("closed2.bmmail");
    auto key = key32();
    Mailbox m;
    m.create(path, "key-1", key);
    m.close();
    CHECK_THROWS(m.advance(5));
    CHECK_THROWS(m.checkpoint());
    CHECK_THROWS(m.bindCache("cache-1"));
    CHECK_THROWS(m.bindIdentities("fp-1"));
}

TEST(a_star_is_kept_until_it_is_taken_off) {
    const auto path = aNewMailbox("star-flag.bmmail");
    auto key = key32();
    Mailbox m;
    m.create(path, "key-1", key);
    bmc::setClockForTesting(testClock);
    storeThree(m);
    CHECK(!m.starred("hash-a"));
    CHECK(!m.starred("no-such-hash"));
    m.setStarred("hash-a", true, 10);
    CHECK(m.starred("hash-a"));
    CHECK(!m.starred("hash-b"));
    m.setStarred("hash-a", true, 20); // starred again: still starred, nothing to say
    CHECK(m.starred("hash-a"));
    m.setStarred("hash-a", false, 30);
    CHECK(!m.starred("hash-a"));
    m.setStarred("hash-a", false, 40); // taken off twice: nothing happens
    // A star needs a message (and says so in the words the other letter calls use); taking one off
    // never fails.
    try {
        m.setStarred("no-such-hash", true, 50);
        bmc::test::fail(__FILE__, __LINE__, "a star was put on a message that is not there");
    } catch (const bmc::Error &e) {
        CHECK_EQ(std::string(e.what()), std::string("Letter no longer exists"));
    }
    CHECK(!m.starred("no-such-hash"));
    m.setStarred("no-such-hash", false, 50);
    m.close();
    CHECK_THROWS(m.starred("hash-a")); // a closed mailbox says so
    bmc::setClockForTesting(nullptr);
}

TEST(starred_posts_list_with_the_latest_star_first_and_page) {
    const auto path = aNewMailbox("star-list.bmmail");
    auto key = key32();
    Mailbox m;
    m.create(path, "key-1", key);
    bmc::setClockForTesting(testClock);
    storeThree(m);
    CHECK(m.starredSummaries(0, 10).empty());
    m.setStarred("hash-a", true, 10);
    m.setStarred("hash-c", true, 30);
    m.setStarred("hash-b", true, 20);
    // The order of the stars, not of the posts: c (30), b (20), a (10).
    const auto all = m.starredSummaries(0, 10);
    CHECK_EQ(all.size(), size_t(3));
    CHECK_EQ(all[0].hash, std::string("hash-c"));
    CHECK_EQ(all[1].hash, std::string("hash-b"));
    CHECK_EQ(all[2].hash, std::string("hash-a"));
    // The summary is the one the lists give: sender, recipient, folder, a short body.
    CHECK_EQ(all[2].subject, std::string("Subject alpha"));
    CHECK_EQ(all[2].from, std::string("BM-2cAlice"));
    CHECK_EQ(all[2].folder, std::string("Inbox"));
    CHECK(all[2].received > 0);
    // A window from an offset, and past the end.
    const auto window = m.starredSummaries(1, 1);
    CHECK_EQ(window.size(), size_t(1));
    CHECK_EQ(window.front().hash, std::string("hash-b"));
    CHECK(m.starredSummaries(3, 10).empty());
    // The same moment: the one starred later is first.
    m.setStarred("hash-a", false, 60);
    m.setStarred("hash-b", false, 60);
    m.setStarred("hash-a", true, 70);
    m.setStarred("hash-b", true, 70);
    const auto tied = m.starredSummaries(0, 10);
    CHECK_EQ(tied.size(), size_t(3));
    CHECK_EQ(tied[0].hash, std::string("hash-b"));
    CHECK_EQ(tied[1].hash, std::string("hash-a"));
    CHECK_EQ(tied[2].hash, std::string("hash-c"));
    m.close();
    bmc::setClockForTesting(nullptr);
}

TEST(starring_again_keeps_the_time_of_the_first_star) {
    const auto path = aNewMailbox("star-again.bmmail");
    auto key = key32();
    Mailbox m;
    m.create(path, "key-1", key);
    bmc::setClockForTesting(testClock);
    storeThree(m);
    m.setStarred("hash-a", true, 10);
    m.setStarred("hash-b", true, 15);
    m.setStarred("hash-a", true, 20); // already starred: it does not move up
    const auto listed = m.starredSummaries(0, 10);
    CHECK_EQ(listed.size(), size_t(2));
    CHECK_EQ(listed[0].hash, std::string("hash-b"));
    CHECK_EQ(listed[1].hash, std::string("hash-a"));
    m.close();
    bmc::setClockForTesting(nullptr);
}

TEST(a_starred_post_in_trash_is_not_listed_and_its_star_stays) {
    const auto path = aNewMailbox("star-trash.bmmail");
    auto key = key32();
    Mailbox m;
    m.create(path, "key-1", key);
    bmc::setClockForTesting(testClock);
    storeThree(m);
    m.setStarred("hash-a", true, 10);
    m.setStarred("hash-b", true, 20);
    m.setStarred("hash-c", true, 30); // hash-c is archived: archived posts stay in
    CHECK_EQ(m.starredSummaries(0, 10).size(), size_t(3));
    m.moveMessage("hash-b", "Trash");
    const auto listed = m.starredSummaries(0, 10);
    CHECK_EQ(listed.size(), size_t(2));
    CHECK_EQ(listed[0].hash, std::string("hash-c"));
    CHECK_EQ(listed[0].folder, std::string("Archive"));
    CHECK_EQ(listed[1].hash, std::string("hash-a"));
    CHECK(m.starred("hash-b")); // trashed, not unstarred
    m.restoreMessage("hash-b");
    const auto back = m.starredSummaries(0, 10);
    CHECK_EQ(back.size(), size_t(3));
    CHECK_EQ(back[1].hash, std::string("hash-b")); // at the place its star gives it
    m.close();
    bmc::setClockForTesting(nullptr);
}

TEST(a_message_deleted_for_good_takes_its_star_with_it) {
    const auto path = aNewMailbox("star-delete.bmmail");
    auto key = key32();
    Mailbox m;
    m.create(path, "key-1", key);
    bmc::setClockForTesting(testClock);
    storeThree(m);
    m.setStarred("hash-a", true, 10);
    m.moveMessage("hash-a", "Trash");
    m.deleteMessage("hash-a");
    CHECK(!m.starred("hash-a"));
    // The same post arriving again later is a new post, not a starred one.
    m.store("hash-a", "BM-2cAlice", "BM-2cBob", "Subject alpha", "Body one", -1);
    CHECK(!m.starred("hash-a"));
    CHECK(m.starredSummaries(0, 10).empty());
    m.close();
    bmc::setClockForTesting(nullptr);
}

TEST(stars_survive_closing_and_opening_the_mailbox_and_tell_the_revision) {
    const auto path = aNewMailbox("star-reopen.bmmail");
    auto key = key32();
    Mailbox m;
    m.create(path, "key-1", key);
    bmc::setClockForTesting(testClock);
    storeThree(m);
    const auto before = m.messageRevision();
    m.setStarred("hash-b", true, 10);
    CHECK(m.messageRevision() > before); // the lists are told
    const auto starred = m.messageRevision();
    m.setStarred("hash-b", false, 20);
    CHECK(m.messageRevision() > starred);
    m.setStarred("hash-b", true, 30);
    m.close();
    Mailbox again;
    again.open(path, key);
    CHECK(again.starred("hash-b"));
    CHECK(!again.starred("hash-a"));
    CHECK_EQ(again.starredSummaries(0, 10).size(), size_t(1));
    again.close();
    bmc::setClockForTesting(nullptr);
}
