#include "websocket.h"
#include <QCryptographicHash>
#include <QStringDecoder>
#include <QTcpSocket>
#include <QtEndian>

namespace bm {
namespace ws {
QByteArray acceptKey(const QByteArray &clientKey) {
    return QCryptographicHash::hash(clientKey.trimmed() + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11",
                                    QCryptographicHash::Sha1)
        .toBase64();
}
QByteArray encodeFrame(quint8 opcode, const QByteArray &payload, bool fin,
                       std::optional<quint32> mask) {
    QByteArray out;
    out += char((fin ? 0x80 : 0) | (opcode & 0x0F));
    const quint8 maskBit = mask ? 0x80 : 0;
    const qint64 size = payload.size();
    if (size < 126) {
        out += char(maskBit | size);
    } else if (size <= 0xFFFF) {
        out += char(maskBit | 126);
        out += char(size >> 8);
        out += char(size & 0xFF);
    } else {
        out += char(maskBit | 127);
        for (int shift = 56; shift >= 0; shift -= 8)
            out += char((size >> shift) & 0xFF);
    }
    if (!mask)
        return out + payload;
    const char key[4] = {char(*mask >> 24), char(*mask >> 16), char(*mask >> 8), char(*mask)};
    out.append(key, 4);
    QByteArray masked = payload;
    for (qsizetype i = 0; i < masked.size(); ++i)
        masked[i] = char(masked[i] ^ key[i % 4]);
    return out + masked;
}
qsizetype decodeFrame(const QByteArray &buffer, Frame *frame, qint64 maxPayload) {
    if (buffer.size() < 2)
        return 0;
    const auto b0 = quint8(buffer[0]), b1 = quint8(buffer[1]);
    if (b0 & 0x70) // no extension was agreed, so no reserved bit may be set
        return -1;
    const quint8 opcode = b0 & 0x0F;
    const bool fin = b0 & 0x80;
    const bool control = opcode & 0x08;
    if ((opcode > Binary && opcode < Close) || opcode > Pong)
        return -1;
    qsizetype at = 2;
    quint64 size = b1 & 0x7F;
    if (size == 126) {
        if (buffer.size() < at + 2)
            return 0;
        size = qFromBigEndian<quint16>(buffer.constData() + at);
        at += 2;
    } else if (size == 127) {
        if (buffer.size() < at + 8)
            return 0;
        size = qFromBigEndian<quint64>(buffer.constData() + at);
        at += 8;
        if (size >> 63)
            return -1;
    }
    if (control && (!fin || size > 125))
        return -1;
    if (qint64(size) > maxPayload)
        return -1;
    const bool masked = b1 & 0x80;
    char key[4] = {};
    if (masked) {
        if (buffer.size() < at + 4)
            return 0;
        std::copy_n(buffer.constData() + at, 4, key);
        at += 4;
    }
    if (buffer.size() < at + qsizetype(size))
        return 0;
    frame->opcode = opcode;
    frame->fin = fin;
    frame->masked = masked;
    frame->payload = buffer.mid(at, qsizetype(size));
    if (masked)
        for (qsizetype i = 0; i < frame->payload.size(); ++i)
            frame->payload[i] = char(frame->payload[i] ^ key[i % 4]);
    return at + qsizetype(size);
}
} // namespace ws

WebSocket::WebSocket(QTcpSocket *socket, const QByteArray &rest, QObject *parent)
    : QObject(parent), socket_(socket), buffer_(rest) {
    socket_->setParent(this);
    connect(socket_, &QTcpSocket::readyRead, this, &WebSocket::read);
    connect(socket_, &QTcpSocket::disconnected, this, &WebSocket::end);
    ping_.setInterval(kPingMs);
    connect(&ping_, &QTimer::timeout, this, [this] {
        if (isOpen())
            socket_->write(ws::encodeFrame(ws::Ping, "ynotbit"));
    });
    ping_.start();
    silence_.setSingleShot(true);
    silence_.setInterval(kSilenceMs);
    connect(&silence_, &QTimer::timeout, this, &WebSocket::abort);
    silence_.start();
    if (!buffer_.isEmpty())
        QTimer::singleShot(0, this, &WebSocket::read);
}
bool WebSocket::isOpen() const {
    return !closing_ && !ended_ && socket_->state() == QAbstractSocket::ConnectedState;
}
void WebSocket::sendText(const QByteArray &utf8) {
    if (isOpen())
        socket_->write(ws::encodeFrame(ws::Text, utf8));
}
void WebSocket::close(quint16 code, const QByteArray &reason) {
    if (!isOpen())
        return;
    closing_ = true;
    QByteArray payload;
    payload += char(code >> 8);
    payload += char(code & 0xFF);
    payload += reason.left(120);
    socket_->write(ws::encodeFrame(ws::Close, payload));
    QTimer::singleShot(2000, this, &WebSocket::abort);
}
void WebSocket::abort() {
    if (ended_)
        return;
    socket_->abort();
    end();
}
void WebSocket::end() {
    if (ended_)
        return;
    ended_ = true;
    ping_.stop();
    silence_.stop();
    emit closed();
    deleteLater();
}
void WebSocket::read() {
    if (ended_)
        return;
    buffer_ += socket_->readAll();
    while (!ended_) {
        ws::Frame frame;
        const auto used = ws::decodeFrame(buffer_, &frame, kMaxMessage);
        if (used == 0)
            return;
        if (used < 0)
            return fail(1002);
        buffer_.remove(0, used);
        silence_.start(); // any frame says the client is there
        if (!frame.masked)
            return fail(1002); // RFC 6455 5.1: a client masks every frame
        handle(frame);
    }
}
void WebSocket::handle(const ws::Frame &frame) {
    switch (frame.opcode) {
    case ws::Ping:
        socket_->write(ws::encodeFrame(ws::Pong, frame.payload));
        return;
    case ws::Pong:
        return;
    case ws::Close:
        if (!closing_) {
            closing_ = true;
            socket_->write(ws::encodeFrame(ws::Close, frame.payload.left(2)));
        }
        socket_->disconnectFromHost();
        return;
    case ws::Text:
    case ws::Binary:
        if (messageType_ != 0)
            return fail(1002); // a new message before the last one ended
        messageType_ = frame.opcode;
        message_ = frame.payload;
        break;
    case ws::Continuation:
        if (messageType_ == 0)
            return fail(1002);
        if (message_.size() + frame.payload.size() > kMaxMessage)
            return fail(1009);
        message_ += frame.payload;
        break;
    }
    if (!frame.fin)
        return;
    const auto type = std::exchange(messageType_, 0);
    const auto text = std::exchange(message_, {});
    if (type == ws::Binary)
        return fail(1003);
    QStringDecoder utf8(QStringDecoder::Utf8, QStringDecoder::Flag::Stateless);
    (void)utf8.decode(text);
    if (utf8.hasError())
        return fail(1007);
    emit textReceived(text);
}
void WebSocket::fail(quint16 code) {
    if (!isOpen())
        return abort();
    close(code);
    socket_->disconnectFromHost();
}
} // namespace bm
