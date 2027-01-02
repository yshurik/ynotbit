#include <algorithm>
#include <appbox/appbox.h>
#include <bmc/card.h>
#include <bmc/json.h>
#include <bmc/text.h>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <deque>
#include <list>
#include <map>
#include <optional>
#include <quickjs.h>
#include <string>
#include <unordered_map>
#include <vector>

namespace appbox {
namespace {
constexpr size_t kMaxLogsPerBatch = 50;
constexpr size_t kMaxLogBytesPerBatch = 8 * 1024;
constexpr size_t kMaxStorageKeyBytes = 256;

int64_t steadyNowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

size_t countCodePoints(std::string_view utf8) {
    size_t count = 0;
    size_t pos = 0;
    while (pos < utf8.size()) {
        const size_t len = bmc::text::sequenceLength(utf8.substr(pos));
        pos += len ? len : 1;
        ++count;
    }
    return count;
}

void writeJsonValue(const bmc::json::Value &v, std::string &out) {
    switch (v.type()) {
    case bmc::json::Value::Type::Undefined:
    case bmc::json::Value::Type::Null:
        out += "null";
        return;
    case bmc::json::Value::Type::Bool:
        out += v.toBool() ? "true" : "false";
        return;
    case bmc::json::Value::Type::Number: {
        const double d = v.toDouble();
        if (!std::isfinite(d)) {
            out += "null";
            return;
        }
        const int64_t whole = v.toInteger(INT64_MIN);
        if (std::floor(d) == d && !(whole == INT64_MIN && d != double(INT64_MIN))) {
            out += std::to_string(whole);
            return;
        }
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%.17g", d);
        out += buf;
        return;
    }
    case bmc::json::Value::Type::String:
        out += bmc::json::quote(v.toString());
        return;
    case bmc::json::Value::Type::Array:
        out += '[';
        for (size_t i = 0; i < v.items().size(); ++i) {
            if (i > 0)
                out += ',';
            writeJsonValue(v.items()[i], out);
        }
        out += ']';
        return;
    case bmc::json::Value::Type::Object:
        out += '{';
        for (size_t i = 0; i < v.keys().size(); ++i) {
            if (i > 0)
                out += ',';
            out += bmc::json::quote(v.keys()[i]);
            out += ':';
            writeJsonValue(v.values()[i], out);
        }
        out += '}';
        return;
    }
}

std::string stringifyBmcJson(const bmc::json::Value &v) {
    std::string out;
    writeJsonValue(v, out);
    return out;
}

std::string jsString(JSContext *ctx, JSValueConst val) {
    size_t len = 0;
    const char *s = JS_ToCStringLen(ctx, &len, val);
    if (!s)
        return {};
    std::string out(s, len);
    JS_FreeCString(ctx, s);
    return out;
}

std::optional<std::string> jsJsonStringify(JSContext *ctx, JSValueConst val) {
    JSValue jsonVal = JS_JSONStringify(ctx, val, JS_UNDEFINED, JS_UNDEFINED);
    if (JS_IsException(jsonVal))
        return std::nullopt;
    if (JS_IsUndefined(jsonVal)) {
        JS_FreeValue(ctx, jsonVal);
        return std::nullopt;
    }
    std::string out = jsString(ctx, jsonVal);
    JS_FreeValue(ctx, jsonVal);
    return out;
}

JSValue jsParseJson(JSContext *ctx, std::string_view jsonText) {
    return JS_ParseJSON(ctx, jsonText.data(), jsonText.size(), "<json>");
}

std::string formatException(JSContext *ctx, bool timedOut) {
    if (timedOut) {
        JSValue exc = JS_GetException(ctx);
        JS_FreeValue(ctx, exc);
        return "Execution timed out";
    }
    JSValue exc = JS_GetException(ctx);
    std::string msg = jsString(ctx, exc);
    if (msg.empty())
        msg = "JavaScript error";
    JS_FreeValue(ctx, exc);
    return msg;
}

struct SendRecord {
    std::string payloadJson;
    std::string words;
};

struct Instance {
    std::string id;
    JSRuntime *rt = nullptr;
    JSContext *ctx = nullptr;
    JSValue onEventFn = JS_UNDEFINED;
    JSValue onUpdateFn = JS_UNDEFINED;
    JSValue onSnapshotFn = JS_UNDEFINED;

    // Static configuration for this instance.
    bool readOnly = false;
    size_t maxSendBytes = kDefaultMaxSendBytes;
    size_t maxSendsPerEvent = kDefaultMaxSendsPerEvent;
    size_t maxSendsPerHour = kDefaultMaxSendsPerHour;
    std::function<int64_t()> clock;

    // Per-instance storage (key -> compact JSON string) and its serialized byte size.
    std::map<std::string, std::string> storage;
    size_t storageBytes = 0;

    // Rate-limit history (timestamps in ms from clock).
    std::deque<int64_t> sendTimesMs;

    // Per-call interrupt deadline.
    std::chrono::steady_clock::time_point deadline;
    bool deadlineActive = false;
    bool timedOut = false;

    // Per-batch state cleared before each load / event / updates / snapshot call.
    bool inEvent = false;
    std::optional<std::string> batchCardJson;
    std::vector<SendRecord> batchSends;
    std::map<std::string, std::optional<std::string>> batchStorageWrites;
    bool batchOpenChat = false;
    std::vector<std::string> batchLogs;
    size_t batchLogBytes = 0;

    ~Instance() {
        if (ctx) {
            JS_FreeValue(ctx, onEventFn);
            JS_FreeValue(ctx, onUpdateFn);
            JS_FreeValue(ctx, onSnapshotFn);
            JS_FreeContext(ctx);
        }
        if (rt)
            JS_FreeRuntime(rt);
    }

    void resetBatch(bool eventMode) {
        inEvent = eventMode;
        batchCardJson.reset();
        batchSends.clear();
        batchStorageWrites.clear();
        batchOpenChat = false;
        batchLogs.clear();
        batchLogBytes = 0;
    }

    void beginCall() {
        timedOut = false;
        deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(kCallTimeoutMs);
        deadlineActive = true;
    }

    void endCall() {
        deadlineActive = false;
    }

    // Drains any queued Promise microtasks under the same 200 ms deadline.
    bool drainJobs(std::string &error) {
        JSContext *jobCtx = nullptr;
        for (;;) {
            const int rc = JS_ExecutePendingJob(rt, &jobCtx);
            if (rc == 0)
                return true;
            if (rc < 0) {
                error = formatException(jobCtx ? jobCtx : ctx, timedOut);
                return false;
            }
            if (timedOut) {
                error = "Execution timed out";
                return false;
            }
        }
    }
};

int interruptHandler(JSContext *, void *opaque) {
    auto *inst = static_cast<Instance *>(opaque);
    if (inst && inst->deadlineActive && std::chrono::steady_clock::now() >= inst->deadline) {
        inst->timedOut = true;
        return 1;
    }
    return 0;
}

Instance *instanceOf(JSContext *ctx) {
    return static_cast<Instance *>(JS_GetContextOpaque(ctx));
}

JSValue jsRender(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
    auto *inst = instanceOf(ctx);
    if (!inst || argc < 1 || !JS_IsObject(argv[0]))
        return JS_ThrowTypeError(ctx, "render expects a card object");
    const auto cardJson = jsJsonStringify(ctx, argv[0]);
    if (!cardJson) {
        if (JS_HasException(ctx))
            return JS_EXCEPTION;
        return JS_ThrowTypeError(ctx, "render expects a JSON-serializable card");
    }
    const auto parsed = bmc::parseCard(*cardJson);
    if (!parsed)
        return JS_ThrowTypeError(ctx, "Invalid card: %s", parsed.error.c_str());
    inst->batchCardJson = *cardJson;
    return JS_UNDEFINED;
}

JSValue jsOnEvent(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
    auto *inst = instanceOf(ctx);
    if (!inst || argc < 1 || !JS_IsFunction(ctx, argv[0]))
        return JS_ThrowTypeError(ctx, "onEvent expects a function");
    JS_FreeValue(ctx, inst->onEventFn);
    inst->onEventFn = JS_DupValue(ctx, argv[0]);
    return JS_UNDEFINED;
}

JSValue jsOnUpdate(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
    auto *inst = instanceOf(ctx);
    if (!inst || argc < 1 || !JS_IsFunction(ctx, argv[0]))
        return JS_ThrowTypeError(ctx, "onUpdate expects a function");
    JS_FreeValue(ctx, inst->onUpdateFn);
    inst->onUpdateFn = JS_DupValue(ctx, argv[0]);
    return JS_UNDEFINED;
}

JSValue jsOnSnapshot(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
    auto *inst = instanceOf(ctx);
    if (!inst || argc < 1 || !JS_IsFunction(ctx, argv[0]))
        return JS_ThrowTypeError(ctx, "onSnapshot expects a function");
    JS_FreeValue(ctx, inst->onSnapshotFn);
    inst->onSnapshotFn = JS_DupValue(ctx, argv[0]);
    return JS_UNDEFINED;
}

JSValue jsSend(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
    auto *inst = instanceOf(ctx);
    if (!inst)
        return JS_ThrowInternalError(ctx, "Missing instance");
    if (!inst->inEvent)
        return JS_ThrowTypeError(ctx, "send is only allowed inside onEvent");
    if (inst->readOnly)
        return JS_ThrowTypeError(ctx, "This app cannot send updates");
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "send requires a payload");
    if (inst->batchSends.size() >= inst->maxSendsPerEvent)
        return JS_ThrowRangeError(ctx, "Too many sends in one event");

    const int64_t nowMs = inst->clock();
    const int64_t cutoff = nowMs - 3600LL * 1000LL;
    while (!inst->sendTimesMs.empty() && inst->sendTimesMs.front() <= cutoff)
        inst->sendTimesMs.pop_front();
    if (inst->sendTimesMs.size() >= inst->maxSendsPerHour)
        return JS_ThrowRangeError(ctx, "Send rate limit exceeded");

    const auto payloadJson = jsJsonStringify(ctx, argv[0]);
    if (!payloadJson) {
        if (JS_HasException(ctx))
            return JS_EXCEPTION;
        return JS_ThrowTypeError(ctx, "send payload must be JSON-serializable");
    }
    if (payloadJson->size() > inst->maxSendBytes)
        return JS_ThrowRangeError(ctx, "send payload exceeds size limit");

    std::string words;
    if (argc >= 2 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1])) {
        if (!JS_IsString(argv[1]))
            return JS_ThrowTypeError(ctx, "send words must be a string");
        words = jsString(ctx, argv[1]);
        if (countCodePoints(words) > kMaxWordsChars)
            return JS_ThrowRangeError(ctx, "send words exceeds 200 characters");
    }

    inst->batchSends.push_back({*payloadJson, std::move(words)});
    inst->sendTimesMs.push_back(nowMs);
    return JS_TRUE;
}

JSValue jsOpenChat(JSContext *ctx, JSValueConst, int, JSValueConst *) {
    auto *inst = instanceOf(ctx);
    if (!inst)
        return JS_ThrowInternalError(ctx, "Missing instance");
    if (!inst->inEvent)
        return JS_ThrowTypeError(ctx, "openChat is only allowed inside onEvent");
    inst->batchOpenChat = true;
    return JS_TRUE;
}

JSValue jsStorageGet(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
    auto *inst = instanceOf(ctx);
    if (!inst || argc < 1 || !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "storage.get expects a string key");
    const std::string key = jsString(ctx, argv[0]);
    const auto it = inst->storage.find(key);
    if (it == inst->storage.end())
        return JS_NULL;
    return jsParseJson(ctx, it->second);
}

JSValue jsStorageSet(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
    auto *inst = instanceOf(ctx);
    if (!inst || argc < 2 || !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "storage.set expects (key, value)");
    const std::string key = jsString(ctx, argv[0]);
    if (key.empty() || key.size() > kMaxStorageKeyBytes)
        return JS_ThrowRangeError(ctx, "Invalid storage key");

    const auto existing = inst->storage.find(key);
    const size_t oldEntrySize =
        existing == inst->storage.end() ? 0 : (existing->first.size() + existing->second.size());

    if (JS_IsUndefined(argv[1]) || JS_IsNull(argv[1])) {
        if (existing != inst->storage.end()) {
            inst->storageBytes -= oldEntrySize;
            inst->storage.erase(existing);
        }
        inst->batchStorageWrites[key] = std::nullopt;
        return JS_UNDEFINED;
    }

    const auto serialized = jsJsonStringify(ctx, argv[1]);
    if (!serialized) {
        if (JS_HasException(ctx))
            return JS_EXCEPTION;
        return JS_ThrowTypeError(ctx, "storage value must be JSON-serializable");
    }
    const size_t newEntrySize = key.size() + serialized->size();
    const size_t nextTotal = inst->storageBytes - oldEntrySize + newEntrySize;
    if (nextTotal > kMaxStorageBytes)
        return JS_ThrowRangeError(ctx, "Storage limit exceeded");

    inst->storageBytes = nextTotal;
    inst->storage[key] = *serialized;
    inst->batchStorageWrites[key] = *serialized;
    return JS_UNDEFINED;
}

JSValue jsConsoleLog(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
    auto *inst = instanceOf(ctx);
    if (!inst || inst->batchLogs.size() >= kMaxLogsPerBatch ||
        inst->batchLogBytes >= kMaxLogBytesPerBatch)
        return JS_UNDEFINED;
    std::string line;
    for (int i = 0; i < argc; ++i) {
        if (i > 0)
            line += ' ';
        line += jsString(ctx, argv[i]);
    }
    if (inst->batchLogBytes + line.size() > kMaxLogBytesPerBatch)
        line.resize(kMaxLogBytesPerBatch - inst->batchLogBytes);
    inst->batchLogBytes += line.size();
    inst->batchLogs.push_back(std::move(line));
    return JS_UNDEFINED;
}

void installConsole(JSContext *ctx) {
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue consoleObj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, consoleObj, "log", JS_NewCFunction(ctx, jsConsoleLog, "log", 1));
    JS_SetPropertyStr(ctx, consoleObj, "warn", JS_NewCFunction(ctx, jsConsoleLog, "warn", 1));
    JS_SetPropertyStr(ctx, consoleObj, "error", JS_NewCFunction(ctx, jsConsoleLog, "error", 1));
    JS_SetPropertyStr(ctx, global, "console", consoleObj);
    JS_FreeValue(ctx, global);
}

void installYnotbitHost(JSContext *ctx, const std::string &id, const std::string &from,
                        int64_t time, const std::optional<std::string> &meAddress,
                        const std::string &lang) {
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue ynotbit = JS_NewObject(ctx);

    JS_SetPropertyStr(ctx, ynotbit, "render", JS_NewCFunction(ctx, jsRender, "render", 1));
    JS_SetPropertyStr(ctx, ynotbit, "onEvent", JS_NewCFunction(ctx, jsOnEvent, "onEvent", 1));
    JS_SetPropertyStr(ctx, ynotbit, "send", JS_NewCFunction(ctx, jsSend, "send", 2));
    JS_SetPropertyStr(ctx, ynotbit, "onUpdate", JS_NewCFunction(ctx, jsOnUpdate, "onUpdate", 1));
    JS_SetPropertyStr(ctx, ynotbit, "onSnapshot",
                      JS_NewCFunction(ctx, jsOnSnapshot, "onSnapshot", 1));
    JS_SetPropertyStr(ctx, ynotbit, "openChat", JS_NewCFunction(ctx, jsOpenChat, "openChat", 0));

    JSValue storage = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, storage, "get", JS_NewCFunction(ctx, jsStorageGet, "get", 1));
    JS_SetPropertyStr(ctx, storage, "set", JS_NewCFunction(ctx, jsStorageSet, "set", 2));
    JS_SetPropertyStr(ctx, ynotbit, "storage", storage);

    if (meAddress && !meAddress->empty()) {
        JSValue me = JS_NewObject(ctx);
        JS_SetPropertyStr(ctx, me, "address",
                          JS_NewStringLen(ctx, meAddress->data(), meAddress->size()));
        JS_SetPropertyStr(ctx, ynotbit, "me", me);
    } else {
        JS_SetPropertyStr(ctx, ynotbit, "me", JS_NULL);
    }

    JSValue instObj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, instObj, "id", JS_NewStringLen(ctx, id.data(), id.size()));
    JS_SetPropertyStr(ctx, instObj, "from", JS_NewStringLen(ctx, from.data(), from.size()));
    JS_SetPropertyStr(ctx, instObj, "time", JS_NewInt64(ctx, time));
    JS_SetPropertyStr(ctx, ynotbit, "instance", instObj);

    JS_SetPropertyStr(ctx, ynotbit, "lang", JS_NewStringLen(ctx, lang.data(), lang.size()));

    JS_SetPropertyStr(ctx, global, "ynotbit", ynotbit);
    JS_FreeValue(ctx, global);
}

std::string makeErrorResponse(std::string_view err, const std::vector<std::string> &logs = {}) {
    std::string out = "{\"ok\":false,\"error\":";
    out += bmc::json::quote(err);
    if (!logs.empty()) {
        out += ",\"logs\":[";
        for (size_t i = 0; i < logs.size(); ++i) {
            if (i > 0)
                out += ',';
            out += bmc::json::quote(logs[i]);
        }
        out += ']';
    }
    out += '}';
    return out;
}

std::string makeBatchResponse(const Instance &inst) {
    std::string out = "{\"ok\":true";
    if (inst.batchCardJson) {
        out += ",\"card\":";
        out += *inst.batchCardJson;
    }
    if (!inst.batchSends.empty()) {
        out += ",\"sends\":[";
        for (size_t i = 0; i < inst.batchSends.size(); ++i) {
            if (i > 0)
                out += ',';
            out += "{\"payload\":";
            out += inst.batchSends[i].payloadJson;
            out += ",\"words\":";
            out += bmc::json::quote(inst.batchSends[i].words);
            out += '}';
        }
        out += ']';
    }
    if (!inst.batchStorageWrites.empty()) {
        out += ",\"storageWrites\":{";
        bool first = true;
        for (const auto &[k, v] : inst.batchStorageWrites) {
            if (!first)
                out += ',';
            first = false;
            out += bmc::json::quote(k);
            out += ':';
            out += v ? *v : "null";
        }
        out += '}';
    }
    if (inst.batchOpenChat)
        out += ",\"openChat\":true";
    if (!inst.batchLogs.empty()) {
        out += ",\"logs\":[";
        for (size_t i = 0; i < inst.batchLogs.size(); ++i) {
            if (i > 0)
                out += ',';
            out += bmc::json::quote(inst.batchLogs[i]);
        }
        out += ']';
    }
    out += '}';
    return out;
}

bool applyUpdates(Instance &inst, const bmc::json::Value &updatesVal, std::string &error) {
    if (!updatesVal.isArray())
        return true;
    if (!JS_IsFunction(inst.ctx, inst.onUpdateFn))
        return true;

    for (const auto &u : updatesVal.items()) {
        if (!u.isObject()) {
            error = "Update entry must be an object";
            return false;
        }
        const std::string jsonStr = stringifyBmcJson(u);
        JSValue arg = jsParseJson(inst.ctx, jsonStr);
        if (JS_IsException(arg)) {
            error = formatException(inst.ctx, inst.timedOut);
            return false;
        }
        inst.beginCall();
        JSValue ret = JS_Call(inst.ctx, inst.onUpdateFn, JS_UNDEFINED, 1, &arg);
        JS_FreeValue(inst.ctx, arg);
        if (JS_IsException(ret)) {
            error = formatException(inst.ctx, inst.timedOut);
            inst.endCall();
            return false;
        }
        JS_FreeValue(inst.ctx, ret);
        const bool jobsOk = inst.drainJobs(error);
        inst.endCall();
        if (!jobsOk)
            return false;
    }
    return true;
}

std::string runDoorCheck(const bmc::json::Value &reqObj) {
    const auto &codeVal = reqObj.at("code");
    const auto &reqVal = reqObj.at("req");
    if (!codeVal.isString() || !reqVal.isObject())
        return makeErrorResponse("check requires code and req object");

    Instance inst;
    inst.rt = JS_NewRuntime();
    if (!inst.rt)
        return makeErrorResponse("Failed to create JavaScript runtime");
    JS_SetMemoryLimit(inst.rt, kMemoryLimitBytes);
    JS_SetMaxStackSize(inst.rt, kStackLimitBytes);
    JS_SetInterruptHandler(inst.rt, interruptHandler, &inst);

    inst.ctx = JS_NewContext(inst.rt);
    if (!inst.ctx)
        return makeErrorResponse("Failed to create JavaScript context");
    JS_SetContextOpaque(inst.ctx, &inst);
    installConsole(inst.ctx);

    const std::string code = codeVal.toString();
    inst.beginCall();
    JSValue evalRes =
        JS_Eval(inst.ctx, code.data(), code.size(), "checker.js", JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(evalRes)) {
        const auto err = formatException(inst.ctx, inst.timedOut);
        inst.endCall();
        return makeErrorResponse(err, inst.batchLogs);
    }
    JS_FreeValue(inst.ctx, evalRes);
    std::string err;
    if (!inst.drainJobs(err)) {
        inst.endCall();
        return makeErrorResponse(err, inst.batchLogs);
    }
    inst.endCall();

    JSValue global = JS_GetGlobalObject(inst.ctx);
    JSValue checkFn = JS_GetPropertyStr(inst.ctx, global, "check");
    JS_FreeValue(inst.ctx, global);
    if (!JS_IsFunction(inst.ctx, checkFn)) {
        JS_FreeValue(inst.ctx, checkFn);
        return makeErrorResponse("Checker must define function check(req)", inst.batchLogs);
    }

    const std::string reqJson = stringifyBmcJson(reqVal);
    JSValue arg = jsParseJson(inst.ctx, reqJson);
    if (JS_IsException(arg)) {
        JS_FreeValue(inst.ctx, checkFn);
        return makeErrorResponse(formatException(inst.ctx, inst.timedOut), inst.batchLogs);
    }

    inst.beginCall();
    JSValue ret = JS_Call(inst.ctx, checkFn, JS_UNDEFINED, 1, &arg);
    JS_FreeValue(inst.ctx, arg);
    JS_FreeValue(inst.ctx, checkFn);
    if (JS_IsException(ret)) {
        const auto callErr = formatException(inst.ctx, inst.timedOut);
        inst.endCall();
        return makeErrorResponse(callErr, inst.batchLogs);
    }
    if (!inst.drainJobs(err)) {
        JS_FreeValue(inst.ctx, ret);
        inst.endCall();
        return makeErrorResponse(err, inst.batchLogs);
    }
    inst.endCall();

    if (!JS_IsObject(ret)) {
        JS_FreeValue(inst.ctx, ret);
        return makeErrorResponse("check(req) must return an object", inst.batchLogs);
    }
    JSValue showVal = JS_GetPropertyStr(inst.ctx, ret, "show");
    JSValue noteVal = JS_GetPropertyStr(inst.ctx, ret, "note");
    const bool show = JS_ToBool(inst.ctx, showVal) > 0;
    const std::string note = JS_IsString(noteVal) ? jsString(inst.ctx, noteVal) : std::string();
    JS_FreeValue(inst.ctx, showVal);
    JS_FreeValue(inst.ctx, noteVal);
    JS_FreeValue(inst.ctx, ret);

    std::string out = "{\"ok\":true,\"show\":";
    out += show ? "true" : "false";
    out += ",\"note\":";
    out += bmc::json::quote(note);
    if (!inst.batchLogs.empty()) {
        out += ",\"logs\":[";
        for (size_t i = 0; i < inst.batchLogs.size(); ++i) {
            if (i > 0)
                out += ',';
            out += bmc::json::quote(inst.batchLogs[i]);
        }
        out += ']';
    }
    out += '}';
    return out;
}
} // namespace

struct Engine::Impl {
    Clock clock;
    // Front = most recently used, back = least recently used.
    std::list<std::unique_ptr<Instance>> lru;
    std::unordered_map<std::string, std::list<std::unique_ptr<Instance>>::iterator> index;

    Instance *findAndTouch(const std::string &id) {
        const auto it = index.find(id);
        if (it == index.end())
            return nullptr;
        lru.splice(lru.begin(), lru, it->second);
        return it->second->get();
    }

    void erase(const std::string &id) {
        const auto it = index.find(id);
        if (it == index.end())
            return;
        lru.erase(it->second);
        index.erase(it);
    }

    void insert(std::unique_ptr<Instance> inst) {
        erase(inst->id);
        while (lru.size() >= kMaxInstances) {
            index.erase(lru.back()->id);
            lru.pop_back();
        }
        const std::string id = inst->id;
        lru.push_front(std::move(inst));
        index[id] = lru.begin();
    }
};

Engine::Engine(Clock clock) : impl_(std::make_unique<Impl>()) {
    impl_->clock = clock ? std::move(clock) : Clock(steadyNowMs);
}

Engine::~Engine() = default;

size_t Engine::loadedInstanceCount() const {
    return impl_->lru.size();
}

bool Engine::hasInstance(std::string_view instanceId) const {
    return impl_->index.find(std::string(instanceId)) != impl_->index.end();
}

std::string Engine::handleRequest(std::string_view requestJson) {
    const auto doc = bmc::json::parse(requestJson);
    if (!doc || !doc->isObject())
        return makeErrorResponse("Invalid JSON request");

    const std::string cmd = doc->at("cmd").toString();
    if (cmd == "ping")
        return "{\"ok\":true}";

    if (cmd == "check")
        return runDoorCheck(*doc);

    if (cmd == "unload") {
        const std::string id = doc->at("id").toString();
        if (id.empty())
            return makeErrorResponse("unload requires id");
        impl_->erase(id);
        return "{\"ok\":true}";
    }

    if (cmd == "load") {
        const std::string id = doc->at("id").toString();
        const auto &codeVal = doc->at("code");
        if (id.empty() || !codeVal.isString())
            return makeErrorResponse("load requires id and code");

        auto inst = std::make_unique<Instance>();
        inst->id = id;
        inst->clock = impl_->clock;
        inst->readOnly = doc->at("readOnly").toBool(false);
        if (const auto &msb = doc->at("maxSendBytes"); msb.isNumber()) {
            const int64_t n = msb.toInteger(int64_t(kDefaultMaxSendBytes));
            if (n > 0 && size_t(n) <= kMaxFeedSendBytes)
                inst->maxSendBytes = size_t(n);
        }
        if (const auto &mspe = doc->at("maxSendsPerEvent"); mspe.isNumber()) {
            const int64_t n = mspe.toInteger(int64_t(kDefaultMaxSendsPerEvent));
            if (n > 0 && size_t(n) <= kMaxFeedSendsPerEvent)
                inst->maxSendsPerEvent = size_t(n);
        }
        if (const auto &msph = doc->at("maxSendsPerHour"); msph.isNumber()) {
            const int64_t n = msph.toInteger(int64_t(kDefaultMaxSendsPerHour));
            if (n > 0 && size_t(n) <= 1000)
                inst->maxSendsPerHour = size_t(n);
        }

        // Load initial storage, enforcing the 256 KiB cap.
        if (const auto &st = doc->at("storage"); st.isObject()) {
            for (size_t i = 0; i < st.keys().size(); ++i) {
                const auto &k = st.keys()[i];
                if (k.empty() || k.size() > kMaxStorageKeyBytes)
                    continue;
                const std::string v = stringifyBmcJson(st.values()[i]);
                if (inst->storageBytes + k.size() + v.size() > kMaxStorageBytes)
                    break;
                inst->storageBytes += k.size() + v.size();
                inst->storage[k] = v;
            }
        }

        inst->rt = JS_NewRuntime();
        if (!inst->rt)
            return makeErrorResponse("Failed to create JavaScript runtime");
        JS_SetMemoryLimit(inst->rt, kMemoryLimitBytes);
        JS_SetMaxStackSize(inst->rt, kStackLimitBytes);
        JS_SetInterruptHandler(inst->rt, interruptHandler, inst.get());

        inst->ctx = JS_NewContext(inst->rt);
        if (!inst->ctx)
            return makeErrorResponse("Failed to create JavaScript context");
        JS_SetContextOpaque(inst->ctx, inst.get());

        std::optional<std::string> meAddress;
        if (const auto &me = doc->at("me"); me.isString() && !me.toString().empty())
            meAddress = me.toString();
        const std::string from = doc->at("from").toString();
        const int64_t time = doc->at("time").toInteger(0);
        const std::string lang =
            doc->at("lang").isString() ? doc->at("lang").toString() : std::string("en");

        installConsole(inst->ctx);
        installYnotbitHost(inst->ctx, id, from, time, meAddress, lang);

        inst->resetBatch(false);
        const std::string code = codeVal.toString();
        inst->beginCall();
        JSValue evalRes =
            JS_Eval(inst->ctx, code.data(), code.size(), "app.js", JS_EVAL_TYPE_GLOBAL);
        if (JS_IsException(evalRes)) {
            const auto err = formatException(inst->ctx, inst->timedOut);
            inst->endCall();
            return makeErrorResponse(err, inst->batchLogs);
        }
        JS_FreeValue(inst->ctx, evalRes);
        std::string err;
        if (!inst->drainJobs(err)) {
            inst->endCall();
            return makeErrorResponse(err, inst->batchLogs);
        }
        inst->endCall();

        if (!applyUpdates(*inst, doc->at("updates"), err))
            return makeErrorResponse(err, inst->batchLogs);

        const std::string response = makeBatchResponse(*inst);
        if (const auto *prev = impl_->findAndTouch(id)) {
            inst->sendTimesMs = prev->sendTimesMs;
            const int64_t rollback = doc->at("rollbackSends").toInteger(0);
            for (int64_t r = 0; r < rollback && !inst->sendTimesMs.empty(); ++r)
                inst->sendTimesMs.pop_back();
        }
        impl_->insert(std::move(inst));
        return response;
    }

    if (cmd == "event") {
        const std::string id = doc->at("id").toString();
        const auto &ev = doc->at("event");
        if (id.empty() || !ev.isObject())
            return makeErrorResponse("event requires id and event object");
        Instance *inst = impl_->findAndTouch(id);
        if (!inst)
            return makeErrorResponse("Instance not loaded");
        inst->resetBatch(true);
        if (!JS_IsFunction(inst->ctx, inst->onEventFn))
            return makeBatchResponse(*inst);

        const std::string evJson = stringifyBmcJson(ev);
        JSValue arg = jsParseJson(inst->ctx, evJson);
        if (JS_IsException(arg))
            return makeErrorResponse(formatException(inst->ctx, inst->timedOut), inst->batchLogs);

        inst->beginCall();
        JSValue ret = JS_Call(inst->ctx, inst->onEventFn, JS_UNDEFINED, 1, &arg);
        JS_FreeValue(inst->ctx, arg);
        if (JS_IsException(ret)) {
            const auto err = formatException(inst->ctx, inst->timedOut);
            inst->endCall();
            return makeErrorResponse(err, inst->batchLogs);
        }
        JS_FreeValue(inst->ctx, ret);
        std::string err;
        if (!inst->drainJobs(err)) {
            inst->endCall();
            return makeErrorResponse(err, inst->batchLogs);
        }
        inst->endCall();
        return makeBatchResponse(*inst);
    }

    if (cmd == "updates") {
        const std::string id = doc->at("id").toString();
        if (id.empty() || !doc->at("updates").isArray())
            return makeErrorResponse("updates requires id and updates array");
        Instance *inst = impl_->findAndTouch(id);
        if (!inst)
            return makeErrorResponse("Instance not loaded");
        inst->resetBatch(false);
        std::string err;
        if (!applyUpdates(*inst, doc->at("updates"), err))
            return makeErrorResponse(err, inst->batchLogs);
        return makeBatchResponse(*inst);
    }

    if (cmd == "snapshot") {
        const std::string id = doc->at("id").toString();
        if (id.empty())
            return makeErrorResponse("snapshot requires id");
        Instance *inst = impl_->findAndTouch(id);
        if (!inst)
            return makeErrorResponse("Instance not loaded");
        inst->resetBatch(false);
        if (!JS_IsFunction(inst->ctx, inst->onSnapshotFn))
            return makeErrorResponse("Instance did not register onSnapshot");

        inst->beginCall();
        JSValue ret = JS_Call(inst->ctx, inst->onSnapshotFn, JS_UNDEFINED, 0, nullptr);
        if (JS_IsException(ret)) {
            const auto err = formatException(inst->ctx, inst->timedOut);
            inst->endCall();
            return makeErrorResponse(err, inst->batchLogs);
        }
        std::string err;
        if (!inst->drainJobs(err)) {
            JS_FreeValue(inst->ctx, ret);
            inst->endCall();
            return makeErrorResponse(err, inst->batchLogs);
        }
        inst->endCall();

        if (!JS_IsArray(ret)) {
            JS_FreeValue(inst->ctx, ret);
            return makeErrorResponse("onSnapshot must return an array of pages", inst->batchLogs);
        }
        int64_t len = 0;
        if (JS_GetLength(inst->ctx, ret, &len) < 0 || len < 0 || size_t(len) > kMaxSnapshotPages) {
            JS_FreeValue(inst->ctx, ret);
            return makeErrorResponse("Snapshot has too many pages", inst->batchLogs);
        }
        std::vector<std::string> pages;
        pages.reserve(size_t(len));
        for (int64_t i = 0; i < len; ++i) {
            JSValue elem = JS_GetPropertyInt64(inst->ctx, ret, i);
            const auto pageJson = jsJsonStringify(inst->ctx, elem);
            JS_FreeValue(inst->ctx, elem);
            if (!pageJson || pageJson->size() > kMaxFeedSendBytes) {
                JS_FreeValue(inst->ctx, ret);
                return makeErrorResponse("Snapshot page is invalid or exceeds 250000 bytes",
                                         inst->batchLogs);
            }
            pages.push_back(*pageJson);
        }
        JS_FreeValue(inst->ctx, ret);

        std::string out = "{\"ok\":true,\"pages\":[";
        for (size_t i = 0; i < pages.size(); ++i) {
            if (i > 0)
                out += ',';
            out += pages[i];
        }
        out += ']';
        if (!inst->batchLogs.empty()) {
            out += ",\"logs\":[";
            for (size_t i = 0; i < inst->batchLogs.size(); ++i) {
                if (i > 0)
                    out += ',';
                out += bmc::json::quote(inst->batchLogs[i]);
            }
            out += ']';
        }
        out += '}';
        return out;
    }

    return makeErrorResponse("Unknown command");
}
} // namespace appbox
