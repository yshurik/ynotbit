#pragma once
// The MCP server of the local API (docs/local-api.md): AI assistants (Claude Code, Claude Desktop
// and others) use the app's operations as MCP tools, by JSON-RPC 2.0 posted to /mcp. Only the
// tools of the scopes the user gave assistants are listed or run. With "Ask me" on, a letter, a
// chat, a post or a nickname an assistant wants to send waits for the user's Allow in the app.
// No tool reads or makes private keys.
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QStringList>
#include <functional>
#include <memory>
#include <vector>

namespace bm {
class ApiAccess;
class ApiOps;
struct ApprovalRequest {
    QString kind;   // letter, chat, post or nickname
    QString client; // the assistant, as it named itself
    QString from, to, subject, body;
    QStringList files; // the names of the files it carries
};
// A question to the user. The approver shows it and calls answer(); the server withdraws it when
// the assistant cancels its request or no answer came in time, and then the approver closes it.
// Either way it deletes itself after.
class Approval : public QObject {
    Q_OBJECT
  public:
    explicit Approval(ApprovalRequest request, QObject *parent = nullptr);
    const ApprovalRequest &request() const {
        return request_;
    }
    bool pending() const {
        return pending_;
    }
    void answer(bool allowed); // the first answer counts; none after a withdrawal
    void withdraw();

  signals:
    void answered(bool allowed);
    void withdrawn();

  private:
    ApprovalRequest request_;
    bool pending_ = true;
};
using Approver = std::function<void(Approval *)>;

class McpServer : public QObject {
    Q_OBJECT
  public:
    static constexpr int kApprovalMs = 5 * 60 * 1000; // then the question is answered Deny
    // The protocol versions it speaks, the newest first.
    static const QStringList &versions();
    McpServer(ApiOps &ops, ApiAccess &access, QObject *parent = nullptr);
    ~McpServer() override;
    // Who asks the user. Without one, what would be asked is refused.
    void setApprover(Approver approver);
    void setApprovalTimeout(int ms);
    // Answers one POST to /mcp: 200 with the JSON-RPC answer (an array for a batch), or 202 and no
    // body when it held only notifications and responses. A question to the user makes the
    // answer come later.
    void handle(const QByteArray &body, std::function<void(int status, QByteArray body)> done);
    // The tools the assistants' scopes allow, as tools/list gives them.
    QJsonArray tools() const;

  signals:
    // A letter, post or chat an assistant sent: the events follow its delivery.
    void sent(QString id, bool chat, QString identity, QString peer);

  private:
    struct Tool;
    struct Outcome;
    using Reply = std::function<void(const QJsonObject &)>; // empty for no answer
    ApiOps &ops_;
    ApiAccess &access_;
    Approver approver_;
    int approvalMs_ = kApprovalMs;
    QString client_; // the name the last initialize gave
    std::vector<Tool> tools_;
    QHash<QString, std::function<void()>> cancels_; // by request id: withdraws its question
    void addTools();
    const Tool *allowed(const QString &name) const;
    void message(const QJsonValue &message, Reply reply);
    void call(const QJsonValue &id, const Tool &tool, const QJsonObject &arguments, Reply reply);
    void run(const QJsonValue &id, const Tool &tool, const QJsonObject &arguments, Reply reply);
    void record(const QString &tool, int status);
};
} // namespace bm
