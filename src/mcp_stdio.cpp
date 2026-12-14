#include "mcp_stdio.h"
#include "api_access.h"
#include "mcp_server.h"
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>
#include <QTcpSocket>
#include <QThreadPool>
#include <cstdio>
#include <iostream>
#include <mutex>
#include <optional>
#include <string>
#ifdef Q_OS_WIN
#include <fcntl.h>
#include <io.h>
#endif

namespace bm {
namespace {
// A JSON-RPC server error (-32000 to -32099): the app could not be reached, or refused.
constexpr int kNotReached = -32000;
// An answer can wait as long as a question to the user does, and a minute more.
constexpr qint64 kAnswerMs = McpServer::kApprovalMs + 60 * 1000;

QByteArray compact(const QJsonDocument &document) {
    return document.toJson(QJsonDocument::Compact);
}
QJsonObject errorAnswer(const QJsonValue &id, int code, const QString &message) {
    return {{"jsonrpc", "2.0"},
            {"id", id},
            {"error", QJsonObject{{"code", code}, {"message", message}}}};
}
// The same error for each request of a message (one, or a batch); notifications and responses get
// none.
QByteArray errorFor(const QJsonDocument &message, int code, const QString &why) {
    const auto one = [&](const QJsonValue &value) -> std::optional<QJsonObject> {
        const auto object = value.toObject();
        if (!object.contains("id") || !object.contains("method"))
            return std::nullopt;
        return errorAnswer(object.value("id"), code, why);
    };
    if (message.isArray()) {
        QJsonArray answers;
        for (const auto &value : message.array())
            if (const auto answer = one(value))
                answers.append(*answer);
        return answers.isEmpty() ? QByteArray() : compact(QJsonDocument(answers));
    }
    const auto answer = one(message.object());
    return answer ? compact(QJsonDocument(*answer)) : QByteArray();
}
} // namespace

QByteArray postMcp(const QString &host, quint16 port, const QByteArray &token,
                   const QByteArray &body, QString *error) {
    const auto fail = [error](const QString &why) {
        if (error)
            *error = why;
        return QByteArray();
    };
    if (error)
        error->clear();
    const auto notRunning = QString("ynotbit is not running, or AI assistants are off in it "
                                    "(nothing answers on port %1): start ynotbit and turn them on "
                                    "in Settings > API & AI")
                                .arg(port);
    QTcpSocket socket;
    socket.connectToHost(host, port);
    if (!socket.waitForConnected(3000))
        return fail(notRunning);
    // With nothing listening, a refused connection can look made for a moment (no peer port, seen
    // on macOS), and one to a port of the range the system picks local ports from can meet itself
    // (TCP's simultaneous open): neither is the app.
    if (socket.peerPort() != port || socket.localPort() == port)
        return fail(notRunning);
    const auto name = host.contains(':') ? "[" + host.toLatin1() + "]" : host.toLatin1();
    socket.write("POST /mcp HTTP/1.1\r\nHost: " + name + ":" + QByteArray::number(port) +
                 "\r\nAuthorization: Bearer " + token +
                 "\r\nContent-Type: application/json\r\nAccept: application/json\r\n"
                 "Content-Length: " +
                 QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
    QByteArray in;
    qsizetype headEnd = -1;
    qint64 length = -1; // the Content-Length, when it came
    const auto complete = [&] {
        if (headEnd < 0) {
            headEnd = in.indexOf("\r\n\r\n");
            if (headEnd < 0)
                return false;
            for (const auto &line : in.left(headEnd).split('\n')) {
                const auto colon = line.indexOf(':');
                if (colon > 0 && line.left(colon).trimmed().toLower() == "content-length")
                    length = line.mid(colon + 1).trimmed().toLongLong();
            }
        }
        return length >= 0 && in.size() >= headEnd + 4 + length;
    };
    QElapsedTimer clock;
    clock.start();
    while (!complete()) {
        if (clock.elapsed() > kAnswerMs)
            return fail("No answer came from ynotbit in time");
        if (socket.waitForReadyRead(1000)) {
            in += socket.readAll();
            continue;
        }
        in += socket.readAll();
        if (socket.state() != QAbstractSocket::ConnectedState) {
            complete();
            break; // closed: what came is all there is
        }
    }
    if (headEnd < 0)
        return fail("ynotbit closed the connection without an answer");
    const int status = in.left(in.indexOf('\n')).split(' ').value(1).toInt();
    const auto answer = in.mid(headEnd + 4, length >= 0 ? length : -1);
    if (status == 200)
        return answer;
    if (status == 202)
        return {};
    const auto message =
        QJsonDocument::fromJson(answer).object().value("error").toObject().value("message").toString();
    return fail("ynotbit refused (HTTP " + QString::number(status) + ")" +
                (message.isEmpty() ? QString() : ": " + message));
}

QByteArray stdioAnswer(const QByteArray &line, quint16 port, const QByteArray &token) {
    const auto text = line.trimmed();
    if (text.isEmpty())
        return {};
    QJsonParseError parsed;
    const auto message = QJsonDocument::fromJson(text, &parsed);
    if (parsed.error != QJsonParseError::NoError)
        return compact(QJsonDocument(
            errorAnswer(QJsonValue::Null, -32700, "Parse error: " + parsed.errorString())));
    if (token.isEmpty())
        return errorFor(message, kNotReached,
                        "No token: set YNOTBIT_MCP_TOKEN to the token that ynotbit shows in "
                        "Settings > API & AI > Connect an assistant…");
    QString error;
    auto answer = postMcp("127.0.0.1", port, token, text, &error);
    if (!error.isEmpty())
        return errorFor(message, kNotReached, error);
    // One line each: the stdio transport has no other way to tell where an answer ends.
    if (answer.contains('\n'))
        answer = compact(QJsonDocument::fromJson(answer));
    return answer.trimmed();
}

void serveMcpLines(std::istream &in, const std::function<void(const QByteArray &)> &write,
                   quint16 port, const QByteArray &token) {
    // Most of these threads only wait for the app (a question to the user can take minutes).
    QThreadPool pool;
    pool.setMaxThreadCount(64);
    std::mutex writing;
    std::string line;
    while (std::getline(in, line)) {
        const auto bytes = QByteArray::fromStdString(line);
        if (bytes.trimmed().isEmpty())
            continue;
        pool.start([bytes, port, token, &write, &writing] {
            const auto answer = stdioAnswer(bytes, port, token);
            if (answer.isEmpty())
                return;
            std::lock_guard<std::mutex> hold(writing);
            write(answer);
        });
    }
    pool.waitForDone();
}

int runMcpStdio(int argc, char **argv) {
#ifdef Q_OS_WIN
    // Lines end in \n alone, as the transport says, not \r\n.
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    // No window, no Dock icon: only the settings' location is needed, named as the app names it.
    QCoreApplication app(argc, argv);
    app.setOrganizationName(QString());
    app.setOrganizationDomain("ynotbit");
    app.setApplicationName("ynotbit");
    const auto args = app.arguments();
    const auto token = qgetenv("YNOTBIT_MCP_TOKEN").trimmed();
    bool given = false;
    const int fromEnvironment = qEnvironmentVariableIntValue("YNOTBIT_API_PORT", &given);
    quint16 port = 0;
    if (given && fromEnvironment > 0 && fromEnvironment < 65536) {
        port = quint16(fromEnvironment);
    } else {
        // The port of the app's settings, in its node folder (found as the app finds it).
        auto root = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + "/node";
        if (args.contains("--portable"))
            root = QDir::currentPath() + "/notbit-data/node";
        const int index = args.indexOf("--data-dir");
        if (index >= 0 && index + 1 < args.size())
            root = QDir(args[index + 1]).absolutePath();
        port = ApiAccess(root + "/desktop.ini").port();
    }
    if (token.isEmpty())
        std::cerr << "ynotbit --mcp-stdio: set YNOTBIT_MCP_TOKEN to the token that ynotbit shows in "
                     "Settings > API & AI > Connect an assistant\n";
    serveMcpLines(
        std::cin,
        [](const QByteArray &answer) {
            std::fwrite(answer.constData(), 1, size_t(answer.size()), stdout);
            std::fputc('\n', stdout);
            std::fflush(stdout);
        },
        port, token);
    return 0;
}
} // namespace bm
