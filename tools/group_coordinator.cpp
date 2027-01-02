// Headless group coordinator daemon built on bmbot (docs/groups.md, "Coordinator on a server").
// Runs a group's coordinator from the file saved by ynotbit ("Save the file..."), without holding
// the owner's identity keys. Does nothing until a state names its file, then publishes states,
// rotates keys, applies statements and owner orders, and forwards private join requests. Exits
// cleanly when the owner takes the coordinator back ("Run it here"), saves a new server file, or
// closes the group.
//
//   cmake --build build --target group_coordinator bmnode
//   build/group_coordinator --file friends-coordinator.json --data-dir /var/lib/friends-coord \
//                           --public --listen --log coord.log --status-file status.json
#include "rotating_log.h"
#include <bmbot.h>
#include <bmc/json.h>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>
#include <unistd.h>

namespace {
volatile std::sig_atomic_t interrupted = 0;
namespace fs = std::filesystem;

void handleSignal(int) {
    interrupted = 1;
}

std::string timestamp() {
    const std::time_t now = std::time(nullptr);
    std::tm local{};
    localtime_r(&now, &local);
    char text[32];
    std::strftime(text, sizeof text, "%Y-%m-%d %H:%M:%S ", &local);
    return text;
}

class Logger {
  public:
    void open(const std::string &path) {
        if (!file_.open(path))
            std::cerr << "cannot write the log " << path << "\n";
    }
    void say(const std::string &message) {
        const auto line = timestamp() + message;
        std::cout << line << std::endl;
        file_.write(line);
    }

  private:
    tools::RotatingLog file_;
};

bool writeFileAtomic(const std::string &path, const std::string &content) {
    const std::string tmp = path + ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out)
            return false;
        out << content;
        if (!out)
            return false;
    }
    std::error_code ec;
    fs::rename(tmp, path, ec);
    return !ec;
}

int checkStatusFile(const std::string &path, int maxAge, int minPeers) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        std::cerr << "cannot read status file: " << path << "\n";
        return 1;
    }
    std::string raw(std::istreambuf_iterator<char>(in), {});
    const auto doc = bmc::json::parse(raw);
    if (!doc || !doc->isObject()) {
        std::cerr << "invalid JSON in status file\n";
        return 1;
    }
    const int64_t now = std::time(nullptr);
    const int64_t ts = doc->at("time").toInteger(0);
    if (now - ts > maxAge) {
        std::cerr << "status file is too old (" << (now - ts) << " s)\n";
        return 1;
    }
    const auto &node = doc->at("node");
    const int64_t peers = node.isObject() ? node.at("peers").toInteger(0) : 0;
    if (peers < minPeers) {
        std::cerr << "too few peers (" << peers << " < " << minPeers << ")\n";
        return 1;
    }
    return 0;
}

void printUsage() {
    std::cout
        << "Usage: group_coordinator --file <coordinator.json> --data-dir <dir> [options]\n"
        << "  --file <path>          coordinator file exported by ynotbit (required)\n"
        << "  --data-dir <dir>       storage directory for vault, mailbox, and node (required)\n"
        << "  --peer <ip:port>       peer to connect to (default 127.0.0.1:8444 unless --public)\n"
        << "  --public               join the public Bitmessage network\n"
        << "  --listen               accept incoming peer connections (with --public)\n"
        << "  --port <n>             listen port (default 8444)\n"
        << "  --proxy <ip:port>      SOCKS5 proxy (e.g. Tor 127.0.0.1:9050)\n"
        << "  --max-outgoing <n>     outgoing peers target (default 8; 12 with --public)\n"
        << "  --max-incoming <n>     incoming peers limit (default 8; 24 with --public)\n"
        << "  --watchdog <minutes>   restart node with no peers for this long (0 never)\n"
        << "  --hang <seconds>       abort if driver loop stalls this long (default 120)\n"
        << "  --retention-mb <n>     node cache size cap in MB (default 2048)\n"
        << "  --retention-days <n>   node cache age cap in days (default 90)\n"
        << "  --node-bin <path>      path to bmnode (\"\" to use an external node)\n"
        << "  --nickbot <BM-...>     nickbot address for registering the group's +name\n"
        << "  --log <file>           write rotated log file\n"
        << "  --status-file <file>   write status JSON every 10 seconds\n"
        << "  --check <status-file> [--max-age <sec>] [--peers <n>]\n"
        << "                         health check mode\n";
}
} // namespace

int main(int argc, char **argv) {
    std::string coordFile, dataDir, peer, proxy, nodeBin = "auto", nickbot, logPath, statusFile;
    std::string checkPath;
    bool publicNet = false, listen = false, peerSet = false;
    int port = 0, maxOut = 0, maxIn = 0, watchdog = -1, hang = 120;
    int retentionMB = 2048, retentionDays = 90;
    int checkMaxAge = 60, checkPeers = 1;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        const auto need = [&](const char *flag) -> std::string {
            if (i + 1 >= argc) {
                std::cerr << flag << " requires a value\n";
                std::exit(2);
            }
            return argv[++i];
        };
        if (arg == "-h" || arg == "--help") {
            printUsage();
            return 0;
        } else if (arg == "--file") {
            coordFile = need("--file");
        } else if (arg == "--data-dir") {
            dataDir = need("--data-dir");
        } else if (arg == "--peer") {
            peer = need("--peer");
            peerSet = true;
        } else if (arg == "--public") {
            publicNet = true;
        } else if (arg == "--listen") {
            listen = true;
        } else if (arg == "--port") {
            port = std::atoi(need("--port").c_str());
        } else if (arg == "--proxy") {
            proxy = need("--proxy");
        } else if (arg == "--max-outgoing") {
            maxOut = std::atoi(need("--max-outgoing").c_str());
        } else if (arg == "--max-incoming") {
            maxIn = std::atoi(need("--max-incoming").c_str());
        } else if (arg == "--watchdog") {
            watchdog = std::atoi(need("--watchdog").c_str());
        } else if (arg == "--hang") {
            hang = std::atoi(need("--hang").c_str());
        } else if (arg == "--retention-mb") {
            retentionMB = std::atoi(need("--retention-mb").c_str());
        } else if (arg == "--retention-days") {
            retentionDays = std::atoi(need("--retention-days").c_str());
        } else if (arg == "--node-bin") {
            nodeBin = need("--node-bin");
        } else if (arg == "--nickbot") {
            nickbot = need("--nickbot");
        } else if (arg == "--log") {
            logPath = need("--log");
        } else if (arg == "--status-file") {
            statusFile = need("--status-file");
        } else if (arg == "--check") {
            checkPath = need("--check");
        } else if (arg == "--max-age") {
            checkMaxAge = std::atoi(need("--max-age").c_str());
        } else if (arg == "--peers") {
            checkPeers = std::atoi(need("--peers").c_str());
        } else {
            std::cerr << "unknown option: " << arg << "\n";
            return 2;
        }
    }

    if (!checkPath.empty())
        return checkStatusFile(checkPath, checkMaxAge, checkPeers);

    if (coordFile.empty() || dataDir.empty()) {
        std::cerr << "--file and --data-dir are required\n";
        printUsage();
        return 2;
    }

    if (!peerSet && !publicNet && !nodeBin.empty())
        peer = "127.0.0.1:8444";
    if (watchdog < 0)
        watchdog = publicNet ? 15 : 0;
    if (maxOut == 0)
        maxOut = publicNet ? 12 : 8;
    if (maxIn == 0)
        maxIn = publicNet ? 24 : 8;

    Logger log;
    if (!logPath.empty())
        log.open(logPath);

    std::signal(SIGINT, handleSignal);
    std::signal(SIGTERM, handleSignal);

    std::ostringstream cfg;
    cfg << "{"
        << "\"data_dir\":" << bmc::json::quote(dataDir) << ","
        << "\"coordinator_file\":" << bmc::json::quote(coordFile) << ","
        << "\"hang_seconds\":" << hang;
    if (!nickbot.empty())
        cfg << ",\"nickbot\":" << bmc::json::quote(nickbot);
    cfg << ",\"node\":{"
        << "\"bin\":" << bmc::json::quote(nodeBin) << ","
        << "\"peer\":" << bmc::json::quote(peer) << ","
        << "\"proxy\":" << bmc::json::quote(proxy) << ","
        << "\"public\":" << (publicNet ? "true" : "false") << ","
        << "\"listen\":" << (listen ? "true" : "false") << ","
        << "\"port\":" << port << ","
        << "\"max_outgoing\":" << maxOut << ","
        << "\"max_incoming\":" << maxIn << ","
        << "\"watchdog_minutes\":" << watchdog << ","
        << "\"retention_mb\":" << retentionMB << ","
        << "\"retention_days\":" << retentionDays << "}}";

    bmbot *bot = nullptr;
    char *err = nullptr;
    if (bmbot_open(cfg.str().c_str(), &bot, &err) != BMBOT_OK) {
        log.say(std::string("Failed to start coordinator: ") + (err ? err : "unknown error"));
        bmbot_free(err);
        return 1;
    }

    log.say("Group coordinator started");
    int64_t lastStatusAt = 0;

    while (!interrupted) {
        char *ev = nullptr;
        char *evErr = nullptr;
        const int rc = bmbot_next(bot, 1000, &ev, &evErr);
        if (rc == BMBOT_OK && ev) {
            if (const auto doc = bmc::json::parse(ev); doc && doc->isObject()) {
                if (doc->at("kind").toString() == "note")
                    log.say(doc->at("text").toString());
            }
            bmbot_free(ev);
        } else if (rc < 0) {
            log.say(std::string("Event loop error: ") + (evErr ? evErr : "unknown"));
            bmbot_free(evErr);
            break;
        } else {
            bmbot_free(evErr);
        }

        const int64_t now = std::time(nullptr);
        if (!statusFile.empty() && now - lastStatusAt >= 10) {
            char *st = nullptr;
            char *stErr = nullptr;
            if (bmbot_status(bot, &st, &stErr) == BMBOT_OK && st) {
                writeFileAtomic(statusFile, st);
                bmbot_free(st);
            }
            bmbot_free(stErr);
            lastStatusAt = now;
        }

        char *gs = nullptr;
        char *gsErr = nullptr;
        if (bmbot_group_status(bot, &gs, &gsErr) == BMBOT_OK && gs) {
            const auto doc = bmc::json::parse(gs);
            const bool stopped = doc && doc->isObject() && doc->at("state").toString() == "stopped";
            bmbot_free(gs);
            bmbot_free(gsErr);
            if (stopped) {
                log.say("Coordinator is no longer active for this group; shutting down.");
                break;
            }
        } else {
            bmbot_free(gs);
            bmbot_free(gsErr);
        }
    }

    if (!statusFile.empty()) {
        char *st = nullptr;
        char *stErr = nullptr;
        if (bmbot_status(bot, &st, &stErr) == BMBOT_OK && st) {
            writeFileAtomic(statusFile, st);
            bmbot_free(st);
        }
        bmbot_free(stErr);
    }

    bmbot_close(bot);
    log.say("Group coordinator stopped");
    return 0;
}
