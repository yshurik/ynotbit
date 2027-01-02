#pragma once
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QStringList>
#include <appbox/appbox.h>
#include <appbox/sandbox.h>
#include <memory>

class QProcess;

namespace bm {
// Talks to the isolated `ynotbit --appbox` child process over a length-prefixed JSON pipe.
// Starts the child lazily (inside a capability-free AppContainer on Windows, Seatbelt on macOS,
// seccomp-bpf on Linux), kills and restarts it if a call takes longer than 2 seconds or if the
// child crashes, and never runs JavaScript inside the main app's process.
class AppboxClient : public QObject {
    Q_OBJECT
  public:
    explicit AppboxClient(QObject *parent = nullptr);
    ~AppboxClient() override;

    // Overrides the executable path and extra arguments (defaults to current executable +
    // --appbox).
    void setProgram(const QString &program, const QStringList &args = {"--appbox"});
    void setTimeoutMs(int timeoutMs);
    // Developer mode exception: allows running even if the OS sandbox could not be set up.
    void setAllowUnsandboxed(bool allow);
    bool allowUnsandboxed() const {
        return allowUnsandboxed_;
    }

    struct Reply {
        bool ok = false;
        QJsonObject body;
        QString error;
        bool processRestarted = false;
    };

    // Sends one JSON command and waits up to timeoutMs (default 2000 ms) for its reply.
    Reply request(const QJsonObject &cmd);

    bool isRunning() const;
    qint64 processId() const;
    void stop();
    // Force-kills the running child immediately (used by tests to verify auto-restart).
    void killForTest();

  private:
    bool ensureStarted(QString &error);
    bool readExact(QByteArray &out, int n, int deadlineMs);
    void killChild();

    QString program_;
    QStringList args_{"--appbox"};
    int timeoutMs_ = int(appbox::kProcessTimeoutMs);
    bool allowUnsandboxed_ = false;
#ifdef _WIN32
    std::unique_ptr<appbox::SandboxedChild> child_;
#else
    std::unique_ptr<QProcess> proc_;
#endif
};
} // namespace bm
