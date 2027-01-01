#include "mailbox_cost.h"
#include "storage_fixtures.h"
#include <bmc/clock.h>
#include <bmc/mailbox.h>
#include <bmc/random.h>
#include <bmc/test.h>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <functional>
#include <map>
#include <sqlcipher/sqlite3.h>
#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

using bmc::Mailbox;

namespace {
bmc::Secret key32(uint8_t fill = 0x01) {
    bmc::Secret key(32);
    for (int i = 0; i < 32; ++i)
        key.data()[i] = fill;
    return key;
}
std::string aNewMailbox(const char *name = "m.bmmail") {
    return bmc::test::tempDir() + "/" + name;
}
// A mailbox file the tests open with the raw SQLCipher API, to put it into a state the public API
// would never make: another format version, or metadata that is not there at all. The key is the
// same 32 bytes the mailbox itself keys the file with.
void editMailbox(const std::string &path, const bmc::Secret &key, const char *sql) {
    sqlite3 *db = nullptr;
    if (sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READWRITE, nullptr) != SQLITE_OK)
        bmc::test::fail(__FILE__, __LINE__, "cannot open the mailbox file");
    const bool keyed = sqlite3_key(db, key.data(), 32) == SQLITE_OK;
    const bool ran = keyed && sqlite3_exec(db, sql, nullptr, nullptr, nullptr) == SQLITE_OK;
    const std::string why = ran ? std::string() : sqlite3_errmsg(db);
    sqlite3_close(db);
    if (!ran)
        bmc::test::fail(__FILE__, __LINE__, why);
}
// What SQLite says it will do for a statement, one line of detail per step.
std::string queryPlan(const std::string &path, const bmc::Secret &key, const char *sql) {
    sqlite3 *db = nullptr;
    if (sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READWRITE, nullptr) != SQLITE_OK)
        bmc::test::fail(__FILE__, __LINE__, "cannot open the mailbox file");
    std::string plan;
    if (sqlite3_key(db, key.data(), 32) == SQLITE_OK) {
        sqlite3_exec(
            db, sql,
            [](void *out, int columns, char **values, char **) {
                if (columns >= 4 && values[3])
                    *static_cast<std::string *>(out) += std::string(values[3]) + "\n";
                return 0;
            },
            &plan, nullptr);
    }
    sqlite3_close(db);
    return plan;
}
// What `run` writes on stderr, the stream and the file descriptor under it, as text.
std::string stderrOf(const std::function<void()> &run) {
    const auto file = bmc::test::tempDir() + "/stderr.txt";
    std::fflush(stderr);
    FILE *out = std::fopen(file.c_str(), "wb");
    if (!out)
        bmc::test::fail(__FILE__, __LINE__, "cannot open a file for stderr");
#ifdef _WIN32
    const int saved = _dup(_fileno(stderr));
    _dup2(_fileno(out), _fileno(stderr));
#else
    const int saved = dup(fileno(stderr));
    dup2(fileno(out), fileno(stderr));
#endif
    std::exception_ptr failure;
    try {
        run();
    } catch (...) {
        failure = std::current_exception();
    }
    std::fflush(stderr);
#ifdef _WIN32
    _dup2(saved, _fileno(stderr));
    _close(saved);
#else
    dup2(saved, fileno(stderr));
    close(saved);
#endif
    std::fclose(out);
    if (failure)
        std::rethrow_exception(failure);
    std::ifstream in(file, std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}
// SQLCipher as the Windows build has it by default: a wrong key, and each memory lock that fails,
// is a line on stderr. Whatever the build's own default, this puts it so.
void cipherLogsOnStderr() {
    sqlite3 *db = nullptr;
    if (sqlite3_open(":memory:", &db) == SQLITE_OK)
        sqlite3_exec(db, "PRAGMA cipher_log = stderr; PRAGMA cipher_log_level = ERROR", nullptr,
                     nullptr, nullptr);
    sqlite3_close(db);
}
} // namespace

TEST(a_new_mailbox_has_the_schema_and_a_key_id) {
    const auto path = aNewMailbox();
    auto key = key32();
    Mailbox m;
    m.create(path, "key-1", key);
    CHECK(m.isOpen());
    CHECK_EQ(m.keyId(), std::string("key-1"));
    CHECK_EQ(m.checkpoint(), int64_t(0));
    CHECK_EQ(m.messages().size(), size_t(0));
    m.close();
    CHECK(!m.isOpen());
}

TEST(a_letter_round_trips_and_unread_is_tracked) {
    const auto path = aNewMailbox();
    auto key = key32();
    Mailbox m;
    m.create(path, "key-1", key);
    m.store("hash-a", "BM-2cA", "BM-2cB", "Subject A", "Body A", -1);
    m.store("hash-b", "BM-2cC", "BM-2cB", "Subject B", "Body B", -1);
    CHECK_EQ(m.messages().size(), size_t(2));
    CHECK(m.unread("hash-a"));
    // A letter stored by a catch-up pass lands behind the checkpoint and leaves it be.
    m.store("hash-c", "BM-2cA", "BM-2cB", "Subject C", "Body C", 99);
    CHECK_EQ(m.checkpoint(), int64_t(99));
    CHECK_EQ(m.messageCount("Inbox", ""), 3);
    m.markRead("hash-a");
    CHECK(!m.unread("hash-a"));
    CHECK(m.unread("hash-b"));
    CHECK_EQ(m.messageSummaries(1).size(), size_t(1));
    const auto summaries = m.messageSummaries("Inbox", "", 0, 10);
    CHECK_EQ(summaries.size(), size_t(3));
    CHECK_EQ(summaries.front().folder, std::string("Inbox"));
    CHECK_EQ(m.message("hash-b").subject, std::string("Subject B"));
    const auto hashes = m.messageHashes("Inbox");
    CHECK_EQ(hashes.size(), size_t(3));
    CHECK(m.messagePosition("hash-a", "Inbox") >= 0);
    CHECK_EQ(m.messagePosition("nope", "Inbox"), -1);
    m.close();
}

TEST(a_list_of_letters_is_marked_read_in_one_go) {
    const auto path = aNewMailbox();
    auto key = key32();
    Mailbox m;
    m.create(path, "key-1", key);
    for (const auto *hash : {"hash-a", "hash-b", "hash-c", "hash-d"})
        m.store(hash, "BM-2cA", "BM-2cB", hash, "body", -1);
    m.store("hash-e", "BM-2cB", "BM-2cA", "In Archive", "body", -1, "Archive");
    m.markRead("hash-b"); // one is read already
    // Only the unread ones are counted, and a hash that is no letter is passed over.
    const auto before = m.messageRevision();
    CHECK_EQ(m.markRead(std::vector<std::string>{"hash-a", "hash-b", "hash-c", "nope"}), 2);
    CHECK(!m.unread("hash-a") && !m.unread("hash-b") && !m.unread("hash-c"));
    CHECK(m.unread("hash-d") && m.unread("hash-e")); // not asked for
    CHECK(m.messageRevision() > before);             // the list is told to reload
    // Nothing unread among them: nothing changes, and nobody is told.
    const auto settled = m.messageRevision();
    CHECK_EQ(m.markRead(std::vector<std::string>{"hash-a", "hash-c"}), 0);
    CHECK_EQ(m.markRead(std::vector<std::string>{}), 0);
    CHECK_EQ(m.messageRevision(), settled);
    m.close();
}

TEST(a_folder_or_one_source_is_marked_read_with_one_statement) {
    const auto path = aNewMailbox();
    auto key = key32();
    {
        Mailbox m;
        m.create(path, "key-1", key);
        m.store("a1", "BM-2cA", "BM-2cA", "One", "body", -1, "Broadcasts");
        m.store("a2", "BM-2cA", "BM-2cA", "Two", "body", -1, "Broadcasts");
        m.store("b1", "BM-2cB", "BM-2cB", "Three", "body", -1, "Broadcasts");
        m.store("in-1", "BM-2cC", "BM-2cD", "A letter", "body", -1);
        // One source: only its unread posts, and the count says how many.
        const auto before = m.messageRevision();
        CHECK_EQ(m.markAllRead("Broadcasts", "BM-2cA"), 2);
        CHECK(!m.unread("a1") && !m.unread("a2"));
        CHECK(m.unread("b1") && m.unread("in-1"));
        CHECK(m.messageRevision() > before); // the list is told to reload
        // The whole folder: what is left of it, and nothing of another folder.
        CHECK_EQ(m.markAllRead("Broadcasts"), 1);
        CHECK(!m.unread("b1"));
        CHECK(m.unread("in-1"));
        // Nothing unread: nothing changes, and nobody is told.
        const auto settled = m.messageRevision();
        CHECK_EQ(m.markAllRead("Broadcasts"), 0);
        CHECK_EQ(m.markAllRead("Broadcasts", "BM-2cA"), 0);
        CHECK_EQ(m.messageRevision(), settled);
        m.close();
    }
    // A mailbox with tens of thousands of unread posts is not read through, one post at a time.
    const auto plan = queryPlan(path, key,
                                "EXPLAIN QUERY PLAN UPDATE messages SET unread=0 WHERE "
                                "folder='Broadcasts' AND unread<>0");
    CHECK(plan.find("messages_unread") != std::string::npos);
}

TEST(the_unread_letters_are_those_of_the_folders_that_receive_mail) {
    const auto path = aNewMailbox();
    auto key = key32();
    Mailbox m;
    m.create(path, "key-1", key);
    CHECK_EQ(m.unreadLetters(), 0);
    m.store("in-1", "BM-2cA", "BM-2cB", "One", "body", -1);
    m.store("in-2", "BM-2cA", "BM-2cB", "Two", "body", -1);
    m.store("chan-1", "BM-2cA", "BM-2cChan", "Chan", "body", -1, "Channels");
    m.store("bc-1", "BM-2cA", "BM-2cA", "Broadcast", "body", -1, "Broadcasts");
    // Stored unread, as every letter is, but not in a folder that receives mail.
    m.store("kept-1", "BM-2cA", "BM-2cB", "Kept", "body", -1, "Archive");
    m.store("sent-1", "BM-2cB", "BM-2cA", "Sent", "body", -1, "Sent");
    CHECK(m.unread("kept-1") && m.unread("sent-1"));
    CHECK_EQ(m.unreadLetters(), 4);
    m.markRead("in-1");
    CHECK_EQ(m.unreadLetters(), 3);
    m.moveMessage("in-2", "Trash"); // an unread letter thrown away is not counted
    CHECK_EQ(m.unreadLetters(), 2);
    m.restoreMessage("in-2"); // and is again when it comes back
    CHECK_EQ(m.unreadLetters(), 3);
    m.markRead(std::vector<std::string>{"in-2", "chan-1", "bc-1"});
    CHECK_EQ(m.unreadLetters(), 0);
    m.close();
}

TEST(the_unread_letters_are_counted_for_each_folder_that_receives_mail) {
    const auto path = aNewMailbox();
    auto key = key32();
    Mailbox m;
    m.create(path, "key-1", key);
    CHECK(m.unreadByFolder().empty());
    m.store("in-1", "BM-2cA", "BM-2cB", "One", "body", -1);
    m.store("in-2", "BM-2cA", "BM-2cB", "Two", "body", -1);
    m.store("chan-1", "BM-2cA", "BM-2cChan", "Chan", "body", -1, "Channels");
    for (const auto *hash : {"bc-1", "bc-2", "bc-3"})
        m.store(hash, "BM-2cA", "BM-2cA", hash, "body", -1, "Broadcasts");
    m.store("kept-1", "BM-2cA", "BM-2cB", "Kept", "body", -1, "Archive"); // not a folder for mail
    auto counts = m.unreadByFolder();
    CHECK_EQ(counts.size(), size_t(3));
    CHECK_EQ(counts["Inbox"], 2);
    CHECK_EQ(counts["Channels"], 1);
    CHECK_EQ(counts["Broadcasts"], 3);
    m.markRead(std::vector<std::string>{"in-1", "in-2", "bc-1"});
    counts = m.unreadByFolder();
    CHECK_EQ(counts.count("Inbox"), size_t(0)); // a folder with nothing unread is not listed
    CHECK_EQ(counts["Channels"], 1);
    CHECK_EQ(counts["Broadcasts"], 2);
    int sum = 0;
    for (const auto &[folder, count] : counts)
        sum += count;
    CHECK_EQ(sum, m.unreadLetters()); // the total is the folders' together
    m.close();
}

TEST(the_data_version_tells_of_what_another_connection_wrote) {
    // The update hook (messageRevision) tells of this connection's own changes only; a count kept
    // for as long as nothing changed needs this too.
    const auto path = aNewMailbox();
    auto key = key32();
    Mailbox first;
    first.create(path, "key-1", key);
    Mailbox second;
    second.open(path, key);
    const auto before = first.dataVersion();
    second.store("elsewhere-1", "BM-2cA", "BM-2cB", "Elsewhere", "body", -1);
    CHECK(first.dataVersion() != before);
    CHECK_EQ(first.unreadLetters(), 1); // and what it wrote is there to count
    const auto settled = first.dataVersion();
    first.store("here-1", "BM-2cA", "BM-2cB", "Here", "body", -1);
    CHECK_EQ(first.dataVersion(), settled); // its own changes do not move it
    first.close();
    second.close();
}

TEST(the_unread_count_is_served_by_an_index_not_by_reading_the_letters) {
    // The window asks after every change of the mailbox, and a big mailbox must not be read
    // through for it.
    const auto path = aNewMailbox();
    auto key = key32();
    {
        Mailbox m;
        m.create(path, "key-1", key);
        m.store("in-1", "BM-2cA", "BM-2cB", "One", "body", -1);
        m.close();
    }
    const auto plan =
        queryPlan(path, key,
                  "EXPLAIN QUERY PLAN SELECT folder, COUNT(*) FROM messages WHERE unread<>0 AND "
                  "folder IN ('Inbox','Channels','Broadcasts') GROUP BY folder");
    CHECK(plan.find("messages_unread") != std::string::npos);
}

TEST(the_letters_without_a_signed_id_are_found_by_an_index_not_by_reading_the_letters) {
    // They are looked for whenever a letter arrives, and a rescan reads thousands again.
    const auto path = aNewMailbox();
    auto key = key32();
    {
        Mailbox m;
        m.create(path, "key-1", key);
        m.store("in-1", "BM-2cA", "BM-2cB", "One", "body", -1);
        m.close();
    }
    const auto plan = queryPlan(
        path, key,
        "EXPLAIN QUERY PLAN SELECT hash,CASE object_hash WHEN '' THEN hash ELSE object_hash END "
        "FROM messages WHERE signed_id='' AND sender='BM-2cA' AND recipient='BM-2cB' AND "
        "subject='One' AND body='body' ORDER BY rowid");
    CHECK(plan.find("messages_unsigned (sender=? AND subject=?)") != std::string::npos);
}

TEST(the_newest_post_of_each_source_is_served_by_an_index_not_by_reading_the_letters) {
    // The window asks for the sources of the Subscriptions page after every change of the mailbox.
    const auto path = aNewMailbox();
    auto key = key32();
    {
        Mailbox m;
        m.create(path, "key-1", key);
        m.store("post-1", "BM-2cA", "BM-2cA", "Post", "body", -1, "Broadcasts");
        m.close();
    }
    const auto plan =
        queryPlan(path, key,
                  "EXPLAIN QUERY PLAN SELECT recipient,MAX(received) FROM messages WHERE "
                  "folder='Broadcasts' AND recipient<>'' GROUP BY recipient");
    CHECK(plan.find("COVERING INDEX messages_channel_received") != std::string::npos);
}

TEST(the_feed_page_is_served_by_an_index_without_sorting) {
    // The Feed pages the whole of Broadcasts, newest first, far down a big mailbox: a page deep in
    // the list must be read from the index in order, not sorted out of every post.
    const auto path = aNewMailbox();
    auto key = key32();
    {
        Mailbox m;
        m.create(path, "key-1", key);
        m.store("post-1", "BM-2cA", "BM-2cA", "Post", "body", -1, "Broadcasts");
        m.close();
    }
    const auto plan =
        queryPlan(path, key,
                  "EXPLAIN QUERY PLAN SELECT hash,sender,recipient,substr(subject,1,240),"
                  "substr(body,1,240),folder,received FROM messages WHERE folder='Broadcasts' "
                  "ORDER BY received DESC,rowid DESC LIMIT 50 OFFSET 100");
    CHECK(plan.find("messages_folder_received") != std::string::npos);
    CHECK(plan.find("TEMP B-TREE") == std::string::npos);
}

TEST(arrivals_are_counted_once_each_from_the_last_open) {
    // What the desktop watches to play a sound: a new incoming row, once. A replay, a broadcast and
    // our own outgoing chat are not arrivals.
    const auto path = aNewMailbox();
    auto key = key32();
    Mailbox m;
    m.create(path, "key-1", key);
    CHECK_EQ(m.incomingLetterCount(), uint64_t(0));
    CHECK_EQ(m.incomingChatCount(), uint64_t(0));
    m.store("letter-1", "BM-peer", "BM-local", "hi", "body", -1, "Inbox");
    CHECK_EQ(m.incomingLetterCount(), uint64_t(1)); // a new Inbox letter
    m.store("letter-1", "BM-peer", "BM-local", "hi", "body", -1, "Inbox");
    CHECK_EQ(m.incomingLetterCount(), uint64_t(1)); // the same letter again is not one
    m.store("broadcast-1", "BM-peer", "BM-local", "hi", "body", -1, "Broadcasts");
    CHECK_EQ(m.incomingLetterCount(), uint64_t(1)); // a broadcast is not a new email
    const auto expiry = bmc::now() + 86400;
    m.storeChat("chat-1", "BM-peer", "BM-local", 1, "hello", expiry, false);
    CHECK_EQ(m.incomingChatCount(), uint64_t(1)); // a new incoming chat
    m.storeChat("chat-1", "BM-peer", "BM-local", 1, "hello", expiry, false);
    CHECK_EQ(m.incomingChatCount(), uint64_t(1)); // the same chat again is not one
    m.storeChat("chat-2", "BM-local", "BM-peer", 2, "mine", expiry, true);
    CHECK_EQ(m.incomingChatCount(), uint64_t(1)); // our own outgoing chat is not an arrival
    m.close();
    // Counted from the last open: what the mailbox already holds is not an arrival.
    m.open(path, key);
    CHECK_EQ(m.incomingLetterCount(), uint64_t(0));
    CHECK_EQ(m.incomingChatCount(), uint64_t(0));
    m.store("letter-1", "BM-peer", "BM-local", "hi", "body", -1, "Inbox");
    CHECK_EQ(m.incomingLetterCount(), uint64_t(0));
    m.close();
}

TEST(the_senders_of_arrivals_are_taken_once_each_from_the_last_open) {
    // The desktop puts the people who write in the address book: the senders of the letters and chats
    // that were counted as arrivals, each once and in order of address, until they are taken.
    const auto path = aNewMailbox();
    auto key = key32();
    const auto joined = [](const std::vector<std::string> &list) { // an empty one would show
        std::string text;
        for (const auto &a : list)
            text += a + ";";
        return text;
    };
    Mailbox m;
    m.create(path, "key-1", key);
    CHECK(m.takeArrivalSenders().empty());
    const auto expiry = bmc::now() + 86400;
    m.store("letter-1", "BM-bob", "BM-local", "hi", "body", -1, "Inbox");
    m.store("letter-1", "BM-bob", "BM-local", "hi", "body", -1, "Inbox");   // the same letter again
    m.store("letter-2", "BM-bob", "BM-local", "again", "body", -1, "Inbox"); // the same sender again
    m.storeChat("chat-1", "BM-amy", "BM-local", 1, "hello", expiry, false);
    // No arrival from a person: a broadcast, a chan's post, a letter with no sender, our own chat.
    m.store("post-1", "BM-news", "BM-news", "hi", "body", -1, "Broadcasts");
    m.store("chan-1", "BM-chatter", "BM-chan", "hi", "body", -1, "Channels");
    m.store("letter-3", "", "BM-local", "hi", "body", -1, "Inbox");
    m.storeChat("chat-2", "BM-local", "BM-zed", 2, "mine", expiry, true);
    CHECK_EQ(joined(m.takeArrivalSenders()), std::string("BM-amy;BM-bob;"));
    CHECK(m.takeArrivalSenders().empty()); // taken: gone
    m.store("letter-4", "BM-cat", "BM-local", "hi", "body", -1, "Inbox");
    m.store("letter-1", "BM-bob", "BM-local", "hi", "body", -1, "Inbox"); // seen before, not new
    CHECK_EQ(joined(m.takeArrivalSenders()), std::string("BM-cat;"));
    // Counted from the last open, like the arrivals: what is not taken is not carried over.
    m.store("letter-5", "BM-dan", "BM-local", "hi", "body", -1, "Inbox");
    m.close();
    m.open(path, key);
    CHECK(m.takeArrivalSenders().empty());
    m.close();
}

TEST(the_senders_of_arrivals_that_nobody_takes_stop_at_a_limit) {
    // A service never takes them, and must not grow with every stranger who writes to it.
    const auto path = aNewMailbox();
    auto key = key32();
    Mailbox m;
    m.create(path, "key-1", key);
    {
        Mailbox::Batch batch(m);
        for (int i = 0; i < 4200; ++i)
            m.store("letter-" + std::to_string(i), "BM-writer-" + std::to_string(i), "BM-local",
                    "hi", "body", -1, "Inbox");
        batch.commit();
    }
    CHECK_EQ(m.incomingLetterCount(), uint64_t(4200)); // every one is an arrival
    CHECK_EQ(m.takeArrivalSenders().size(), size_t(4096)); // but not every sender is kept
    m.close();
}

TEST(a_letter_moves_between_folders_and_is_deleted_from_trash) {
    const auto path = aNewMailbox();
    auto key = key32();
    Mailbox m;
    m.create(path, "key-1", key);
    m.store("hash-a", "BM-2cA", "BM-2cB", "Subject A", "Body A", -1);
    m.moveMessage("hash-a", "Archive");
    CHECK_EQ(m.message("hash-a").folder, std::string("Archive"));
    m.restoreMessage("hash-a");
    CHECK_EQ(m.message("hash-a").folder, std::string("Inbox"));
    m.moveMessage("hash-a", "Trash");
    CHECK_THROWS(m.deleteMessage("hash-b")); // not in Trash
    m.deleteMessage("hash-a");
    CHECK_THROWS(m.message("hash-a")); // "Letter no longer exists"
    CHECK_EQ(m.messages().size(), size_t(0));
    m.close();
}

TEST(a_draft_is_saved_and_queued_for_delivery) {
    const auto path = aNewMailbox();
    auto key = key32();
    Mailbox m;
    m.create(path, "key-1", key);
    const auto id = m.saveDraft({}, "BM-2cA", "BM-2cB", "Draft subject", "Draft body");
    CHECK_EQ(m.message(id).folder, std::string("Drafts"));
    CHECK_THROWS(m.queueDraft(id, "direct", bmc::now() - 1)); // "Message expiry is in the past"
    m.queueDraft(id, "direct", bmc::now() + 3600);
    CHECK_EQ(m.message(id).folder, std::string("Outbox"));
    const auto o = m.outgoing(id);
    CHECK_EQ(o.kind, std::string("direct"));
    CHECK_EQ(o.state, std::string("queued"));
    CHECK_EQ(o.attempts, 1);
    CHECK(!o.chat);
    CHECK_EQ(m.outbox().size(), size_t(1));
    const auto events = m.events(id);
    CHECK(!events.empty());
    CHECK_EQ(events.front().state, std::string("queued"));
    m.setObjectHash(id, "object-hash");
    m.setAck(id, bmc::Bytes(32, 0x07));
    CHECK(m.acknowledge(bmc::Bytes(32, 0x07)));
    CHECK(!m.acknowledge(bmc::Bytes(32, 0x08)));
    m.close();
}

TEST(a_job_and_a_public_key_round_trip) {
    const auto path = aNewMailbox();
    auto key = key32();
    Mailbox m;
    m.create(path, "key-1", key);
    bmc::NetworkJob job;
    job.owner = "owner-1";
    job.kind = "pubkey";
    job.address = "BM-2cB";
    job.payload = bmc::Bytes(10, 0x09);
    const auto id = m.addJob(job);
    CHECK(!id.empty());
    const auto jobs = m.jobs();
    CHECK_EQ(jobs.size(), size_t(1));
    CHECK_EQ(jobs.front().nonceTrials, uint64_t(1000));
    m.updateJob(id, "running");
    CHECK_EQ(m.jobs().front().state, std::string("running"));
    m.removeJob(id);
    CHECK_EQ(m.jobs().size(), size_t(0));

    bmc::StoredPublicKey pk;
    pk.address = "BM-2cB";
    pk.signingKey = bmc::Bytes(65, 0x02);
    pk.encryptionKey = bmc::Bytes(65, 0x03);
    pk.expires = bmc::now() + 3600;
    m.savePublicKey(pk);
    const auto back = m.publicKey("BM-2cB", bmc::now());
    CHECK(back.has_value());
    CHECK_EQ(back->signingKey.size(), size_t(65));
    CHECK(!m.publicKey("BM-2cB", bmc::now() + 7200).has_value()); // expired
    m.close();
}

TEST(subscriptions_contacts_and_settings_round_trip) {
    const auto path = aNewMailbox();
    auto key = key32();
    Mailbox m;
    m.create(path, "key-1", key);
    CHECK_THROWS(m.subscribe("", "label")); // "Enter a broadcast address"
    m.subscribe("BM-2cBroadcaster", "Release notes");
    CHECK_EQ(m.subscriptions().size(), size_t(1));
    m.unsubscribe("BM-2cBroadcaster");
    CHECK_EQ(m.subscriptions().size(), size_t(0));
    CHECK_THROWS(m.saveContact("BM-2cA", "  ")); // "A contact needs an address and a name"
    m.saveContact("BM-2cA", "  Ada  ");
    CHECK_EQ(m.contacts().front().label, std::string("Ada")); // trimmed
    m.removeContact("BM-2cA");
    CHECK_EQ(m.contacts().size(), size_t(0));
    CHECK_EQ(m.setting("theme"), std::string());
    CHECK_EQ(m.setting("theme", "dark"), std::string("dark"));
    m.setSetting("theme", "light");
    CHECK_EQ(m.setting("theme"), std::string("light"));
    m.close();
}

// A pending subscription listens for an address's broadcasts without listing the address: the
// user deals with the person (a letter, a chat, the address book), and what they announce, if ever,
// is heard.
TEST(a_pending_subscription_is_listened_to_and_not_listed) {
    const auto path = aNewMailbox();
    auto key = key32();
    Mailbox m;
    m.create(path, "key-1", key);
    CHECK_THROWS(m.watch("")); // "Enter a broadcast address"
    CHECK(m.watch("BM-2cPerson"));
    CHECK(!m.watch("BM-2cPerson")); // pending already
    CHECK_EQ(m.subscriptions().size(), size_t(0));
    CHECK_EQ(m.watched(), std::vector<std::string>{"BM-2cPerson"});
    // A listed subscription is listened to as well, once; asking for one that is listed does
    // nothing.
    m.subscribe("BM-2cNews", "News");
    CHECK(!m.watch("BM-2cNews"));
    CHECK_EQ(m.watched(), (std::vector<std::string>{"BM-2cNews", "BM-2cPerson"}));
    CHECK_EQ(m.subscriptions().size(), size_t(1));
    m.close();
}

TEST(a_pending_subscription_is_listed_when_its_address_posts_or_is_subscribed_to) {
    const auto path = aNewMailbox();
    auto key = key32();
    Mailbox m;
    m.create(path, "key-1", key);
    m.watch("BM-2cA");
    m.watch("BM-2cB");
    m.reveal("BM-2cA"); // a post came from it: a subscription, with no name of its own
    auto subscriptions = m.subscriptions();
    CHECK_EQ(subscriptions.size(), size_t(1));
    CHECK_EQ(subscriptions[0].address, std::string("BM-2cA"));
    CHECK_EQ(subscriptions[0].label, std::string());
    CHECK_EQ(m.watched().size(), size_t(2)); // still listened to, once each
    m.reveal("BM-2cA");                      // again, or for one that is not pending: nothing
    m.reveal("BM-2cNobody");
    CHECK_EQ(m.subscriptions().size(), size_t(1));
    CHECK_EQ(m.watched().size(), size_t(2));
    // A subscription with a name of its own keeps it when it posts.
    m.subscribe("BM-2cC", "Named");
    m.reveal("BM-2cC");
    // Subscribing on purpose lists a pending one, with the name given, though it has not posted.
    m.subscribe("BM-2cB", "Bee");
    std::map<std::string, std::string> names;
    for (const auto &s : m.subscriptions())
        names[s.address] = s.label;
    CHECK_EQ(names.size(), size_t(3));
    CHECK_EQ(names["BM-2cB"], std::string("Bee"));
    CHECK_EQ(names["BM-2cC"], std::string("Named"));
    CHECK_EQ(m.watched().size(), size_t(3));
    m.close();
}

TEST(an_address_the_user_unsubscribed_from_is_not_watched_again) {
    const auto path = aNewMailbox();
    auto key = key32();
    Mailbox m;
    m.create(path, "key-1", key);
    m.subscribe("BM-2cA", "A");
    m.unsubscribe("BM-2cA");
    CHECK(!m.watch("BM-2cA")); // a letter from it must not bring the subscription back
    CHECK(m.watched().empty());
    // A pending one that is dropped is not made again either.
    CHECK(m.watch("BM-2cB"));
    m.unsubscribe("BM-2cB");
    CHECK(!m.watch("BM-2cB"));
    CHECK(m.watched().empty());
    // Subscribing on purpose is what lets it back.
    m.subscribe("BM-2cA", "A again");
    CHECK_EQ(m.subscriptions().size(), size_t(1));
    m.unsubscribe("BM-2cA");
    m.subscribe("BM-2cA", "A once more");
    CHECK_EQ(m.subscriptions().size(), size_t(1));
    m.close();
}

TEST(an_address_with_posts_and_no_subscription_was_unsubscribed_from_and_is_not_watched) {
    const auto path = aNewMailbox();
    auto key = key32();
    Mailbox m;
    m.create(path, "key-1", key);
    // Its posts stay when the subscription goes (nothing is deleted for the user), which is how an
    // unsubscription from before pending subscriptions shows.
    m.store("post-1", "BM-2cA", "BM-2cA", "Post", "Body", -1, "Broadcasts");
    CHECK(!m.watch("BM-2cA"));
    CHECK(m.watch("BM-2cB"));
    m.close();
}

TEST(a_broadcast_source_is_a_subscription_or_a_sender_with_a_post) {
    const auto path = aNewMailbox();
    auto key = key32();
    Mailbox m;
    m.create(path, "key-1", key);
    m.subscribe("BM-2cNews", "News"); // listed, with no post yet
    m.store("p1", "BM-2cPoster", "BM-2cPoster", "Post", "body", -1, "Broadcasts"); // no subscription
    m.store("l1", "BM-2cLetter", "BM-2cLetter", "Letter", "body", -1);              // a letter is no post
    CHECK(m.watch("BM-2cPending")); // listened to, and not listed: not a source yet
    CHECK(m.isBroadcastSource("BM-2cNews"));
    CHECK(m.isBroadcastSource("BM-2cPoster"));
    CHECK(!m.isBroadcastSource("BM-2cLetter"));
    CHECK(!m.isBroadcastSource("BM-2cPending"));
    CHECK(!m.isBroadcastSource("BM-2cNobody"));
    CHECK(!m.isBroadcastSource(""));
    m.unsubscribe("BM-2cNews");
    CHECK(!m.isBroadcastSource("BM-2cNews"));
    m.close();
}

TEST(importing_a_subscription_lists_a_pending_one) {
    const auto path = aNewMailbox();
    auto key = key32();
    Mailbox m;
    m.create(path, "key-1", key);
    m.watch("BM-2cA");
    CHECK_EQ(m.importSubscriptions({{"BM-2cA", "PyBitmessage's name"}, {"BM-2cB", "Other"}}), 2);
    std::map<std::string, std::string> names;
    for (const auto &s : m.subscriptions())
        names[s.address] = s.label;
    CHECK_EQ(names.size(), size_t(2));
    CHECK_EQ(names["BM-2cA"], std::string("PyBitmessage's name"));
    CHECK_EQ(m.watched().size(), size_t(2));
    m.close();
}

TEST(the_time_of_the_newest_post_of_each_source_is_known) {
    const auto path = aNewMailbox();
    auto key = key32();
    Mailbox m;
    m.create(path, "key-1", key);
    const auto letter = [](const char *id, const char *who, const char *folder, int64_t at) {
        bmc::ImportedLetter l;
        l.id = id;
        l.sender = who;
        l.recipient = who;
        l.subject = "Subject";
        l.body = "Body";
        l.folder = folder;
        l.received = at;
        return l;
    };
    m.importLetters({letter("p1", "BM-2cA", "Broadcasts", 100),
                     letter("p2", "BM-2cA", "Broadcasts", 300),
                     letter("p3", "BM-2cB", "Broadcasts", 200),
                     letter("l1", "BM-2cC", "Inbox", 999)}); // a letter is no post
    const auto last = m.lastPosts();
    CHECK_EQ(last.size(), size_t(2));
    CHECK_EQ(last.at("BM-2cA"), int64_t(300));
    CHECK_EQ(last.at("BM-2cB"), int64_t(200));
    m.close();
}

TEST(settings_that_share_a_prefix_are_read_together_and_a_prefix_is_never_a_pattern) {
    const auto path = aNewMailbox();
    auto key = key32();
    Mailbox m;
    m.create(path, "key-1", key);
    m.setSetting("nickname:BM-b", "@bee");
    m.setSetting("nickname:BM-a", "@ant");
    m.setSetting("nicknamex:BM-c", "no");
    m.setSetting("nick_name:BM-d", "no");
    m.setSetting("theme", "dark");
    m.setSetting("100%", "per cent");
    const auto nicknames = m.settings("nickname:");
    CHECK_EQ(nicknames.size(), size_t(2));
    CHECK(nicknames[0].first == "nickname:BM-a" &&
          nicknames[0].second == "@ant"); // in order of name
    CHECK(nicknames[1].first == "nickname:BM-b" && nicknames[1].second == "@bee");
    CHECK(m.settings("none:").empty());
    // % and _ are letters of a name here, not wildcards.
    CHECK_EQ(m.settings("nick_name:").size(), size_t(1));
    CHECK_EQ(m.settings("100%").size(), size_t(1));
    CHECK(m.settings("%").empty());
    CHECK(m.settings("_").empty());
    CHECK_EQ(m.settings("").size(), size_t(6)); // the empty prefix is everything
    m.close();
}

TEST(channels_are_listed_with_their_unread_state) {
    const auto path = aNewMailbox();
    auto key = key32();
    Mailbox m;
    m.create(path, "key-1", key);
    m.store("hash-1", "BM-2cChan", "BM-2cChan", "On a chan", "Body", -1, "Channels");
    m.store("hash-2", "BM-2cElse", "BM-2cOther", "A letter", "Body", -1, "Inbox");
    CHECK_EQ(m.channelAddresses().size(), size_t(1));
    CHECK_EQ(m.channelAddresses().front(), std::string("BM-2cChan"));
    CHECK(m.channelUnread("BM-2cChan"));
    m.close();
}

TEST(the_senders_of_a_folder_are_listed_once_each) {
    const auto path = aNewMailbox();
    auto key = key32();
    Mailbox m;
    m.create(path, "key-1", key);
    m.store("hash-1", "BM-2cBob", "BM-2cMe", "One", "Body", -1, "Inbox");
    m.store("hash-2", "BM-2cAnn", "BM-2cMe", "Two", "Body", -1, "Inbox");
    m.store("hash-3", "BM-2cBob", "BM-2cMe", "Three", "Body", -1, "Inbox");
    m.store("hash-4", "", "BM-2cMe", "Nobody wrote this", "Body", -1, "Inbox");
    m.store("hash-5", "BM-2cChan", "BM-2cChan", "On a chan", "Body", -1, "Channels");
    const auto inbox = m.senders("Inbox");
    CHECK_EQ(inbox.size(), size_t(2)); // each once, and none for a letter with no sender
    CHECK_EQ(inbox.front(), std::string("BM-2cAnn")); // in order of address
    CHECK_EQ(inbox.back(), std::string("BM-2cBob"));
    CHECK_EQ(m.senders("Channels").size(), size_t(1)); // a folder of its own
    CHECK_EQ(m.senders("Channels").front(), std::string("BM-2cChan"));
    CHECK(m.senders("Sent").empty());
    m.close();
}

TEST(a_backup_is_a_usable_mailbox) {
    const auto path = aNewMailbox();
    const auto copy = aNewMailbox("copy.bmmail");
    auto key = key32();
    Mailbox m;
    m.create(path, "key-1", key);
    m.store("hash-a", "BM-2cA", "BM-2cB", "Subject A", "Body A", -1);
    m.backup(copy, key);
    Mailbox other;
    other.open(copy, key);
    CHECK_EQ(other.messages().size(), size_t(1));
    CHECK_EQ(other.keyId(), std::string("key-1"));
    other.close();
    m.close();
}

TEST(the_golden_v1_mailbox_of_the_previous_release_migrates) {
    const fake::ReleaseRounds rounds; // the file is one of a release
    const auto path = aNewMailbox("golden1.bmmail");
    bmc::test::writeFile(path, fixtures::goldenMailbox1());
    auto key = fixtures::goldenMailboxKey();
    Mailbox m;
    m.open(path, key);
    CHECK(m.isOpen());
    CHECK_EQ(m.keyId(), std::string("key-1"));
    CHECK_EQ(m.messages().size(), size_t(1)); // the letter the generator stored
    CHECK(m.unread("hash-welcome"));          // migrate() gave Inbox letters unread=1
    CHECK_EQ(m.subscriptions().size(), size_t(0));
    m.close();
}

TEST(the_golden_v2_mailbox_of_the_previous_release_opens) {
    const fake::ReleaseRounds rounds; // the file is one of a release
    const auto path = aNewMailbox("golden2.bmmail");
    bmc::test::writeFile(path, fixtures::goldenMailbox2());
    auto key = fixtures::goldenMailboxKey();
    Mailbox m;
    m.open(path, key);
    CHECK_EQ(m.keyId(), std::string("key-1"));
    CHECK_EQ(m.checkpoint(), int64_t(42));
    CHECK_EQ(m.messages().size(), size_t(4)); // two Inbox letters, a draft, an archived letter
    CHECK_EQ(m.subscriptions().size(), size_t(1));
    CHECK_EQ(m.contacts().size(), size_t(1));
    CHECK_EQ(m.contacts().front().label, std::string("Ada"));
    const auto pk = m.publicKey("BM-2cSenderTwo", 1700000000);
    CHECK(pk.has_value());
    CHECK_EQ(pk->signingKey.size(), size_t(65));
    CHECK_EQ(m.outbox().size(), size_t(1)); // the queued chat
    m.close();
}

TEST(opening_a_mailbox_leaves_stderr_alone_even_when_the_key_is_wrong) {
    // SQLCipher writes a line on stderr for each wrong key, and on Windows for nearly every
    // allocation of a connection with memory security (the process cannot lock that much memory).
    // A program whose stderr is a pipe waits there for whoever reads it: under ctest the desktop
    // test's window stood still for a second at a time, and its search took 20 s instead of one.
    const auto path = aNewMailbox();
    Mailbox m;
    m.create(path, "key-1", key32(0x01));
    m.close();
    cipherLogsOnStderr();
    const auto text = stderrOf([&] {
        Mailbox other;
        CHECK_THROWS(other.open(path, key32(0x02)));
        CHECK(!other.isOpen());
        Mailbox same;
        same.open(path, key32(0x01));
        CHECK(same.isOpen());
    });
    CHECK_EQ(text, std::string());
}

TEST(a_mailbox_of_another_format_or_with_no_metadata_is_refused) {
    const auto path = aNewMailbox("format.bmmail");
    auto key = key32();
    Mailbox m;
    m.create(path, "key-1", key);
    m.close();
    // A file whose user_version is not one this build knows: refused by name, with the file left
    // where it is, as the vault's own format check does.
    editMailbox(path, key, "PRAGMA user_version=3");
    try {
        Mailbox later;
        later.open(path, key);
        bmc::test::fail(__FILE__, __LINE__, "a mailbox of a later format was opened");
    } catch (const bmc::Error &e) {
        CHECK_EQ(std::string(e.what()), std::string("Unsupported mailbox format"));
        CHECK_EQ(int(e.code()), int(bmc::Code::Invalid));
    }
    editMailbox(path, key, "PRAGMA user_version=2");
    // One that claims this format but has no metadata row is not a mailbox either, and was not
    // removed by the open that failed.
    editMailbox(path, key, "DELETE FROM meta");
    try {
        Mailbox empty;
        empty.open(path, key);
        bmc::test::fail(__FILE__, __LINE__, "a mailbox with no metadata was opened");
    } catch (const bmc::Error &e) {
        CHECK_EQ(std::string(e.what()), std::string("Invalid mailbox"));
        CHECK_EQ(int(e.code()), int(bmc::Code::Invalid));
    }
    CHECK(std::filesystem::exists(path));
}

// The earliest v1 mailbox: a meta table of an id and a checkpoint only, and letters with none of the
// columns added since. A draft the user had in it comes through, and is still theirs to edit.
TEST(the_earliest_v1_mailbox_with_a_draft_migrates_and_the_draft_stays_editable) {
    const auto path = aNewMailbox("earliest-v1.bmmail");
    const auto key = key32();
    sqlite3 *db = nullptr;
    CHECK(sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) ==
          SQLITE_OK);
    CHECK(sqlite3_key(db, key.data(), 32) == SQLITE_OK);
    const bool made = sqlite3_exec(
                          db,
                          "CREATE TABLE meta(id TEXT NOT NULL,checkpoint INTEGER NOT NULL);"
                          "INSERT INTO meta VALUES('legacy',17);"
                          "CREATE TABLE messages(hash TEXT PRIMARY KEY,sender TEXT NOT NULL,"
                          "recipient TEXT NOT NULL,subject TEXT NOT NULL,body TEXT NOT NULL,"
                          "folder TEXT NOT NULL,received INTEGER NOT NULL);"
                          "INSERT INTO messages VALUES('draft-old','','BM-to','My existing draft',"
                          "'Keep this text','Drafts',123);PRAGMA user_version=1;",
                          nullptr, nullptr, nullptr) == SQLITE_OK;
    sqlite3_close(db);
    CHECK(made);
    Mailbox m;
    m.open(path, key);
    CHECK_EQ(m.message("draft-old").body, std::string("Keep this text"));
    CHECK_EQ(m.checkpoint(), int64_t(17));
    // The columns the later versions added are there to be written, and are read back.
    m.bindCache("cache-1");
    m.bindIdentities("fingerprint-1", true);
    m.saveDraft("draft-old", "new sender", "BM-to", "My existing draft", "Edited safely");
    m.close();
    m.open(path, key);
    CHECK_EQ(m.message("draft-old").body, std::string("Edited safely"));
    CHECK_EQ(m.boundIdentities(), std::string("fingerprint-1"));
    m.close();
}

TEST(a_scan_batch_commits_what_it_stored_or_leaves_it_out) {
    const auto path = aNewMailbox("batch.bmmail");
    auto key = key32();
    Mailbox m;
    m.create(path, "key-1", key);
    {
        Mailbox::Batch batch(m);
        m.store("hash-1", "BM-2cA", "BM-2cB", "Subject", "Body", 5);
        batch.commit();
    }
    CHECK_EQ(m.messageCount("Inbox", ""), 1);
    CHECK_EQ(m.checkpoint(), int64_t(5));
    // A batch that is not committed leaves nothing behind at all: the letters and the checkpoint it
    // moved are both back where they were, which is what a scan that throws wants.
    {
        Mailbox::Batch batch(m);
        m.store("hash-2", "BM-2cA", "BM-2cB", "Subject", "Body", 9);
        CHECK_EQ(m.messageCount("Inbox", ""), 2); // visible inside the batch
        CHECK_EQ(m.checkpoint(), int64_t(9));
    }
    CHECK_EQ(m.messageCount("Inbox", ""), 1);
    CHECK_EQ(m.checkpoint(), int64_t(5));
    m.close();
}

TEST(mailbox_times_opened) {
    const auto path = aNewMailbox("times.bmmail");
    auto key = key32();
    Mailbox m;
    CHECK_EQ(m.timesOpened(), uint64_t(0));
    m.create(path, "key-1", key);
    CHECK_EQ(m.timesOpened(), uint64_t(1));
    m.close();
    m.open(path, key);
    CHECK_EQ(m.timesOpened(), uint64_t(2));
    m.close();
    // What fails does not count: a wrong key, a file that is there already, and a format this
    // build does not know, which is only found once the file is open.
    CHECK_THROWS(m.open(path, key32(0x02)));
    CHECK_THROWS(m.create(path, "key-2", key));
    editMailbox(path, key, "PRAGMA user_version=3");
    CHECK_THROWS(m.open(path, key));
    CHECK_EQ(m.timesOpened(), uint64_t(2));
}
