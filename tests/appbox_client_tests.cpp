#include "appbox_client.h"
#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QThread>
#include <cstdio>

namespace {
int failures = 0;

void check(bool ok, const char *what, int line) {
    if (!ok) {
        std::fprintf(stderr, "FAIL (line %d): %s\n", line, what);
        ++failures;
    }
}
#define CHECK(expr, msg) check((expr), (msg), __LINE__)
} // namespace

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    if (argc < 2) {
        std::fprintf(stderr, "Usage: %s <path-to-ynotbit>\n", argv[0]);
        return 2;
    }
    const QString ynotbitBin = QString::fromLocal8Bit(argv[1]);

    bm::AppboxClient client;
    client.setProgram(ynotbitBin, {"--appbox"});

    // 1. Ping starts ynotbit --appbox lazily and replies ok.
    const auto ping = client.request(QJsonObject{{"cmd", "ping"}});
    CHECK(ping.ok && ping.processRestarted && client.isRunning(),
          "ping starts ynotbit --appbox over pipe");
    const qint64 firstPid = client.processId();
    CHECK(firstPid > 0, "appbox child has a valid PID");

    // 2. Load a mini app and trigger an event over the real pipe.
    const QString code = R"(
        let n = 0;
        function draw(){ ynotbit.render({v:1,id:'c',blocks:[{type:'text',text:'count=' + n}]}); }
        draw();
        ynotbit.onEvent(e => { n += 1; ynotbit.send({n}, 'Step ' + n); draw(); });
    )";
    const auto loaded = client.request(QJsonObject{
        {"cmd", "load"},
        {"id", "counter"},
        {"from", "BM-a"},
        {"time", 1700000000},
        {"me", "BM-me"},
        {"lang", "en"},
        {"code", code},
    });
    CHECK(loaded.ok && !loaded.processRestarted, "load succeeds in same appbox process");
    CHECK(loaded.body.value("card")
                  .toObject()
                  .value("blocks")
                  .toArray()
                  .at(0)
                  .toObject()
                  .value("text")
                  .toString() == "count=0",
          "initial card returned across pipe");

    const auto ev = client.request(QJsonObject{
        {"cmd", "event"},
        {"id", "counter"},
        {"event", QJsonObject{{"type", "button"}, {"id", "inc"}, {"values", QJsonObject{}}}},
    });
    CHECK(ev.ok && ev.body.value("sends").toArray().size() == 1 &&
              ev.body.value("card")
                      .toObject()
                      .value("blocks")
                      .toArray()
                      .at(0)
                      .toObject()
                      .value("text")
                      .toString() == "count=1",
          "event runs across pipe and returns send + updated card");

    // 3. Endless loop & memory bomb fail cleanly without crashing the appbox child.
    const auto loop = client.request(QJsonObject{
        {"cmd", "load"},
        {"id", "bad1"},
        {"from", "BM-a"},
        {"time", 1},
        {"me", "BM-me"},
        {"lang", "en"},
        {"code", "while(true){}"},
    });
    CHECK(!loop.ok && client.isRunning() && client.processId() == firstPid,
          "endless loop is stopped inside QuickJS while appbox stays alive");

    const auto mem = client.request(QJsonObject{
        {"cmd", "load"},
        {"id", "bad2"},
        {"from", "BM-a"},
        {"time", 1},
        {"me", "BM-me"},
        {"lang", "en"},
        {"code", "let a=[]; for(let i=0;i<200;++i) a.push('x'.repeat(1048576));"},
    });
    CHECK(!mem.ok && client.isRunning() && client.processId() == firstPid,
          "memory bomb is stopped by 32 MB limit while appbox stays alive");

    // 4. Forced crash recovery: killing the child causes the next request to restart cleanly.
    client.killForTest();
    CHECK(!client.isRunning(), "child terminated after killForTest");
    const auto afterCrash = client.request(QJsonObject{{"cmd", "ping"}});
    CHECK(afterCrash.ok && afterCrash.processRestarted && client.isRunning() &&
              client.processId() != firstPid,
          "appbox automatically restarts after crash with a new PID");

    // 5. Idle exit: --idle-ms 250 exits cleanly on idle, then restarts transparently on next call.
    client.setProgram(ynotbitBin, {"--appbox", "--idle-ms", "250"});
    const auto idlePing1 = client.request(QJsonObject{{"cmd", "ping"}});
    CHECK(idlePing1.ok, "short-idle appbox responds");
    const qint64 idlePid = client.processId();
    QThread::msleep(500);
    const auto idlePing2 = client.request(QJsonObject{{"cmd", "ping"}});
    CHECK(idlePing2.ok && client.processId() != idlePid,
          "appbox exited after idle timeout and restarted on next call");

    // 6. Process timeout: if a single call takes longer than client's timeout, client kills child
    //    and reports "The app stopped", then recovers on the next request.
    client.setProgram(ynotbitBin, {"--appbox"});
    client.setTimeoutMs(80);
    const auto slow = client.request(QJsonObject{
        {"cmd", "load"},
        {"id", "slow"},
        {"from", "BM-a"},
        {"time", 1},
        {"me", "BM-me"},
        {"lang", "en"},
        {"code", "while(true){}"},
    });
    CHECK(!slow.ok && slow.error == "The app stopped" && !client.isRunning(),
          "unresponsive appbox is killed after timeout and reports 'The app stopped'");

    client.setTimeoutMs(int(appbox::kProcessTimeoutMs));
    const auto recovered = client.request(QJsonObject{{"cmd", "ping"}});
    CHECK(recovered.ok && recovered.processRestarted, "appbox recovers cleanly after timeout kill");

    // 7. OS sandbox active inside real ynotbit --appbox process.
    const auto sb = client.request(QJsonObject{{"cmd", "sandbox_status"}});
    CHECK(sb.ok && sb.body.value("sandboxed").toBool(false) &&
              !sb.body.value("backend").toString().isEmpty(),
          "real ynotbit --appbox runs inside active OS sandbox");

    // 8. Real ynotbit --appbox --sandbox-test verifies network sockets fail inside sandbox.
    {
        appbox::SandboxedChild probe;
        std::string startErr;
        CHECK(probe.start(ynotbitBin.toUtf8().toStdString(), {"--appbox", "--sandbox-test"},
                          /*sandboxed=*/true, startErr),
              "spawn real ynotbit --appbox --sandbox-test");
        std::string line;
        char ch = 0;
        while (probe.readExact(&ch, 1, 5000)) {
            if (ch == '\n')
                break;
            if (ch != '\r')
                line.push_back(ch);
        }
        int exitCode = -1;
        CHECK(probe.waitForExit(5000, &exitCode), "ynotbit --sandbox-test exits cleanly");
        CHECK(exitCode == 0 && line.find("\"networkBlocked\":true") != std::string::npos &&
                  line.find("\"sandboxed\":true") != std::string::npos,
              "real ynotbit --appbox blocks network sockets in OS sandbox");
    }

    // 9. Fail-closed vs developer-mode exception when sandbox fails.
    client.setAllowUnsandboxed(false);
    client.setProgram(ynotbitBin, {"--appbox", "--force-sandbox-fail"});
    const auto failClosed = client.request(QJsonObject{
        {"cmd", "load"},
        {"id", "fc"},
        {"from", "BM-a"},
        {"time", 1},
        {"me", "BM-me"},
        {"lang", "en"},
        {"code", "ynotbit.render({v:1,id:'fc',blocks:[]});"},
    });
    CHECK(!failClosed.ok && failClosed.error.contains("sandbox", Qt::CaseInsensitive),
          "normal mode fails closed and explains why when sandbox setup fails");

    client.setAllowUnsandboxed(true);
    const auto devOk = client.request(QJsonObject{
        {"cmd", "load"},
        {"id", "fc"},
        {"from", "BM-a"},
        {"time", 1},
        {"me", "BM-me"},
        {"lang", "en"},
        {"code", "ynotbit.render({v:1,id:'fc',blocks:[{type:'text',text:'dev'}]});"},
    });
    CHECK(devOk.ok, "developer mode allows running when sandbox setup fails");

    client.stop();
    if (failures > 0) {
        std::fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    std::printf("PASS appbox_client_tests\n");
    return 0;
}
