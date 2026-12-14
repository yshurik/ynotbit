#pragma once
// RFC 6455 for the local API's event stream: the handshake's key, frames, and a WebSocket on the
// socket the HTTP server hands over once it has answered 101 Switching Protocols. Text messages
// only; a server's frames are not masked, a client's must be.
#include <QByteArray>
#include <QObject>
#include <QTimer>
#include <optional>
class QTcpSocket;
namespace bm {
namespace ws {
enum Opcode : quint8 {
    Continuation = 0x0,
    Text = 0x1,
    Binary = 0x2,
    Close = 0x8,
    Ping = 0x9,
    Pong = 0xA
};
struct Frame {
    quint8 opcode = 0;
    bool fin = true, masked = false;
    QByteArray payload; // unmasked
};
// Sec-WebSocket-Accept for a client's Sec-WebSocket-Key.
QByteArray acceptKey(const QByteArray &clientKey);
QByteArray encodeFrame(quint8 opcode, const QByteArray &payload, bool fin = true,
                       std::optional<quint32> mask = {});
// One frame from the start of buffer: the bytes it took, 0 while it is incomplete, -1 when it is
// malformed (reserved bits, an unknown opcode, a control frame that is fragmented or too long) or
// its payload is over maxPayload.
qsizetype decodeFrame(const QByteArray &buffer, Frame *frame, qint64 maxPayload);
} // namespace ws
class WebSocket : public QObject {
    Q_OBJECT
  public:
    static constexpr qint64 kMaxMessage = 64 * 1024;
    // Pings: one every kPingMs; no frame at all from the client for kSilenceMs closes it.
    static constexpr int kPingMs = 30000, kSilenceMs = 75000;
    // Takes the socket (and the bytes read past the handshake, which may hold frames).
    WebSocket(QTcpSocket *socket, const QByteArray &rest, QObject *parent);
    void sendText(const QByteArray &utf8);
    // The closing handshake: a Close frame, then the connection ends when the client answers (or
    // in two seconds).
    void close(quint16 code = 1000, const QByteArray &reason = {});
    // Ends the connection now, without the handshake.
    void abort();
    bool isOpen() const;

  signals:
    void textReceived(QByteArray text);
    void closed();

  private:
    QTcpSocket *socket_;
    QByteArray buffer_, message_;
    quint8 messageType_ = 0;
    bool closing_ = false, ended_ = false;
    QTimer ping_, silence_;
    void read();
    void handle(const ws::Frame &frame);
    void fail(quint16 code);
    void end();
};
} // namespace bm
