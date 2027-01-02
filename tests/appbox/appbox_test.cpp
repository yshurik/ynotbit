#include <appbox/appbox.h>
#include <bmc/json.h>
#include <chrono>
#include <cstdio>
#include <string>

namespace {
int failures = 0;

void check(bool ok, const char *what, int line) {
    if (!ok) {
        std::fprintf(stderr, "FAIL (line %d): %s\n", line, what);
        ++failures;
    }
}
#define CHECK(expr, msg) check((expr), (msg), __LINE__)

bmc::json::Value call(appbox::Engine &eng, const std::string &req) {
    const std::string resp = eng.handleRequest(req);
    const auto parsed = bmc::json::parse(resp);
    if (!parsed || !parsed->isObject()) {
        std::fprintf(stderr, "Invalid JSON reply: %s\n", resp.c_str());
        ++failures;
        return {};
    }
    return *parsed;
}

std::string loadReq(const std::string &id, const std::string &code,
                    const std::string &extraFields = {}) {
    std::string out = "{\"cmd\":\"load\",\"id\":";
    out += bmc::json::quote(id);
    out += ",\"from\":\"BM-author\",\"time\":1700000000,\"me\":\"BM-me\",\"lang\":\"en\",\"code\":";
    out += bmc::json::quote(code);
    if (!extraFields.empty()) {
        out += ',';
        out += extraFields;
    }
    out += '}';
    return out;
}

void testEndlessLoopStopped() {
    appbox::Engine eng;
    const auto t0 = std::chrono::steady_clock::now();
    const auto r = call(eng, loadReq("loop", "while (true) {}"));
    const auto elapsedMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0)
            .count();
    CHECK(!r.at("ok").toBool(), "endless loop fails");
    CHECK(r.at("error").toString().find("timed out") != std::string::npos,
          "endless loop reports timeout");
    CHECK(elapsedMs >= 150 && elapsedMs < 1500, "endless loop stopped near 200 ms");

    // Infinite microtask loop must also time out under the same budget.
    const auto r2 =
        call(eng, loadReq("micro", "function spin(){ Promise.resolve().then(spin); } spin();"));
    CHECK(!r2.at("ok").toBool(), "infinite promise microtask loop fails");
}

void testMemoryBombAndStackOverflow() {
    appbox::Engine eng;
    const auto rMem = call(
        eng,
        loadReq("mem",
                "const a = []; for (let i = 0; i < 200; ++i) a.push('x'.repeat(1024 * 1024));"));
    CHECK(!rMem.at("ok").toBool(), "memory bomb stopped by 32 MB limit");

    const auto rStack = call(eng, loadReq("stk", "function f(n){ return 1 + f(n + 1); } f(0);"));
    CHECK(!rStack.at("ok").toBool(), "deep recursion stopped by 1 MB stack limit");
}

void testForbiddenGlobalsAbsent() {
    appbox::Engine eng;
    const std::string code = R"(
        const forbidden = ['std', 'os', 'bjson', 'fetch', 'XMLHttpRequest', 'require', 'setTimeout', 'setInterval'];
        const found = forbidden.filter(k => typeof globalThis[k] !== 'undefined');
        ynotbit.render({
            v: 1,
            id: 'sec',
            blocks: [{ type: 'text', text: found.length === 0 ? 'clean' : found.join(',') }]
        });
    )";
    const auto r = call(eng, loadReq("sec", code));
    CHECK(r.at("ok").toBool(), "forbidden-globals probe succeeds");
    CHECK(r.at("card").at("blocks").items().size() == 1 &&
              r.at("card").at("blocks").items()[0].at("text").toString() == "clean",
          "no std, os, bjson, fetch, XMLHttpRequest, require, or timers exist");
}

void testApi1LifecycleAndStorage() {
    appbox::Engine eng;
    const std::string code = R"(
        let votes = 0;
        function draw() {
            ynotbit.render({
                v: 1,
                id: 'poll',
                blocks: [
                    { type: 'text', text: ynotbit.lang + ':' + ynotbit.me.address + ':' + votes },
                    { type: 'button', id: 'vote', text: 'Vote' }
                ]
            });
        }
        console.log('loaded', ynotbit.instance.id, ynotbit.storage.get('draft'));
        // Two renders in one batch: only the last card is returned.
        ynotbit.render({ v: 1, id: 'first', blocks: [{ type: 'text', text: 'stale' }] });
        draw();
        ynotbit.onUpdate(u => {
            votes += u.payload.delta || 0;
            draw();
        });
        ynotbit.onEvent(ev => {
            if (ev.id === 'vote') {
                ynotbit.storage.set('draft', ev.values.note || 'ok');
                ynotbit.send({ delta: 1 }, 'Voted');
                ynotbit.openChat();
            }
        });
        ynotbit.onSnapshot(() => [{ votes }]);
    )";

    const auto rLoad = call(eng, loadReq("inst-1", code, "\"storage\":{\"draft\":\"saved\"}"));
    CHECK(rLoad.at("ok").toBool(), "load succeeds");
    CHECK(rLoad.at("card").at("id").toString() == "poll", "only last rendered card returned");
    CHECK(rLoad.at("logs").items().size() == 1 &&
              rLoad.at("logs").items()[0].toString() == "loaded inst-1 saved",
          "console.log and initial storage.get work");

    // Apply updates batch
    const auto rUpd = call(
        eng,
        R"({"cmd":"updates","id":"inst-1","updates":[{"from":"BM-a","self":false,"time":1,"payload":{"delta":2},"snapshot":false},{"from":"BM-b","self":true,"time":2,"payload":{"delta":3},"snapshot":false}]})");
    CHECK(rUpd.at("ok").toBool(), "updates batch succeeds");
    CHECK(rUpd.at("card").at("blocks").items()[0].at("text").toString() == "en:BM-me:5",
          "updates update state and redraw");

    // Trigger event
    const auto rEv = call(
        eng,
        R"({"cmd":"event","id":"inst-1","event":{"type":"button","id":"vote","values":{"note":"hi"}}})");
    CHECK(rEv.at("ok").toBool(), "event succeeds");
    CHECK(rEv.at("openChat").toBool(), "openChat flag returned from onEvent");
    CHECK(rEv.at("storageWrites").at("draft").toString() == "hi", "storageWrites captures updates");
    CHECK(rEv.at("sends").items().size() == 1 &&
              rEv.at("sends").items()[0].at("payload").at("delta").toInteger() == 1 &&
              rEv.at("sends").items()[0].at("words").toString() == "Voted",
          "send returns payload and words");

    // Snapshot
    const auto rSnap = call(eng, R"({"cmd":"snapshot","id":"inst-1"})");
    CHECK(rSnap.at("ok").toBool() && rSnap.at("pages").items().size() == 1 &&
              rSnap.at("pages").items()[0].at("votes").toInteger() == 5,
          "onSnapshot returns snapshot pages");

    // Storage 256 KiB limit
    const auto rBigStore =
        call(eng, loadReq("bigst", "ynotbit.storage.set('huge', 'a'.repeat(300000));"));
    CHECK(!rBigStore.at("ok").toBool(), "storage exceeding 256 KiB fails");

    // Feed reader mode: me === null and readOnly blocks send
    const auto rReader = call(
        eng,
        R"({"cmd":"load","id":"feed-r","from":"BM-shop","time":1,"me":null,"lang":"en","readOnly":true,"code":"ynotbit.onEvent(() => ynotbit.send({x:1})); ynotbit.render({v:1,blocks:[{type:'text',text:String(ynotbit.me)}]});"})");
    CHECK(rReader.at("ok").toBool() &&
              rReader.at("card").at("blocks").items()[0].at("text").toString() == "null",
          "Feed reader sees ynotbit.me === null");
    const auto rReaderEv = call(
        eng, R"({"cmd":"event","id":"feed-r","event":{"type":"button","id":"b","values":{}}})");
    CHECK(!rReaderEv.at("ok").toBool(), "Feed reader cannot call ynotbit.send");
}

void testSendLimitsAndHourlyRate() {
    int64_t nowMs = 1000000;
    appbox::Engine eng([&] { return nowMs; });

    // send outside onEvent fails
    const auto rOut = call(eng, loadReq("s-out", "ynotbit.send({a:1});"));
    CHECK(!rOut.at("ok").toBool(), "send during load fails");

    // send inside onUpdate fails
    const auto rUpdLoad =
        call(eng, loadReq("s-upd", "ynotbit.onUpdate(() => ynotbit.send({a:1}));"));
    CHECK(rUpdLoad.at("ok").toBool(), "load with onUpdate send handler succeeds");
    const auto rUpd = call(
        eng,
        R"({"cmd":"updates","id":"s-upd","updates":[{"from":"BM-a","self":false,"time":1,"payload":{},"snapshot":false}]})");
    CHECK(!rUpd.at("ok").toBool(), "send inside onUpdate fails");

    // Twice in one event fails (default chat limit = 1)
    const auto rTwiceLoad =
        call(eng, loadReq("s-twice",
                          "ynotbit.onEvent(() => { ynotbit.send({a:1}); ynotbit.send({a:2}); });"));
    CHECK(rTwiceLoad.at("ok").toBool(), "load twice-send app");
    const auto rTwice = call(
        eng, R"({"cmd":"event","id":"s-twice","event":{"type":"button","id":"b","values":{}}})");
    CHECK(!rTwice.at("ok").toBool(), "second send in one chat event fails");

    // > 16 KiB payload fails
    const auto rBigLoad =
        call(eng, loadReq("s-big", "ynotbit.onEvent(() => ynotbit.send({s: 'x'.repeat(17000)}));"));
    CHECK(rBigLoad.at("ok").toBool(), "load big-payload app");
    const auto rBig =
        call(eng, R"({"cmd":"event","id":"s-big","event":{"type":"button","id":"b","values":{}}})");
    CHECK(!rBig.at("ok").toBool(), "send payload over 16 KiB fails");

    // > 200-char words fails
    const auto rWordsLoad = call(
        eng, loadReq("s-words", "ynotbit.onEvent(() => ynotbit.send({a:1}, 'w'.repeat(201)));"));
    CHECK(rWordsLoad.at("ok").toBool(), "load long-words app");
    const auto rWords = call(
        eng, R"({"cmd":"event","id":"s-words","event":{"type":"button","id":"b","values":{}}})");
    CHECK(!rWords.at("ok").toBool(), "send words over 200 chars fails");

    // 30 sends per hour limit + recovery after 1 hour
    const auto rRateLoad =
        call(eng, loadReq("s-rate", "ynotbit.onEvent(e => ynotbit.send({n: e.id}));"));
    CHECK(rRateLoad.at("ok").toBool(), "load rate-limit app");
    for (int i = 0; i < 30; ++i) {
        nowMs += 1000;
        const auto r = call(
            eng, R"({"cmd":"event","id":"s-rate","event":{"type":"button","id":"b","values":{}}})");
        CHECK(r.at("ok").toBool(), "send within 30/hour limit succeeds");
    }
    nowMs += 1000;
    const auto r31 = call(
        eng, R"({"cmd":"event","id":"s-rate","event":{"type":"button","id":"b","values":{}}})");
    CHECK(!r31.at("ok").toBool(), "31st send in an hour is rejected");

    // Advance past 1 hour: sending succeeds again
    nowMs += 3600LL * 1000LL;
    const auto rAfter = call(
        eng, R"({"cmd":"event","id":"s-rate","event":{"type":"button","id":"b","values":{}}})");
    CHECK(rAfter.at("ok").toBool(), "send succeeds again after 1 hour window passes");
}

void testLruEviction() {
    appbox::Engine eng;
    for (int i = 0; i < 20; ++i) {
        const auto r = call(eng, loadReq("i-" + std::to_string(i), "ynotbit.onEvent(() => {});"));
        CHECK(r.at("ok").toBool(), "load instance inside LRU capacity");
    }
    CHECK(eng.loadedInstanceCount() == 20, "20 instances loaded");

    // Touch i-0 so i-1 becomes the least recently used.
    const auto touch =
        call(eng, R"({"cmd":"event","id":"i-0","event":{"type":"button","id":"b","values":{}}})");
    CHECK(touch.at("ok").toBool(), "touching i-0 succeeds");

    // Loading a 21st instance evicts i-1 and keeps i-0.
    const auto r21 = call(eng, loadReq("i-20", "ynotbit.onEvent(() => {});"));
    CHECK(r21.at("ok").toBool(), "21st instance loads");
    CHECK(eng.loadedInstanceCount() == 20, "instance count stays capped at 20");
    CHECK(eng.hasInstance("i-0") && eng.hasInstance("i-20") && !eng.hasInstance("i-1"),
          "LRU evicted i-1 and kept touched i-0");
}

void testDoorCheck() {
    appbox::Engine eng;
    const auto rOk = call(
        eng,
        R"({"cmd":"check","code":"function check(req){ return { show: req.contact || req.values.code === '42', note: 'checked:' + req.from }; }","req":{"from":"BM-joiner","values":{"code":"42"},"time":123,"contact":false}})");
    CHECK(rOk.at("ok").toBool() && rOk.at("show").toBool() &&
              rOk.at("note").toString() == "checked:BM-joiner",
          "group door check returns show and note");

    const auto rNoYnotbit = call(
        eng,
        R"({"cmd":"check","code":"function check(req){ return { show: typeof ynotbit === 'undefined', note: '' }; }","req":{"from":"BM-x","values":{},"time":1,"contact":false}})");
    CHECK(rNoYnotbit.at("ok").toBool() && rNoYnotbit.at("show").toBool(),
          "door checker cannot access ynotbit.send");

    const auto rHang = call(
        eng,
        R"({"cmd":"check","code":"function check(req){ while(true){} }","req":{"from":"BM-x","values":{},"time":1,"contact":false}})");
    CHECK(!rHang.at("ok").toBool(), "door checker endless loop is stopped");
}
} // namespace

int main() {
    testEndlessLoopStopped();
    testMemoryBombAndStackOverflow();
    testForbiddenGlobalsAbsent();
    testApi1LifecycleAndStorage();
    testSendLimitsAndHourlyRate();
    testLruEviction();
    testDoorCheck();
    if (failures > 0) {
        std::fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    std::printf("PASS appbox_tests\n");
    return 0;
}
