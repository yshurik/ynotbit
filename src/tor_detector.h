#pragma once
#include <QObject>
#include <QString>
#include <QTimer>
class QTcpSocket;
namespace bm {
// Whether Tor's SOCKS port answers on this computer. A look connects to it and sends a SOCKS5
// greeting offering no authentication; only "version 5, no authentication" counts, so another
// program on the port is not taken for Tor. Tor is found by the first look that is answered, and
// lost after two looks in a row that are not: a Tor that restarts is not left at once.
class TorDetector : public QObject {
    Q_OBJECT
  public:
    static constexpr quint16 kPort = 9050;
    explicit TorDetector(quint16 port = kPort, int intervalMs = 15000, int timeoutMs = 2000,
                         QObject *parent = nullptr);
    void start(); // looks at once, then every interval
    void stop();  // stops looking and forgets: neither known nor found
    void look();  // one look now, unless one is under way
    bool known() const {
        return known_; // a look has finished since start()
    }
    bool found() const {
        return found_;
    }
    int looks() const {
        return looks_; // how many looks have finished
    }
    QString address() const; // "127.0.0.1:9050"
  signals:
    void changed(); // after the first look, and whenever found() flips

  private:
    void drop(); // the look under way, if any
    void finish(bool answered);
    quint16 port_;
    int timeoutMs_;
    QTimer interval_, timeout_;
    QTcpSocket *socket_ = nullptr; // of the look under way
    bool known_ = false, found_ = false;
    int misses_ = 0, looks_ = 0;
};
} // namespace bm
