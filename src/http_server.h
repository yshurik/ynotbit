#pragma once
// A small HTTP/1.1 server for programs on this computer: the local API and the MCP server
// (docs/local-api.md). It listens on the loopback interface only, reads requests with a
// Content-Length body, keeps connections open between requests, and hands each request over as
// an HttpExchange, which may be answered at once or later. A request may also become a WebSocket
// (RFC 6455) or a stream of Server-Sent Events.
#include <QByteArray>
#include <QJsonValue>
#include <QList>
#include <QMap>
#include <QObject>
#include <QPair>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QUrlQuery>
class QTcpServer;
class QTcpSocket;
namespace bm {
class HttpConnection;
class HttpServer;
class WebSocket;
using HttpHeaders = QList<QPair<QByteArray, QByteArray>>;
struct HttpRequest {
    QByteArray method;  // as sent: "GET", "POST"...
    QByteArray target;  // the request line's target: "/v1/messages?folder=inbox"
    QByteArray version; // "HTTP/1.1" or "HTTP/1.0"
    QStringList path;   // the target's path, split at "/" and each part percent-decoded
    QUrlQuery query;
    QMap<QByteArray, QByteArray> headers; // names in lower case
    QByteArray body;
    QByteArray header(const QByteArray &name) const {
        return headers.value(name.toLower());
    }
};
// The reason phrase of a status code, "OK" for 200.
QByteArray httpReason(int status);
// One request and what is said back. It belongs to its connection: when the client goes, closed()
// is said, and answering after that does nothing.
class HttpExchange : public QObject {
    Q_OBJECT
  public:
    static constexpr const char *kJson = "application/json; charset=utf-8";
    const HttpRequest &request() const {
        return request_;
    }
    void respond(int status, const QByteArray &body = {}, const QByteArray &type = kJson,
                 const HttpHeaders &headers = {});
    void respondJson(int status, const QJsonValue &json, const HttpHeaders &headers = {});
    bool answered() const {
        return answered_;
    }
    // Whether the client is still connected.
    bool connected() const;
    // A GET that asks to become a WebSocket, with what RFC 6455 needs of it.
    bool isWebSocketRequest() const;
    // Answers with 101 Switching Protocols and hands the connection to a WebSocket, which then
    // belongs to the server and deletes itself when it closes. Null when the request is no valid
    // upgrade (then it is answered with 400) or was answered already.
    WebSocket *acceptWebSocket();
    // Answers with an event stream (text/event-stream): the headers now, then each sendEvent().
    // The stream ends when the client goes or finishEvents() is called.
    bool startEvents();
    void sendEvent(const QByteArray &data, const QByteArray &id = {});
    void sendComment(const QByteArray &text); // ": text", which keeps proxies and clients awake
    void finishEvents();
    bool streaming() const {
        return streaming_;
    }

  signals:
    void closed();

  private:
    friend class HttpConnection;
    HttpExchange(HttpConnection *connection, HttpRequest request);
    QPointer<HttpConnection> connection_;
    HttpRequest request_;
    bool answered_ = false, streaming_ = false;
};
class HttpServer : public QObject {
    Q_OBJECT
  public:
    static constexpr int kMaxHeaderBytes = 16 * 1024;
    static constexpr qint64 kMaxBodyBytes = 8 * 1024 * 1024;
    static constexpr int kMaxConnections = 64;
    static constexpr int kIdleMs = 120000;
    explicit HttpServer(QObject *parent = nullptr);
    ~HttpServer() override;
    // Listens on 127.0.0.1, and on ::1 with the same port where the system has it. Port 0 takes
    // any free port (port() says which). False, with *error saying why, when 127.0.0.1 cannot be
    // had; the connections already open are kept either way.
    bool listen(quint16 port, QString *error = nullptr);
    // Stops listening and drops every connection, WebSockets and streams included.
    void close();
    bool isListening() const;
    quint16 port() const;
    int connectionCount() const;

  signals:
    void request(bm::HttpExchange *exchange);

  private:
    friend class HttpConnection;
    friend class HttpExchange;
    QTcpServer *v4_, *v6_;
    QList<QPointer<QObject>> connections_; // HttpConnections and WebSockets
    void accept(QTcpServer *server);
    void forget(QObject *connection);
};
} // namespace bm
