#include <appbox/appbox.h>
#include <appbox/sandbox.h>
#include <bmc/json.h>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace {
int failures = 0;

void check(bool ok, const char *what, int line) {
    if (!ok) {
        std::fprintf(stderr, "FAIL (line %d): %s\n", line, what);
        ++failures;
    }
}
#define CHECK(expr, msg) check((expr), (msg), __LINE__)

std::optional<bmc::json::Value> sendFramed(appbox::SandboxedChild &child, std::string_view req) {
    const std::string framed = appbox::encodeFrame(req);
    if (!child.writeAll(framed.data(), framed.size(), 2000))
        return std::nullopt;
    uint8_t header[4];
    if (!child.readExact(header, 4, 2000))
        return std::nullopt;
    const uint32_t len = (uint32_t(header[0]) << 24) | (uint32_t(header[1]) << 16) |
                         (uint32_t(header[2]) << 8) | uint32_t(header[3]);
    if (len == 0 || len > appbox::kMaxFrameBytes)
        return std::nullopt;
    std::string payload(len, '\0');
    if (!child.readExact(payload.data(), len, 2000))
        return std::nullopt;
    return bmc::json::parse(payload);
}
} // namespace

int main(int argc, char **argv) {
    // Child helper mode: re-enters the real appbox pipe / sandbox self-test.
    for (int i = 1; i < argc; ++i) {
        if (std::string_view(argv[i]) == "--child-probe")
            return appbox::runAppboxPipe(argc, argv);
    }

    const std::string selfExe = argv[0];

    // 1. Real OS sandbox probe: enters Seatbelt (macOS), seccomp-bpf (Linux), or capability-free
    //    AppContainer (Windows), verifies sockets/network (and io_uring on Linux) fail, and
    //    confirms QuickJS still executes cleanly inside the sandbox.
    {
        appbox::SandboxedChild child;
        std::string startErr;
        CHECK(
            child.start(selfExe, {"--child-probe", "--sandbox-test"}, /*sandboxed=*/true, startErr),
            "spawn sandboxed child for network probe");
        if (!startErr.empty())
            std::fprintf(stderr, "startErr: %s\n", startErr.c_str());

        std::string line;
        char ch = 0;
        while (child.readExact(&ch, 1, 5000)) {
            if (ch == '\n')
                break;
            if (ch != '\r')
                line.push_back(ch);
        }
        int exitCode = -1;
        CHECK(child.waitForExit(5000, &exitCode), "sandbox probe child exits cleanly");
        const auto parsed = bmc::json::parse(line);
        CHECK(parsed.has_value() && parsed->isObject(), "sandbox probe outputs JSON summary");
        if (parsed && parsed->isObject()) {
            const bool sandboxed = parsed->at("sandboxed").toBool(false);
            const bool blocked = parsed->at("networkBlocked").toBool(false);
            const bool jsOk = parsed->at("jsOk").toBool(false);
            if (!sandboxed || !blocked || !jsOk || exitCode != 0)
                std::fprintf(stderr, "sandbox probe output: %s (exit=%d)\n", line.c_str(),
                             exitCode);
            CHECK(sandboxed, "OS sandbox is active inside child");
            CHECK(blocked, "socket/network access is blocked by OS sandbox");
            CHECK(jsOk, "QuickJS engine runs inside active OS sandbox");
            CHECK(exitCode == 0, "sandbox probe returns exit code 0");
        }
    }

    // 2. Fail-closed behavior: when sandbox setup fails in normal mode, appbox refuses to run JS
    //    and explains why.
    {
        appbox::SandboxedChild child;
        std::string startErr;
        CHECK(child.start(selfExe, {"--child-probe", "--force-sandbox-fail"}, /*sandboxed=*/false,
                          startErr),
              "spawn child simulating sandbox failure");
        const auto loadReply = sendFramed(
            child,
            R"({"cmd":"load","id":"x","from":"BM-a","time":1,"me":"BM-a","lang":"en","code":"ynotbit.render({v:1,id:'x',blocks:[]});"})");
        CHECK(loadReply.has_value() && !loadReply->at("ok").toBool(true),
              "load fails closed when sandbox cannot be set up");
        if (loadReply) {
            const std::string err = loadReply->at("error").toString();
            CHECK(err.find("sandbox") != std::string::npos &&
                      err.find("Simulated sandbox failure") != std::string::npos,
                  "fail-closed reply explains why sandbox could not be set up");
        }
        const auto statusReply = sendFramed(child, R"({"cmd":"sandbox_status"})");
        CHECK(statusReply.has_value() && statusReply->at("ok").toBool(false) &&
                  !statusReply->at("sandboxed").toBool(true),
              "sandbox_status reports sandboxed=false on failure");
        child.closeStdin();
        child.waitForExit(2000);
    }

    // 3. Developer-mode exception: --allow-unsandboxed permits running when sandbox fails.
    {
        appbox::SandboxedChild child;
        std::string startErr;
        CHECK(child.start(selfExe, {"--child-probe", "--force-sandbox-fail", "--allow-unsandboxed"},
                          /*sandboxed=*/false, startErr),
              "spawn child with developer-mode unsandboxed exception");
        const auto loadReply = sendFramed(
            child,
            R"({"cmd":"load","id":"x","from":"BM-a","time":1,"me":"BM-a","lang":"en","code":"ynotbit.render({v:1,id:'x',blocks:[{type:'text',text:'dev-ok'}]});"})");
        CHECK(loadReply.has_value() && loadReply->at("ok").toBool(false),
              "developer-mode --allow-unsandboxed runs JS despite sandbox failure");
        child.closeStdin();
        child.waitForExit(2000);
    }

    if (failures > 0) {
        std::fprintf(stderr, "%d failure(s) in appbox_sandbox_tests\n", failures);
        return 1;
    }
    std::printf("PASS appbox_sandbox_tests\n");
    return 0;
}
