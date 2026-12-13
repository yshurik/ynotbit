#include "http_server.h"
#include "websocket.h"
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QUrl>
#include <optional>

namespace bm {
QByteArray httpReason(int status) {
    switch (status) {
    case 100: return "Continue";
    case 101: return "Switching Protocols";
    case 200: return "OK";
    case 201: return "Created";
    case 202: return "Accepted";
    case 204: return "No Content";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 406: return "Not Acceptable";
    case 409: return "Conflict";
    case 411: return "Length Required";
    case 413: return "Content Too Large";
    case 415: return "Unsupported Media Type";
    case 422: return "Unprocessable Content";
    case 423: return "Locked";
    case 429: return "Too Many Requests";
    case 431: return "Request Header Fields Too Large";
    case 500: return "Internal Server Error";
    case 501: return "Not Implemented";
    case 503: return "Service Unavailable";
    default: return "Status";
    }
}
namespace {
QByteArray errorBody(const QByteArray &code, const QByteArray &message) {
    return R"({"error":{"code":")" + code + R"(","message":")" + message + R"("}})";
}
// A method or a header name: RFC 9110's token characters.
bool isToken(const QByteArray &text) {
    if (text.isEmpty())
        return false;
    for (const char c : text) {
        const auto u = static_cast<unsigned char>(c);
        if (u <= 32 || u >= 127 || QByteArray("()<>@,;:\\\"/[]?={}").contains(c))
            return false;
    }
    return true;
}
// Whether a comma-separated header (Connection, Upgrade) holds a token, in any case.
bool hasToken(const QByteArray &value, const QByteArray &token) {
    for (const auto &part : value.split(','))
        if (part.trimmed().toLower() == token)
            return true;
    return false;
}
} // namespace

// One client connection: reads its requests one at a time and writes what their exchanges say.
class HttpConnection : public QObject {
  public:
    HttpConnection(HttpServer *server, QTcpSocket *socket)
        : QObject(server), server_(server), socket_(socket) {
        socket_->setParent(this);
        idle_.setSingleShot(true);
        idle_.setInterval(HttpServer::kIdleMs);
        connect(&idle_, &QTimer::timeout, this, [this] {
            if (!exchange_) // a request waiting for its answer is not idle
                drop();
        });
        connect(socket_, &QTcpSocket::readyRead, this, &HttpConnection::read);
        connect(socket_, &QTcpSocket::disconnected, this, &HttpConnection::gone);
        idle_.start();
    }
    ~HttpConnection() override {
        if (exchange_)
            emit exchange_->closed();
    }
    bool connected() const {
        return socket_ && socket_->state() == QAbstractSocket::ConnectedState;
    }
    // What an exchange says back: the status line, the headers and the body, then the next request.
    void answer(HttpExchange *exchange, int status, const QByteArray &body, const QByteArray &type,
                const HttpHeaders &headers) {
        if (exchange != exchange_ || !connected())
            return;
        const bool keep = keepAlive_;
        write(status, body, type, headers, keep, exchange->request().method == "HEAD");
        finish(keep);
    }
    // The exchange's answer becomes a stream of events: it stays this connection's until either
    // side ends it, and whatever the client sends meanwhile is ignored.
    bool startEvents(HttpExchange *exchange) {
        if (exchange != exchange_ || !connected())
            return false;
        socket_->write("HTTP/1.1 200 OK\r\nContent-Type: text/event-stream; charset=utf-8\r\n"
                       "Cache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n"
                       "Connection: close\r\n\r\n");
        streaming_ = exchange;
        exchange_ = nullptr;
        buffer_.clear();
        idle_.stop();
        return true;
    }
    void sendRaw(const QByteArray &bytes) {
        if (connected())
            socket_->write(bytes);
    }
    void finishEvents() {
        streaming_ = nullptr;
        if (connected())
            socket_->disconnectFromHost();
    }
    // The socket for a WebSocket: taken away from this connection, which then goes.
    QTcpSocket *takeSocket(QByteArray *rest) {
        idle_.stop();
        disconnect(socket_, nullptr, this, nullptr);
        auto socket = socket_;
        socket_ = nullptr;
        *rest = buffer_;
        buffer_.clear();
        if (exchange_) {
            exchange_->connection_ = nullptr;
            exchange_->deleteLater();
            exchange_ = nullptr;
        }
        server_->forget(this);
        deleteLater();
        return socket;
    }
    void writeRaw(const QByteArray &bytes) {
        if (connected())
            socket_->write(bytes);
    }
    bool isCurrent(const HttpExchange *exchange) const {
        return exchange == exchange_;
    }

  private:
    enum class State { Head, Body, Answering };
    HttpServer *server_;
    QTcpSocket *socket_;
    QByteArray buffer_;
    QTimer idle_;
    State state_ = State::Head;
    HttpRequest request_;
    qint64 length_ = 0;
    bool keepAlive_ = true, continued_ = false;
    QPointer<HttpExchange> exchange_, streaming_;

    void read() {
        if (!socket_)
            return;
        if (streaming_) {
            socket_->readAll();
            return;
        }
        buffer_ += socket_->readAll();
        idle_.start();
        process();
    }
    void process() {
        while (socket_ && !streaming_) {
            if (state_ == State::Head) {
                const auto end = buffer_.indexOf("\r\n\r\n");
                if (end < 0) {
                    if (buffer_.size() > HttpServer::kMaxHeaderBytes)
                        return refuse(431, "too_large", "The request's headers are too long");
                    return;
                }
                if (end > HttpServer::kMaxHeaderBytes)
                    return refuse(431, "too_large", "The request's headers are too long");
                const auto head = buffer_.left(end);
                buffer_.remove(0, end + 4);
                if (!parseHead(head))
                    return;
                state_ = State::Body;
            }
            if (state_ == State::Body) {
                if (buffer_.size() < length_) {
                    if (!continued_ && request_.header("expect").toLower() == "100-continue") {
                        continued_ = true;
                        socket_->write("HTTP/1.1 100 Continue\r\n\r\n");
                    }
                    return;
                }
                request_.body = buffer_.left(length_);
                buffer_.remove(0, length_);
                state_ = State::Answering;
                exchange_ = new HttpExchange(this, std::exchange(request_, {}));
                emit server_->request(exchange_);
                // Not answered at once: the rest waits for the answer.
                if (state_ == State::Answering || !socket_)
                    return;
            }
            if (state_ == State::Answering)
                return;
        }
    }
    bool parseHead(const QByteArray &head) {
        const auto lines = head.split('\n');
        auto requestLine = lines.value(0);
        if (requestLine.endsWith('\r'))
            requestLine.chop(1);
        const auto parts = requestLine.split(' ');
        if (parts.size() != 3 || !isToken(parts[0]) || !parts[1].startsWith('/') ||
            (parts[2] != "HTTP/1.1" && parts[2] != "HTTP/1.0")) {
            refuse(400, "bad_request", "The request line is not HTTP/1.1");
            return false;
        }
        request_ = {};
        request_.method = parts[0];
        request_.target = parts[1];
        request_.version = parts[2];
        for (int i = 1; i < lines.size(); ++i) {
            auto line = lines[i];
            if (line.endsWith('\r'))
                line.chop(1);
            const auto colon = line.indexOf(':');
            const auto name = line.left(colon);
            if (colon <= 0 || !isToken(name)) {
                refuse(400, "bad_request", "A header line is malformed");
                return false;
            }
            const auto key = name.toLower();
            const auto value = line.mid(colon + 1).trimmed();
            request_.headers.insert(key, request_.headers.contains(key)
                                             ? request_.headers.value(key) + ", " + value
                                             : value);
        }
        if (request_.headers.contains("transfer-encoding")) {
            refuse(411, "length_required", "Send the body with a Content-Length");
            return false;
        }
        length_ = 0;
        if (request_.headers.contains("content-length")) {
            const auto text = request_.header("content-length");
            bool ok = !text.isEmpty();
            for (const char c : text)
                ok = ok && c >= '0' && c <= '9';
            length_ = ok && text.size() < 18 ? text.toLongLong() : -1;
            if (length_ < 0) {
                refuse(400, "bad_request", "The Content-Length is not a number");
                return false;
            }
            if (length_ > HttpServer::kMaxBodyBytes) {
                refuse(413, "too_large", "The request's body is too large");
                return false;
            }
        }
        const auto connection = request_.header("connection");
        keepAlive_ = request_.version == "HTTP/1.1" ? !hasToken(connection, "close")
                                                    : hasToken(connection, "keep-alive");
        continued_ = false;
        const auto target = request_.target;
        const auto question = target.indexOf('?');
        const auto path = question < 0 ? target : target.left(question);
        for (const auto &part : path.mid(1).split('/'))
            if (!part.isEmpty())
                request_.path << QUrl::fromPercentEncoding(part);
        if (question >= 0)
            // A "+" in a query is a space, as HTML forms and most HTTP libraries write one.
            request_.query.setQuery(
                QString::fromUtf8(target.mid(question + 1)).replace('+', QStringLiteral("%20")));
        return true;
    }
    void write(int status, const QByteArray &body, const QByteArray &type,
               const HttpHeaders &headers, bool keep, bool head = false) {
        QByteArray out = "HTTP/1.1 " + QByteArray::number(status) + ' ' + httpReason(status) +
                         "\r\n";
        if (status != 204 && status != 101)
            out += "Content-Type: " + type + "\r\nContent-Length: " +
                   QByteArray::number(body.size()) + "\r\n";
        out += "Cache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n";
        out += keep ? "Connection: keep-alive\r\n" : "Connection: close\r\n";
        for (const auto &[name, value] : headers)
            out += name + ": " + value + "\r\n";
        out += "\r\n";
        if (!head && status != 204)
            out += body;
        socket_->write(out);
    }
    void finish(bool keep) {
        if (exchange_) {
            exchange_->connection_ = nullptr;
            exchange_->deleteLater();
            exchange_ = nullptr;
        }
        if (!keep) {
            socket_->disconnectFromHost();
            return;
        }
        state_ = State::Head;
        idle_.start();
        // Requests that came while this one was answered: read now, but not inside the answer.
        if (!buffer_.isEmpty())
            QTimer::singleShot(0, this, [this] { process(); });
    }
    // A request that cannot be read is answered and its connection closed: what follows it on the
    // connection cannot be trusted to be where a request starts.
    void refuse(int status, const QByteArray &code, const QByteArray &message) {
        buffer_.clear();
        write(status, errorBody(code, message), HttpExchange::kJson, {}, false);
        state_ = State::Answering;
        socket_->disconnectFromHost();
    }
  public:
    // Ends the connection now: the client is cut off and its exchange says closed.
    void drop() {
        if (socket_) {
            disconnect(socket_, nullptr, this, nullptr);
            socket_->abort();
        }
        gone();
    }

  private:
    void gone() {
        if (exchange_) {
            const auto exchange = exchange_;
            exchange_ = nullptr;
            exchange->connection_ = nullptr;
            emit exchange->closed();
            exchange->deleteLater();
        }
        if (streaming_) {
            const auto stream = streaming_;
            streaming_ = nullptr;
            stream->connection_ = nullptr;
            emit stream->closed();
            stream->deleteLater();
        }
        server_->forget(this);
        deleteLater();
    }
};

HttpExchange::HttpExchange(HttpConnection *connection, HttpRequest request)
    : QObject(connection), connection_(connection), request_(std::move(request)) {}
void HttpExchange::respond(int status, const QByteArray &body, const QByteArray &type,
                           const HttpHeaders &headers) {
    if (answered_)
        return;
    answered_ = true;
    if (connection_)
        connection_->answer(this, status, body, type, headers);
}
void HttpExchange::respondJson(int status, const QJsonValue &json, const HttpHeaders &headers) {
    const auto body = json.isArray() ? QJsonDocument(json.toArray()).toJson(QJsonDocument::Compact)
                                     : QJsonDocument(json.toObject()).toJson(QJsonDocument::Compact);
    respond(status, body, kJson, headers);
}
bool HttpExchange::connected() const {
    return connection_ && connection_->connected();
}
bool HttpExchange::isWebSocketRequest() const {
    const auto &r = request_;
    const auto key = QByteArray::fromBase64(r.header("sec-websocket-key"));
    return r.method == "GET" && hasToken(r.header("upgrade"), "websocket") &&
           hasToken(r.header("connection"), "upgrade") &&
           r.header("sec-websocket-version") == "13" && key.size() == 16;
}
WebSocket *HttpExchange::acceptWebSocket() {
    if (answered_ || !connection_ || !connection_->isCurrent(this))
        return nullptr;
    if (!isWebSocketRequest()) {
        respond(400, errorBody("bad_request", "This is no WebSocket upgrade (RFC 6455)"));
        return nullptr;
    }
    answered_ = true;
    connection_->writeRaw("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\n"
                          "Connection: Upgrade\r\nSec-WebSocket-Accept: " +
                          ws::acceptKey(request_.header("sec-websocket-key")) + "\r\n\r\n");
    auto server = qobject_cast<HttpServer *>(connection_->parent());
    QByteArray rest;
    auto socket = connection_->takeSocket(&rest); // this exchange goes with its connection
    auto webSocket = new WebSocket(socket, rest, server);
    server->connections_ << QPointer<QObject>(webSocket);
    connect(webSocket, &WebSocket::closed, server, [server, webSocket] { server->forget(webSocket); });
    return webSocket;
}
bool HttpExchange::startEvents() {
    if (answered_ || !connection_)
        return false;
    if (!connection_->startEvents(this))
        return false;
    answered_ = streaming_ = true;
    return true;
}
void HttpExchange::sendEvent(const QByteArray &data, const QByteArray &id) {
    if (!streaming_ || !connection_)
        return;
    QByteArray out;
    if (!id.isEmpty())
        out += "id: " + id + "\n";
    for (const auto &line : data.split('\n'))
        out += "data: " + line + "\n";
    connection_->writeRaw(out + "\n");
}
void HttpExchange::sendComment(const QByteArray &text) {
    if (streaming_ && connection_)
        connection_->writeRaw(": " + text + "\n\n");
}
void HttpExchange::finishEvents() {
    if (streaming_ && connection_)
        connection_->finishEvents();
}

HttpServer::HttpServer(QObject *parent)
    : QObject(parent), v4_(new QTcpServer(this)), v6_(new QTcpServer(this)) {
    v4_->setMaxPendingConnections(kMaxConnections);
    v6_->setMaxPendingConnections(kMaxConnections);
    connect(v4_, &QTcpServer::newConnection, this, [this] { accept(v4_); });
    connect(v6_, &QTcpServer::newConnection, this, [this] { accept(v6_); });
}
HttpServer::~HttpServer() {
    close();
}
bool HttpServer::listen(quint16 port, QString *error) {
    v4_->close();
    v6_->close();
    if (!v4_->listen(QHostAddress::LocalHost, port)) {
        if (error)
            *error = v4_->errorString();
        return false;
    }
    // ::1 as well, for clients that try it first for "localhost"; a system without IPv6 has none.
    v6_->listen(QHostAddress::LocalHostIPv6, v4_->serverPort());
    return true;
}
void HttpServer::close() {
    v4_->close();
    v6_->close();
    const auto open = connections_;
    connections_.clear();
    // Cut off now, deleted later: close() may be called from inside one of their signals.
    for (const auto &connection : open) {
        if (auto http = dynamic_cast<HttpConnection *>(connection.data()))
            http->drop();
        else if (auto socket = qobject_cast<WebSocket *>(connection.data()))
            socket->abort();
    }
}
bool HttpServer::isListening() const {
    return v4_->isListening();
}
quint16 HttpServer::port() const {
    return v4_->isListening() ? v4_->serverPort() : 0;
}
int HttpServer::connectionCount() const {
    int count = 0;
    for (const auto &connection : connections_)
        count += !connection.isNull();
    return count;
}
void HttpServer::accept(QTcpServer *server) {
    while (auto socket = server->nextPendingConnection()) {
        // Listening on loopback already keeps others out; this says so again in code.
        if (!socket->peerAddress().isLoopback()) {
            socket->abort();
            socket->deleteLater();
            continue;
        }
        if (connectionCount() >= kMaxConnections) {
            socket->write("HTTP/1.1 503 Service Unavailable\r\nContent-Length: 0\r\n"
                          "Connection: close\r\n\r\n");
            socket->disconnectFromHost();
            connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            continue;
        }
        connections_ << QPointer<QObject>(new HttpConnection(this, socket));
    }
}
void HttpServer::forget(QObject *connection) {
    connections_.removeIf([connection](const QPointer<QObject> &c) {
        return c.isNull() || c.data() == connection;
    });
}
} // namespace bm
