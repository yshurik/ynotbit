#include "local_api.h"
#include "session.h"
#include <QCryptographicHash>
#include <QDateTime>
#include <QFile>
#include <QJsonDocument>
#include <QPointer>
#include <QUrl>

namespace bm {
namespace {
QByteArray compact(const QJsonValue &json) {
    return json.isArray() ? QJsonDocument(json.toArray()).toJson(QJsonDocument::Compact)
                          : QJsonDocument(json.toObject()).toJson(QJsonDocument::Compact);
}
QByteArray failureBody(const QString &code, const QString &message) {
    return compact(QJsonObject{{"error", QJsonObject{{"code", code}, {"message", message}}}});
}
// The API explorer's pages may load what this server sends and reach this server, and nothing else.
// Swagger UI sets styles inline; its images are data: URLs.
constexpr const char *kExplorerPolicy =
    "default-src 'none'; script-src 'self'; style-src 'self' 'unsafe-inline'; "
    "img-src 'self' data:; connect-src 'self'; base-uri 'none'; form-action 'none'; "
    "frame-ancestors 'none'";
// A file of the API explorer, from the app's resources; a page also gets the policy.
void answerFile(HttpExchange *exchange, const QString &name, const QByteArray &type, bool page) {
    QFile file(":/api-explorer/" + name);
    if (!file.open(QIODevice::ReadOnly))
        return exchange->respond(404, failureBody("not_found", "There is nothing here"));
    HttpHeaders headers{{"X-Content-Type-Options", "nosniff"},
                        {"Referrer-Policy", "no-referrer"},
                        {"Cache-Control", "no-store"}};
    if (page)
        headers.append(
            qMakePair(QByteArray("Content-Security-Policy"), QByteArray(kExplorerPolicy)));
    exchange->respond(200, file.readAll(), type, headers);
}
// A field of a request's JSON: a string, or absent (empty).
QString text(const QJsonObject &json, const char *name, bool required = false) {
    const auto value = json.value(name);
    if (value.isUndefined() || value.isNull()) {
        if (required)
            throw ApiFailure(400, "bad_request", QString("\"%1\" is missing").arg(name));
        return {};
    }
    if (!value.isString())
        throw ApiFailure(400, "bad_request", QString("\"%1\" must be a string").arg(name));
    return value.toString();
}
std::optional<bool> flag(const QJsonObject &json, const char *name) {
    const auto value = json.value(name);
    if (value.isUndefined() || value.isNull())
        return std::nullopt;
    if (!value.isBool())
        throw ApiFailure(400, "bad_request", QString("\"%1\" must be true or false").arg(name));
    return value.toBool();
}
QString param(const QUrlQuery &query, const char *name) {
    return query.queryItemValue(name, QUrl::FullyDecoded);
}
int number(const QUrlQuery &query, const char *name, int fallback) {
    if (!query.hasQueryItem(name))
        return fallback;
    bool ok = false;
    const int value = param(query, name).toInt(&ok);
    if (!ok || value < 0)
        throw ApiFailure(400, "bad_request", QString("\"%1\" must be a whole number").arg(name));
    return value;
}
bool truth(const QUrlQuery &query, const char *name) {
    if (!query.hasQueryItem(name))
        return false;
    const auto value = param(query, name).toLower();
    if (value == "true" || value == "1" || value.isEmpty())
        return true;
    if (value == "false" || value == "0")
        return false;
    throw ApiFailure(400, "bad_request", QString("\"%1\" must be true or false").arg(name));
}
// "Host: 127.0.0.1:8446", "localhost", "[::1]:8446": this computer, on any port.
bool localHost(const QByteArray &host) {
    const auto h = host.trimmed().toLower();
    QByteArray name, rest;
    if (h.startsWith('[')) {
        const auto end = h.indexOf(']');
        if (end < 0)
            return false;
        name = h.left(end + 1);
        rest = h.mid(end + 1);
    } else {
        const auto colon = h.indexOf(':');
        name = colon < 0 ? h : h.left(colon);
        rest = colon < 0 ? QByteArray() : h.mid(colon);
    }
    if (!rest.isEmpty()) {
        if (rest.size() < 2 || rest[0] != ':')
            return false;
        for (const char c : rest.mid(1))
            if (c < '0' || c > '9')
                return false;
    }
    return name == "127.0.0.1" || name == "localhost" || name == "[::1]";
}
// A file's name in Content-Disposition: ASCII for old clients, UTF-8 (RFC 5987) for the rest.
QByteArray disposition(const QString &name) {
    QByteArray ascii;
    for (const QChar c : name)
        ascii += (c.unicode() >= 32 && c.unicode() < 127 && c != '"' && c != '\\')
                     ? char(c.unicode())
                     : '_';
    return "attachment; filename=\"" + ascii + "\"; filename*=UTF-8''" +
           QUrl::toPercentEncoding(name);
}
} // namespace

QJsonObject LocalApi::Call::body() const {
    if (request.body.trimmed().isEmpty())
        return {};
    QJsonParseError error;
    const auto document = QJsonDocument::fromJson(request.body, &error);
    if (error.error != QJsonParseError::NoError)
        throw ApiFailure(400, "bad_request", "The body is not JSON: " + error.errorString());
    if (!document.isObject())
        throw ApiFailure(400, "bad_request", "The body must be a JSON object");
    return document.object();
}

LocalApi::LocalApi(Session &session, QObject *parent)
    : QObject(parent), session_(session), access_(session.dataRoot() + "/desktop.ini"),
      ops_(session), events_(session, ops_), mcp_(ops_, access_) {
    connect(&server_, &HttpServer::request, this, &LocalApi::handle);
    // What an assistant sends is followed like what a program sends.
    connect(&mcp_, &McpServer::sent, &events_, &ApiEvents::track);
    connect(&access_, &ApiAccess::changed, this, &LocalApi::apply);
    addRoutes();
    apply();
}
LocalApi::~LocalApi() {
    server_.close();
}
bool LocalApi::listening() const {
    return server_.isListening();
}
quint16 LocalApi::port() const {
    return server_.port();
}
void LocalApi::apply() {
    const bool wanted = access_.restEnabled() || access_.mcpEnabled();
    const auto before = std::make_pair(server_.port(), problem_);
    if (!wanted) {
        server_.close();
        problem_.clear();
    } else if (!server_.isListening() || server_.port() != access_.port()) {
        server_.close();
        QString why;
        problem_ = server_.listen(access_.port(), &why)
                       ? QString()
                       : tr("Port %1 cannot be used: %2").arg(access_.port()).arg(why);
    }
    // Events are part of the REST API: looked for only while a program can listen, and heard
    // only with a key that still may read.
    QSet<QString> readers;
    for (const auto &key : access_.keys())
        if (key.scopes.contains("read"))
            readers.insert(key.id);
    events_.keepOnly(readers);
    events_.setActive(server_.isListening() && access_.restEnabled());
    if (before != std::make_pair(server_.port(), problem_))
        emit stateChanged();
}

// Only programs on this computer, not web pages: the Host must name this computer (a page whose
// name was pointed at 127.0.0.1 sends its own), and an Origin, which browsers send and other
// programs do not, must be this server's.
bool LocalApi::allowed(const HttpRequest &request) const {
    if (!localHost(request.header("host")))
        return false;
    if (!request.headers.contains("origin"))
        return true;
    const auto origin = request.header("origin").trimmed().toLower();
    const auto port = QByteArray::number(server_.port());
    return origin == "http://127.0.0.1:" + port || origin == "http://localhost:" + port ||
           origin == "http://[::1]:" + port;
}
void LocalApi::finish(HttpExchange *exchange, const QString &client, const Answer &answer) {
    const auto &request = exchange->request();
    const auto question = request.target.indexOf('?');
    // The path only: a query may hold what was searched for.
    access_.record(client,
                   QString::fromUtf8(request.method + ' ' +
                                     (question < 0 ? request.target : request.target.left(question))),
                   answer.status);
    exchange->respond(answer.status, answer.body, answer.type, answer.headers);
}
void LocalApi::handle(HttpExchange *exchange) {
    const auto &request = exchange->request();
    static const QString nobody = QString::fromUtf8("—");
    if (!allowed(request))
        return finish(exchange, nobody,
                      {403, failureBody("forbidden_origin",
                                        "Only programs on this computer may use the API, not web "
                                        "pages")});
    if (request.path == QStringList{"mcp"})
        return mcp(exchange);
    if (request.path.value(0) == "docs")
        return explorer(exchange);
    if (request.path.value(0) == "v1") {
        if (!access_.restEnabled())
            return finish(exchange, nobody,
                          {403, failureBody("rest_off",
                                            "The REST API is off: turn it on in Settings")});
        return rest(exchange);
    }
    finish(exchange, nobody, {404, failureBody("not_found", "There is nothing here")});
}
// The API explorer, for a browser: Swagger UI, our pages, and the event stream's page. No key is
// needed (they hold no secret and change nothing), they are not in the activity list, and they are
// there while programs may use the REST API.
void LocalApi::explorer(HttpExchange *exchange) {
    const auto &request = exchange->request();
    if (!access_.restEnabled())
        return exchange->respond(
            403, failureBody("rest_off", "The REST API is off: turn it on in Settings"));
    if (request.method != "GET" && request.method != "HEAD")
        return exchange->respond(405, failureBody("method_not_allowed", "Use GET, HEAD"),
                                 HttpExchange::kJson, {{"Allow", "GET, HEAD"}});
    static const QStringList files{"swagger-ui-bundle.js", "swagger-ui.css", "explorer.js",
                                   "explorer.css", "events.js"};
    const auto parts = request.path.mid(1);
    QString name;
    if (parts.isEmpty())
        name = "index.html";
    else if (parts == QStringList{"events"})
        name = "events.html";
    else if (parts.size() == 1 && files.contains(parts.first()))
        name = parts.first();
    if (name.isEmpty())
        return exchange->respond(404, failureBody("not_found", "There is nothing here"));
    const QByteArray type = name.endsWith(".html")  ? "text/html; charset=utf-8"
                            : name.endsWith(".css") ? "text/css; charset=utf-8"
                                                    : "text/javascript; charset=utf-8";
    answerFile(exchange, name, type, name.endsWith(".html"));
}
void LocalApi::rest(HttpExchange *exchange) {
    const auto &request = exchange->request();
    // The API's description, for the API explorer and for tools that read OpenAPI: no key, as the
    // explorer's pages, and not in the activity list.
    if (request.path == QStringList{"v1", "openapi.json"}) {
        if (request.method != "GET" && request.method != "HEAD")
            return exchange->respond(405, failureBody("method_not_allowed", "Use GET, HEAD"),
                                     HttpExchange::kJson, {{"Allow", "GET, HEAD"}});
        return answerFile(exchange, "openapi.json", HttpExchange::kJson, false);
    }
    static const QString nobody = QString::fromUtf8("—");
    const bool events = request.path.mid(1) == QStringList{"events"};
    auto token = request.header("authorization").trimmed();
    if (token.toLower().startsWith("bearer "))
        token = token.mid(7).trimmed();
    else
        token.clear();
    // A browser's EventSource and WebSocket cannot send headers: the event stream also takes the
    // key in its query. (The activity notes paths only, never queries.)
    if (token.isEmpty() && events)
        token = param(request.query, "token").toUtf8();
    const auto key = access_.keyFor(token);
    if (!key)
        return finish(exchange, nobody,
                      {401,
                       failureBody("unauthorized",
                                   "Send a key of Settings > API: Authorization: Bearer ynb_..."),
                       HttpExchange::kJson,
                       {{"WWW-Authenticate", "Bearer realm=\"ynotbit\""}}});
    access_.markUsed(key->id);
    if (events)
        return listen(exchange, *key);
    const Call call{request, request.path.mid(1), *key};
    const QByteArray method = request.method == "HEAD" ? QByteArray("GET") : request.method;
    const Route *route = nullptr;
    QStringList methods;
    for (const auto &r : routes_) {
        if (r.pattern.size() != call.path.size())
            continue;
        bool same = true;
        for (int i = 0; same && i < r.pattern.size(); ++i)
            same = r.pattern[i] == "*" || r.pattern[i] == call.path[i];
        if (!same)
            continue;
        methods << QString::fromLatin1(r.method);
        if (r.method == method)
            route = &r;
    }
    if (!route) {
        if (methods.isEmpty())
            return finish(exchange, key->name,
                          {404, failureBody("not_found", "The API has no such path")});
        return finish(exchange, key->name,
                      {405, failureBody("method_not_allowed", "Use " + methods.join(", ")),
                       HttpExchange::kJson,
                       {{"Allow", methods.join(", ").toLatin1()}}});
    }
    if (!route->scope.isEmpty() && !key->scopes.contains(route->scope))
        return finish(exchange, key->name,
                      {403, failureBody("insufficient_scope",
                                        "This key may not do this: it needs the scope \"" +
                                            route->scope + "\"")});
    // A send that comes again with its Idempotency-Key is answered as it was the first time.
    QString remember;
    QByteArray fingerprint;
    if (route->idempotent && !request.header("idempotency-key").isEmpty()) {
        const auto now = QDateTime::currentSecsSinceEpoch();
        while (!rememberedOrder_.isEmpty() &&
               (remembered_.value(rememberedOrder_.first()).time < now - kIdempotencySeconds ||
                rememberedOrder_.size() > kIdempotencyKept)) {
            remembered_.remove(rememberedOrder_.takeFirst());
        }
        remember = key->id + '|' + QString::fromLatin1(request.method) + ' ' +
                   call.path.join('/') + '|' + QString::fromUtf8(request.header("idempotency-key"));
        fingerprint = QCryptographicHash::hash(request.body, QCryptographicHash::Sha256);
        if (const auto it = remembered_.constFind(remember); it != remembered_.cend()) {
            if (it->request != fingerprint)
                return finish(exchange, key->name,
                              {422, failureBody("idempotency_mismatch",
                                                "This Idempotency-Key was used for another "
                                                "request")});
            auto again = it->answer;
            again.headers.append(qMakePair(QByteArray("Idempotent-Replayed"), QByteArray("true")));
            return finish(exchange, key->name, again);
        }
    }
    Answer answer;
    try {
        answer = route->run(call);
    } catch (const ApiFailure &failure) {
        answer = {failure.status, compact(failure.json())};
    } catch (const std::exception &e) {
        answer = {500, failureBody("failed", QString::fromUtf8(e.what()))};
    }
    if (!remember.isEmpty() && answer.status >= 200 && answer.status < 300) {
        remembered_.insert(remember, {QDateTime::currentSecsSinceEpoch(), fingerprint, answer});
        rememberedOrder_ << remember;
    }
    finish(exchange, key->name, answer);
}

// POST /mcp: JSON-RPC for assistants, with the token made for them. MCP's Streamable HTTP lets a
// server without messages of its own answer GET (a stream for those) and DELETE (a session's end)
// with 405; this one keeps no sessions.
void LocalApi::mcp(HttpExchange *exchange) {
    const auto &request = exchange->request();
    static const QString nobody = QString::fromUtf8("—");
    if (!access_.mcpEnabled())
        return finish(exchange, nobody,
                      {403, failureBody("mcp_off",
                                        "The MCP server is off: turn it on in Settings")});
    auto token = request.header("authorization").trimmed();
    token = token.toLower().startsWith("bearer ") ? token.mid(7).trimmed() : QByteArray();
    if (!access_.isMcpToken(token))
        return finish(exchange, nobody,
                      {401,
                       failureBody("unauthorized",
                                   "Send the token of Settings > API & AI > Connect an assistant"),
                       HttpExchange::kJson,
                       {{"WWW-Authenticate", "Bearer realm=\"ynotbit\""}}});
    if (request.method != "POST")
        return finish(exchange, nobody,
                      {405, failureBody("method_not_allowed", "Use POST"), HttpExchange::kJson,
                       {{"Allow", "POST"}}});
    const auto version = QString::fromLatin1(request.header("mcp-protocol-version")).trimmed();
    if (!version.isEmpty() && !McpServer::versions().contains(version))
        return finish(exchange, nobody,
                      {400, failureBody("bad_request",
                                        "MCP-Protocol-Version " + version +
                                            " is not spoken here: use " +
                                            McpServer::versions().join(", "))});
    // The answer may wait for the user; the client may be gone by then.
    const QPointer<HttpExchange> waiting(exchange);
    mcp_.handle(request.body, [waiting](int status, const QByteArray &body) {
        if (waiting && !waiting->answered())
            waiting->respond(status, body, HttpExchange::kJson);
    });
}

// GET /v1/events: a WebSocket when the request asks to upgrade, else an event stream.
void LocalApi::listen(HttpExchange *exchange, const ApiKey &key) {
    const auto &request = exchange->request();
    if (request.method != "GET")
        return finish(exchange, key.name,
                      {405, failureBody("method_not_allowed", "Use GET"), HttpExchange::kJson,
                       {{"Allow", "GET"}}});
    if (!key.scopes.contains("read"))
        return finish(exchange, key.name,
                      {403, failureBody("insufficient_scope",
                                        "This key may not do this: it needs the scope \"read\"")});
    QStringList types;
    qint64 since = -1;
    try {
        types = ApiEvents::parseTypes(param(request.query, "types"));
        // An event stream that reconnects says where it was in Last-Event-ID.
        auto from = QString::fromLatin1(request.header("last-event-id")).trimmed();
        if (from.isEmpty())
            from = param(request.query, "since").trimmed();
        if (!from.isEmpty()) {
            bool ok = false;
            since = from.toLongLong(&ok);
            if (!ok || since < 0)
                throw ApiFailure(400, "bad_request", "\"since\" must be an event's id");
        }
    } catch (const ApiFailure &failure) {
        return finish(exchange, key.name, {failure.status, compact(failure.json())});
    }
    if (!request.header("upgrade").isEmpty()) {
        const auto socket = exchange->acceptWebSocket(); // a broken upgrade is answered 400
        access_.record(key.name, "GET /v1/events", socket ? 101 : 400);
        if (socket)
            events_.addWebSocket(socket, types, since, key.id);
        return;
    }
    access_.record(key.name, "GET /v1/events", 200);
    events_.addStream(exchange, types, since, key.id);
}

QList<ApiRoute> LocalApi::routes() const {
    QList<ApiRoute> out;
    for (const auto &route : routes_)
        out.append({route.method, route.pattern.join('/'), route.scope});
    return out;
}
void LocalApi::addRoutes() {
    const auto json = [](int status, const QJsonValue &value) {
        return Answer{status, compact(value)};
    };
    const auto none = [] { return Answer{204, {}}; };
    const auto add = [this](const char *method, const QString &pattern, const QString &scope,
                            std::function<Answer(const Call &)> run, bool idempotent = false) {
        routes_.push_back({method, pattern.split('/'), scope, idempotent, std::move(run)});
    };
    add("GET", "status", {}, [this, json](const Call &c) {
        auto status = ops_.status();
        status["key"] = QJsonObject{{"name", c.key.name},
                                    {"scopes", QJsonArray::fromStringList(c.key.scopes)}};
        status["api"] = QJsonObject{{"rest", access_.restEnabled()},
                                    {"mcp", access_.mcpEnabled()},
                                    {"port", int(port())}};
        return json(200, status);
    });
    // Identities.
    add("GET", "identities", "read", [this, json](const Call &) {
        return json(200, ops_.identities());
    });
    add("POST", "identities", "identities", [this, json](const Call &c) {
        const auto body = c.body();
        return json(201, ops_.createIdentity(text(body, "label"), text(body, "passphrase")));
    });
    add("POST", "identities/import", "identities", [this, json](const Call &c) {
        return json(200, ops_.importIdentities(text(c.body(), "keys_dat", true)));
    });
    add("PATCH", "identities/*", "identities", [this, json](const Call &c) {
        const auto body = c.body();
        const auto makeDefault = flag(body, "default");
        if (makeDefault && !*makeDefault)
            throw ApiFailure(400, "bad_request",
                             "\"default\" can only be true: make another identity the default");
        std::optional<QString> label;
        if (body.contains("label"))
            label = text(body, "label");
        return json(200, ops_.updateIdentity(c.path[1], label, makeDefault.value_or(false)));
    });
    add("GET", "identities/*/nickname", "read", [this, json](const Call &c) {
        return json(200, ops_.registration(c.path[1]));
    });
    add("POST", "identities/*/nickname", "nickbots", [this, json](const Call &c) {
        return json(202, ops_.registerNickname(c.path[1], text(c.body(), "nickname", true)));
    });
    // The address book.
    add("GET", "contacts", "read", [this, json](const Call &) { return json(200, ops_.contacts()); });
    add("PUT", "contacts/*", "contacts", [this, json](const Call &c) {
        return json(200, ops_.saveContact(c.path[1], text(c.body(), "label")));
    });
    add("DELETE", "contacts/*", "contacts", [this, none](const Call &c) {
        ops_.removeContact(c.path[1]);
        return none();
    });
    // Letters.
    add("GET", "messages", "read", [this, json](const Call &c) {
        const auto &q = c.request.query;
        MessageQuery query;
        if (q.hasQueryItem("folder"))
            query.folder = param(q, "folder");
        query.search = param(q, "search");
        query.source = param(q, "source");
        query.unreadOnly = truth(q, "unread");
        query.limit = number(q, "limit", 50);
        query.offset = number(q, "offset", 0);
        return json(200, ops_.messages(query));
    });
    add(
        "POST", "messages", "messages",
        [this, json](const Call &c) {
            const auto sent = ops_.sendLetter(ApiOps::parseLetter(c.body(), false));
            events_.track(sent["id"].toString(), false);
            return json(202, sent);
        },
        true);
    add("GET", "messages/*", "read", [this, json](const Call &c) {
        return json(200, ops_.message(c.path[1]));
    });
    add("PATCH", "messages/*", "messages", [this, json](const Call &c) {
        const auto body = c.body();
        return json(200, ops_.updateMessage(c.path[1], flag(body, "read"), flag(body, "starred"),
                                            text(body, "folder")));
    });
    add("GET", "messages/*/attachments/*", "read", [this](const Call &c) {
        const auto file = ops_.attachment(c.path[1], c.path[3]);
        const auto type = file.type.isEmpty() ? QByteArray("application/octet-stream")
                                               : file.type.toLatin1();
        return Answer{200, file.bytes, type, {{"Content-Disposition", disposition(file.name)}}};
    });
    add("GET", "messages/*/delivery", "read", [this, json](const Call &c) {
        return json(200, ops_.delivery(c.path[1]));
    });
    add("POST", "messages/*/restore", "messages", [this, json](const Call &c) {
        return json(200, ops_.restoreMessage(c.path[1]));
    });
    add("POST", "messages/*/cancel", "messages", [this, json](const Call &c) {
        return json(200, ops_.cancelMessage(c.path[1]));
    });
    add("POST", "messages/*/retry", "messages", [this, json](const Call &c) {
        const auto row = ops_.retryMessage(c.path[1]);
        events_.track(c.path[1], false);
        return json(200, row);
    });
    // Chats.
    add("GET", "chats", "read", [this, json](const Call &) { return json(200, ops_.chats()); });
    add("GET", "chats/*/*", "read", [this, json](const Call &c) {
        return json(200, ops_.chat(c.path[1], c.path[2], number(c.request.query, "limit", 50)));
    });
    add(
        "POST", "chats/*/*", "messages",
        [this, json](const Call &c) {
            const auto sent = ops_.sendChat(c.path[1], c.path[2], text(c.body(), "body", true));
            events_.track(sent["id"].toString(), true, c.path[1], c.path[2]);
            return json(202, sent);
        },
        true);
    add("POST", "chats/*/*/read", "messages", [this, json](const Call &c) {
        return json(200, ops_.markChatRead(c.path[1], c.path[2]));
    });
    // Chans and subscriptions.
    add("GET", "chans", "read", [this, json](const Call &) { return json(200, ops_.chans()); });
    add("POST", "chans", "chans", [this, json](const Call &c) {
        const auto body = c.body();
        return json(201, ops_.joinChan(text(body, "passphrase", true), text(body, "name"),
                                       text(body, "address")));
    });
    add("GET", "subscriptions", "read", [this, json](const Call &) {
        return json(200, ops_.subscriptions());
    });
    add("POST", "subscriptions", "subscriptions", [this, json](const Call &c) {
        const auto body = c.body();
        return json(201, ops_.subscribe(text(body, "address", true), text(body, "label")));
    });
    add("DELETE", "subscriptions/*", "subscriptions", [this, none](const Call &c) {
        ops_.unsubscribe(c.path[1]);
        return none();
    });
    // Posts.
    add("GET", "posts", "read", [this, json](const Call &c) {
        const auto &q = c.request.query;
        return json(200, ops_.posts(param(q, "from"), number(q, "limit", 50), number(q, "offset", 0)));
    });
    add(
        "POST", "posts", "posts",
        [this, json](const Call &c) {
            const auto sent = ops_.publishPost(ApiOps::parseLetter(c.body(), true));
            events_.track(sent["id"].toString(), false);
            return json(202, sent);
        },
        true);
    // Nicknames.
    add("GET", "nicknames", "read", [this, json](const Call &) { return json(200, ops_.nicknames()); });
    add("GET", "nickbots", "read", [this, json](const Call &) { return json(200, ops_.nickbots()); });
    add("GET", "nicknames/lookups", "read", [this, json](const Call &) {
        return json(200, ops_.lookups());
    });
    add("POST", "nicknames/lookups", "nickbots", [this, json](const Call &c) {
        const auto body = c.body();
        for (const auto kind : {"nickname", "address", "search"})
            if (body.contains(kind))
                return json(202, ops_.lookup(kind, text(body, kind, true)));
        throw ApiFailure(400, "bad_request", "Give a \"nickname\", an \"address\" or a \"search\"");
    });
}
} // namespace bm
