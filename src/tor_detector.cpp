#include "tor_detector.h"
#include <QHostAddress>
#include <QNetworkProxy>
#include <QTcpSocket>
namespace bm {
TorDetector::TorDetector(quint16 port, int intervalMs, int timeoutMs, QObject *parent)
    : QObject(parent), port_(port), timeoutMs_(timeoutMs) {
    interval_.setInterval(intervalMs);
    connect(&interval_, &QTimer::timeout, this, &TorDetector::look);
    timeout_.setSingleShot(true);
    connect(&timeout_, &QTimer::timeout, this, [this] { finish(false); });
}
void TorDetector::start() {
    stop();
    interval_.start();
    look();
}
void TorDetector::stop() {
    interval_.stop();
    drop();
    known_ = found_ = false;
    misses_ = 0;
}
QString TorDetector::address() const {
    return QString("127.0.0.1:%1").arg(port_);
}
void TorDetector::look() {
    if (socket_)
        return;
    socket_ = new QTcpSocket(this);
    // Straight to this computer, whatever proxy the system names.
    socket_->setProxy(QNetworkProxy::NoProxy);
    connect(socket_, &QTcpSocket::connected, this, [this] { socket_->write("\x05\x01\x00", 3); });
    connect(socket_, &QTcpSocket::readyRead, this, [this] {
        if (socket_->bytesAvailable() >= 2)
            finish(socket_->read(2) == QByteArray("\x05\x00", 2));
    });
    connect(socket_, &QTcpSocket::errorOccurred, this, [this] { finish(false); });
    timeout_.start(timeoutMs_);
    socket_->connectToHost(QHostAddress(QHostAddress::LocalHost), port_);
}
void TorDetector::drop() {
    timeout_.stop();
    if (!socket_)
        return;
    socket_->disconnect(this);
    socket_->abort();
    socket_->deleteLater(); // this may be one of its own signals
    socket_ = nullptr;
}
void TorDetector::finish(bool answered) {
    if (!socket_)
        return;
    drop();
    ++looks_;
    const bool first = !known_, was = found_;
    known_ = true;
    if (answered) {
        found_ = true;
        misses_ = 0;
    } else if (first || ++misses_ >= 2) {
        found_ = false;
    }
    if (first || was != found_)
        emit changed();
}
} // namespace bm
