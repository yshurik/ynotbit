#pragma once
// `ynotbit --mcp-stdio` (docs/local-api.md): for AI assistants that start a program and talk to it
// over its standard input and output, such as Claude Desktop. It does not start the app: it
// forwards each JSON-RPC line it reads to the running app's MCP server (POST /mcp on this
// computer) and writes the answer as a line. The token comes from YNOTBIT_MCP_TOKEN, the port from
// YNOTBIT_API_PORT or else the app's settings. When the app is not running, each request gets an
// error answer that says so.
#include <QByteArray>
#include <QString>
#include <functional>
#include <istream>

namespace bm {
// The whole run, before any QApplication: returns the exit code.
int runMcpStdio(int argc, char **argv);
// Forwards each line of `in` on a thread of its own, so that a request that waits for the user
// holds up no other, and hands each answer to `write` (from those threads, one at a time). Returns
// when the input ends and every answer is written.
void serveMcpLines(std::istream &in, const std::function<void(const QByteArray &)> &write,
                   quint16 port, const QByteArray &token);
// One line's answer, as one line without its line break; empty when there is none to write (a
// notification, or a blank line).
QByteArray stdioAnswer(const QByteArray &line, quint16 port, const QByteArray &token);
// Posts one JSON-RPC body to the app's /mcp and waits for the answer (for as long as a question to
// the user can wait). The body of a 200, empty for a 202; on failure empty, and why in `error`.
QByteArray postMcp(const QString &host, quint16 port, const QByteArray &token,
                   const QByteArray &body, QString *error);
} // namespace bm
