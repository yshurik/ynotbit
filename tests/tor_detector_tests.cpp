// Whether Tor answers on this computer: a SOCKS5 greeting to its port, looked for again and
// again. A fake SOCKS server on loopback stands in for Tor.
#include "tor_detector.h"
#include <QCoreApplication>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTest>
#include <iostream>
#include <memory>
#include <stdexcept>
static void require(bool ok, const char *message) {
    if (!ok) {
        std::cerr << "FAIL: " << message << "\n";
        throw std::runtime_error(message);
    }
}
// Answers each greeting with `reply`; an empty reply says nothing at all.
struct FakeSocks {
    QTcpServer server;
    QByteArray greeting;
    FakeSocks(const QByteArray &reply, quint16 port = 0) {
        require(server.listen(QHostAddress::LocalHost, port), "the fake server listens");
        QObject::connect(&server, &QTcpServer::newConnection, &server, [this, reply] {
            auto socket = server.nextPendingConnection();
            QObject::connect(socket, &QTcpSocket::readyRead, socket, [this, socket, reply] {
                greeting = socket->readAll();
                socket->write(reply);
            });
        });
    }
    quint16 port() const {
        return server.serverPort();
    }
};
static const QByteArray kAccepts("\x05\x00", 2);
// One look, waited for: how many looks have finished goes up by one.
static void lookOnce(bm::TorDetector &tor) {
    const int before = tor.looks();
    tor.look();
    require(QTest::qWaitFor([&] { return tor.looks() > before; }, 5000), "a look finishes");
}
int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    try {
        {
            FakeSocks socks(kAccepts);
            bm::TorDetector tor(socks.port(), 3600000, 2000);
            int changes = 0;
            QObject::connect(&tor, &bm::TorDetector::changed, [&] { ++changes; });
            require(!tor.known() && !tor.found(), "nothing is known before the first look");
            tor.start();
            require(QTest::qWaitFor([&] { return tor.known(); }, 5000), "starting looks at once");
            require(tor.found() && changes == 1, "a SOCKS5 server answering is Tor, said once");
            require(socks.greeting == QByteArray("\x05\x01\x00", 3),
                    "the greeting offers no authentication");
            require(tor.address() == QString("127.0.0.1:%1").arg(socks.port()),
                    "the address is the loopback's, with the port looked at");
            lookOnce(tor);
            require(tor.found() && changes == 1, "finding it again says nothing new");
            // A restarting Tor is not left at the first miss.
            const auto port = socks.port(); // a closed server has no port
            socks.server.close();
            lookOnce(tor);
            require(tor.found() && changes == 1, "one miss keeps Tor");
            lookOnce(tor);
            require(!tor.found() && tor.known() && changes == 2, "two misses in a row lose it");
            require(socks.server.listen(QHostAddress::LocalHost, port), "it comes back");
            lookOnce(tor);
            require(tor.found() && changes == 3, "one good look finds it again");
            tor.stop();
            require(!tor.found() && !tor.known(), "stopped, it knows nothing");
        }
        {
            quint16 free = 0;
            {
                FakeSocks socks(kAccepts);
                free = socks.port();
            }
            bm::TorDetector tor(free, 3600000, 2000);
            int changes = 0;
            QObject::connect(&tor, &bm::TorDetector::changed, [&] { ++changes; });
            tor.start();
            require(QTest::qWaitFor([&] { return tor.known(); }, 5000), "a look with no server ends");
            require(!tor.found() && changes == 1,
                    "nothing listening: not found, and the first look says so");
        }
        {
            FakeSocks web("HTTP/1.1 400 Bad Request\r\n\r\n");
            bm::TorDetector tor(web.port(), 3600000, 2000);
            tor.start();
            require(QTest::qWaitFor([&] { return tor.known(); }, 5000) && !tor.found(),
                    "another server on the port is not Tor");
        }
        {
            FakeSocks silent{QByteArray()};
            bm::TorDetector tor(silent.port(), 3600000, 200);
            tor.start();
            require(QTest::qWaitFor([&] { return tor.known(); }, 5000) && !tor.found(),
                    "a server that never answers is given up on");
        }
        {
            FakeSocks socks(kAccepts);
            bm::TorDetector tor(socks.port(), 50, 2000);
            tor.start();
            require(QTest::qWaitFor([&] { return tor.looks() >= 3; }, 5000),
                    "it looks again by itself");
        }
    } catch (const std::exception &) {
        return 1;
    }
    std::cout << "PASS\n";
    return 0;
}
