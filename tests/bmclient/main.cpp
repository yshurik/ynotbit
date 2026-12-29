// Runs the tests registered by bmc/test.h. A suite is the tests of one file.
//   bmclient_tests                                 all of them
//   bmclient_tests --suite groups_chat,delivery    only these suites; `groups_*` takes all that
//                                                  begin so
//   bmclient_tests --skip node_supervisor          all but these
//   bmclient_tests --filter text                   those with this in their name
//   bmclient_tests --part 2/4                      every fourth of what is left, from the second on
//   bmclient_tests --stop                          ends at the first that fails
//   bmclient_tests --list, --suites                only shows what the rest of the line takes
#include <bmc/clock.h>
#include <bmc/test.h>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <exception>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace {
std::vector<std::string> split(std::string_view names) {
    std::vector<std::string> found;
    while (!names.empty()) {
        const auto comma = names.find(',');
        found.emplace_back(names.substr(0, comma));
        names.remove_prefix(comma == names.npos ? names.size() : comma + 1);
    }
    return found;
}
bool matches(const std::string &suite, const std::string &name) {
    return name.ends_with('*') ? suite.starts_with(name.substr(0, name.size() - 1)) : suite == name;
}
bool among(const std::string &suite, const std::vector<std::string> &names) {
    for (const auto &name : names)
        if (matches(suite, name))
            return true;
    return false;
}
// A name with a slip in it must not pass for a suite whose tests are all well.
bool known(const std::vector<std::string> &names) {
    for (const auto &name : names) {
        bool found = false;
        for (const auto &c : bmc::test::cases())
            found = found || matches(c.suite, name);
        if (!found) {
            std::printf("there is no suite %s (--suites lists them)\n", name.c_str());
            return false;
        }
    }
    return true;
}
} // namespace

int main(int argc, char **argv) {
    const char *filter = nullptr;
    std::vector<std::string> only, skip;
    bool list = false, suites = false, stop = false;
    int part = 1, parts = 1;
    for (int i = 1; i < argc; ++i) {
        const std::string_view option = argv[i];
        const bool more = i + 1 < argc;
        if (option == "--list") {
            list = true;
        } else if (option == "--suites") {
            suites = true;
        } else if (option == "--stop") {
            stop = true;
        } else if (option == "--filter" && more) {
            filter = argv[++i];
        } else if (option == "--suite" && more) {
            only = split(argv[++i]);
        } else if (option == "--skip" && more) {
            skip = split(argv[++i]);
        } else if (option == "--part" && more) {
            if (std::sscanf(argv[++i], "%d/%d", &part, &parts) != 2 || part < 1 || part > parts) {
                std::puts("--part takes a part and how many there are, as 1/4");
                return 2;
            }
        } else {
            std::printf("%s is no option, or something is missing after it\n", argv[i]);
            return 2;
        }
    }
    if (!known(only) || !known(skip))
        return 2;
    std::vector<const bmc::test::Case *> chosen;
    int seen = 0;
    for (const auto &c : bmc::test::cases())
        if ((only.empty() || among(c.suite, only)) && !among(c.suite, skip) &&
            (!filter || std::strstr(c.name, filter)) && seen++ % parts == part - 1)
            chosen.push_back(&c);
    if (list) {
        for (const auto *c : chosen)
            std::puts(c->name);
        return 0;
    }
    if (suites) {
        std::map<std::string, int> tests;
        for (const auto *c : chosen)
            ++tests[c->suite];
        for (const auto &[suite, count] : tests)
            std::printf("%4d %s\n", count, suite.c_str());
        return 0;
    }
    int ran = 0, failed = 0;
    for (const auto *c : chosen) {
        ++ran;
        const auto started = std::chrono::steady_clock::now();
        // A test that takes seconds says so: a search for a nonce is random, and a runner that is
        // slow shows it here before it shows it as a deadline.
        const auto took = [&] {
            const auto seconds =
                std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
            char text[32] = "";
            if (seconds >= 5)
                std::snprintf(text, sizeof text, " (%.1f s)", seconds);
            return std::string(text);
        };
        try {
            c->run();
            std::printf("PASS %s%s\n", c->name, took().c_str());
        } catch (const bmc::test::Failure &f) {
            ++failed;
            // A test that failed part way through may have left a clock of its own behind, and
            // every test after it would run on that clock.
            bmc::setClockForTesting(nullptr);
            std::printf("FAIL %s%s: %s\n", c->name, took().c_str(), f.message.c_str());
        } catch (const std::exception &e) {
            ++failed;
            bmc::setClockForTesting(nullptr);
            std::printf("FAIL %s%s: unexpected exception: %s\n", c->name, took().c_str(), e.what());
        }
        std::fflush(stdout);
        if (failed && stop)
            break;
    }
    std::printf("%d run, %d failed\n", ran, failed);
    return ran == 0 || failed ? 1 : 0;
}
