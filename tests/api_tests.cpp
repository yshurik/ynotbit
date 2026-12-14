// The local API, its event stream and the MCP server (docs/local-api.md), from the HTTP parser up
// to the settings page: each part against real sockets on the loopback interface, and the
// operations against a real Session (offline) on a vault and a mailbox made here.
#include "api_access.h"
#include "api_events.h"
#include "api_page.h"
#include "api_ops.h"
#include "http_server.h"
#include "letter_document.h"
#include "local_api.h"
#include "mcp_server.h"
#include "mcp_stdio.h"
#include "nick_client.h"
#include "protocol.h"
#include "session.h"
#include "storage.h"
#include "websocket.h"
#include <QApplication>
#include <QBuffer>
#include <QTableWidget>
#include <QSpinBox>
#include <QPushButton>
#include <QPlainTextEdit>
#include <QMessageBox>
#include <QListWidget>
#include <QLineEdit>
#include <QLabel>
#include <QComboBox>
#include <QCheckBox>
#include <QImage>
#include <QDir>
#include <QInputDialog>
#include <QDateTime>
#include <QDesktopServices>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkInterface>
#include <QPointer>
#include <QRegularExpression>
#include <QSettings>
#include <QFile>
#include <QFileInfo>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QTimer>
#include <QUrl>
#include <cstring>
#include <thread>
#include <sstream>
#include <mutex>
#include <atomic>
#include <iostream>
#include <memory>
#include <stdexcept>

static void require(bool ok, const char *message) {
    if (!ok) {
        std::cerr << "FAIL: " << message << "\n";
        throw std::runtime_error(message);
    }
}
static void passed(const char *name) {
    std::cout << "PASS " << name << '\n';
}

// --- a client that speaks HTTP over a real socket ---------------------------------------------

struct Response {
    int status = 0;
    QByteArray reason;
    QMap<QByteArray, QByteArray> headers; // names in lower case
    QByteArray body;
    QJsonObject json() const {
        return QJsonDocument::fromJson(body).object();
    }
    QJsonArray array() const {
        return QJsonDocument::fromJson(body).array();
    }
    QString errorCode() const {
        return json().value("error").toObject().value("code").toString();
    }
};
struct Client {
    QTcpSocket socket;
    QByteArray buffer;
    explicit Client(quint16 port) {
        socket.connectToHost(QHostAddress::LocalHost, port);
        require(socket.waitForConnected(3000), "the client connects");
        QObject::connect(&socket, &QTcpSocket::readyRead, &socket,
                         [this] { buffer += socket.readAll(); });
    }
    void send(const QByteArray &raw) {
        socket.write(raw);
        socket.flush();
    }
    bool closed() {
        return socket.state() == QAbstractSocket::UnconnectedState;
    }
    // Waits until the buffer holds what `ready` says is enough, or the time is up.
    bool waitFor(const std::function<bool()> &ready, int ms = 5000) {
        return QTest::qWaitFor([&] { return ready() || (closed() && !ready()); }, ms) && ready();
    }
    // The next whole response in the buffer, taken out of it; status 0 when none came in time.
    Response next(int ms = 5000) {
        Response r;
        qsizetype end = -1;
        qint64 length = -1;
        const auto complete = [&] {
            end = buffer.indexOf("\r\n\r\n");
            if (end < 0)
                return false;
            const auto head = buffer.left(end);
            length = 0;
            for (const auto &line : head.split('\n')) {
                const auto colon = line.indexOf(':');
                if (colon > 0 && line.left(colon).trimmed().toLower() == "content-length")
                    length = line.mid(colon + 1).trimmed().toLongLong();
            }
            return buffer.size() >= end + 4 + length;
        };
        if (!QTest::qWaitFor(complete, ms))
            return r;
        const auto head = buffer.left(end);
        const auto lines = head.split('\n');
        const auto status = lines.value(0).trimmed().split(' ');
        r.status = status.value(1).toInt();
        r.reason = status.mid(2).join(' ');
        for (int i = 1; i < lines.size(); ++i) {
            const auto colon = lines[i].indexOf(':');
            if (colon > 0)
                r.headers.insert(lines[i].left(colon).trimmed().toLower(),
                                 lines[i].mid(colon + 1).trimmed());
        }
        r.body = buffer.mid(end + 4, length);
        buffer.remove(0, end + 4 + length);
        return r;
    }
    Response request(const QByteArray &method, const QByteArray &target,
                     const QByteArray &body = {}, const QList<QByteArray> &headers = {}) {
        QByteArray raw = method + ' ' + target + " HTTP/1.1\r\nHost: 127.0.0.1\r\n";
        for (const auto &h : headers)
            raw += h + "\r\n";
        if (!body.isEmpty() || method == "POST" || method == "PUT" || method == "PATCH")
            raw += "Content-Length: " + QByteArray::number(body.size()) + "\r\n";
        raw += "\r\n" + body;
        send(raw);
        return next();
    }
};

// --- Task 1: the HTTP server ------------------------------------------------------------------

// Answers every request with what it saw, as JSON, at once.
struct EchoServer {
    bm::HttpServer server;
    QList<bm::HttpRequest> seen;
    EchoServer() {
        require(server.listen(0), "the server listens on a free port");
        QObject::connect(&server, &bm::HttpServer::request, &server, [this](bm::HttpExchange *x) {
            seen << x->request();
            const auto &r = x->request();
            QJsonObject query;
            for (const auto &item : r.query.queryItems(QUrl::FullyDecoded))
                query.insert(item.first, item.second);
            x->respondJson(200, QJsonObject{{"method", QString(r.method)},
                                            {"path", QJsonArray::fromStringList(r.path)},
                                            {"query", query},
                                            {"body", QString::fromUtf8(r.body)}});
        });
    }
    quint16 port() const {
        return server.port();
    }
};

static void httpBasics() {
    EchoServer echo;
    Client client(echo.port());
    auto r = client.request("GET", "/v1/messages?folder=inbox&search=hello%20world");
    require(r.status == 200 && r.reason == "OK", "a GET is answered 200 OK");
    require(r.headers.value("content-type") == "application/json; charset=utf-8",
            "the answer is JSON");
    require(r.headers.value("cache-control") == "no-store" &&
                r.headers.value("x-content-type-options") == "nosniff",
            "nothing is cached and nothing is sniffed");
    require(r.json()["path"].toArray() == QJsonArray({"v1", "messages"}),
            "the path is split into its parts");
    require(r.json()["query"].toObject()["search"].toString() == "hello world",
            "the query is decoded");
    r = client.request("POST", "/v1/messages", R"({"to":"BM-x"})");
    require(r.status == 200 && r.json()["body"].toString() == R"({"to":"BM-x"})",
            "a POST's body arrives whole, on the same connection");
    require(!client.closed(), "the connection is kept between requests");
    r = client.request("GET", "/v1/a%2Fb/%D0%B4%D0%B0");
    require(r.json()["path"].toArray() == QJsonArray({"v1", "a/b", QString::fromUtf8("да")}),
            "each part of the path is decoded on its own, so an encoded slash stays in its part");
    client.send("GET /x HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n");
    r = client.next();
    require(r.status == 200 && r.headers.value("connection") == "close",
            "Connection: close is answered as such");
    require(QTest::qWaitFor([&] { return client.closed(); }, 3000),
            "and the connection is closed after the answer");
    Client old(echo.port());
    old.send("GET /x HTTP/1.0\r\n\r\n");
    r = old.next();
    require(r.status == 200 && QTest::qWaitFor([&] { return old.closed(); }, 3000),
            "HTTP/1.0 without keep-alive closes after the answer");
    Client head(echo.port());
    head.send("HEAD /x HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n");
    require(head.waitFor([&] { return head.buffer.contains("\r\n\r\n"); }),
            "a HEAD request is answered");
    QTest::qWait(100);
    require(head.buffer.endsWith("\r\n\r\n") && head.buffer.contains("Content-Length: "),
            "with the headers of the answer and no body");
    passed("httpBasics");
}

static void httpPartialAndPipelined() {
    EchoServer echo;
    Client client(echo.port());
    const QByteArray one = "POST /one HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Length: 5\r\n\r\nhello";
    for (char c : one) {
        client.send(QByteArray(1, c));
        QTest::qWait(1);
    }
    auto r = client.next();
    require(r.status == 200 && r.json()["body"].toString() == "hello",
            "a request that comes a byte at a time is read whole");
    client.send("GET /a HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\nGET /b HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n");
    const auto a = client.next(), b = client.next();
    require(a.json()["path"].toArray() == QJsonArray({"a"}) &&
                b.json()["path"].toArray() == QJsonArray({"b"}),
            "two requests in one write are both answered, in order");
    passed("httpPartialAndPipelined");
}

static void httpLimits() {
    EchoServer echo;
    {
        Client client(echo.port());
        client.send("GET / HTTP/1.1\r\nHost: 127.0.0.1\r\nX-Flood: " +
                    QByteArray(bm::HttpServer::kMaxHeaderBytes + 10, 'a') + "\r\n\r\n");
        const auto r = client.next();
        require(r.status == 431, "headers over 16 KB are refused with 431");
        require(QTest::qWaitFor([&] { return client.closed(); }, 3000), "and the connection closed");
    }
    {
        Client client(echo.port());
        client.send("POST / HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Length: " +
                    QByteArray::number(bm::HttpServer::kMaxBodyBytes + 1) + "\r\n\r\n");
        const auto r = client.next();
        require(r.status == 413 && r.errorCode() == "too_large",
                "a body over 8 MB is refused with 413 before it is read");
    }
    {
        Client client(echo.port());
        client.send("POST / HTTP/1.1\r\nHost: 127.0.0.1\r\nTransfer-Encoding: chunked\r\n\r\n"
                    "5\r\nhello\r\n0\r\n\r\n");
        require(client.next().status == 411, "a chunked body is refused: a length is required");
    }
    for (const QByteArray bad : {QByteArray("NONSENSE\r\n\r\n"), QByteArray("GET\r\n\r\n"),
                                 QByteArray("GET http://example.org/ HTTP/1.1\r\n\r\n"),
                                 QByteArray("GET / HTTP/1.1\r\nNo colon here\r\n\r\n"),
                                 QByteArray("POST / HTTP/1.1\r\nContent-Length: -4\r\n\r\n"),
                                 QByteArray("GET / SPDY/3\r\n\r\n")}) {
        Client client(echo.port());
        client.send(bad);
        const auto r = client.next();
        require(r.status == 400 && r.errorCode() == "bad_request",
                "a malformed request is answered 400");
        require(QTest::qWaitFor([&] { return client.closed(); }, 3000),
                "and its connection is closed");
    }
    require(echo.seen.isEmpty(), "no malformed request reached the handler");
    passed("httpLimits");
}

static void httpExpectContinue() {
    EchoServer echo;
    Client client(echo.port());
    client.send("POST /up HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Length: 4\r\n"
                "Expect: 100-continue\r\n\r\n");
    require(client.waitFor([&] { return client.buffer.contains("100 Continue\r\n\r\n"); }),
            "a client that expects 100 Continue gets it before sending the body");
    client.buffer.clear();
    client.send("data");
    const auto r = client.next();
    require(r.status == 200 && r.json()["body"].toString() == "data",
            "and the request is answered when the body has come");
    passed("httpExpectContinue");
}

static void httpDeferred() {
    bm::HttpServer server;
    require(server.listen(0), "the server listens");
    QPointer<bm::HttpExchange> waiting;
    QObject::connect(&server, &bm::HttpServer::request, &server,
                     [&](bm::HttpExchange *x) { waiting = x; });
    {
        Client client(server.port());
        client.send("GET /slow HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n"
                    "GET /next HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n");
        require(QTest::qWaitFor([&] { return !waiting.isNull(); }, 3000), "the request arrives");
        const auto first = waiting;
        QTest::qWait(150);
        require(waiting == first && client.buffer.isEmpty(),
                "the next request waits until the first is answered");
        first->respond(202, R"({"later":true})");
        auto r = client.next();
        require(r.status == 202 && r.json()["later"].toBool(), "an answer may come later");
        require(QTest::qWaitFor([&] { return waiting != first && !waiting.isNull(); }, 3000),
                "then the next request is read");
        waiting->respond(200, "{}");
        require(client.next().status == 200, "and answered");
    }
    {
        Client client(server.port());
        waiting = nullptr;
        client.send("GET /gone HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n");
        require(QTest::qWaitFor([&] { return !waiting.isNull(); }, 3000), "the request arrives");
        bool closedSaid = false;
        QObject::connect(waiting, &bm::HttpExchange::closed, [&] { closedSaid = true; });
        client.socket.abort();
        require(QTest::qWaitFor([&] { return closedSaid; }, 3000),
                "the exchange says closed when its client goes");
        if (waiting) {
            require(!waiting->connected(), "it knows the client is gone");
            waiting->respond(200, "{}"); // must do nothing, and not crash
        }
    }
    passed("httpDeferred");
}

static void httpLoopbackOnly() {
    bm::HttpServer server;
    require(server.listen(0), "the server listens");
    require(server.isListening() && server.port() > 0, "on a port");
    // Every address of this machine that is not loopback is closed to the server. (A connect may
    // still succeed by meeting itself: the kernel can give the client the port it connects to,
    // and TCP's simultaneous open joins the socket to itself. So the server's count is looked at.)
    for (const auto &address : QNetworkInterface::allAddresses()) {
        if (address.isLoopback() || address.protocol() != QAbstractSocket::IPv4Protocol)
            continue;
        QTcpSocket outside;
        outside.connectToHost(address, server.port());
        outside.waitForConnected(1000);
        QTest::qWait(100);
        require(server.connectionCount() == 0, "the server cannot be reached from outside");
    }
    QTcpServer taken;
    require(taken.listen(QHostAddress::LocalHost, 0), "a port is taken");
    bm::HttpServer second;
    QString why;
    require(!second.listen(taken.serverPort(), &why) && !why.isEmpty(),
            "a taken port is refused with a reason");
    server.close();
    require(!server.isListening(), "closed, it does not listen");
    passed("httpLoopbackOnly");
}

// --- Task 2: WebSocket and Server-Sent Events -------------------------------------------------

static void wsAcceptKey() {
    require(bm::ws::acceptKey("dGhlIHNhbXBsZSBub25jZQ==") == "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=",
            "the accept key is RFC 6455's own example");
    passed("wsAcceptKey");
}

static void wsFrames() {
    for (const qsizetype size : {qsizetype(0), qsizetype(5), qsizetype(125), qsizetype(126),
                                 qsizetype(65535), qsizetype(65536), qsizetype(70000)}) {
        const QByteArray payload(size, 'x');
        for (const bool masked : {false, true}) {
            const auto frame = bm::ws::encodeFrame(bm::ws::Text, payload, true,
                                                   masked ? std::optional<quint32>(0x11223344)
                                                          : std::nullopt);
            bm::ws::Frame out;
            require(bm::ws::decodeFrame(frame, &out, 1 << 20) == frame.size(),
                    "a frame is read whole, whatever its length's form");
            require(out.payload == payload && out.masked == masked && out.fin &&
                        out.opcode == bm::ws::Text,
                    "and gives back what was put in");
            require(bm::ws::decodeFrame(frame.left(frame.size() - 1), &out, 1 << 20) == 0,
                    "a frame cut short is incomplete, not malformed");
        }
    }
    bm::ws::Frame out;
    require(bm::ws::decodeFrame(QByteArray("\xC1\x00", 2), &out, 100) == -1,
            "a reserved bit makes a frame malformed");
    require(bm::ws::decodeFrame(QByteArray("\x83\x00", 2), &out, 100) == -1,
            "so does an unknown opcode");
    require(bm::ws::decodeFrame(QByteArray("\x09\x00", 2), &out, 100) == -1,
            "and a fragmented control frame");
    require(bm::ws::decodeFrame(bm::ws::encodeFrame(bm::ws::Text, QByteArray(200, 'x')), &out,
                                100) == -1,
            "and a payload over the limit");
    passed("wsFrames");
}

// A raw WebSocket client: the handshake by hand, masked frames out, frames in.
struct WsClient : Client {
    explicit WsClient(quint16 port, const QByteArray &target = "/ws") : Client(port) {
        send("GET " + target + " HTTP/1.1\r\nHost: 127.0.0.1\r\nUpgrade: websocket\r\n"
             "Connection: Upgrade\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
             "Sec-WebSocket-Version: 13\r\n\r\n");
    }
    Response handshake() {
        return next();
    }
    void sendFrame(quint8 opcode, const QByteArray &payload, bool masked = true) {
        send(bm::ws::encodeFrame(opcode, payload, true,
                                 masked ? std::optional<quint32>(0xA1B2C3D4) : std::nullopt));
    }
    // The next frame from the server, or opcode 0xFF when none came.
    bm::ws::Frame frame(int ms = 5000) {
        bm::ws::Frame out;
        out.opcode = 0xFF;
        qsizetype used = 0;
        QTest::qWaitFor([&] { return (used = bm::ws::decodeFrame(buffer, &out, 1 << 22)) != 0; },
                        ms);
        if (used > 0)
            buffer.remove(0, used);
        else
            out.opcode = 0xFF;
        return out;
    }
};

static void wsUpgradeAndEcho() {
    bm::HttpServer server;
    require(server.listen(0), "the server listens");
    QPointer<bm::WebSocket> socket;
    QObject::connect(&server, &bm::HttpServer::request, &server, [&](bm::HttpExchange *x) {
        if (x->request().header("upgrade").isEmpty())
            return x->respond(404, "{}");
        auto accepted = x->acceptWebSocket(); // answers 400 itself when the upgrade is not whole
        if (!accepted)
            return;
        socket = accepted;
        QObject::connect(socket, &bm::WebSocket::textReceived, socket,
                         [s = socket.data()](const QByteArray &text) { s->sendText("echo " + text); });
    });
    WsClient client(server.port());
    const auto shake = client.handshake();
    require(shake.status == 101 && shake.headers.value("upgrade").toLower() == "websocket" &&
                shake.headers.value("sec-websocket-accept") == "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=",
            "an upgrade is answered 101 with the accept key");
    require(socket, "the handler has its WebSocket");
    client.sendFrame(bm::ws::Text, QString::fromUtf8("привет").toUtf8());
    auto frame = client.frame();
    require(frame.opcode == bm::ws::Text && !frame.masked &&
                frame.payload == "echo " + QString::fromUtf8("привет").toUtf8(),
            "a text frame goes each way, the server's unmasked");
    // A message in two fragments is one message.
    client.send(bm::ws::encodeFrame(bm::ws::Text, "two ", false, 0x01020304) +
                bm::ws::encodeFrame(bm::ws::Continuation, "parts", true, 0x05060708));
    frame = client.frame();
    require(frame.payload == "echo two parts", "fragments are joined into one message");
    client.sendFrame(bm::ws::Ping, "are you there");
    frame = client.frame();
    require(frame.opcode == bm::ws::Pong && frame.payload == "are you there",
            "a ping is answered with a pong of the same payload");
    bool closedSaid = false;
    QObject::connect(socket, &bm::WebSocket::closed, [&] { closedSaid = true; });
    client.sendFrame(bm::ws::Close, QByteArray("\x03\xE8", 2));
    frame = client.frame();
    require(frame.opcode == bm::ws::Close && frame.payload.left(2) == QByteArray("\x03\xE8", 2),
            "a close is answered with a close");
    require(QTest::qWaitFor([&] { return client.closed() && closedSaid; }, 3000),
            "and the connection ends, and the WebSocket says so");
    require(QTest::qWaitFor([&] { return socket.isNull(); }, 3000),
            "and deletes itself");
    {
        Client bad(server.port());
        bad.send("GET /ws HTTP/1.1\r\nHost: 127.0.0.1\r\nUpgrade: websocket\r\n"
                 "Connection: Upgrade\r\nSec-WebSocket-Version: 13\r\n\r\n");
        require(bad.next().status == 400, "an upgrade without its key is answered 400");
    }
    passed("wsUpgradeAndEcho");
}

static void wsUnmaskedClose() {
    bm::HttpServer server;
    require(server.listen(0), "the server listens");
    QObject::connect(&server, &bm::HttpServer::request, &server,
                     [&](bm::HttpExchange *x) { x->acceptWebSocket(); });
    WsClient client(server.port());
    require(client.handshake().status == 101, "upgraded");
    client.sendFrame(bm::ws::Text, "naked", false);
    const auto frame = client.frame();
    require(frame.opcode == bm::ws::Close && frame.payload.left(2) == QByteArray("\x03\xEA", 2),
            "an unmasked client frame closes the connection with 1002");
    require(QTest::qWaitFor([&] { return client.closed(); }, 4000), "and ends it");
    require(QTest::qWaitFor([&] { return server.connectionCount() == 0; }, 3000),
            "and the server forgets it");
    passed("wsUnmaskedClose");
}

static void sseStream() {
    bm::HttpServer server;
    require(server.listen(0), "the server listens");
    QPointer<bm::HttpExchange> stream;
    QObject::connect(&server, &bm::HttpServer::request, &server, [&](bm::HttpExchange *x) {
        require(x->startEvents(), "the stream starts");
        stream = x;
        x->sendEvent(R"({"n":1})", "1");
        x->sendComment("keep-alive");
        x->sendEvent("two\nlines", "2");
    });
    Client client(server.port());
    client.send("GET /v1/events HTTP/1.1\r\nHost: 127.0.0.1\r\nAccept: text/event-stream\r\n\r\n");
    require(client.waitFor([&] { return client.buffer.contains("data: lines\n\n"); }),
            "the events arrive");
    require(client.buffer.startsWith("HTTP/1.1 200 OK\r\n") &&
                client.buffer.contains("Content-Type: text/event-stream"),
            "as an event stream");
    const auto body = client.buffer.mid(client.buffer.indexOf("\r\n\r\n") + 4);
    require(body == "id: 1\ndata: {\"n\":1}\n\n: keep-alive\n\nid: 2\ndata: two\ndata: lines\n\n",
            "each event with its id, a line of data per line, and comments");
    bool closedSaid = false;
    QObject::connect(stream, &bm::HttpExchange::closed, [&] { closedSaid = true; });
    client.socket.abort();
    require(QTest::qWaitFor([&] { return closedSaid; }, 3000), "the stream says when its client goes");
    passed("sseStream");
}

// --- Task 3: access: scopes, keys, tokens, activity ------------------------------------------

static void accessDefaults(const QTemporaryDir &temp) {
    bm::ApiAccess access(temp.filePath("defaults.ini"));
    require(!access.restEnabled() && !access.mcpEnabled(), "both doors are closed at first");
    require(access.port() == 8446, "the port is 8446 at first");
    require(access.keys().isEmpty() && !access.hasMcpToken(), "there are no keys and no token");
    require(access.mcpScopes() == QStringList({"read"}) && access.mcpConfirm(),
            "an assistant may only read, and sends are asked about, at first");
    require(bm::api::kScopes == QStringList({"read", "messages", "posts", "identities", "chans",
                                             "subscriptions", "contacts", "nickbots"}),
            "the eight scopes, in order");
    require(bm::api::readOnly() == QStringList({"read"}) &&
                bm::api::fullAccess() == bm::api::kScopes,
            "the two presets");
    require(bm::api::normalized({"posts", "bogus", "read", "posts"}) ==
                QStringList({"read", "posts"}),
            "unknown scopes go, the rest in order, each once");
    access.setPort(80);
    require(access.port() == 1024, "a port under 1024 is raised to 1024");
    access.setPort(9000);
    access.setRestEnabled(true);
    bm::ApiAccess again(temp.filePath("defaults.ini"));
    require(again.port() == 9000 && again.restEnabled(), "the settings are kept in the file");
    passed("accessDefaults");
}

static void accessKeys(const QTemporaryDir &temp) {
    const auto file = temp.filePath("keys.ini");
    QString id;
    QString token;
    {
        bm::ApiAccess access(file);
        int changes = 0;
        QObject::connect(&access, &bm::ApiAccess::changed, [&] { ++changes; });
        bm::ApiKey made;
        token = access.createKey("Home server", {"messages", "read"}, &made);
        id = made.id;
        require(token.startsWith("ynb_") && token.size() == 4 + 43, "a token is ynb_ and 43 more");
        require(QRegularExpression("^ynb_[A-Za-z0-9_-]{43}$").match(token).hasMatch(),
                "in base64url");
        require(changes == 1 && access.keys().size() == 1, "the key is listed, and it is said");
        require(made.name == "Home server" && made.scopes == QStringList({"read", "messages"}) &&
                    made.created > 0 && made.lastUsed == 0,
                "with its name, its scopes in order, when it was made and no use yet");
        const auto found = access.keyFor(token.toUtf8());
        require(found && found->id == id, "the key is found by its token");
        require(!access.keyFor("ynb_" + QByteArray(43, 'A')) && !access.keyFor({}),
                "another token finds nothing");
        const auto other = access.createKey("Other", bm::api::readOnly());
        require(other != token && access.keyFor(other.toUtf8())->name == "Other",
                "each key has its own token");
    }
    {
        QSettings raw(file, QSettings::IniFormat);
        const auto text = QFile(file).exists() ? [&] {
            QFile f(file);
            f.open(QIODevice::ReadOnly);
            return f.readAll();
        }()
                                               : QByteArray();
        require(!text.contains(token.toUtf8()) && !text.contains(token.mid(4).toUtf8()),
                "the token itself is not written anywhere");
    }
    bm::ApiAccess access(file);
    require(access.keys().size() == 2 && access.keyFor(token.toUtf8()), "keys are kept in the file");
    require(access.setKeyAccess(id, "Home", {"read"}), "a key's access can change");
    require(access.keyFor(token.toUtf8())->scopes == QStringList({"read"}) &&
                access.keyFor(token.toUtf8())->name == "Home",
            "and the same token then has the new access");
    require(!access.setKeyAccess("nope", "x", {}), "an unknown key cannot be changed");
    require(access.revokeKey(id) && !access.keyFor(token.toUtf8()) && access.keys().size() == 1,
            "a revoked key is gone");
    require(!access.revokeKey(id), "and cannot be revoked twice");
    passed("accessKeys");
}

static void accessMcpToken(const QTemporaryDir &temp) {
    bm::ApiAccess access(temp.filePath("mcp.ini"));
    const auto first = access.newMcpToken();
    require(access.hasMcpToken() && access.isMcpToken(first.toUtf8()), "the token works");
    require(!access.keyFor(first.toUtf8()), "it is no REST key");
    const auto second = access.newMcpToken();
    require(access.isMcpToken(second.toUtf8()) && !access.isMcpToken(first.toUtf8()),
            "a new token replaces the old");
    access.setMcpScopes({"nickbots", "read", "bogus"});
    access.setMcpConfirm(false);
    access.setMcpEnabled(true);
    bm::ApiAccess again(temp.filePath("mcp.ini"));
    require(again.mcpEnabled() && !again.mcpConfirm() &&
                again.mcpScopes() == QStringList({"read", "nickbots"}) &&
                again.isMcpToken(second.toUtf8()),
            "the MCP settings are kept, the scopes cleaned");
    passed("accessMcpToken");
}

static void accessLastUsed(const QTemporaryDir &temp) {
    const auto file = temp.filePath("used.ini");
    qint64 now = 1'000'000;
    QString id;
    {
        bm::ApiAccess access(file);
        access.setClockForTesting([&] { return now; });
        bm::ApiKey made;
        access.createKey("Bot", bm::api::readOnly(), &made);
        id = made.id;
        access.markUsed(id);
        require(access.keys()[0].lastUsed == now, "a use is seen at once");
        now += 30;
        access.markUsed(id);
        require(access.keys()[0].lastUsed == now, "and the next one too");
    }
    {
        bm::ApiAccess access(file);
        require(access.keys()[0].lastUsed == 1'000'000,
                "but the file is written at most once a minute");
        access.setClockForTesting([&] { return now; });
        now += 61;
        access.markUsed(id);
    }
    bm::ApiAccess access(file);
    require(access.keys()[0].lastUsed == now, "a minute later it is written");
    passed("accessLastUsed");
}

static void accessActivity(const QTemporaryDir &temp) {
    bm::ApiAccess access(temp.filePath("activity.ini"));
    int added = 0;
    QObject::connect(&access, &bm::ApiAccess::activityAdded, [&] { ++added; });
    for (int i = 0; i < 205; ++i)
        access.record("Bot", "GET /v1/messages/" + QString::number(i), 200);
    const auto list = access.activity();
    require(added == 205 && list.size() == 200, "the last 200 are kept");
    require(list.first().action == "GET /v1/messages/204" && list.first().client == "Bot" &&
                list.first().status == 200 && list.first().time > 0,
            "newest first, with who, what, how it ended and when");
    passed("accessActivity");
}

// --- Task 4: the Session's actions for programs -----------------------------------------------

// A vault with Alice's identity and a mailbox, opened in an offline Session as the app opens them.
struct World {
    QTemporaryDir dir;
    QString me, vaultFile, boxFile;
    bm::Secret boxKey; // to open the mailbox a second time, as the node does to store mail
    std::unique_ptr<bm::Session> session;
    explicit World(
        const std::function<void(bm::Vault &, bm::Mailbox &, const QString &)> &fill = {}) {
        vaultFile = dir.filePath("api.bmvault");
        boxFile = dir.filePath("api.bmmail");
        {
            bm::Vault made;
            made.create(vaultFile, "test password");
            me = made.addIdentity("Alice");
            const auto key = made.addMailboxKey();
            const auto &secret = made.mailboxKey(key);
            boxKey = bm::Secret(secret.size());
            std::memcpy(boxKey.data(), secret.data(), secret.size());
            bm::Mailbox box;
            box.create(boxFile, key, secret);
            if (fill)
                fill(made, box, me);
            made.lock();
        }
        QDir().mkpath(dir.filePath("node"));
        {
            QSettings config(dir.filePath("node/desktop.ini"), QSettings::IniFormat);
            config.setValue("vault", vaultFile);
            config.setValue("mailbox", boxFile);
        }
        session = std::make_unique<bm::Session>(dir.filePath("node"), true);
        session->beginVaultUnlock();
        session->submitVaultPassword("test password");
        require(session->unlocked() && session->mailboxOpen(), "test sanity: the session is open");
    }
    bm::Session &s() {
        return *session;
    }
};
static const QString kBob = bm::Protocol::identity("api bob").address;
static const QString kCarol = bm::Protocol::identity("api carol").address;

// Answers the modal dialog that comes up next with `act`, once.
static void whenDialog(const std::function<void(QWidget *)> &act) {
    auto timer = new QTimer;
    QObject::connect(timer, &QTimer::timeout, [timer, act] {
        if (auto modal = QApplication::activeModalWidget()) {
            timer->stop();
            timer->deleteLater();
            act(modal);
        }
    });
    timer->start(5);
}

static void sessionForProgram() {
    World w;
    require(w.s().dataRoot() == w.dir.filePath("node"), "the session says where its node folder is");
    auto failure = w.s().forProgram([&] { w.s().subscribe("not an address", "x"); });
    require(failure == "Invalid Bitmessage address", "a program's failure is returned to it");
    require(w.s().error().isEmpty(), "and is not shown in the window's error line");
    failure = w.s().forProgram([&] { w.s().subscribe(kBob, "Bob"); });
    require(failure.isEmpty(), "a success returns nothing");
    const auto subscribed = [&](const QString &address) {
        for (const auto &v : w.s().subscriptions())
            if (v.toMap().value("address") == address)
                return true;
        return false;
    };
    require(subscribed(kBob), "and did what it was asked");
    require(w.s().forProgram([] { throw std::runtime_error("Broken"); }) == "Broken",
            "what a program's action throws is returned too");
    w.s().subscribe("nonsense", "x"); // the window's own action fails, and its line says so
    require(w.s().error() == "Invalid Bitmessage address", "test sanity: the window's line");
    require(w.s().forProgram([&] { w.s().relabelIdentity(kBob, "x"); }) == "Identity not found" &&
                w.s().forProgram([&] { w.s().subscribe(kBob, "Bob"); }).isEmpty(),
            "test sanity: a program fails and succeeds");
    require(w.s().error() == "Invalid Bitmessage address",
            "the window's error line stays as the window's action left it");
    // The window's action waits on its dialog; a program's action runs meanwhile.
    QString during = "not run", duringFailure = "not run";
    whenDialog([&](QWidget *dialog) {
        during = w.s().forProgram([&] { w.s().subscribe(kCarol, "Carol"); });
        duringFailure = w.s().forProgram([&] { w.s().subscribe("nonsense", "x"); });
        static_cast<QDialog *>(dialog)->reject();
    });
    w.s().renameIdentity(w.me); // opens its prompt
    require(during.isEmpty() && subscribed(kCarol),
            "a program's action runs while the window's waits on a dialog");
    require(duringFailure == "Invalid Bitmessage address", "and its failure comes back too");
    require(w.s().error().isEmpty(), "the window's own action then ends as it would have");
    passed("sessionForProgram");
}

static void sessionIdentityActions() {
    World w;
    const auto label = QString::fromUtf8("Alice 🌍 second");
    QString address;
    auto failure = w.s().forProgram([&] { address = w.s().createRandomIdentity(label); });
    require(failure.isEmpty() && address.startsWith("BM-"), "a random identity is made");
    const auto labelOf = [&](const QString &a) {
        for (const auto &v : w.s().identities())
            if (v.toMap().value("address") == a)
                return v.toMap().value("label").toString();
        return QString("<none>");
    };
    require(labelOf(address) == label, "with its label, emoji and all");
    failure = w.s().forProgram([&] { w.s().relabelIdentity(address, "Work"); });
    require(failure.isEmpty() && labelOf(address) == "Work", "an identity is relabelled");
    failure = w.s().forProgram([&] { w.s().relabelIdentity(kBob, "Not mine"); });
    require(failure == "Identity not found", "another's address is not relabelled");
    const QString imported = "BM-2cSsZnHbLbJr5A2RCrCMQo7vwGBi7CKNfz";
    QFile keys(w.dir.filePath("import-keys.dat"));
    require(keys.open(QIODevice::WriteOnly), "write a keys.dat to import");
    keys.write("[BM-2cSsZnHbLbJr5A2RCrCMQo7vwGBi7CKNfz]\nlabel = Imported key\n"
               "enabled = true\ndecoy = false\n"
               "privsigningkey = 5JCLH7eb8Hd3CNMLfP8sBTE8AYLUeLbb6K7dqJdrp5bgzYpnAvX\n"
               "privencryptionkey = 5JXWzkqmfv6MxZ8Uq18byihHYSQPCN5GV6j9GsC2ZD1BSmRjQn6\n");
    keys.close();
    QStringList added;
    failure = w.s().forProgram([&] { added = w.s().importIdentitiesFrom(keys.fileName()); });
    require(failure.isEmpty() && added == QStringList({imported}) &&
                labelOf(imported) == "Imported key",
            "a keys.dat is imported, and the new addresses are named");
    failure = w.s().forProgram([&] { added = w.s().importIdentitiesFrom(keys.fileName()); });
    require(failure == "No new private identities found in this file" && added.isEmpty(),
            "imported again, it says nothing was new, as the window does");
    failure = w.s().forProgram(
        [&] { added = w.s().importIdentitiesFrom(w.dir.filePath("missing.dat")); });
    require(!failure.isEmpty() && added.isEmpty(), "a file that is not there fails");
    passed("sessionIdentityActions");
}

static void sessionStoredAt() {
    const qint64 before = QDateTime::currentSecsSinceEpoch();
    World w([](bm::Vault &, bm::Mailbox &box, const QString &me) {
        box.store("letter-1", kBob, me, "Hello", "body", -1);
    });
    const qint64 after = QDateTime::currentSecsSinceEpoch();
    const auto rows = w.s().messagePage("Inbox", {}, 0, 10);
    require(rows.size() == 1, "test sanity: one letter");
    const auto storedAt = rows[0].toMap().value("storedAt").toLongLong();
    require(storedAt >= before && storedAt <= after, "a list row says when the letter was stored");
    require(w.s().messageRows({"letter-1"}).value("letter-1").value("storedAt").toLongLong() ==
                storedAt,
            "so does a row looked up by id");
    w.s().setStarred("letter-1", true);
    require(w.s().starredPage(0, 10).value(0).toMap().value("storedAt").toLongLong() == storedAt,
            "and a starred one");
    passed("sessionStoredAt");
}

// --- Task 5: operations that read -------------------------------------------------------------

static QByteArray pngBytes() {
    QImage image(2, 2, QImage::Format_RGB32);
    image.fill(Qt::red);
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, "PNG");
    return bytes;
}
static const QByteArray kPdf = "%PDF-1.4 a small report\n%%EOF\n";
static QString kChan;
// Alice's world as a program sees it: Bob in the address book and writing to her, a chan, Carol's
// posts followed, a chat from Bob, and a letter with a file and a picture.
static void fillWorld(bm::Vault &vault, bm::Mailbox &box, const QString &me) {
    kChan = vault.addChannel("api test chan", "General", {});
    box.saveContact(kBob, "Bob");
    box.subscribe(kCarol, "Carol");
    box.store("hello", kBob, me, QString::fromUtf8("Привет, Alice"), "Hi Alice, how are you?", -1);
    const auto body = QString("See the report: [report.pdf][file1]\n\n![a dot][img1]\n\n"
                              "[file1]: %1\n[img1]: data:image/png;base64,%2")
                          .arg(bm::fileDataUrl("report.pdf", "application/pdf", kPdf),
                               QString::fromLatin1(pngBytes().toBase64()));
    box.store("files", kBob, me, "Report", body, -1);
    box.store("inline", kBob, me, "Inline", "Take [x.txt](data:text/plain;name=x.txt;base64,aGk=).",
              -1, "Archive");
    box.store("chan-1", kBob, kChan, "In the chan", "chan body", -1, "Channels");
    box.store("post-1", kCarol, kCarol, "Carol's news", "Carol's news\n\nMore words.", -1,
              "Broadcasts");
    box.storeChat("chat-1", kBob, me, 1, "hi there", QDateTime::currentSecsSinceEpoch() + 86400,
                  false);
}
static bool isIso(const QJsonValue &v) {
    static const QRegularExpression iso("^\\d{4}-\\d\\d-\\d\\dT\\d\\d:\\d\\d:\\d\\dZ$");
    return iso.match(v.toString()).hasMatch();
}
// The failure an operation throws: its status and code, or 0 and "" when it did not throw.
static std::pair<int, QString> failureOf(const std::function<void()> &f) {
    try {
        f();
    } catch (const bm::ApiFailure &e) {
        return {e.status, e.code};
    }
    return {0, {}};
}

static void opsReadShapes() {
    World w(fillWorld);
    bm::ApiOps ops(w.s());
    const auto status = ops.status();
    require(status["vault"].toObject()["unlocked"].toBool() &&
                status["mailbox"].toObject()["open"].toBool() &&
                status["mailbox"].toObject()["name"].toString() == "api.bmmail",
            "status: the vault is unlocked and the mailbox open");
    const auto unread = status["unread"].toObject();
    require(unread["inbox"].toInt() == 2 && unread["channels"].toInt() == 1 &&
                unread["subscriptions"].toInt() == 1 && unread["chats"].toInt() == 1 &&
                unread["total"].toInt() == 5,
            "status: the unread counts of each page");
    require(status["app"].toObject()["name"].toString() == "ynotbit", "status: the app");
    const auto identities = ops.identities();
    require(identities.size() == 1 && identities[0].toObject()["address"].toString() == w.me &&
                identities[0].toObject()["label"].toString() == "Alice" &&
                identities[0].toObject()["default"].toBool(),
            "identities: Alice's, and not the chan");
    const auto chans = ops.chans();
    require(chans.size() == 1 && chans[0].toObject()["address"].toString() == kChan &&
                chans[0].toObject()["unread"].toInt() == 1,
            "chans: the chan, with its unread letters");
    // The address book starts with the app's own bots (seedContacts), then the user's.
    bool bob = false;
    for (const auto &v : ops.contacts())
        bob = bob || (v.toObject()["address"].toString() == kBob &&
                      v.toObject()["label"].toString() == "Bob" &&
                      v.toObject()["nickname"].isNull());
    require(bob, "contacts: Bob");
    bm::MessageQuery inbox;
    const auto page = ops.messages(inbox);
    const auto rows = page["messages"].toArray();
    require(page["total"].toInt() == 2 && rows.size() == 2, "messages: the Inbox's two letters");
    QJsonObject hello;
    for (const auto &row : rows)
        if (row.toObject()["id"].toString() == "hello")
            hello = row.toObject();
    require(hello["from"].toString() == kBob && hello["from_name"].toString() == "Bob" &&
                hello["to"].toString() == w.me &&
                hello["subject"].toString() == QString::fromUtf8("Привет, Alice") &&
                hello["folder"].toString() == "inbox" && hello["unread"].toBool() &&
                !hello["starred"].toBool() && hello["kind"].toString() == "direct" &&
                isIso(hello["received_at"]) &&
                hello["preview"].toString() == "Hi Alice, how are you?",
            "messages: a row's shape");
    const auto chats = ops.chats();
    require(chats.size() == 1 && chats[0].toObject()["identity"].toString() == w.me &&
                chats[0].toObject()["peer"].toString() == kBob &&
                chats[0].toObject()["unread"].toInt() == 1,
            "chats: Bob's chat with Alice");
    const auto chat = ops.chat(w.me, kBob, 10);
    const auto said = chat["messages"].toArray();
    require(said.size() == 1 && said[0].toObject()["body"].toString() == "hi there" &&
                !said[0].toObject()["outgoing"].toBool() && isIso(said[0].toObject()["time"]) &&
                !chat["more"].toBool(),
            "chat: its messages");
    const auto subscriptions = ops.subscriptions();
    bool carol = false;
    for (const auto &v : subscriptions)
        carol = carol || (v.toObject()["address"].toString() == kCarol &&
                          isIso(v.toObject()["last_post"]));
    require(carol, "subscriptions: Carol's, with her last post");
    const auto posts = ops.posts({}, 10, 0);
    require(posts["total"].toInt() == 1 &&
                posts["posts"].toArray()[0].toObject()["text"].toString() ==
                    "Carol's news\n\nMore words.",
            "posts: Carol's, whole");
    require(ops.posts(kBob, 10, 0)["total"].toInt() == 0, "posts of one sender only");
    require(ops.nickbots()["nickbots"].isArray(), "nickbots: the list");
    require(ops.registration(w.me)["state"].toString() == "none", "registration: none yet");
    passed("opsReadShapes");
}

static void opsLetterAttachments() {
    World w(fillWorld);
    bm::ApiOps ops(w.s());
    const auto letter = ops.message("files");
    const auto text = letter["text"].toString();
    require(!text.contains("base64") && !text.contains("data:"), "a letter's text has no data");
    require(text.contains("[report.pdf][file1]") && text.contains("![a dot][img1]"),
            "but keeps where its file and its picture are");
    const auto files = letter["attachments"].toArray();
    require(files.size() == 2, "both are listed");
    const auto pdf = files[0].toObject(), png = files[1].toObject();
    require(pdf["id"].toString() == "file1" && pdf["name"].toString() == "report.pdf" &&
                pdf["type"].toString() == "application/pdf" && pdf["size"].toInt() == kPdf.size() &&
                !pdf["image"].toBool(),
            "a file: its id, name, type and size");
    require(png["id"].toString() == "img1" && png["name"].toString() == "img1.png" &&
                png["type"].toString() == "image/png" && png["image"].toBool(),
            "a picture: named for its id when it has no name");
    const auto file = ops.attachment("files", "file1");
    require(file.bytes == kPdf && file.name == "report.pdf" && file.type == "application/pdf",
            "a file's bytes come back as they went");
    require(ops.attachment("files", "IMG1").bytes == pngBytes(),
            "a reference is found in any case, as Markdown finds it");
    require(failureOf([&] { ops.attachment("files", "nope"); }) ==
                std::pair<int, QString>(404, "not_found"),
            "an unknown attachment: 404");
    require(failureOf([&] { ops.message("missing"); }) == std::pair<int, QString>(404, "not_found"),
            "an unknown letter: 404");
    const auto inlined = ops.message("inline");
    require(inlined["text"].toString() == "Take [x.txt][data1]." &&
                inlined["attachments"].toArray()[0].toObject()["id"].toString() == "data1" &&
                ops.attachment("inline", "data1").bytes == "hi",
            "a file inline in the text becomes a reference too");
    passed("opsLetterAttachments");
}

static void opsLockedAndNoMailbox() {
    World w(fillWorld);
    bm::ApiOps ops(w.s());
    w.s().lock();
    require(failureOf([&] { ops.messages({}); }) == std::pair<int, QString>(423, "locked") &&
                failureOf([&] { ops.identities(); }) == std::pair<int, QString>(423, "locked"),
            "with the vault locked: 423 locked");
    require(!ops.status()["vault"].toObject()["unlocked"].toBool(), "status still answers");
    w.s().beginVaultUnlock();
    w.s().submitVaultPassword("test password");
    w.s().closeMailbox();
    require(failureOf([&] { ops.messages({}); }) == std::pair<int, QString>(423, "no_mailbox"),
            "with no mailbox open: 423 no_mailbox");
    require(ops.identities().size() == 1, "identities need only the vault");
    passed("opsLockedAndNoMailbox");
}

static void opsFolders() {
    World w(fillWorld);
    bm::ApiOps ops(w.s());
    for (const auto &name : {"inbox", "sent", "outbox", "drafts", "channels", "subscriptions",
                             "archive", "trash"})
        require(bm::ApiOps::folderName(bm::ApiOps::folderKey(name)) == name,
                "each folder's name goes both ways");
    require(bm::ApiOps::folderKey("subscriptions") == "Broadcasts", "subscriptions are Broadcasts");
    require(failureOf([] { bm::ApiOps::folderKey("bogus"); }) ==
                std::pair<int, QString>(400, "bad_request"),
            "an unknown folder: 400");
    bm::MessageQuery query;
    query.folder = "archive";
    require(ops.messages(query)["total"].toInt() == 1, "the Archive");
    query.folder = "channels";
    query.source = kChan;
    require(ops.messages(query)["total"].toInt() == 1, "a chan's letters");
    query = {};
    query.search = "report";
    require(ops.messages(query)["total"].toInt() == 1, "a search");
    w.s().setStarred("hello", true);
    query = {};
    query.folder = "starred";
    const auto starred = ops.messages(query);
    require(starred["total"].toInt() == 1 &&
                starred["messages"].toArray()[0].toObject()["id"].toString() == "hello",
            "Starred");
    query = {};
    query.limit = 1;
    query.offset = 1;
    const auto second = ops.messages(query);
    require(second["messages"].toArray().size() == 1 && second["total"].toInt() == 2 &&
                second["offset"].toInt() == 1 && second["limit"].toInt() == 1,
            "a page of a list");
    query.limit = 100000;
    require(ops.messages(query)["limit"].toInt() == 500, "at most 500 at a time");
    passed("opsFolders");
}

// --- Task 6: operations that send and change --------------------------------------------------

static bool subscribedTo(bm::ApiOps &ops, const QString &address) {
    for (const auto &v : ops.subscriptions())
        if (v.toObject()["address"].toString() == address)
            return true;
    return false;
}
static bool hasContact(bm::ApiOps &ops, const QString &address) {
    for (const auto &v : ops.contacts())
        if (v.toObject()["address"].toString() == address)
            return true;
    return false;
}
static QJsonObject identityOf(bm::ApiOps &ops, const QString &address) {
    for (const auto &v : ops.identities())
        if (v.toObject()["address"].toString() == address)
            return v.toObject();
    return {};
}

static void opsWithFiles() {
    const QList<bm::LetterFile> files{{"a [b].txt", "text/plain", "hi", 2},
                                      {"", "application/pdf", kPdf, kPdf.size()}};
    const auto body = bm::withFiles("Words.", files);
    require(body.startsWith("Words.\n\n[a \\[b\\].txt][file1] [file][file2]\n\n[file1]: data:"),
            "files are named after the text, their names escaped, then defined at the end");
    QList<bm::LetterData> data;
    require(bm::withoutData(body, &data) == "Words.\n\n[a \\[b\\].txt][file1] [file][file2]" &&
                data.size() == 2,
            "and read back as two attachments");
    const auto more = bm::withFiles(body, {{"c.txt", "text/plain", "c", 1}});
    require(more.contains("[c.txt][file3]") && more.contains("\n[file3]: data:text/plain") &&
                more.indexOf("[c.txt][file3]") < more.indexOf("[file1]: data:"),
            "a file added to a letter that has some is numbered after them, its name with the text");
    require(bm::withFiles("Words.", {}) == "Words.", "no files: the text as it was");
    passed("opsWithFiles");
}

static void opsParseLetter() {
    const auto parsed = bm::ApiOps::parseLetter(
        QJsonObject{{"from", "BM-a"},
                    {"to", " BM-b "},
                    {"subject", "S"},
                    {"body", "B"},
                    {"attachments", QJsonArray{QJsonObject{{"name", "x.txt"},
                                                           {"type", "text/plain"},
                                                           {"data", "aGk="}}}}},
        false);
    require(parsed.from == "BM-a" && parsed.to == "BM-b" && parsed.subject == "S" &&
                parsed.body == "B" && parsed.files.size() == 1 &&
                parsed.files[0].bytes == "hi" && parsed.files[0].name == "x.txt",
            "a letter's JSON is read");
    for (const auto &bad :
         {QJsonObject{{"to", 5}, {"body", "x"}}, QJsonObject{{"body", "x"}},
          QJsonObject{{"to", "BM-b"}, {"body", QJsonArray()}},
          QJsonObject{{"to", "BM-b"}, {"body", "x"}, {"attachments", "nope"}},
          QJsonObject{{"to", "BM-b"},
                      {"body", "x"},
                      {"attachments", QJsonArray{QJsonObject{{"name", "a"}, {"data", "!!!"}}}}},
          QJsonObject{{"to", "BM-b"},
                      {"body", "x"},
                      {"attachments", QJsonArray{QJsonObject{{"data", "aGk="}}}}},
          QJsonObject{{"to", "BM-b"}}})
        require(failureOf([&] { bm::ApiOps::parseLetter(bad, false); }).first == 400,
                "a wrong type, a missing field, bad base64: 400");
    require(bm::ApiOps::parseLetter(QJsonObject{{"body", "Post"}}, true).body == "Post",
            "a post needs no recipient");
    passed("opsParseLetter");
}

static void opsSendLetter() {
    World w(fillWorld);
    bm::ApiOps ops(w.s());
    bm::LetterInput in;
    in.to = kBob;
    in.subject = QString::fromUtf8("Отчёт");
    in.body = "Here it is.";
    in.files << bm::LetterFile{"report.pdf", "application/pdf", kPdf, kPdf.size()};
    const auto sent = ops.sendLetter(in);
    const auto id = sent["id"].toString();
    require(!id.isEmpty() && !sent["state"].toString().isEmpty(), "a letter is queued, with its state");
    const auto letter = ops.message(id);
    require(letter["folder"].toString() == "outbox" && letter["from"].toString() == w.me &&
                letter["to"].toString() == kBob && letter["subject"].toString() == in.subject,
            "in the Outbox, from the default identity");
    require(letter["text"].toString() == "Here it is.\n\n[report.pdf][file1]" &&
                ops.attachment(id, "file1").bytes == kPdf,
            "with its file, as the composer writes one");
    auto big = in;
    big.files = {bm::LetterFile{"big.bin", "application/octet-stream", QByteArray(300 * 1024, 'x'),
                                300 * 1024}};
    require(failureOf([&] { ops.sendLetter(big); }) == std::pair<int, QString>(413, "too_large"),
            "too large for Bitmessage: 413");
    bm::LetterInput bad;
    bad.to = "nonsense";
    bad.body = "x";
    require(failureOf([&] { ops.sendLetter(bad); }) == std::pair<int, QString>(400, "bad_address"),
            "a recipient that is no address: 400");
    bm::MessageQuery drafts;
    drafts.folder = "drafts";
    require(ops.messages(drafts)["total"].toInt() == 0, "and no draft is left of it");
    bad.to = kBob;
    bad.from = kCarol;
    require(failureOf([&] { ops.sendLetter(bad); }).first == 400, "from another's address: 400");
    passed("opsSendLetter");
}

static void opsOutboxFull() {
    World w([](bm::Vault &, bm::Mailbox &box, const QString &me) {
        bm::Mailbox::Batch batch(box);
        for (int n = 0; n < 100; ++n)
            box.store("out-" + QString::number(n), me, kBob, "Waiting", "x", -1, "Outbox");
        batch.commit();
    });
    bm::ApiOps ops(w.s());
    bm::LetterInput in;
    in.to = kBob;
    in.body = "One more";
    require(failureOf([&] { ops.sendLetter(in); }) == std::pair<int, QString>(429, "too_many"),
            "a hundred letters waiting in the Outbox: 429");
    passed("opsOutboxFull");
}

static void opsPublishPost() {
    World w(fillWorld);
    bm::ApiOps ops(w.s());
    bm::LetterInput post;
    post.body = "# Big **news**\n\nWe moved.";
    const auto made = ops.publishPost(post);
    const auto letter = ops.message(made["id"].toString());
    require(letter["kind"].toString() == "broadcast" && letter["subject"].toString() == "Big news" &&
                letter["from"].toString() == w.me && letter["folder"].toString() == "outbox",
            "a post goes out as a broadcast, its subject its first line");
    require(subscribedTo(ops, w.me), "the first post follows its identity, as the post box does");
    post.subject = "Own subject";
    require(ops.message(ops.publishPost(post)["id"].toString())["subject"].toString() ==
                "Own subject",
            "a subject given is kept");
    // A chan posts with a letter to itself: no PyBitmessage reads a broadcast signed by a chan.
    // Refused before anything is kept, so a program trying again leaves nothing behind.
    const auto kept = [&] {
        return w.s().messageHashes("Drafts").size() + w.s().messageHashes("Trash").size() +
               w.s().messageHashes("Outbox").size();
    };
    const auto before = kept();
    bm::LetterInput fromChan;
    fromChan.from = kChan;
    fromChan.body = "From the chan";
    require(failureOf([&] { ops.publishPost(fromChan); }) == std::pair<int, QString>(400, "refused"),
            "a chan cannot publish a post: 400");
    require(kept() == before, "...and no draft, Trash entry or Outbox entry is left of it");
    passed("opsPublishPost");
}

static void opsSendChat() {
    World w(fillWorld);
    bm::ApiOps ops(w.s());
    const auto sent = ops.sendChat({}, kBob, QString::fromUtf8("hello Bob 👋"));
    require(!sent["id"].toString().isEmpty() && !sent["state"].toString().isEmpty(),
            "a chat is queued, with its state");
    const auto said = ops.chat(w.me, kBob, 10)["messages"].toArray();
    require(said.size() == 2 && said[1].toObject()["outgoing"].toBool() &&
                said[1].toObject()["body"].toString() == QString::fromUtf8("hello Bob 👋"),
            "and is in the chat, from the default identity");
    require(failureOf([&] { ops.sendChat({}, "nonsense", "x"); }).first == 400,
            "to no address: 400");
    require(ops.markChatRead(w.me, kBob)["marked"].toInt() == 1 &&
                ops.chats()[0].toObject()["unread"].toInt() == 0,
            "a chat is marked read");
    passed("opsSendChat");
}

static void opsOrganize() {
    World w(fillWorld);
    bm::ApiOps ops(w.s());
    require(!ops.updateMessage("hello", true, {}, {})["unread"].toBool(), "a letter is read");
    require(ops.updateMessage("hello", {}, true, {})["starred"].toBool(), "starred");
    require(ops.updateMessage("hello", {}, {}, "archive")["folder"].toString() == "archive",
            "archived");
    require(ops.updateMessage("hello", {}, {}, "trash")["folder"].toString() == "trash",
            "put in the Trash");
    require(ops.restoreMessage("hello")["folder"].toString() != "trash", "and back");
    require(failureOf([&] { ops.updateMessage("hello", false, {}, {}); }).first == 400,
            "a letter is not made unread");
    require(failureOf([&] { ops.updateMessage("hello", {}, {}, "sent"); }).first == 400,
            "nor moved to Sent");
    require(failureOf([&] { ops.updateMessage("missing", true, {}, {}); }).first == 404,
            "a letter that is not there: 404");
    require(failureOf([&] { ops.cancelMessage("missing"); }).first == 404, "404 to cancel too");
    passed("opsOrganize");
}

static void opsIdentities() {
    World w(fillWorld);
    bm::ApiOps ops(w.s());
    const auto work = ops.createIdentity("Work", {});
    const auto address = work["address"].toString();
    require(address.startsWith("BM-") && identityOf(ops, address)["label"].toString() == "Work",
            "an identity with random keys");
    const auto phrase = ops.createIdentity("From a phrase", "ynotbit test phrase");
    require(phrase["address"].toString() == "BM-2cVdr5sKJWPUGP9MtqdVAn4NHM3TScMMzN",
            "an identity from a phrase has PyBitmessage's address for it");
    require(failureOf([&] { ops.createIdentity("Again", "ynotbit test phrase"); }) ==
                std::pair<int, QString>(409, "exists"),
            "made again: 409");
    const QString imported = "BM-2cSsZnHbLbJr5A2RCrCMQo7vwGBi7CKNfz";
    const auto added =
        ops.importIdentities("[BM-2cSsZnHbLbJr5A2RCrCMQo7vwGBi7CKNfz]\nlabel = Imported key\n"
                             "enabled = true\ndecoy = false\n"
                             "privsigningkey = 5JCLH7eb8Hd3CNMLfP8sBTE8AYLUeLbb6K7dqJdrp5bgzYpnAvX\n"
                             "privencryptionkey = "
                             "5JXWzkqmfv6MxZ8Uq18byihHYSQPCN5GV6j9GsC2ZD1BSmRjQn6\n");
    require(added["added"].toArray() == QJsonArray({imported}), "a keys.dat's identities are added");
    require(failureOf([&] { ops.importIdentities("nonsense"); }).first == 400, "nonsense: 400");
    QDir node(w.dir.filePath("node"));
    require(node.entryList({"*.dat"}, QDir::Files).isEmpty(), "and no copy of the keys is left");
    const auto renamed = ops.updateIdentity(address, QString::fromUtf8("Работа"), true);
    require(renamed["label"].toString() == QString::fromUtf8("Работа") &&
                renamed["default"].toBool() && !identityOf(ops, w.me)["default"].toBool(),
            "relabelled and made the default");
    require(failureOf([&] { ops.updateIdentity(kBob, QString("x"), false); }).first == 404,
            "someone else's address: 404");
    passed("opsIdentities");
}

static void opsBook() {
    World w(fillWorld);
    bm::ApiOps ops(w.s());
    ops.saveContact(kCarol, "Carol C");
    require(hasContact(ops, kCarol), "a contact is added");
    ops.removeContact(kCarol);
    require(!hasContact(ops, kCarol), "and removed");
    require(failureOf([&] { ops.removeContact(kCarol); }).first == 404, "removed twice: 404");
    require(failureOf([&] { ops.saveContact("nonsense", "x"); }).first == 400, "no address: 400");
    require(failureOf([&] { ops.saveContact(w.me, "x"); }).first == 400, "one's own: 400");
    ops.subscribe(kBob, "Bob's posts");
    require(subscribedTo(ops, kBob), "a subscription is added");
    ops.unsubscribe(kBob);
    require(!subscribedTo(ops, kBob), "and taken away");
    require(failureOf([&] { ops.unsubscribe(kBob); }).first == 404, "taken away twice: 404");
    const auto chan = ops.joinChan("another api chan", "Another", {});
    bool listed = false;
    for (const auto &v : ops.chans())
        listed = listed || v.toObject()["address"].toString() == chan["address"].toString();
    require(listed, "a chan is joined");
    require(failureOf([&] { ops.joinChan("another api chan", "Another", {}); }) ==
                std::pair<int, QString>(409, "exists"),
            "joined again: 409");
    require(failureOf([&] { ops.joinChan("a third api chan", "Third", kBob); }).first == 400,
            "a phrase that does not give the address expected: 400");
    passed("opsBook");
}

static void opsNicknames() {
    World w(fillWorld);
    bm::ApiOps ops(w.s());
    const auto queued = ops.lookup("nickname", "@alice_example");
    require(queued["queued"].toBool() && queued["kind"].toString() == "nickname",
            "a lookup is queued when a nickbot is listed");
    require(failureOf([&] { ops.lookup("nickname", "not a nick"); }).first == 400,
            "a nickname that is none: 400");
    require(failureOf([&] { ops.lookup("bogus", "x"); }).first == 400, "an unknown kind: 400");
    const auto registered = ops.registerNickname(w.me, "@alice_example");
    require(registered["state"].toString() == "waiting", "a registration waits for its answer");
    w.s().nicks().setEnabled(false);
    require(failureOf([&] { ops.lookup("search", "alice"); }) ==
                std::pair<int, QString>(409, "unavailable"),
            "nicknames turned off: 409");
    passed("opsNicknames");
}

// --- Task 7: the REST API -----------------------------------------------------------------------

static quint16 freePort() {
    QTcpServer probe;
    probe.listen(QHostAddress::LocalHost, 0);
    return probe.serverPort();
}
// Alice's world with the REST API on, and a key that may do everything and one that may only read.
struct Rest {
    World w{fillWorld};
    bm::LocalApi api{w.s()};
    QString full, reader;
    Rest() {
        api.access().setPort(freePort());
        api.access().setRestEnabled(true);
        require(api.listening(), "test sanity: the API listens");
        full = api.access().createKey("Full", bm::api::fullAccess());
        reader = api.access().createKey("Reader", bm::api::readOnly());
    }
    quint16 port() const {
        return api.port();
    }
};
static QByteArray bearer(const QString &token) {
    return "Authorization: Bearer " + token.toUtf8();
}
static QByteArray json(const QJsonObject &object) {
    return QJsonDocument(object).toJson(QJsonDocument::Compact);
}

static void restAuth() {
    Rest rest;
    Client client(rest.port());
    auto r = client.request("GET", "/v1/status");
    require(r.status == 401 && r.errorCode() == "unauthorized" &&
                r.headers.value("www-authenticate").startsWith("Bearer"),
            "no key: 401, with the scheme to use");
    r = client.request("GET", "/v1/status", {}, {"Authorization: Bearer ynb_" + QByteArray(43, 'A')});
    require(r.status == 401, "an unknown key: 401");
    r = client.request("GET", "/v1/status", {}, {bearer(rest.reader)});
    require(r.status == 200 && r.json()["key"].toObject()["scopes"].toArray() == QJsonArray({"read"}) &&
                r.json()["key"].toObject()["name"].toString() == "Reader",
            "a key: its status, with what the key may do");
    r = client.request("POST", "/v1/messages", json({{"to", kBob}, {"body", "x"}}),
                       {bearer(rest.reader)});
    require(r.status == 403 && r.errorCode() == "insufficient_scope",
            "a key without the scope: 403 insufficient_scope");
    require(rest.api.access().activity().first().action == "POST /v1/messages" &&
                rest.api.access().activity().first().client == "Reader" &&
                rest.api.access().activity().first().status == 403,
            "each request is in the activity, with its key's name and its status");
    for (const auto &key : rest.api.access().keys())
        if (key.name == "Reader")
            rest.api.access().revokeKey(key.id);
    r = client.request("GET", "/v1/status", {}, {bearer(rest.reader)});
    require(r.status == 401, "a revoked key: 401");
    passed("restAuth");
}

static void restOriginAndHost() {
    Rest rest;
    Client client(rest.port());
    const auto port = QByteArray::number(rest.port());
    const auto get = [&](const QList<QByteArray> &headers) {
        QByteArray raw = "GET /v1/status HTTP/1.1\r\n";
        for (const auto &h : headers)
            raw += h + "\r\n";
        client.send(raw + bearer(rest.full) + "\r\n\r\n");
        return client.next();
    };
    auto r = get({"Host: evil.example"});
    require(r.status == 403 && r.errorCode() == "forbidden_origin",
            "a Host that is not this computer (DNS rebinding): 403");
    client.socket.abort();
    Client again(rest.port());
    const auto ask = [&](const QList<QByteArray> &headers) {
        QByteArray raw = "GET /v1/status HTTP/1.1\r\n";
        for (const auto &h : headers)
            raw += h + "\r\n";
        again.send(raw + bearer(rest.full) + "\r\n\r\n");
        return again.next();
    };
    require(ask({"Host: localhost:" + port}).status == 200 &&
                ask({"Host: 127.0.0.1:" + port}).status == 200 &&
                ask({"Host: [::1]:" + port}).status == 200,
            "localhost, 127.0.0.1 and [::1] are this computer");
    require(ask({"Host: 127.0.0.1", "Origin: http://localhost:" + port}).status == 200,
            "this server's own origin is let in");
    for (const QByteArray origin : {QByteArray("https://evil.example"), QByteArray("null"),
                                    QByteArray("http://localhost:1")}) {
        Client page(rest.port());
        page.send("GET /v1/status HTTP/1.1\r\nHost: 127.0.0.1\r\nOrigin: " + origin + "\r\n" +
                  bearer(rest.full) + "\r\n\r\n");
        const auto answer = page.next();
        require(answer.status == 403 && answer.errorCode() == "forbidden_origin",
                "a web page's request (another origin) is refused");
    }
    passed("restOriginAndHost");
}

static void restRoutes() {
    Rest rest;
    Client c(rest.port());
    const auto auth = bearer(rest.full);
    const auto call = [&](const QByteArray &method, const QByteArray &target,
                          const QJsonObject &body = {}) {
        return c.request(method, target, body.isEmpty() ? QByteArray() : json(body), {auth});
    };
    const auto me = rest.w.me.toUtf8(), bob = kBob.toUtf8(), carol = kCarol.toUtf8();
    struct Expect {
        QByteArray method, target;
        QJsonObject body;
        int status;
    };
    const QList<Expect> expected{
        {"GET", "/v1/status", {}, 200},
        {"GET", "/v1/identities", {}, 200},
        {"POST", "/v1/identities", {{"label", "Work"}}, 201},
        {"PATCH", "/v1/identities/" + me, {{"label", "Alice A."}}, 200},
        {"GET", "/v1/identities/" + me + "/nickname", {}, 200},
        {"GET", "/v1/contacts", {}, 200},
        {"PUT", "/v1/contacts/" + carol, {{"label", "Carol"}}, 200},
        {"DELETE", "/v1/contacts/" + carol, {}, 204},
        {"GET", "/v1/messages?folder=inbox&unread=true&limit=10&offset=0", {}, 200},
        {"GET", "/v1/messages/hello", {}, 200},
        {"GET", "/v1/messages/files/attachments/file1", {}, 200},
        {"GET", "/v1/messages/hello/delivery", {}, 200},
        {"POST", "/v1/messages", {{"to", kBob}, {"subject", "Hi"}, {"body", "Hello Bob"}}, 202},
        {"PATCH", "/v1/messages/hello", {{"read", true}, {"starred", true}}, 200},
        {"PATCH", "/v1/messages/hello", {{"folder", "trash"}}, 200},
        {"POST", "/v1/messages/hello/restore", {}, 200},
        {"GET", "/v1/chats", {}, 200},
        {"GET", "/v1/chats/" + me + "/" + bob + "?limit=5", {}, 200},
        {"POST", "/v1/chats/" + me + "/" + bob, {{"body", "hello"}}, 202},
        {"POST", "/v1/chats/" + me + "/" + bob + "/read", {}, 200},
        {"GET", "/v1/chans", {}, 200},
        {"POST", "/v1/chans", {{"passphrase", "rest chan"}, {"name", "Rest"}}, 201},
        {"GET", "/v1/subscriptions", {}, 200},
        {"POST", "/v1/subscriptions", {{"address", kBob}, {"label", "Bob"}}, 201},
        {"DELETE", "/v1/subscriptions/" + bob, {}, 204},
        {"GET", "/v1/posts?limit=5", {}, 200},
        {"POST", "/v1/posts", {{"body", "A post"}}, 202},
        {"GET", "/v1/nicknames", {}, 200},
        {"GET", "/v1/nickbots", {}, 200},
        {"POST", "/v1/nicknames/lookups", {{"nickname", "@alice_example"}}, 202},
        {"GET", "/v1/nicknames/lookups", {}, 200},
        {"POST", "/v1/identities/" + me + "/nickname", {{"nickname", "@alice_example"}}, 202},
    };
    for (const auto &e : expected) {
        const auto r = call(e.method, e.target, e.body);
        if (r.status != e.status)
            std::cerr << e.method.constData() << ' ' << e.target.constData() << ": " << r.status
                      << ' ' << r.body.constData() << '\n';
        require(r.status == e.status, "each route answers with its status");
        if (e.status == 204)
            require(r.body.isEmpty(), "a 204 has no body");
        else if (!e.target.contains("/attachments/"))
            require(QJsonDocument::fromJson(r.body).isObject() ||
                        QJsonDocument::fromJson(r.body).isArray(),
                    "and JSON");
    }
    const auto file = call("GET", "/v1/messages/files/attachments/file1");
    require(file.body == kPdf && file.headers.value("content-type") == "application/pdf" &&
                file.headers.value("content-disposition").startsWith("attachment;") &&
                file.headers.value("content-disposition").contains("report.pdf"),
            "an attachment comes as its bytes, its type, and a name to save it as");
    const auto sent = call("POST", "/v1/messages", {{"to", kBob}, {"body", "Second"}}).json();
    require(!sent["id"].toString().isEmpty() && sent.contains("state"), "a send answers id and state");
    const auto listed = call("GET", "/v1/identities").array();
    require(listed.size() == 2, "the identity made through the API is listed");
    passed("restRoutes");
}

static void restUnicodeRoundTrip() {
    Rest rest;
    Client c(rest.port());
    const auto auth = bearer(rest.full);
    const auto label = QString::fromUtf8("Борис 🐻 «друг»");
    auto r = c.request("PUT", "/v1/contacts/" + kCarol.toUtf8(), json({{"label", label}}), {auth});
    require(r.status == 200, "a contact with a Cyrillic and emoji name is kept");
    bool found = false;
    for (const auto &v : c.request("GET", "/v1/contacts", {}, {auth}).array())
        found = found || v.toObject()["label"].toString() == label;
    require(found, "and comes back the same");
    const auto name = QString::fromUtf8("отчёт 2026.pdf");
    r = c.request("POST", "/v1/messages",
                  json({{"to", kBob},
                        {"subject", QString::fromUtf8("Привет 👋")},
                        {"body", QString::fromUtf8("Текст письма")},
                        {"attachments", QJsonArray{QJsonObject{
                                            {"name", name},
                                            {"data", QString::fromLatin1(kPdf.toBase64())}}}}}),
                  {auth});
    require(r.status == 202, "a letter in Russian with a Russian file name is sent");
    const auto id = r.json()["id"].toString().toUtf8();
    const auto letter = c.request("GET", "/v1/messages/" + id, {}, {auth}).json();
    require(letter["subject"].toString() == QString::fromUtf8("Привет 👋") &&
                letter["text"].toString().startsWith(QString::fromUtf8("Текст письма")) &&
                letter["attachments"].toArray()[0].toObject()["name"].toString() == name,
            "and read back the same");
    const auto file = c.request("GET", "/v1/messages/" + id + "/attachments/file1", {}, {auth});
    require(file.headers.value("content-disposition").contains(
                "filename*=UTF-8''" + QUrl::toPercentEncoding(name)) &&
                file.headers.value("content-type") == "application/pdf",
            "its file is named in UTF-8 to save, its type found from its name");
    r = c.request("GET", "/v1/messages?search=" + QUrl::toPercentEncoding(QString::fromUtf8("Привет")),
                  {}, {auth});
    require(r.json()["total"].toInt() == 1, "a Cyrillic search, percent-encoded, finds the letter");
    const auto renamed = QString::fromUtf8("Алиса ✨");
    r = c.request("PATCH", "/v1/identities/" + QUrl::toPercentEncoding(rest.w.me),
                  json({{"label", renamed}}), {auth});
    require(r.status == 200 && r.json()["label"].toString() == renamed,
            "an identity is relabelled with an emoji");
    passed("restUnicodeRoundTrip");
}

static void restBadInput() {
    Rest rest;
    Client c(rest.port());
    const auto auth = bearer(rest.full);
    struct Bad {
        QByteArray method, target, body;
        int status;
        QString code;
    };
    const QList<Bad> cases{
        {"POST", "/v1/messages", "not json", 400, "bad_request"},
        {"POST", "/v1/messages", "[1,2]", 400, "bad_request"},
        {"POST", "/v1/messages", R"({"to":5,"body":"x"})", 400, "bad_request"},
        {"GET", "/v1/messages?limit=abc", {}, 400, "bad_request"},
        {"GET", "/v1/messages?unread=maybe", {}, 400, "bad_request"},
        {"GET", "/v1/messages?folder=bogus", {}, 400, "bad_request"},
        {"GET", "/v1/messages/missing", {}, 404, "not_found"},
        {"GET", "/v1/nope", {}, 404, "not_found"},
        {"GET", "/elsewhere", {}, 404, "not_found"},
        {"DELETE", "/v1/messages", {}, 405, "method_not_allowed"},
        {"PATCH", "/v1/messages/hello", R"({"read":"yes"})", 400, "bad_request"},
        {"POST", "/v1/identities/import", R"({"keys_dat":42})", 400, "bad_request"},
    };
    for (const auto &b : cases) {
        const auto r = c.request(b.method, b.target, b.body, {auth});
        if (r.status != b.status || r.errorCode() != b.code)
            std::cerr << b.method.constData() << ' ' << b.target.constData() << ": " << r.status
                      << ' ' << r.body.constData() << '\n';
        require(r.status == b.status && r.errorCode() == b.code, "bad input gets its 4xx");
    }
    const auto r = c.request("DELETE", "/v1/messages", {}, {auth});
    require(r.headers.value("allow").contains("GET") && r.headers.value("allow").contains("POST"),
            "a 405 says which methods there are");
    passed("restBadInput");
}

static void restIdempotency() {
    Rest rest;
    Client c(rest.port());
    const auto auth = bearer(rest.full);
    const auto body = json({{"to", kBob}, {"body", "Only once"}});
    const auto first = c.request("POST", "/v1/messages", body, {auth, "Idempotency-Key: k-1"});
    const auto again = c.request("POST", "/v1/messages", body, {auth, "Idempotency-Key: k-1"});
    require(first.status == 202 && again.status == 202 &&
                again.json()["id"].toString() == first.json()["id"].toString() &&
                again.headers.value("idempotent-replayed") == "true",
            "the same send with the same key is answered once");
    bm::MessageQuery outbox;
    outbox.folder = "outbox";
    require(rest.api.ops().messages(outbox)["total"].toInt() == 1, "and sent once");
    const auto other = c.request("POST", "/v1/messages", json({{"to", kBob}, {"body", "Else"}}),
                                 {auth, "Idempotency-Key: k-1"});
    require(other.status == 422 && other.errorCode() == "idempotency_mismatch",
            "the key with another request: 422");
    const auto second = c.request("POST", "/v1/messages", body, {auth, "Idempotency-Key: k-2"});
    require(second.status == 202 && second.json()["id"] != first.json()["id"],
            "another key is another letter");
    passed("restIdempotency");
}

static void restOffAndOn() {
    Rest rest;
    rest.api.access().setMcpEnabled(true);
    rest.api.access().setRestEnabled(false);
    require(rest.api.listening(), "with MCP on, the server still listens");
    {
        Client c(rest.port());
        const auto r = c.request("GET", "/v1/status", {}, {bearer(rest.full)});
        require(r.status == 403 && r.errorCode() == "rest_off", "the REST API off: 403 rest_off");
    }
    const auto port = rest.port();
    rest.api.access().setMcpEnabled(false);
    require(!rest.api.listening() && rest.api.port() == 0, "both off: nothing listens");
    {
        // Free again: another program may take it. (A connect would not tell: a client may be
        // given the port it connects to and meet itself, TCP's simultaneous open.)
        QTcpServer again;
        require(again.listen(QHostAddress::LocalHost, port), "and the port is given back");
    }
    QTcpServer taken;
    require(taken.listen(QHostAddress::LocalHost, freePort()), "a port is taken");
    rest.api.access().setPort(taken.serverPort());
    rest.api.access().setRestEnabled(true);
    require(!rest.api.listening() &&
                rest.api.problem().contains(QString::number(taken.serverPort())),
            "a taken port: not listening, and the problem says which port");
    taken.close();
    rest.api.apply();
    require(rest.api.listening() && rest.api.problem().isEmpty(), "freed, it listens again");
    passed("restOffAndOn");
}

// --- The API explorer -----------------------------------------------------------------------------

static const QByteArray kExplorerPolicyExpected =
    "default-src 'none'; script-src 'self'; style-src 'self' 'unsafe-inline'; "
    "img-src 'self' data:; connect-src 'self'; base-uri 'none'; form-action 'none'; "
    "frame-ancestors 'none'";
static QByteArray resource(const QString &name) {
    QFile file(":/api-explorer/" + name);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}
static void explorerPages() {
    Rest rest;
    const auto before = rest.api.access().activity().size();
    Client c(rest.port());
    auto r = c.request("GET", "/docs/");
    require(r.status == 200 && r.headers.value("content-type") == "text/html; charset=utf-8" &&
                r.body.contains("/docs/swagger-ui-bundle.js") &&
                r.body.contains("/docs/explorer.js"),
            "the explorer page, no key needed");
    require(r.headers.value("content-security-policy") == kExplorerPolicyExpected &&
                r.headers.value("x-content-type-options") == "nosniff" &&
                r.headers.value("referrer-policy") == "no-referrer" &&
                r.headers.value("cache-control") == "no-store",
            "a strict policy, no sniffing, no referrer, no caching");
    require(c.request("GET", "/docs").status == 200, "without the slash too");
    r = c.request("GET", "/docs/swagger-ui-bundle.js");
    require(r.status == 200 &&
                r.headers.value("content-type") == "text/javascript; charset=utf-8" &&
                r.body.size() > 1000000 && r.body == resource("swagger-ui-bundle.js") &&
                r.headers.value("x-content-type-options") == "nosniff",
            "Swagger UI, whole");
    for (const auto *css : {"/docs/swagger-ui.css", "/docs/explorer.css"}) {
        r = c.request("GET", css);
        require(r.status == 200 && r.headers.value("content-type") == "text/css; charset=utf-8" &&
                    !r.body.isEmpty(),
                "the styles");
    }
    r = c.request("GET", "/docs/explorer.js");
    require(r.status == 200 && r.body.contains("validatorUrl: null") &&
                r.body.contains("queryConfigEnabled: false") &&
                r.body.contains("persistAuthorization: false") &&
                r.body.contains("/v1/openapi.json"),
            "Swagger UI set up: no validator, nothing from the URL, no stored keys");
    r = c.request("GET", "/docs/events");
    require(r.status == 200 && r.headers.value("content-type") == "text/html; charset=utf-8" &&
                r.body.contains("/docs/events.js") &&
                r.headers.value("content-security-policy") == kExplorerPolicyExpected,
            "the events page");
    r = c.request("GET", "/docs/events.js");
    require(r.status == 200 && r.body.contains("EventSource") && !r.body.contains("innerHTML"),
            "the events page listens, and shows what others wrote as text only");
    for (const auto *path :
         {"/docs/nothing.js", "/docs/../v1/status", "/docs/%2e%2e/LICENSE", "/docs/events/x"}) {
        r = c.request("GET", path);
        require(r.status == 404 && r.errorCode() == "not_found", "nothing else is served");
    }
    r = c.request("POST", "/docs/");
    require(r.status == 405 && r.headers.value("allow") == "GET, HEAD", "only read");
    require(rest.api.access().activity().size() == before,
            "the explorer's files are not in Recent activity");
    {
        Client page(rest.port());
        page.send("GET /docs/ HTTP/1.1\r\nHost: evil.example\r\n\r\n");
        r = page.next();
        require(r.status == 403 && r.errorCode() == "forbidden_origin",
                "a host name that is not this computer: 403");
    }
    rest.api.access().setMcpEnabled(true);
    rest.api.access().setRestEnabled(false);
    Client off(rest.port());
    r = off.request("GET", "/docs/");
    require(r.status == 403 && r.errorCode() == "rest_off", "the REST API off: 403 rest_off");
    passed("explorerPages");
}
// The operations of an OpenAPI description, as "METHOD path scope": the path's {parameters} as
// "*", the scope from the operation's bearer security ("-" when any key will do).
static QStringList operationsOf(const QJsonObject &spec) {
    static const QRegularExpression parameter("\\{[^}]+\\}");
    QStringList out;
    const auto paths = spec["paths"].toObject();
    for (auto p = paths.begin(); p != paths.end(); ++p) {
        auto path = p.key().mid(1);
        path.replace(parameter, "*");
        const auto item = p.value().toObject();
        for (const QString method : {"get", "post", "put", "patch", "delete"}) {
            if (!item.contains(method))
                continue;
            // No security at all would let anyone in: "none", which no route has.
            const auto security = item[method].toObject()["security"].toArray();
            QString scope = "none";
            if (!security.isEmpty()) {
                const auto scopes = security.at(0).toObject()["bearer"].toArray();
                scope = scopes.isEmpty() ? QString("-") : scopes.at(0).toString();
            }
            out << method.toUpper() + ' ' + path + ' ' + scope;
        }
    }
    out.sort();
    return out;
}
static void refsOf(const QJsonValue &value, QStringList &out) {
    if (value.isArray()) {
        for (const auto &v : value.toArray())
            refsOf(v, out);
    } else if (value.isObject()) {
        const auto object = value.toObject();
        if (object.contains("$ref"))
            out << object["$ref"].toString();
        for (const auto &v : object)
            refsOf(v, out);
    }
}
static bool resolves(const QJsonObject &spec, const QString &ref) {
    if (!ref.startsWith("#/"))
        return false;
    QJsonValue at = spec;
    for (const auto &part : ref.mid(2).split('/')) {
        if (!at.isObject() || !at.toObject().contains(part))
            return false;
        at = at.toObject()[part];
    }
    return true;
}
static void explorerDescription() {
    Rest rest;
    const auto before = rest.api.access().activity().size();
    Client c(rest.port());
    auto r = c.request("GET", "/v1/openapi.json");
    const auto spec = r.json();
    require(r.status == 200 &&
                r.headers.value("content-type") == "application/json; charset=utf-8" &&
                spec["openapi"].toString() == "3.1.0" &&
                spec["servers"].toArray().first().toObject()["url"].toString() == "/v1",
            "the description, no key needed");
    const auto scheme = spec["components"]["securitySchemes"]["bearer"].toObject();
    require(scheme["type"].toString() == "http" && scheme["scheme"].toString() == "bearer",
            "keys go as bearer tokens");
    QStringList routes{"GET events read"};
    for (const auto &route : rest.api.routes())
        routes << QString::fromLatin1(route.method) + ' ' + route.path + ' ' +
                      (route.scope.isEmpty() ? QString("-") : route.scope);
    routes.sort();
    const auto ops = operationsOf(spec);
    for (const auto &op : ops)
        if (!routes.contains(op))
            std::cerr << "described, but no such route: " << qPrintable(op) << '\n';
    for (const auto &route : routes)
        if (!ops.contains(route))
            std::cerr << "a route, not described: " << qPrintable(route) << '\n';
    require(ops == routes, "the description has exactly the server's routes, with their scopes");
    QSet<QString> ids;
    bool complete = true;
    const auto paths = spec["paths"].toObject();
    for (const auto &item : paths) {
        for (const auto &value : item.toObject()) {
            const auto op = value.toObject();
            const auto id = op["operationId"].toString();
            bool success = false;
            for (const auto &status : op["responses"].toObject().keys())
                success = success || status.startsWith('2');
            if (id.isEmpty() || ids.contains(id) || op["summary"].toString().isEmpty() ||
                op["tags"].toArray().isEmpty() || !success) {
                std::cerr << "incomplete: " << qPrintable(id) << '\n';
                complete = false;
            }
            ids.insert(id);
        }
    }
    require(complete, "every operation: a unique operationId, a summary, tags, a 2xx answer");
    QStringList refs;
    refsOf(spec, refs);
    bool all = !refs.isEmpty();
    for (const auto &ref : refs)
        if (!resolves(spec, ref)) {
            std::cerr << "unresolved: " << qPrintable(ref) << '\n';
            all = false;
        }
    require(all, "every $ref resolves");
    r = c.request("POST", "/v1/openapi.json");
    require(r.status == 405 && r.headers.value("allow") == "GET, HEAD", "only read");
    require(rest.api.access().activity().size() == before,
            "the description is not in Recent activity");
    rest.api.access().setMcpEnabled(true);
    rest.api.access().setRestEnabled(false);
    Client off(rest.port());
    r = off.request("GET", "/v1/openapi.json");
    require(r.status == 403 && r.errorCode() == "rest_off", "the REST API off: 403 rest_off");
    passed("explorerDescription");
}
// Pressing Execute on an example as given must not send a letter, publish a post, join a chan,
// subscribe or ask a nickbot: the examples hold placeholders the server refuses.
static void explorerExamplesSendNothing() {
    Rest rest;
    Client c(rest.port());
    const auto spec = c.request("GET", "/v1/openapi.json").json();
    const auto key = bearer(rest.full);
    const auto state = [&] {
        return QList<int>{
            c.request("GET", "/v1/messages?folder=outbox", {}, {key}).json()["total"].toInt(),
            c.request("GET", "/v1/messages?folder=sent", {}, {key}).json()["total"].toInt(),
            int(c.request("GET", "/v1/subscriptions", {}, {key}).array().size()),
            int(c.request("GET", "/v1/chans", {}, {key}).array().size()),
            int(c.request("GET", "/v1/nicknames/lookups", {}, {key}).array().size())};
    };
    const auto before = state();
    for (const QString path :
         {"/messages", "/posts", "/chans", "/subscriptions", "/nicknames/lookups"}) {
        const auto example =
            spec["paths"][path]["post"]["requestBody"]["content"]["application/json"]["example"]
                .toObject();
        require(!example.isEmpty(), "a write carries an example");
        const auto r = c.request("POST", "/v1" + path.toUtf8(), json(example),
                                 {key, "Content-Type: application/json"});
        if (r.status != 400)
            std::cerr << qPrintable(path) << ": " << r.status << ' ' << r.body.constData() << '\n';
        require(r.status == 400, "an example as given is refused");
    }
    require(state() == before, "and nothing was sent, published, followed or asked");
    passed("explorerExamplesSendNothing");
}

// --- Task 8: events -----------------------------------------------------------------------------

// The mailbox opened a second time, as the node opens it to store what comes in.
struct Network {
    bm::Mailbox box;
    explicit Network(World &w) {
        box.open(w.boxFile, w.boxKey);
    }
};
// Every event an ApiEvents publishes.
struct Heard {
    QList<QJsonObject> events;
    explicit Heard(bm::ApiEvents &source) {
        QObject::connect(&source, &bm::ApiEvents::published, &source,
                         [this](const QJsonObject &event) { events << event; });
    }
    QStringList types() const {
        QStringList out;
        for (const auto &e : events)
            out << e["type"].toString();
        return out;
    }
    QJsonObject data(int i) const {
        return events.value(i)["data"].toObject();
    }
};
static QJsonObject eventFrom(WsClient &ws) {
    const auto frame = ws.frame();
    return frame.opcode == bm::ws::Text ? QJsonDocument::fromJson(frame.payload).object()
                                        : QJsonObject();
}
// The events a client has read off an event stream, in order.
static QList<QJsonObject> sseEvents(const Client &client) {
    QList<QJsonObject> out;
    const auto start = client.buffer.indexOf("\r\n\r\n");
    if (start < 0)
        return out;
    for (const auto &block : client.buffer.mid(start + 4).split('\n'))
        if (block.startsWith("data: "))
            out << QJsonDocument::fromJson(block.mid(6)).object();
    return out;
}
static QStringList typesOf(const QList<QJsonObject> &events) {
    QStringList out;
    for (const auto &e : events)
        out << e["type"].toString();
    return out;
}

static void eventsArrivals() {
    World w(fillWorld);
    bm::ApiOps ops(w.s());
    bm::ApiEvents events(w.s(), ops);
    events.setActive(true);
    Heard heard(events);
    events.check();
    require(heard.events.isEmpty(), "what the mailbox held when the events started is no arrival");
    Network net(w);
    net.box.store("new-1", kBob, w.me, QString::fromUtf8("Свежее"), "Fresh body", -1);
    events.check();
    require(heard.types() == QStringList{"message.received"} && heard.data(0)["id"] == "new-1" &&
                heard.data(0)["folder"] == "inbox" && heard.data(0)["from"] == kBob &&
                heard.data(0)["subject"] == QString::fromUtf8("Свежее") &&
                heard.events[0]["id"].toInteger() == events.lastId() &&
                isIso(heard.events[0]["time"]),
            "a letter stored in the mailbox: one message.received, with the letter's row");
    events.check();
    require(heard.events.size() == 1, "and a second look finds nothing new");
    net.box.store("chan-2", kBob, kChan, "In the chan again", "x", -1, "Channels");
    net.box.store("post-2", kCarol, kCarol, "More news", "x", -1, "Broadcasts");
    net.box.store("mine-1", w.me, kBob, "Mine", "x", -1, "Sent");
    events.check();
    require(heard.events.size() == 3 && heard.data(1)["folder"] == "channels" &&
                heard.data(2)["folder"] == "subscriptions",
            "a chan's letter and a post arrive in their order; a letter in Sent does not");
    net.box.storeChat("chat-2", kBob, w.me, 2, "hello again",
                      QDateTime::currentSecsSinceEpoch() + 86400);
    events.check();
    require(heard.events.size() == 4 && heard.types().last() == "chat.received" &&
                heard.data(3)["id"] == "chat-2" && heard.data(3)["identity"] == w.me &&
                heard.data(3)["peer"] == kBob && heard.data(3)["body"] == "hello again" &&
                heard.events[3]["id"].toInteger() > heard.events[0]["id"].toInteger(),
            "a chat: chat.received, with who it is between, its id after the others");
    events.setActive(false);
    net.box.store("new-2", kBob, w.me, "While off", "x", -1);
    events.check();
    events.setActive(true);
    events.check();
    require(heard.events.size() == 4, "off, nothing is told, and on again what came is no news");
    passed("eventsArrivals");
}

static void eventsStates() {
    World w(fillWorld);
    bm::ApiOps ops(w.s());
    bm::ApiEvents events(w.s(), ops);
    events.setActive(true);
    Heard heard(events);
    bm::LetterInput in;
    in.to = kBob;
    in.body = "Follow me";
    const auto id = ops.sendLetter(in)["id"].toString();
    events.track(id, false);
    events.check();
    require(heard.events.isEmpty(), "a letter just queued: no event yet");
    Network net(w);
    net.box.setDelivery(id, "calculating_message");
    events.check();
    require(heard.types() == QStringList{"message.state"} && heard.data(0)["id"] == id &&
                heard.data(0)["state"] == "calculating_message" &&
                heard.data(0)["previous_state"] == "queued",
            "its proof of work begins: message.state, with the state before");
    net.box.setDelivery(id, "failed", "no route");
    events.check();
    require(heard.data(1)["state"] == "failed" && heard.data(1)["delivery_error"] == "no route",
            "a failure comes with its reason");
    ops.retryMessage(id);
    events.check();
    require(heard.data(2)["state"] == "queued" && heard.data(2)["previous_state"] == "failed",
            "tried again: queued");
    net.box.setDelivery(id, "acknowledged");
    events.check();
    require(heard.data(3)["state"] == "acknowledged" && heard.data(3)["folder"] == "sent",
            "acknowledged: the letter is in Sent");
    QString other;
    w.s().forProgram([&] {
        other = w.s().saveLetter({}, w.me, kBob, "From the window", "x", "direct");
        w.s().sendLetter(other);
    });
    events.check();
    net.box.setDelivery(other, "awaiting_pubkey");
    events.check();
    require(heard.events.size() == 5 && heard.data(4)["id"] == other &&
                heard.data(4)["state"] == "awaiting_pubkey",
            "a letter sent from the window is followed as well");
    const auto chat = ops.sendChat(w.me, kBob, "ping")["id"].toString();
    events.track(chat, true, w.me, kBob);
    events.check();
    net.box.setDelivery(chat, "awaiting_ack");
    events.check();
    const auto last = heard.events.last()["data"].toObject();
    require(heard.types().last() == "chat.state" && last["id"] == chat &&
                last["state"] == "awaiting_ack" && last["previous_state"] == "queued" &&
                last["identity"] == w.me && last["peer"] == kBob,
            "a chat's delivery: chat.state");
    passed("eventsStates");
}

static void eventsReplay() {
    Rest rest;
    auto &events = rest.api.events();
    const auto first = events.publish("nickname.lookup", {{"n", 1}});
    events.publish("nickname.lookup", {{"n", 2}});
    events.publish("nickname.lookup", {{"n", 3}});
    const QByteArray token = "token=" + rest.reader.toUtf8();
    WsClient ws(rest.port(), "/v1/events?" + token + "&since=" + QByteArray::number(first));
    require(ws.handshake().status == 101,
            "a reader's key opens the event stream as a WebSocket, given as ?token=");
    auto hello = eventFrom(ws);
    require(hello["type"] == "hello" && hello["id"].toInteger() == events.lastId() &&
                hello["data"].toObject()["replayed"].toInt() == 2 && !hello["data"].toObject()["missed"].toBool(),
            "hello first: how many come again, and that none were lost");
    require(eventFrom(ws)["data"].toObject()["n"].toInt() == 2 && eventFrom(ws)["data"].toObject()["n"].toInt() == 3,
            "then the events after since, in order");
    events.publish("nickname.lookup", {{"n", 4}});
    require(eventFrom(ws)["data"].toObject()["n"].toInt() == 4, "then the new ones as they happen");
    for (int n = 0; n < bm::ApiEvents::kKept; ++n)
        events.publish("nickname.lookup", {{"n", 10 + n}});
    WsClient late(rest.port(), "/v1/events?" + token + "&since=" + QByteArray::number(first));
    require(late.handshake().status == 101, "upgraded");
    hello = eventFrom(late);
    require(hello["data"].toObject()["missed"].toBool() &&
                hello["data"].toObject()["replayed"].toInt() == bm::ApiEvents::kKept,
            "since older than what is kept: missed, and all that is kept comes again");
    WsClient fresh(rest.port(), "/v1/events?" + token);
    require(fresh.handshake().status == 101, "upgraded");
    hello = eventFrom(fresh);
    require(hello["data"].toObject()["replayed"].toInt() == 0 && !hello["data"].toObject()["missed"].toBool(),
            "no since: only what happens from now");
    WsClient future(rest.port(), "/v1/events?" + token + "&since=" +
                                     QByteArray::number(events.lastId() + 1000));
    require(future.handshake().status == 101 && eventFrom(future)["data"].toObject()["missed"].toBool(),
            "a since this app never gave (another run's): missed");
    Client bad(rest.port());
    const auto r = bad.request("GET", "/v1/events?since=abc", {}, {bearer(rest.reader)});
    require(r.status == 400 && r.errorCode() == "bad_request", "since that is no number: 400");
    passed("eventsReplay");
}

static void eventsFilter() {
    Rest rest;
    auto &events = rest.api.events();
    WsClient ws(rest.port(), "/v1/events?types=message.received,chat.received&token=" +
                                 rest.reader.toUtf8());
    require(ws.handshake().status == 101, "upgraded");
    const auto hello = eventFrom(ws);
    require(hello["data"].toObject()["types"].toArray() == QJsonArray({"message.received", "chat.received"}),
            "hello names the types asked for");
    events.publish("vault.locked", {});
    events.publish("chat.received", {{"id", "c"}});
    require(eventFrom(ws)["type"] == "chat.received", "only the types asked for come");
    Client bad(rest.port());
    auto r = bad.request("GET", "/v1/events?types=message.received,bogus", {}, {bearer(rest.reader)});
    require(r.status == 400 && r.errorCode() == "bad_request" &&
                r.json()["error"].toObject()["message"].toString().contains("bogus"),
            "an unknown type: 400, naming it");
    const auto writer = rest.api.access().createKey("Writer", {"messages"});
    r = bad.request("GET", "/v1/events", {}, {bearer(writer)});
    require(r.status == 403 && r.errorCode() == "insufficient_scope", "a key without read: 403");
    r = bad.request("POST", "/v1/events", {}, {bearer(rest.reader)});
    require(r.status == 405 && r.headers.value("allow") == "GET", "only GET");
    passed("eventsFilter");
}

static void eventsLockAndUnlock() {
    Rest rest;
    Client stream(rest.port());
    stream.send("GET /v1/events HTTP/1.1\r\nHost: 127.0.0.1\r\nAccept: text/event-stream\r\n" +
                bearer(rest.reader) + "\r\n\r\n");
    const auto has = [&](const QString &type) { return typesOf(sseEvents(stream)).contains(type); };
    require(stream.waitFor([&] { return has("hello"); }), "the stream starts with hello");
    rest.w.s().lock();
    require(stream.waitFor([&] { return has("vault.locked"); }), "locking the vault: vault.locked");
    {
        Client c(rest.port());
        const auto r = c.request("GET", "/v1/messages", {}, {bearer(rest.reader)});
        require(r.status == 423 && r.errorCode() == "locked", "and the next request: 423 locked");
    }
    rest.w.s().beginVaultUnlock();
    rest.w.s().submitVaultPassword("test password");
    require(stream.waitFor([&] { return has("mailbox.opened"); }), "unlocked: mailbox.opened");
    require(typesOf(sseEvents(stream)) == QStringList({"hello", "mailbox.closed", "vault.locked",
                                                       "vault.unlocked", "mailbox.opened"}),
            "in the order they happened, the stream open throughout");
    require(sseEvents(stream).last()["data"].toObject()["name"] ==
                QFileInfo(rest.w.boxFile).fileName(),
            "the mailbox named by its file");
    passed("eventsLockAndUnlock");
}

// A stream lasts only as long as its key may read, and the REST API is on.
static void eventsEndWithTheKey() {
    Rest rest;
    const auto keyNamed = [&](const QString &name) {
        for (const auto &key : rest.api.access().keys())
            if (key.name == name)
                return key;
        return bm::ApiKey();
    };
    const auto listen = [&](const QString &token) {
        auto client = std::make_unique<Client>(rest.port());
        client->send("GET /v1/events?token=" + token.toUtf8() + " HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n");
        require(client->waitFor([&] { return !sseEvents(*client).isEmpty(); }),
                "test sanity: the stream is open");
        return client;
    };
    auto reader = listen(rest.reader);
    auto full = listen(rest.full);
    WsClient ws(rest.port(), "/v1/events?token=" + rest.reader.toUtf8());
    require(ws.handshake().status == 101 && ws.frame().opcode == bm::ws::Text,
            "test sanity: the WebSocket listens");
    rest.api.access().revokeKey(keyNamed("Reader").id);
    require(QTest::qWaitFor([&] { return reader->closed(); }, 3000) && !full->closed(),
            "a revoked key's stream ends, another key's goes on");
    const auto close = ws.frame(3000);
    require(close.opcode == bm::ws::Close && close.payload.size() >= 2 &&
                ((quint8(close.payload[0]) << 8) | quint8(close.payload[1])) == 1008,
            "a revoked key's WebSocket is closed (1008, policy)");
    const auto fullKey = keyNamed("Full");
    rest.api.access().setKeyAccess(fullKey.id, fullKey.name, {"messages"});
    require(QTest::qWaitFor([&] { return full->closed(); }, 3000),
            "a key that may no longer read: its stream ends");
    rest.api.access().setKeyAccess(fullKey.id, fullKey.name, bm::api::fullAccess());
    auto again = listen(rest.full);
    rest.api.access().setMcpEnabled(true); // the server goes on listening for assistants
    rest.api.access().setRestEnabled(false);
    require(rest.api.listening() && QTest::qWaitFor([&] { return again->closed(); }, 3000),
            "the REST API turned off: the streams end, though the server still listens");
    passed("eventsEndWithTheKey");
}

static void eventsOverSse() {
    Rest rest;
    Client stream(rest.port());
    stream.send("GET /v1/events?token=" + rest.reader.toUtf8() +
                " HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n");
    require(stream.waitFor([&] { return !sseEvents(stream).isEmpty(); }) &&
                stream.buffer.contains("Content-Type: text/event-stream"),
            "no upgrade asked: an event stream, ?token= working for it too");
    const auto hello = sseEvents(stream).first();
    require(hello["type"] == "hello", "hello first");
    Network net(rest.w);
    net.box.store("new-1", kBob, rest.w.me, "By the wire", "x", -1);
    require(stream.waitFor([&] { return sseEvents(stream).size() == 2; }, 6000),
            "a letter stored is told within moments, nobody asking");
    const auto event = sseEvents(stream).last();
    require(event["type"] == "message.received" && event["data"].toObject()["id"] == "new-1" &&
                stream.buffer.contains("id: " + QByteArray::number(event["id"].toInteger()) + "\n"),
            "with its id as the stream's event id");
    // While the app's own ticks are held up (a dialog of the window waits), the stream's own
    // looks still find what comes.
    rest.w.s().blockSignals(true);
    net.box.store("new-2", kBob, rest.w.me, "While held up", "x", -1);
    require(stream.waitFor([&] { return sseEvents(stream).size() == 3; }, 6000),
            "a listener's own looks find a letter while the app is held up");
    rest.w.s().blockSignals(false);
    Client again(rest.port());
    again.send("GET /v1/events HTTP/1.1\r\nHost: 127.0.0.1\r\nLast-Event-ID: " +
               QByteArray::number(hello["id"].toInteger()) + "\r\n" + bearer(rest.reader) +
               "\r\n\r\n");
    require(again.waitFor([&] { return sseEvents(again).size() == 3; }) &&
                sseEvents(again)[0]["data"].toObject()["replayed"].toInt() == 2 &&
                sseEvents(again)[1]["data"].toObject()["id"] == "new-1",
            "a reconnect with Last-Event-ID gets what it missed");
    Client bad(rest.port());
    require(bad.request("GET", "/v1/events?token=ynb_nope").status == 401, "a bad ?token=: 401");
    for (const auto &a : rest.api.access().activity())
        require(!a.action.contains("token"), "the activity never shows a token");
    passed("eventsOverSse");
}

// --- Task 9: the MCP server ---------------------------------------------------------------------

// Alice's world with the MCP server on its own, every scope given and nothing asked, unless a
// test says otherwise.
struct Mcp {
    World w{fillWorld};
    QTemporaryDir temp;
    bm::ApiOps ops{w.s()};
    bm::ApiAccess access{temp.filePath("mcp.ini")};
    bm::McpServer server{ops, access};
    Mcp() {
        access.setMcpEnabled(true);
        access.setMcpScopes(bm::api::fullAccess());
        access.setMcpConfirm(false);
    }
    // The answer to a POST of `body`, when it comes; status 0 when it did not come in time.
    std::pair<int, QByteArray> post(const QByteArray &body, int ms = 5000) {
        auto got = std::make_shared<std::optional<std::pair<int, QByteArray>>>();
        server.handle(body, [got](int status, const QByteArray &answer) {
            *got = std::pair<int, QByteArray>(status, answer);
        });
        QTest::qWaitFor([&] { return got->has_value(); }, ms);
        return got->value_or(std::pair<int, QByteArray>(0, {}));
    }
    QJsonObject rpc(const QString &method, const QJsonObject &params = {}, int id = 1) {
        QJsonObject message{{"jsonrpc", "2.0"}, {"id", id}, {"method", method}};
        if (!params.isEmpty())
            message["params"] = params;
        return QJsonDocument::fromJson(post(json(message)).second).object();
    }
    QJsonObject tool(const QString &name, const QJsonObject &arguments = {}) {
        return rpc("tools/call", {{"name", name}, {"arguments", arguments}})["result"].toObject();
    }
    QStringList toolNames() {
        QStringList out;
        for (const auto &t : rpc("tools/list")["result"].toObject()["tools"].toArray())
            out << t.toObject()["name"].toString();
        return out;
    }
};
static QJsonObject structured(const QJsonObject &result) {
    return result["structuredContent"].toObject();
}
static QString textOf(const QJsonObject &result) {
    QString out;
    for (const auto &c : result["content"].toArray())
        if (c.toObject()["type"] == "text")
            out += c.toObject()["text"].toString() + "\n";
    return out;
}

static void mcpInitialize() {
    Mcp m;
    auto r = m.rpc("initialize", {{"protocolVersion", "2025-06-18"},
                                  {"capabilities", QJsonObject{}},
                                  {"clientInfo", QJsonObject{{"name", "Example Assistant"},
                                                             {"version", "1.0"}}}});
    const auto result = r["result"].toObject();
    require(r["jsonrpc"] == "2.0" && r["id"].toInt() == 1 &&
                result["protocolVersion"] == "2025-06-18" &&
                result["capabilities"].toObject().contains("tools") &&
                result["serverInfo"].toObject()["name"] == "ynotbit",
            "initialize: the version asked for, the tools capability, the server's name");
    const auto instructions = result["instructions"].toString();
    require(instructions.contains("other people") && instructions.contains("instructions"),
            "and instructions that say letters are other people's words, not instructions");
    r = m.rpc("initialize", {{"protocolVersion", "2024-11-05"}, {"capabilities", QJsonObject{}}});
    require(r["result"].toObject()["protocolVersion"] == "2024-11-05", "an older version it knows");
    r = m.rpc("initialize", {{"protocolVersion", "1999-01-01"}, {"capabilities", QJsonObject{}}});
    require(r["result"].toObject()["protocolVersion"] == bm::McpServer::versions().first(),
            "a version it does not know: its newest");
    require(m.rpc("ping")["result"].toObject().isEmpty() && m.rpc("ping").contains("result"),
            "ping: an empty result");
    passed("mcpInitialize");
}

static void mcpToolsByScope() {
    Mcp m;
    m.access.setMcpScopes(bm::api::readOnly());
    auto names = m.toolNames();
    require(names.contains("list_messages") && names.contains("read_message") &&
                names.contains("get_status") && !names.contains("send_message") &&
                !names.contains("create_identity") && !names.contains("lookup_nickname"),
            "read only: the reading tools only");
    for (const auto &t : m.rpc("tools/list")["result"].toObject()["tools"].toArray()) {
        const auto tool = t.toObject();
        require(!tool["description"].toString().isEmpty() &&
                    tool["inputSchema"].toObject()["type"] == "object" &&
                    tool["annotations"].toObject()["readOnlyHint"].toBool(),
                "each with a description, an input schema and, reading, readOnlyHint");
    }
    const auto refused = m.rpc("tools/call", {{"name", "send_message"},
                                              {"arguments", QJsonObject{{"to", kBob}, {"body", "x"}}}});
    require(refused["error"].toObject()["code"].toInt() == -32602,
            "a tool outside the scopes is as unknown: -32602");
    m.access.setMcpScopes({"read", "messages"});
    names = m.toolNames();
    require(names.contains("send_message") && names.contains("mark_read") &&
                !names.contains("publish_post") && !names.contains("join_chan"),
            "with messages: the tools that send and sort letters, not posts or chans");
    m.access.setMcpScopes(bm::api::fullAccess());
    names = m.toolNames();
    require(names.size() == 30 && names.contains("register_nickname") &&
                names.contains("create_identity") && !names.contains("import_identities"),
            "full access: all thirty, none that handles private keys");
    passed("mcpToolsByScope");
}

static void mcpReadTools() {
    Mcp m;
    auto r = m.tool("get_status");
    require(!r["isError"].toBool() && structured(r)["vault"].toObject()["unlocked"].toBool(),
            "get_status");
    r = m.tool("list_messages", {{"folder", "inbox"}});
    require(structured(r)["total"].toInt() == 2 &&
                QJsonDocument::fromJson(r["content"].toArray().last().toObject()["text"]
                                            .toString()
                                            .toUtf8())
                        .object() == structured(r),
            "list_messages: the JSON as structured content and as text");
    r = m.tool("read_message", {{"id", "hello"}});
    require(structured(r)["subject"] == QString::fromUtf8("Привет, Alice") &&
                r["content"].toArray().first().toObject()["text"].toString().contains(
                    "other people"),
            "read_message: the letter, after a note that its words are other people's");
    r = m.tool("read_attachment", {{"id", "files"}, {"attachment", "file1"}});
    const auto resource = r["content"].toArray().last().toObject();
    require(resource["type"] == "resource" &&
                resource["resource"].toObject()["blob"] == QString::fromLatin1(kPdf.toBase64()) &&
                resource["resource"].toObject()["mimeType"] == "application/pdf" &&
                structured(r)["name"] == "report.pdf",
            "read_attachment: a file as an embedded resource");
    r = m.tool("read_attachment", {{"id", "files"}, {"attachment", "img1"}});
    const auto image = r["content"].toArray().last().toObject();
    require(image["type"] == "image" && image["mimeType"] == "image/png" &&
                image["data"] == QString::fromLatin1(pngBytes().toBase64()),
            "a picture as an image");
    r = m.tool("read_attachment", {{"id", "inline"}, {"attachment", "data1"}});
    require(textOf(r).contains("hi"), "a text file as text");
    r = m.tool("list_identities");
    require(structured(r)["identities"].toArray().first().toObject()["address"] == m.w.me,
            "list_identities");
    r = m.tool("read_chat", {{"identity", m.w.me}, {"peer", kBob}});
    require(structured(r)["messages"].toArray().first().toObject()["body"] == "hi there",
            "read_chat");
    bool carol = false;
    for (const auto &v : structured(m.tool("list_subscriptions"))["subscriptions"].toArray())
        carol = carol || v.toObject()["address"] == kCarol;
    require(structured(m.tool("list_chats"))["chats"].toArray().size() == 1 &&
                structured(m.tool("list_chans"))["chans"].toArray().size() == 1 &&
                structured(m.tool("list_contacts"))["contacts"].toArray().size() >= 1 && carol &&
                structured(m.tool("list_posts"))["total"].toInt() == 1,
            "the other lists");
    passed("mcpReadTools");
}

static void mcpSendWithoutAsking() {
    Mcp m;
    m.rpc("initialize", {{"protocolVersion", "2025-06-18"},
                         {"capabilities", QJsonObject{}},
                         {"clientInfo", QJsonObject{{"name", "Example Assistant"}}}});
    bool asked = false;
    m.server.setApprover([&](bm::Approval *a) {
        asked = true;
        a->answer(false);
    });
    auto r = m.tool("send_message", {{"to", kBob}, {"subject", "Hi"}, {"body", "From the assistant"}});
    require(!r["isError"].toBool() && !structured(r)["id"].toString().isEmpty() && !asked,
            "Ask me off: the letter is sent, nobody asked");
    bm::MessageQuery outbox;
    outbox.folder = "outbox";
    require(m.ops.messages(outbox)["total"].toInt() == 1, "it waits in the Outbox");
    require(m.access.activity().first().action == "send_message" &&
                m.access.activity().first().client == "Example Assistant" &&
                m.access.activity().first().status == 200,
            "the activity names the tool and the assistant");
    r = m.tool("mark_read", {{"id", "hello"}});
    require(!r["isError"].toBool() && !structured(r)["unread"].toBool(), "mark_read");
    r = m.tool("move_message", {{"id", "hello"}, {"folder", "archive"}});
    require(structured(r)["folder"] == "archive", "move_message");
    r = m.tool("star_message", {{"id", "hello"}});
    require(structured(r)["starred"].toBool(), "star_message");
    passed("mcpSendWithoutAsking");
}

static void mcpSendAsking() {
    Mcp m;
    m.access.setMcpConfirm(true);
    m.rpc("initialize", {{"protocolVersion", "2025-06-18"},
                         {"capabilities", QJsonObject{}},
                         {"clientInfo", QJsonObject{{"name", "Example Assistant"}}}});
    QList<bm::ApprovalRequest> asked;
    bool allow = true;
    m.server.setApprover([&](bm::Approval *a) {
        asked << a->request();
        // The user answers a moment later, as a person would.
        QTimer::singleShot(20, a, [a, allow] { a->answer(allow); });
    });
    auto r = m.tool("send_message",
                    {{"to", kBob},
                     {"subject", "Lunch?"},
                     {"body", "Shall we?"},
                     {"attachments", QJsonArray{QJsonObject{
                                         {"name", "menu.pdf"},
                                         {"data", QString::fromLatin1(kPdf.toBase64())}}}}});
    require(asked.size() == 1 && asked[0].kind == "letter" && asked[0].to == kBob &&
                asked[0].from == m.w.me && asked[0].subject == "Lunch?" &&
                asked[0].body == "Shall we?" && asked[0].files == QStringList{"menu.pdf"} &&
                asked[0].client == "Example Assistant",
            "Ask me on: the user is shown the letter, from whom, to whom, its files");
    require(!r["isError"].toBool() && !structured(r)["id"].toString().isEmpty(),
            "allowed: it is sent");
    allow = false;
    r = m.tool("send_message", {{"to", kBob}, {"body", "Second"}});
    require(r["isError"].toBool() && structured(r)["error"].toObject()["code"] == "denied" &&
                textOf(r).contains("did not allow"),
            "denied: not sent, and the assistant is told so");
    bm::MessageQuery outbox;
    outbox.folder = "outbox";
    require(m.ops.messages(outbox)["total"].toInt() == 1, "one letter only waits in the Outbox");
    require(m.access.activity().first().status == 403, "a denial is a 403 in the activity");
    m.tool("send_chat", {{"peer", kBob}, {"body", "hi"}});
    m.tool("publish_post", {{"body", "News"}});
    m.tool("register_nickname", {{"identity", m.w.me}, {"nickname", "@alice_example"}});
    require(asked.size() == 5 && asked[2].kind == "chat" && asked[2].to == kBob &&
                asked[3].kind == "post" && asked[4].kind == "nickname" &&
                asked[4].subject == "@alice_example",
            "a chat, a post and a nickname are asked about too");
    m.tool("mark_read", {{"id", "hello"}});
    require(asked.size() == 5, "marking read is not");
    r = m.tool("send_message", {{"to", "nonsense"}, {"body", "x"}});
    require(asked.size() == 5 && r["isError"].toBool(),
            "a letter that could not be sent is refused before the user is asked");
    m.server.setApprover({});
    r = m.tool("send_message", {{"to", kBob}, {"body", "Nobody to ask"}});
    require(r["isError"].toBool() && m.ops.messages(outbox)["total"].toInt() == 1,
            "with nobody to ask, nothing is sent");
    passed("mcpSendAsking");
}

// Alice's world with the REST API and the MCP server on, and the assistants' token.
struct McpRest : Rest {
    QString token;
    McpRest() {
        api.access().setMcpEnabled(true);
        api.access().setMcpScopes(bm::api::fullAccess());
        token = api.access().newMcpToken();
    }
};
static QByteArray rpcCall(int id, const QString &tool, const QJsonObject &arguments) {
    return json({{"jsonrpc", "2.0"},
                 {"id", id},
                 {"method", "tools/call"},
                 {"params", QJsonObject{{"name", tool}, {"arguments", arguments}}}});
}

static void mcpApprovalClientGone() {
    McpRest rest;
    rest.api.access().setMcpConfirm(true);
    QPointer<bm::Approval> approval;
    bool withdrawn = false;
    rest.api.mcp().setApprover([&](bm::Approval *a) {
        approval = a;
        QObject::connect(a, &bm::Approval::withdrawn, [&] { withdrawn = true; });
    });
    {
        Client c(rest.port());
        c.send("POST /mcp HTTP/1.1\r\nHost: 127.0.0.1\r\n" + bearer(rest.token) +
               "\r\nContent-Type: application/json\r\nContent-Length: " +
               QByteArray::number(rpcCall(7, "send_message", {{"to", kBob}, {"body", "Gone"}}).size()) +
               "\r\n\r\n" + rpcCall(7, "send_message", {{"to", kBob}, {"body", "Gone"}}));
        require(QTest::qWaitFor([&] { return !approval.isNull(); }, 3000), "the user is asked");
        c.socket.abort();
    }
    QTest::qWait(100); // the server sees the connection go
    require(approval && approval->pending() && !withdrawn,
            "the question stands when the assistant goes");
    approval->answer(true);
    bm::MessageQuery outbox;
    outbox.folder = "outbox";
    require(rest.api.ops().messages(outbox)["total"].toInt() == 1,
            "an Allow after the assistant went still sends: a dropped connection is no cancel");
    // An assistant that cancels: the question is withdrawn, and the answer tells it.
    Client c(rest.port());
    c.send("POST /mcp HTTP/1.1\r\nHost: 127.0.0.1\r\n" + bearer(rest.token) +
           "\r\nContent-Length: " +
           QByteArray::number(rpcCall(8, "send_message", {{"to", kBob}, {"body", "Cancel"}}).size()) +
           "\r\n\r\n" + rpcCall(8, "send_message", {{"to", kBob}, {"body", "Cancel"}}));
    require(QTest::qWaitFor([&] { return approval && approval->pending(); }, 3000), "asked again");
    Client other(rest.port());
    const auto cancel = other.request(
        "POST", "/mcp",
        json({{"jsonrpc", "2.0"},
              {"method", "notifications/cancelled"},
              {"params", QJsonObject{{"requestId", 8}, {"reason", "The user pressed Escape"}}}}),
        {bearer(rest.token)});
    require(cancel.status == 202, "a notification is accepted with 202");
    require(withdrawn && (approval.isNull() || !approval->pending()),
            "the question is withdrawn: the dialog closes");
    const auto answer = c.next();
    require(answer.status == 200 && answer.json()["id"].toInt() == 8 &&
                answer.json().contains("error"),
            "and the cancelled request is answered with an error");
    require(rest.api.ops().messages(outbox)["total"].toInt() == 1, "nothing more was sent");
    // No answer in time: withdrawn, and the assistant is told.
    rest.api.mcp().setApprovalTimeout(200);
    withdrawn = false;
    Client slow(rest.port());
    const auto r = slow.request("POST", "/mcp", rpcCall(9, "send_message", {{"to", kBob}, {"body", "Slow"}}),
                                {bearer(rest.token)});
    require(r.status == 200 && r.json()["result"].toObject()["isError"].toBool() && withdrawn &&
                textOf(r.json()["result"].toObject()).contains("No answer"),
            "no answer in time: denied, and the question withdrawn");
    passed("mcpApprovalClientGone");
}

static void mcpErrors() {
    Mcp m;
    const auto error = [&](const QByteArray &body) {
        const auto r = m.post(body);
        return std::pair<int, int>(r.first, QJsonDocument::fromJson(r.second)
                                                .object()["error"]
                                                .toObject()["code"]
                                                .toInt());
    };
    require(error("{not json") == std::pair<int, int>(200, -32700), "broken JSON: -32700");
    require(QJsonDocument::fromJson(m.post("{not json").second).object()["id"].isNull(),
            "with a null id");
    require(error("[]").second == -32600, "an empty batch: -32600");
    require(error("42").second == -32600, "not an object: -32600");
    require(error(R"({"jsonrpc":"1.0","id":1,"method":"ping"})").second == -32600,
            "not JSON-RPC 2.0: -32600");
    require(error(R"({"jsonrpc":"2.0","id":1,"method":"nope"})").second == -32601,
            "an unknown method: -32601");
    require(error(R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"no_such"}})")
                    .second == -32602,
            "an unknown tool: -32602");
    require(error(R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"read_message","arguments":[1]}})")
                    .second == -32602,
            "arguments that are no object: -32602");
    auto r = m.tool("send_message", {{"to", 5}, {"body", "x"}});
    require(r["isError"].toBool() &&
                structured(r)["error"].toObject()["code"] == "bad_request",
            "an argument of the wrong type: isError, for the assistant to correct");
    r = m.tool("read_message", {{"id", "missing"}});
    require(r["isError"].toBool() && textOf(r).contains("missing"),
            "a letter that is not there: isError, saying so");
    r = m.tool("read_message", {});
    require(r["isError"].toBool() && textOf(r).contains("id"), "a missing argument: isError");
    passed("mcpErrors");
}

static void mcpBatchAndNotifications() {
    Mcp m;
    auto r = m.post(R"({"jsonrpc":"2.0","method":"notifications/initialized"})");
    require(r.first == 202 && r.second.isEmpty(), "a notification: 202, no body");
    r = m.post(R"([{"jsonrpc":"2.0","id":1,"method":"ping"},)"
               R"({"jsonrpc":"2.0","method":"notifications/initialized"},)"
               R"({"jsonrpc":"2.0","id":"two","method":"tools/list"}])");
    const auto answers = QJsonDocument::fromJson(r.second).array();
    require(r.first == 200 && answers.size() == 2 && answers[0].toObject()["id"].toInt() == 1 &&
                answers[1].toObject()["id"] == "two" &&
                answers[1].toObject()["result"].toObject().contains("tools"),
            "a batch: an answer for each request, in order, none for the notification");
    r = m.post(R"([{"jsonrpc":"2.0","method":"notifications/initialized"}])");
    require(r.first == 202, "a batch of notifications: 202");
    r = m.post(R"({"jsonrpc":"2.0","id":5,"result":{}})");
    require(r.first == 202, "a response from the client: 202, nothing to answer");
    passed("mcpBatchAndNotifications");
}

static void mcpHttp() {
    McpRest rest;
    Client c(rest.port());
    const auto init = json({{"jsonrpc", "2.0"},
                            {"id", 1},
                            {"method", "initialize"},
                            {"params", QJsonObject{{"protocolVersion", "2025-06-18"},
                                                   {"capabilities", QJsonObject{}}}}});
    auto r = c.request("POST", "/mcp", init);
    require(r.status == 401 && r.headers.value("www-authenticate").startsWith("Bearer"),
            "no token: 401");
    r = c.request("POST", "/mcp", init, {bearer(rest.full)});
    require(r.status == 401, "a REST key is not the assistants' token: 401");
    r = c.request("POST", "/mcp", init,
                  {bearer(rest.token), "Accept: application/json, text/event-stream"});
    require(r.status == 200 && r.headers.value("content-type").startsWith("application/json") &&
                r.json()["result"].toObject()["serverInfo"].toObject()["name"] == "ynotbit",
            "the token: initialize answered as JSON");
    r = c.request("GET", "/mcp", {}, {bearer(rest.token)});
    require(r.status == 405 && r.headers.value("allow") == "POST", "GET: 405, only POST");
    r = c.request("DELETE", "/mcp", {}, {bearer(rest.token)});
    require(r.status == 405, "DELETE: 405");
    r = c.request("POST", "/mcp", init, {bearer(rest.token), "MCP-Protocol-Version: 1999-01-01"});
    require(r.status == 400, "a protocol version it does not speak: 400");
    r = c.request("POST", "/mcp", init, {bearer(rest.token), "MCP-Protocol-Version: 2025-06-18"});
    require(r.status == 200, "one it speaks: 200");
    {
        Client page(rest.port());
        page.send("POST /mcp HTTP/1.1\r\nHost: 127.0.0.1\r\nOrigin: https://evil.example\r\n" +
                  bearer(rest.token) + "\r\nContent-Length: " + QByteArray::number(init.size()) +
                  "\r\n\r\n" + init);
        r = page.next();
        require(r.status == 403 && r.errorCode() == "forbidden_origin", "a web page: 403");
    }
    rest.api.access().setMcpEnabled(false);
    Client off(rest.port());
    r = off.request("POST", "/mcp", init, {bearer(rest.token)});
    require(r.status == 403 && r.errorCode() == "mcp_off", "MCP off, REST on: 403 mcp_off");
    passed("mcpHttp");
}

// --- Task 10: the settings page and the approval dialog ---------------------------------------

// Acts on the next modal dialog whose object name is `name`, once.
static void whenDialogNamed(const QString &name, const std::function<void(QWidget *)> &act) {
    auto timer = new QTimer;
    QObject::connect(timer, &QTimer::timeout, [timer, act, name] {
        const auto modal = QApplication::activeModalWidget();
        if (modal && modal->objectName() == name) {
            timer->stop();
            timer->deleteLater();
            act(modal);
        }
    });
    timer->start(5);
}
template <class T> static T *child(QObject *parent, const char *name) {
    const auto found = parent->findChild<T *>(name);
    require(found, "test sanity: the widget is there");
    return found;
}
static void choosePreset(QWidget *editor, const char *preset) {
    const auto box = child<QComboBox>(editor, "scopePreset");
    box->setCurrentIndex(box->findData(preset));
    emit box->activated(box->currentIndex());
}
// Alice's world with the page open on it.
struct PageWorld {
    World w{fillWorld};
    bm::LocalApi api{w.s()};
    bm::ApiPage page{api};
    PageWorld() {
        api.access().setPort(freePort());
        page.resize(820, 1000);
        page.show();
    }
};

// Takes the addresses the app asks the system to open (QDesktopServices::setUrlHandler).
class UrlCatcher : public QObject {
    Q_OBJECT
  public:
    QList<QUrl> urls;
  public slots:
    void open(const QUrl &url) {
        urls << url;
    }
};

static void pageExplorerButton() {
    PageWorld p;
    UrlCatcher catcher;
    QDesktopServices::setUrlHandler("http", &catcher, "open");
    const auto button = child<QPushButton>(&p.page, "apiExplorerButton");
    require(!button->isEnabled(), "greyed while the REST API is off");
    {
        // Another program holds the port: the address would open its page, not ours.
        QTcpServer taken;
        require(taken.listen(QHostAddress::LocalHost, p.api.access().port()), "a port is taken");
        child<QCheckBox>(&p.page, "restEnabledCheck")->click();
        require(!p.api.listening() && !button->isEnabled(),
                "the REST API on, but the port taken: greyed");
        child<QCheckBox>(&p.page, "restEnabledCheck")->click();
    }
    child<QCheckBox>(&p.page, "restEnabledCheck")->click();
    require(button->isEnabled(), "the REST API on: it can be pressed");
    button->click();
    require(catcher.urls ==
                QList<QUrl>{QUrl(QString("http://127.0.0.1:%1/docs/").arg(p.api.port()))},
            "it opens the explorer in the browser");
    child<QCheckBox>(&p.page, "mcpEnabledCheck")->click();
    child<QCheckBox>(&p.page, "restEnabledCheck")->click();
    require(p.api.listening() && !button->isEnabled(), "MCP alone on: greyed");
    QDesktopServices::unsetUrlHandler("http");
    passed("pageExplorerButton");
}

static void pageSwitches() {
    PageWorld p;
    const auto status = child<QLabel>(&p.page, "apiStatus");
    require(!p.api.listening() && !status->text().isEmpty(), "off at first, and the status says so");
    child<QCheckBox>(&p.page, "restEnabledCheck")->click();
    require(p.api.access().restEnabled() && p.api.listening() &&
                status->text().contains(QString::number(p.api.port())),
            "the REST API on: it listens, and the status names the port");
    const auto other = freePort();
    const auto spin = child<QSpinBox>(&p.page, "apiPortSpin");
    spin->setValue(other);
    emit spin->editingFinished();
    require(p.api.port() == other && status->text().contains(QString::number(other)),
            "another port: it listens there");
    {
        Client c(other);
        c.request("GET", "/v1/status");
    }
    require(QTest::qWaitFor(
                [&] { return child<QListWidget>(&p.page, "apiActivityList")->count() >= 1; }, 2000),
            "a request shows in Recent activity");
    child<QCheckBox>(&p.page, "restEnabledCheck")->click();
    require(!p.api.listening() && !status->text().contains(QString::number(other)),
            "off: it stops listening");
    passed("pageSwitches");
}

static void pageKeys() {
    PageWorld p;
    QString token;
    whenDialogNamed("apiKeyDialog", [&](QWidget *d) {
        child<QLineEdit>(d, "apiKeyNameEdit")->setText("Backup script");
        choosePreset(d, "full");
        whenDialogNamed("apiTokenDialog", [&](QWidget *t) {
            token = child<QLineEdit>(t, "apiTokenEdit")->text();
            static_cast<QDialog *>(t)->reject();
        });
        static_cast<QDialog *>(d)->accept();
    });
    child<QPushButton>(&p.page, "apiNewKeyButton")->click();
    const auto keys = p.api.access().keys();
    require(keys.size() == 1 && keys[0].name == "Backup script" &&
                keys[0].scopes == bm::api::fullAccess(),
            "New key…: a key with its name and the access chosen");
    require(token.startsWith("ynb_") && p.api.access().keyFor(token.toUtf8()),
            "its token is shown once, and it works");
    const auto table = child<QTableWidget>(&p.page, "apiKeysTable");
    require(table->rowCount() == 1 && table->item(0, 0)->text() == "Backup script" &&
                table->item(0, 1)->text() == "Full access",
            "the table lists it with its access");
    table->selectRow(0);
    whenDialogNamed("apiKeyDialog", [&](QWidget *d) {
        choosePreset(d, "read");
        static_cast<QDialog *>(d)->accept();
    });
    child<QPushButton>(&p.page, "apiEditKeyButton")->click();
    require(p.api.access().keys().value(0).scopes == bm::api::readOnly(),
            "Change access…: now the key may only read");
    table->selectRow(0);
    QString question;
    whenDialog([&](QWidget *box) {
        question = qobject_cast<QMessageBox *>(box)->text();
        qobject_cast<QMessageBox *>(box)->button(QMessageBox::Yes)->click();
    });
    child<QPushButton>(&p.page, "apiRevokeButton")->click();
    require(question.contains("Backup script") && p.api.access().keys().isEmpty() &&
                table->rowCount() == 0,
            "Revoke asks, naming the key, then the key is gone");
    passed("pageKeys");
}

static void pageMcp() {
    PageWorld p;
    const auto connectButton = child<QPushButton>(&p.page, "mcpConnectButton");
    require(!connectButton->isEnabled(), "Connect an assistant… waits for MCP to be on");
    child<QCheckBox>(&p.page, "mcpEnabledCheck")->click();
    require(p.api.access().mcpEnabled() && p.api.listening() && connectButton->isEnabled(),
            "MCP on: the server listens");
    const auto scopes = child<bm::ScopeEditor>(&p.page, "mcpScopes");
    require(scopes->scopes() == bm::api::readOnly(), "assistants may only read at first");
    child<QCheckBox>(scopes, "scope_messages")->click();
    require(p.api.access().mcpScopes() == QStringList({"read", "messages"}) &&
                child<QComboBox>(scopes, "scopePreset")->currentData() == "custom",
            "a box more: Custom, saved at once");
    const auto confirm = child<QCheckBox>(&p.page, "mcpConfirmCheck");
    require(confirm->isChecked(), "Ask me is on at first");
    confirm->click();
    require(!p.api.access().mcpConfirm(), "and can be turned off");
    QString token, all;
    whenDialogNamed("mcpSetupDialog", [&](QWidget *d) {
        token = child<QLineEdit>(d, "apiTokenEdit")->text();
        for (const auto e : d->findChildren<QPlainTextEdit *>())
            all += e->toPlainText() + "\n";
        static_cast<QDialog *>(d)->reject();
    });
    connectButton->click();
    require(p.api.access().isMcpToken(token.toUtf8()), "Connect an assistant…: a token that works");
    const auto port = QString::number(p.api.port());
    require(all.contains("claude mcp add") && all.contains("127.0.0.1:" + port + "/mcp") &&
                all.contains("--mcp-stdio") && all.contains("YNOTBIT_MCP_TOKEN") &&
                all.contains(token),
            "with the setup for Claude Code, for assistants that start a command, and for HTTP");
    QString second;
    whenDialog([&](QWidget *box) {
        whenDialogNamed("mcpSetupDialog", [&](QWidget *d) {
            second = child<QLineEdit>(d, "apiTokenEdit")->text();
            static_cast<QDialog *>(d)->reject();
        });
        qobject_cast<QMessageBox *>(box)->button(QMessageBox::Yes)->click();
    });
    connectButton->click();
    require(!second.isEmpty() && second != token && !p.api.access().isMcpToken(token.toUtf8()),
            "a second time asks, then a new token replaces the old");
    passed("pageMcp");
}

static void approvalDialog() {
    const auto ask = bm::dialogApprover(nullptr);
    const auto dialogOf = []() -> QWidget * {
        for (const auto w : QApplication::topLevelWidgets())
            if (w->objectName() == "apiApprovalDialog" && w->isVisible())
                return w;
        return nullptr;
    };
    const bm::ApprovalRequest letter{"letter", "Example Assistant", "BM-from", kBob,
                                     "Lunch?", "Shall we meet at noon?", {"menu.pdf"}};
    std::optional<bool> answer;
    const auto asked = [&] {
        const auto approval = new bm::Approval(letter);
        QObject::connect(approval, &bm::Approval::answered, [&](bool allowed) { answer = allowed; });
        answer.reset();
        ask(approval);
        return approval;
    };
    asked();
    auto dialog = dialogOf();
    require(dialog, "the question is shown in a dialog");
    QString shown;
    for (const auto l : dialog->findChildren<QLabel *>())
        shown += l->text() + "\n";
    for (const auto e : dialog->findChildren<QPlainTextEdit *>())
        shown += e->toPlainText();
    require(shown.contains("Example Assistant") && shown.contains(kBob) && shown.contains("Lunch?") &&
                shown.contains("Shall we meet at noon?") && shown.contains("menu.pdf"),
            "with who asks, the recipient, the subject, the text and the files");
    require(child<QPushButton>(dialog, "apiDenyButton")->isDefault(),
            "Deny is the default button: a stray Enter allows nothing");
    child<QPushButton>(dialog, "apiAllowButton")->click();
    require(answer == true && QTest::qWaitFor([&] { return !dialogOf(); }, 2000),
            "Allow: allowed, and the dialog closes");
    asked();
    child<QPushButton>(dialogOf(), "apiDenyButton")->click();
    require(answer == false && QTest::qWaitFor([&] { return !dialogOf(); }, 2000), "Deny: denied");
    asked();
    dialogOf()->close();
    require(answer == false, "closing the dialog denies");
    const auto withdrawn = asked();
    withdrawn->withdraw();
    require(!dialogOf() && !answer.has_value(),
            "a withdrawn question closes its dialog at once, unanswered");
    passed("approvalDialog");
}

// --- Task 11: MCP over stdio ------------------------------------------------------------------

// Runs `work` on a thread of its own while this one keeps the app's event loop going, as the
// forwarder runs beside the app.
static QByteArray offThread(const std::function<QByteArray()> &work) {
    QByteArray result;
    std::atomic<bool> done{false};
    std::unique_ptr<QThread> thread(QThread::create([&] {
        result = work();
        done = true;
    }));
    thread->start();
    QTest::qWaitFor([&] { return done.load(); }, 20000);
    thread->wait();
    return result;
}
static QJsonObject objectOf(const QByteArray &line) {
    return QJsonDocument::fromJson(line).object();
}

static void stdioForwards() {
    McpRest rest;
    const auto token = rest.token.toUtf8();
    QString error;
    const auto body = offThread([&] {
        return bm::postMcp("127.0.0.1", rest.port(), token,
                           json({{"jsonrpc", "2.0"},
                                 {"id", 1},
                                 {"method", "initialize"},
                                 {"params", QJsonObject{{"protocolVersion", "2025-06-18"},
                                                        {"capabilities", QJsonObject()},
                                                        {"clientInfo", QJsonObject{{"name", "Stdio test"},
                                                                                   {"version", "1"}}}}}}),
                           &error);
    });
    require(error.isEmpty() && objectOf(body)["id"].toInt() == 1 &&
                objectOf(body)["result"].toObject()["serverInfo"].toObject()["name"] == "ynotbit",
            "postMcp: the app's answer to initialize");
    const auto line = offThread([&] {
        return bm::stdioAnswer(R"({"jsonrpc":"2.0","id":"a","method":"tools/list"})", rest.port(),
                               token);
    });
    require(!line.contains('\n') && objectOf(line)["id"] == "a" &&
                !objectOf(line)["result"].toObject()["tools"].toArray().isEmpty(),
            "a line in, its answer out as one line");
    const auto none = offThread([&] {
        return bm::stdioAnswer(R"({"jsonrpc":"2.0","method":"notifications/initialized"})",
                               rest.port(), token);
    });
    require(none.isEmpty(), "a notification: nothing to write back");
    const auto refused = objectOf(offThread([&] {
        return bm::stdioAnswer(R"({"jsonrpc":"2.0","id":2,"method":"ping"})", rest.port(),
                               "ynb_" + QByteArray(43, 'A'));
    }));
    require(refused["id"].toInt() == 2 && refused["error"].toObject()["code"].toInt() == -32000 &&
                refused["error"].toObject()["message"].toString().contains("Connect an assistant"),
            "a token the app does not know: an error answer, with the app's reason");

    // Lines are answered as they are done: a ping is not held up by a letter that waits for the
    // user, and the assistant's cancel reaches the app.
    rest.api.access().setMcpConfirm(true);
    QPointer<bm::Approval> asked;
    rest.api.mcp().setApprover([&](bm::Approval *a) { asked = a; });
    std::istringstream input(rpcCall(5, "send_message", {{"to", kBob}, {"body", "Over stdio"}})
                                 .toStdString() +
                             "\n\n{\"jsonrpc\":\"2.0\",\"id\":6,\"method\":\"ping\"}\n");
    std::mutex lock;
    QList<QJsonObject> written;
    std::atomic<bool> ended{false};
    std::thread forwarder([&] {
        bm::serveMcpLines(input,
                          [&](const QByteArray &answer) {
                              std::lock_guard<std::mutex> hold(lock);
                              written << objectOf(answer);
                          },
                          rest.port(), token);
        ended = true;
    });
    const auto answered = [&](int id) {
        std::lock_guard<std::mutex> hold(lock);
        for (const auto &a : written)
            if (a["id"].toInt() == id)
                return true;
        return false;
    };
    require(QTest::qWaitFor([&] { return answered(6) && asked; }, 10000) && !answered(5) &&
                !ended,
            "the ping is answered while the letter waits for the user");
    asked->answer(true);
    require(QTest::qWaitFor([&] { return ended.load(); }, 10000) && answered(5),
            "the letter's answer comes when the user allows it, and then the input's end ends it");
    forwarder.join();
    {
        std::lock_guard<std::mutex> hold(lock);
        require(written.size() == 2, "and the empty line got no answer");
    }
    passed("stdioForwards");
}

static void stdioAppNotRunning() {
    const auto port = freePort(); // nobody listens there
    const auto answer = objectOf(
        bm::stdioAnswer(R"({"jsonrpc":"2.0","id":7,"method":"tools/list"})", port, "ynb_x"));
    require(answer["jsonrpc"] == "2.0" && answer["id"].toInt() == 7 &&
                answer["error"].toObject()["code"].toInt() == -32000 &&
                answer["error"].toObject()["message"].toString().contains("not running"),
            "the app not running: an error answer with the request's id");
    require(bm::stdioAnswer(R"({"jsonrpc":"2.0","method":"notifications/initialized"})", port,
                            "ynb_x")
                .isEmpty(),
            "a notification gets nothing");
    const auto batch = QJsonDocument::fromJson(
                           bm::stdioAnswer(R"([{"jsonrpc":"2.0","id":1,"method":"ping"},)"
                                           R"({"jsonrpc":"2.0","method":"notifications/initialized"}])",
                                           port, "ynb_x"))
                           .array();
    require(batch.size() == 1 && batch[0].toObject()["id"].toInt() == 1,
            "a batch: an error for each request in it");
    const auto broken = objectOf(bm::stdioAnswer("{not json", port, "ynb_x"));
    require(broken["error"].toObject()["code"].toInt() == -32700 && broken["id"].isNull(),
            "a line that is not JSON: a parse error");
    const auto noToken =
        objectOf(bm::stdioAnswer(R"({"jsonrpc":"2.0","id":3,"method":"ping"})", port, {}));
    require(noToken["id"].toInt() == 3 &&
                noToken["error"].toObject()["message"].toString().contains("YNOTBIT_MCP_TOKEN"),
            "no token: the error says how to give one");
    passed("stdioAppNotRunning");
}

int main(int argc, char **argv) {
    std::cout << std::unitbuf;
    QApplication app(argc, argv);
    app.setOrganizationName("YnotbitTests");
    app.setApplicationName("Api");
    try {
        httpBasics();
        httpPartialAndPipelined();
        httpLimits();
        httpExpectContinue();
        httpDeferred();
        httpLoopbackOnly();
        wsAcceptKey();
        wsFrames();
        wsUpgradeAndEcho();
        wsUnmaskedClose();
        sseStream();
        QTemporaryDir temp;
        accessDefaults(temp);
        accessKeys(temp);
        accessMcpToken(temp);
        accessLastUsed(temp);
        accessActivity(temp);
        sessionForProgram();
        sessionIdentityActions();
        sessionStoredAt();
        opsReadShapes();
        opsLetterAttachments();
        opsLockedAndNoMailbox();
        opsFolders();
        opsWithFiles();
        opsParseLetter();
        opsSendLetter();
        opsOutboxFull();
        opsPublishPost();
        opsSendChat();
        opsOrganize();
        opsIdentities();
        opsBook();
        opsNicknames();
        restAuth();
        restOriginAndHost();
        restRoutes();
        restUnicodeRoundTrip();
        restBadInput();
        restIdempotency();
        restOffAndOn();
        explorerPages();
        explorerDescription();
        explorerExamplesSendNothing();
        eventsArrivals();
        eventsStates();
        eventsReplay();
        eventsFilter();
        eventsLockAndUnlock();
        eventsOverSse();
        eventsEndWithTheKey();
        mcpInitialize();
        mcpToolsByScope();
        mcpReadTools();
        mcpSendWithoutAsking();
        mcpSendAsking();
        mcpApprovalClientGone();
        mcpErrors();
        mcpBatchAndNotifications();
        mcpHttp();
        pageSwitches();
        pageExplorerButton();
        pageKeys();
        pageMcp();
        approvalDialog();
        stdioForwards();
        stdioAppNotRunning();
    } catch (const std::exception &e) {
        std::cerr << "api tests failed: " << e.what() << '\n';
        return 1;
    }
    std::cout << "api tests passed\n";
    return 0;
}

#include "api_tests.moc"
