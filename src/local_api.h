#pragma once
// The local API (docs/local-api.md): the REST API under /v1 and, beside it, the event stream and
// the MCP server, on one HTTP server on this computer's loopback interface. Off until the user
// turns it on in Settings; every request needs a key, and a key does only what its scopes allow.
// A request from a web page (an Origin that is not this server) or for a host name that is not
// this computer (DNS rebinding) is refused.
#include "api_access.h"
#include "api_events.h"
#include "api_ops.h"
#include "http_server.h"
#include "mcp_server.h"
#include <QHash>
#include <QObject>
#include <functional>
#include <vector>

namespace bm {
class Session;
// A REST route: its method, its path under /v1 ("messages/*/attachments/*", where "*" stands for
// any one part) and the scope a key needs (empty: any key).
struct ApiRoute {
    QByteArray method;
    QString path;
    QString scope;
};
class LocalApi : public QObject {
    Q_OBJECT
  public:
    // Sends with an Idempotency-Key are answered once: the answer is kept this long, for this many
    // keys.
    static constexpr qint64 kIdempotencySeconds = 24 * 3600;
    static constexpr int kIdempotencyKept = 1000;
    explicit LocalApi(Session &session, QObject *parent = nullptr);
    ~LocalApi() override;
    ApiAccess &access() {
        return access_;
    }
    ApiOps &ops() {
        return ops_;
    }
    ApiEvents &events() {
        return events_;
    }
    McpServer &mcp() {
        return mcp_;
    }
    // Listens, or stops, as the settings say: it listens while the REST API or MCP is on.
    void apply();
    bool listening() const;
    quint16 port() const; // 0 when it does not listen
    // Why it does not listen although it should (translated), or empty.
    QString problem() const {
        return problem_;
    }
    // The REST routes, which the API's description (/v1/openapi.json) must document. The event
    // stream (/v1/events) is answered apart and is not among them.
    QList<ApiRoute> routes() const;

  signals:
    void stateChanged();

  private:
    struct Answer {
        int status = 200;
        QByteArray body;
        QByteArray type = HttpExchange::kJson;
        HttpHeaders headers;
    };
    struct Call {
        const HttpRequest &request;
        QStringList path; // after "v1"
        const ApiKey &key;
        QJsonObject body() const;
    };
    struct Route {
        QByteArray method;
        QStringList pattern; // "*" stands for any one part
        QString scope;       // empty: any key
        bool idempotent = false;
        std::function<Answer(const Call &)> run;
    };
    struct Remembered {
        qint64 time = 0;
        QByteArray request; // SHA-256 of the body
        Answer answer;
    };
    Session &session_;
    ApiAccess access_;
    ApiOps ops_;
    ApiEvents events_;
    McpServer mcp_;
    HttpServer server_;
    QString problem_;
    std::vector<Route> routes_;
    QHash<QString, Remembered> remembered_;
    QStringList rememberedOrder_;
    void addRoutes();
    void handle(HttpExchange *exchange);
    void rest(HttpExchange *exchange);
    void listen(HttpExchange *exchange, const ApiKey &key);
    void mcp(HttpExchange *exchange);
    void explorer(HttpExchange *exchange);
    bool allowed(const HttpRequest &request) const;
    void finish(HttpExchange *exchange, const QString &client, const Answer &answer);
};
} // namespace bm
