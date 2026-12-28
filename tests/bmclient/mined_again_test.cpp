// An object that is mined again. The nonce is the one part of an object that nobody signs, so
// anybody can find another one for it: the network takes the result for a new object (the hash of
// an object covers its nonce) and hands it out anew, and what is in it is the letter or the post
// that came before. It is stored once.
#include "fake_node.h"
#include <bmc/cache.h>
#include <bmc/clock.h>
#include <bmc/delivery.h>
#include <bmc/mailbox.h>
#include <bmc/protocol.h>
#include <bmc/test.h>
#include <bmc/vault.h>
#include <bmc/wire.h>
#include <filesystem>
#include <memory>
#include <string>

namespace {
// The same object with another nonce, which is its first 8 bytes.
bmc::Bytes minedAgain(bmc::Bytes object) {
    object[7] ^= 1;
    return object;
}

// Somebody who has joined a chan: their vault, their mailbox and the store of their node.
struct Reader {
    const int64_t expires = bmc::now() + 3600;
    const bmc::Identity writer = bmc::Protocol::identity("writer");
    std::string root, chan;
    bmc::Vault vault;
    bmc::Mailbox mailbox;
    std::unique_ptr<bmc::Cache> cache;
    std::unique_ptr<bmc::Delivery> delivery;

    Reader() : root(bmc::test::tempDir() + "/reader") {
        std::filesystem::create_directories(bmc::path(root));
        vault.create(root + "/v.bmvault", "mined-again");
        const auto key = vault.addMailboxKey();
        mailbox.create(root + "/m.bmmail", key, vault.mailboxKey(key));
        chan = vault.addChannel("the chan of the test of copies", "", "");
        cache = std::make_unique<bmc::Cache>(root);
        delivery = std::make_unique<bmc::Delivery>(root);
        mailbox.bindCache(cache->id());
    }
    // A letter to the chan. It carries no acknowledgment, as none there does.
    bmc::Bytes letter(int64_t until) const {
        return bmc::Wire::encodeMessage(writer, bmc::Wire::publicIdentity(vault.identities()[0]),
                                        "Hello", "Is anybody here?", until);
    }
    bmc::Bytes letter() const {
        return letter(expires);
    }
    bmc::Bytes post() const {
        return bmc::Wire::encodeBroadcast(writer, "News", "It is out.", expires);
    }
    void scan() {
        delivery->scan(*cache, mailbox, vault, bmc::now());
    }
    // The node gets the object, and it is read.
    void arrives(const bmc::Bytes &object) {
        const auto before = mailbox.checkpoint();
        fake::cacheObject(root, object);
        scan();
        CHECK_EQ(mailbox.checkpoint(), before + 1);
    }
    // Leaves the mailbox as version 0.9.0 does when it has read the object: the row names the
    // object, as its id, and nothing in it says what was signed.
    void wasReadByAnOlderVersion(const bmc::Bytes &object, const std::string &to,
                                 const std::string &subject, const std::string &body,
                                 const std::string &folder) {
        fake::cacheObject(root, object);
        mailbox.store(bmc::Protocol::inventoryHash(object), writer.address, to, subject, body,
                      mailbox.checkpoint() + 1, folder);
    }
    size_t stored() const {
        return mailbox.messages().size();
    }
};
} // namespace

TEST(a_letter_to_a_chan_is_stored_once_when_its_object_is_mined_again) {
    Reader r;
    const auto letter = r.letter();
    r.arrives(letter);
    CHECK_EQ(r.stored(), size_t(1));
    const auto id = r.mailbox.messages()[0].hash;
    r.mailbox.markRead(id);
    r.arrives(minedAgain(letter));
    CHECK_EQ(r.stored(), size_t(1));
    CHECK_EQ(r.mailbox.messages()[0].hash, id); // the letter the reader knows
    CHECK_EQ(r.mailbox.unreadLetters(), 0);     // and it is no news
}

TEST(a_post_is_stored_once_when_its_object_is_mined_again) {
    Reader r;
    r.mailbox.subscribe(r.writer.address, "The writer");
    const auto post = r.post();
    r.arrives(post);
    CHECK_EQ(r.stored(), size_t(1));
    r.arrives(minedAgain(post));
    CHECK_EQ(r.stored(), size_t(1));
}

// The posts that are here already when somebody subscribes are found by another pass.
TEST(a_late_subscription_finds_a_post_and_its_copy_as_one) {
    Reader r;
    const auto post = r.post();
    r.arrives(post);
    r.arrives(minedAgain(post));
    CHECK_EQ(r.stored(), size_t(0));
    r.mailbox.subscribe(r.writer.address, "The writer");
    r.scan();
    CHECK_EQ(r.stored(), size_t(1));
}

// Everybody who has joined a chan has its key, and so can encrypt a letter of somebody else anew:
// no byte of the object is the same then, and what the writer signed is.
TEST(a_letter_to_a_chan_is_stored_once_when_it_is_encrypted_again) {
    Reader r;
    const auto letter = r.letter();
    const auto again = r.letter();
    CHECK(letter != again);
    r.arrives(letter);
    r.arrives(again);
    CHECK_EQ(r.stored(), size_t(1));
}

TEST(the_same_words_sent_twice_are_two_letters) {
    Reader r;
    r.arrives(r.letter(r.expires));
    r.arrives(r.letter(r.expires + 1));
    CHECK_EQ(r.stored(), size_t(2));
}

TEST(a_copy_of_a_letter_in_the_trash_does_not_come_back_as_new) {
    Reader r;
    const auto letter = r.letter();
    r.arrives(letter);
    r.mailbox.moveMessage(r.mailbox.messages()[0].hash, "Trash");
    r.arrives(minedAgain(letter));
    CHECK_EQ(r.stored(), size_t(1));
    CHECK_EQ(r.mailbox.messages()[0].folder, std::string("Trash"));
}

TEST(a_letter_that_an_older_version_stored_is_known_in_its_copy) {
    Reader r;
    const auto letter = r.letter();
    r.wasReadByAnOlderVersion(letter, r.chan, "Hello", "Is anybody here?", "Channels");
    r.arrives(minedAgain(letter));
    CHECK_EQ(r.stored(), size_t(1));
    CHECK_EQ(r.mailbox.messages()[0].hash, bmc::Protocol::inventoryHash(letter));
}

TEST(a_post_that_an_older_version_stored_is_known_in_its_copy) {
    Reader r;
    r.mailbox.subscribe(r.writer.address, "The writer");
    const auto post = r.post();
    r.wasReadByAnOlderVersion(post, r.writer.address, "News", "It is out.", "Broadcasts");
    r.arrives(minedAgain(post));
    CHECK_EQ(r.stored(), size_t(1));
}

// The other pass meets the post again, and then its copy, which was passed by as long as nobody
// listened.
TEST(a_post_that_an_older_version_stored_and_its_copy_are_one_to_a_late_subscription) {
    Reader r;
    const auto post = r.post();
    r.wasReadByAnOlderVersion(post, r.writer.address, "News", "It is out.", "Broadcasts");
    r.arrives(minedAgain(post));
    CHECK_EQ(r.stored(), size_t(1));
    r.mailbox.subscribe(r.writer.address, "The writer");
    r.scan();
    CHECK_EQ(r.stored(), size_t(1));
}

// A letter from another client's mailbox names its object too, beside its id.
TEST(an_imported_letter_is_known_in_its_copy) {
    Reader r;
    const auto letter = r.letter();
    fake::cacheObject(r.root, letter);
    bmc::ImportedLetter imported;
    imported.id = "imported-1";
    imported.objectHash = bmc::Protocol::inventoryHash(letter);
    imported.sender = r.writer.address;
    imported.recipient = r.chan;
    imported.subject = "Hello";
    imported.body = "Is anybody here?";
    imported.folder = "Channels";
    imported.received = 1'700'000'000;
    CHECK_EQ(r.mailbox.importLetters({imported}).added, 1);
    r.scan();
    r.arrives(minedAgain(letter));
    CHECK_EQ(r.stored(), size_t(1));
    CHECK_EQ(r.mailbox.messages()[0].hash, std::string("imported-1"));
}

// The words alone do not make a copy: without the object of the older letter nobody can tell, and
// then a letter too many is better than one that is lost.
TEST(an_older_letter_with_the_same_words_is_another_letter) {
    Reader r;
    r.wasReadByAnOlderVersion(r.letter(r.expires - 1), r.chan, "Hello", "Is anybody here?",
                              "Channels");
    r.mailbox.store("of an object that the node has no more", r.writer.address, r.chan, "Hello",
                    "Is anybody here?", -1, "Channels");
    r.arrives(r.letter());
    CHECK_EQ(r.stored(), size_t(3));
}
