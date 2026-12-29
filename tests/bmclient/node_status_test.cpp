// The node's status.json: the keys the relay bridge writes, and what the reader does with a file
// that is missing, foreign or half-written.
#include <bmc/node_status.h>
#include <bmc/test.h>
#include <filesystem>

// The object src/relay_bridge.cpp writes, key for key (QJsonObject sorts them).
static const char *kFullStatus =
    R"({"attempts":1,"caught_up":true,"clock_off":-12,"eligible_addresses":3,)"
    R"("established_incoming":2,"established_outgoing":1,"known_addresses":4,)"
    R"("listen_port":8444,"lists":8,"object_bytes":2048,"objects":7,"peers":3,"pending":2,)"
    R"("pending_outgoing":5,"rejections":6,"setup_timeouts":9,"time":1700000000})";

TEST(the_counters_are_read) {
    const auto status = bmc::NodeStatus::parse(kFullStatus);
    CHECK(status.has_value());
    CHECK_EQ(status->time, int64_t(1700000000));
    CHECK_EQ(status->peers, 3);
    CHECK_EQ(status->pending, 2);
    CHECK_EQ(status->objects, int64_t(7));
    CHECK_EQ(status->objectBytes, int64_t(2048));
    CHECK_EQ(status->establishedOutgoing, 1);
    CHECK_EQ(status->pendingOutgoing, 5);
    CHECK_EQ(status->establishedIncoming, 2);
    CHECK_EQ(status->knownAddresses, 4);
    CHECK_EQ(status->eligibleAddresses, 3);
    CHECK_EQ(status->attempts, int64_t(1));
    CHECK_EQ(status->setupTimeouts, int64_t(9));
    CHECK_EQ(status->rejections, int64_t(6));
    CHECK_EQ(status->listenPort, 8444);
    CHECK_EQ(status->lists, 8);
    CHECK(status->caughtUp);
    CHECK_EQ(status->clockOff, int64_t(-12));
}

TEST(a_status_without_the_catching_up_has_caught_up_with_nothing) {
    const auto status = bmc::NodeStatus::parse(R"({"objects":7,"peers":3,"time":1700000000})");
    CHECK(status.has_value());
    CHECK_EQ(status->lists, 0);
    CHECK(!status->caughtUp);
    CHECK_EQ(status->clockOff, int64_t(0)); // nobody has told the node how late it is
}

// A peer can send any time, so the clock can be further off than an int holds.
TEST(a_clock_far_off_is_read_as_it_is) {
    const auto status =
        bmc::NodeStatus::parse(R"({"clock_off":-1097711627776,"objects":0,"time":1700000000})");
    CHECK(status.has_value());
    CHECK_EQ(status->clockOff, int64_t(-1097711627776));
}

TEST(a_status_without_objects_is_not_a_status) {
    // "objects" is the member Session::tick tests before it believes any of the rest.
    for (const char *text :
         {"", "{}", "[]", R"("objects")", R"({"time":5})", "{", "not json", R"({"objects":7)"})
        CHECK(!bmc::NodeStatus::parse(text).has_value());
}

TEST(a_member_of_another_type_reads_as_zero) {
    const auto status = bmc::NodeStatus::parse(
        R"({"objects":"lots","peers":"3","time":null,"listen_port":true,"lists":"3",)"
        R"("caught_up":1,"clock_off":"7200"})");
    CHECK(status.has_value()); // "objects" is there, of whatever type, so this is a status
    CHECK_EQ(status->objects, int64_t(0));
    CHECK_EQ(status->peers, 0);
    CHECK_EQ(status->time, int64_t(0));
    CHECK_EQ(status->listenPort, 0);
    CHECK_EQ(status->lists, 0);
    CHECK(!status->caughtUp);
    CHECK_EQ(status->clockOff, int64_t(0));
}

TEST(a_status_older_than_the_grace_is_not_fresh) {
    const auto status = *bmc::NodeStatus::parse(R"({"objects":0,"time":1000})");
    CHECK(status.fresh(1000));
    CHECK(status.fresh(1010));
    CHECK(!status.fresh(1011));
    // A status with no time at all is never fresh: the node has not said anything yet.
    CHECK(!bmc::NodeStatus::parse(R"({"objects":0})")->fresh(1000));
}

TEST(the_file_is_read_whole_and_a_missing_one_is_nothing) {
    const auto dir = std::filesystem::path(bmc::test::tempDir());
    const auto file = dir / "status.json";
    CHECK(!bmc::NodeStatus::fromFile(file).has_value());
    bmc::test::writeFile(file.string(),
                         bmc::view(std::string(R"({"objects":12,"listen_port":9000})")));
    const auto status = bmc::NodeStatus::fromFile(file);
    CHECK(status.has_value());
    CHECK_EQ(status->objects, int64_t(12));
    CHECK_EQ(status->listenPort, 9000);
    CHECK_EQ(status->peers, 0); // a member the file does not have
    bmc::test::writeFile(file.string(), bmc::view(std::string("garbage")));
    CHECK(!bmc::NodeStatus::fromFile(file).has_value());
}

TEST(the_peers_are_read) {
    const auto peers = bmc::parsePeers(
        R"([{"address":"127.0.0.1:8444","agent":"/x:1/","objects":3,"outgoing":true,)"
        R"("seconds":61,"tls":false},{"address":"bootstrap8444.bitmessage.org:8444",)"
        R"("agent":"","objects":0,"outgoing":false,"seconds":0,"tls":true}])");
    CHECK(peers.has_value());
    CHECK_EQ(peers->size(), size_t(2));
    const auto &first = peers->at(0), &second = peers->at(1);
    CHECK_EQ(first.address, std::string("127.0.0.1:8444"));
    CHECK_EQ(first.agent, std::string("/x:1/"));
    CHECK_EQ(first.objects, int64_t(3));
    CHECK_EQ(first.seconds, int64_t(61));
    CHECK(first.outgoing && !first.tls);
    CHECK_EQ(second.address, std::string("bootstrap8444.bitmessage.org:8444"));
    CHECK(!second.outgoing && second.tls);
}

TEST(peers_that_are_no_list_are_nothing) {
    for (const char *text : {"", "{}", "[", "not json", R"("peers")"})
        CHECK(!bmc::parsePeers(text).has_value());
    CHECK(bmc::parsePeers("[]")->empty());
    // An entry that is no object, or names no address, is no peer.
    CHECK(bmc::parsePeers(R"([1,"two",{},{"agent":"/x/"}])")->empty());
}

TEST(a_peers_file_longer_than_a_status_is_read_whole) {
    const auto dir = std::filesystem::path(bmc::test::tempDir());
    const auto file = dir / "peers.json";
    CHECK(bmc::readPeers(file).empty());
    std::string text = "[";
    for (int i = 0; i < 100; ++i)
        text += std::string(i ? "," : "") + R"({"address":"192.0.2.1:)" + std::to_string(i + 1) +
                R"(","agent":"/PyBitmessage:0.6.3.2/","objects":1,"outgoing":true,)" +
                R"("seconds":5,"tls":true})";
    text += "]";
    CHECK(text.size() > size_t(4096));
    bmc::test::writeFile(file.string(), bmc::view(text));
    CHECK_EQ(bmc::readPeers(file).size(), size_t(100));
    bmc::test::writeFile(file.string(), bmc::view(std::string("garbage")));
    CHECK(bmc::readPeers(file).empty());
}
