#include "appbox_client.h"
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <QProcess>
#include <vector>

namespace bm {
AppboxClient::AppboxClient(QObject *parent) : QObject(parent) {}

AppboxClient::~AppboxClient() {
    stop();
}

void AppboxClient::setProgram(const QString &program, const QStringList &args) {
    stop();
    program_ = program;
    args_ = args;
}

void AppboxClient::setTimeoutMs(int timeoutMs) {
    if (timeoutMs > 0)
        timeoutMs_ = timeoutMs;
}

void AppboxClient::setAllowUnsandboxed(bool allow) {
    if (allowUnsandboxed_ == allow)
        return;
    stop();
    allowUnsandboxed_ = allow;
}

bool AppboxClient::isRunning() const {
#ifdef _WIN32
    return child_ && child_->isRunning();
#else
    return proc_ && proc_->state() == QProcess::Running;
#endif
}

qint64 AppboxClient::processId() const {
#ifdef _WIN32
    return isRunning() ? qint64(child_->processId()) : 0;
#else
    return isRunning() ? proc_->processId() : 0;
#endif
}

void AppboxClient::stop() {
#ifdef _WIN32
    if (!child_)
        return;
    if (child_->isRunning()) {
        child_->closeStdin();
        if (!child_->waitForExit(500))
            child_->kill();
    }
    child_.reset();
#else
    if (!proc_)
        return;
    if (proc_->state() != QProcess::NotRunning) {
        proc_->closeWriteChannel();
        if (!proc_->waitForFinished(500)) {
            proc_->kill();
            proc_->waitForFinished(1000);
        }
    }
    proc_.reset();
#endif
}

void AppboxClient::killForTest() {
    killChild();
}

void AppboxClient::killChild() {
#ifdef _WIN32
    if (!child_)
        return;
    child_->kill();
    child_.reset();
#else
    if (!proc_)
        return;
    if (proc_->state() != QProcess::NotRunning) {
        proc_->kill();
        proc_->waitForFinished(1000);
    }
    proc_.reset();
#endif
}

bool AppboxClient::ensureStarted(QString &error) {
    if (isRunning())
        return true;
    const QString exe = program_.isEmpty() ? QCoreApplication::applicationFilePath() : program_;
    QStringList fullArgs = args_;
    if (allowUnsandboxed_ && !fullArgs.contains("--allow-unsandboxed"))
        fullArgs << "--allow-unsandboxed";

#ifdef _WIN32
    std::vector<std::string> stdArgs;
    stdArgs.reserve(size_t(fullArgs.size()));
    for (const auto &a : fullArgs)
        stdArgs.push_back(a.toUtf8().toStdString());
    const std::string exeUtf8 = exe.toUtf8().toStdString();

    child_ = std::make_unique<appbox::SandboxedChild>();
    std::string startErr;
    if (!child_->start(exeUtf8, stdArgs, /*sandboxed=*/true, startErr)) {
        if (allowUnsandboxed_) {
            std::string devErr;
            if (child_->start(exeUtf8, stdArgs, /*sandboxed=*/false, devErr))
                return true;
            startErr = devErr;
        }
        error = tr("App sandbox could not be set up: %1").arg(QString::fromStdString(startErr));
        child_.reset();
        return false;
    }
    return true;
#else
    proc_ = std::make_unique<QProcess>();
    proc_->setProcessChannelMode(QProcess::SeparateChannels);
    proc_->start(exe, fullArgs);
    if (!proc_->waitForStarted(timeoutMs_)) {
        error = tr("The app stopped");
        killChild();
        return false;
    }
    return true;
#endif
}

bool AppboxClient::readExact(QByteArray &out, int n, int deadlineMs) {
    out.clear();
#ifdef _WIN32
    out.resize(n);
    if (!child_ || !child_->readExact(out.data(), size_t(n), deadlineMs)) {
        out.clear();
        return false;
    }
    return true;
#else
    out.reserve(n);
    QElapsedTimer timer;
    timer.start();
    while (out.size() < n) {
        if (proc_->bytesAvailable() > 0) {
            out.append(proc_->read(n - out.size()));
            continue;
        }
        const int remain = deadlineMs - int(timer.elapsed());
        if (remain <= 0)
            return false;
        if (!proc_->waitForReadyRead(remain)) {
            if (proc_->bytesAvailable() > 0)
                continue;
            return false;
        }
    }
    return true;
#endif
}

AppboxClient::Reply AppboxClient::request(const QJsonObject &cmd) {
    const QByteArray payload = QJsonDocument(cmd).toJson(QJsonDocument::Compact);
    if (payload.isEmpty() || size_t(payload.size()) > appbox::kMaxFrameBytes) {
        Reply bad;
        bad.error = tr("The app stopped");
        return bad;
    }
    const std::string framed =
        appbox::encodeFrame(std::string_view(payload.constData(), size_t(payload.size())));

    // Retry once if a reused child exited cleanly (e.g. after its 60-second idle timeout) before
    // the parent noticed the exit.
    for (int attempt = 0; attempt < 2; ++attempt) {
        Reply reply;
#ifdef _WIN32
        if (child_ && !child_->isRunning())
            child_.reset();
#else
        if (proc_ && proc_->state() == QProcess::Running && proc_->waitForFinished(0))
            proc_.reset();
#endif
        const bool wasDown = !isRunning();
        if (!ensureStarted(reply.error))
            return reply;
        reply.processRestarted = wasDown || attempt > 0;

        QElapsedTimer total;
        total.start();
#ifdef _WIN32
        const bool wroteOk = child_->writeAll(framed.data(), framed.size(), timeoutMs_);
#else
        const qint64 written = proc_->write(framed.data(), qint64(framed.size()));
        const bool wroteOk =
            written == qint64(framed.size()) && proc_->waitForBytesWritten(timeoutMs_);
#endif
        QByteArray header;
        const int rem1 = timeoutMs_ - int(total.elapsed());
        const bool gotHeader = wroteOk && rem1 > 0 && readExact(header, 4, rem1);
        if (!gotHeader) {
#ifdef _WIN32
            const bool exitedBeforeTimeout = !wasDown && attempt == 0 &&
                                             total.elapsed() < timeoutMs_ &&
                                             (!child_->isRunning() || child_->waitForExit(50));
#else
            const bool exitedBeforeTimeout =
                !wasDown && attempt == 0 && total.elapsed() < timeoutMs_ &&
                (proc_->state() == QProcess::NotRunning || proc_->waitForFinished(50));
#endif
            killChild();
            if (exitedBeforeTimeout)
                continue;
            reply.error = tr("The app stopped");
            return reply;
        }

        const auto *h = reinterpret_cast<const uint8_t *>(header.constData());
        const uint32_t len = (uint32_t(h[0]) << 24) | (uint32_t(h[1]) << 16) |
                             (uint32_t(h[2]) << 8) | uint32_t(h[3]);
        if (len == 0 || len > appbox::kMaxFrameBytes) {
            killChild();
            reply.error = tr("The app stopped");
            return reply;
        }

        QByteArray respBytes;
        const int rem2 = timeoutMs_ - int(total.elapsed());
        if (rem2 <= 0 || !readExact(respBytes, int(len), rem2)) {
            killChild();
            reply.error = tr("The app stopped");
            return reply;
        }

        QJsonParseError perr{};
        const QJsonDocument doc = QJsonDocument::fromJson(respBytes, &perr);
        if (perr.error != QJsonParseError::NoError || !doc.isObject()) {
            killChild();
            reply.error = tr("The app stopped");
            return reply;
        }

        reply.body = doc.object();
        reply.ok = reply.body.value("ok").toBool(false);
        if (!reply.ok)
            reply.error = reply.body.value("error").toString(tr("The app stopped"));
        return reply;
    }

    Reply fallback;
    fallback.error = tr("The app stopped");
    return fallback;
}
} // namespace bm
