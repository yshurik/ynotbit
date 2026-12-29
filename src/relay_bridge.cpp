// Ciphertext-only filesystem boundary. Runs in the keyless relay process.
#include "pow.h"
#include "protocol.h"
#include "relay_api.h"
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <csignal>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#else
#include <unistd.h>
#endif

static bool writeFile(const QString &path, const QByteArray &data) {
    QSaveFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size() && file.commit();
}
// The window passes its pid; a node whose window died (crash, kill) would
// keep the port and the object store, and the next window's node could not start.
static bool parentGone() {
    static const qint64 parent = qEnvironmentVariable("YNOTBIT_PARENT_PID").toLongLong();
    if (parent <= 0)
        return false;
#ifdef _WIN32
    static HANDLE handle = OpenProcess(SYNCHRONIZE, FALSE, DWORD(parent));
    return !handle || WaitForSingleObject(handle, 0) == WAIT_OBJECT_0;
#else
    return getppid() != pid_t(parent);
#endif
}
static void addPeer(const ntb_network_peer_info *peer, void *list) {
    static_cast<QJsonArray *>(list)->append(QJsonObject{
        {"address", peer->address}, {"agent", peer->user_agent},
        {"objects", qint64(peer->objects)}, {"outgoing", peer->outgoing},
        {"seconds", qint64(peer->connected_seconds)}, {"tls", peer->tls}});
}
extern "C" void ynotbit_relay_tick(struct ntb_network *nw, const char *directory) {
    static qint64 last = 0;
    const auto now = QDateTime::currentSecsSinceEpoch();
    if (last == now || !directory)
        return;
    last = now;
    if (parentGone()) {
        std::raise(SIGTERM); // the main loop's own quit path: clean shutdown
        return;
    }
    try {
        const QString root = QFile::decodeName(directory);
        QDir().mkpath(root + "/publish");
        QDir().mkpath(root + "/receipts");
        ntb_network_every_second(nw, now);
        const int peers = ntb_network_connected_peers(nw);
        const int pending = ntb_network_pending_objects(nw);
        ntb_network_peer_stats stats;
        ntb_network_get_peer_stats(nw, &stats);
        int64_t objectCount = 0, objectBytes = 0;
        ntb_store_object_stats(nullptr, &objectCount, &objectBytes);
        writeFile(
            root + "/status.json",
            QJsonDocument(QJsonObject{{"peers", peers},
                                      {"pending", pending},
                                      {"time", now},
                                      {"objects", qint64(objectCount)},
                                      {"object_bytes", qint64(objectBytes)},
                                      {"established_outgoing", int(stats.established_outgoing)},
                                      {"pending_outgoing", int(stats.pending_outgoing)},
                                      {"established_incoming", int(stats.established_incoming)},
                                      {"known_addresses", int(stats.known_addresses)},
                                      {"eligible_addresses", int(stats.eligible_addresses)},
                                      {"attempts", qint64(stats.attempts)},
                                      {"setup_timeouts", qint64(stats.setup_timeouts)},
                                      {"rejections", qint64(stats.rejections)},
                                      {"listen_port", ntb_network_listen_port(nw)},
                                      {"lists", int(stats.lists)},
                                      {"caught_up", stats.caught_up},
                                      {"clock_off", qint64(stats.clock_off)}})
                .toJson());
        QJsonArray peerList;
        ntb_network_for_each_peer(nw, addPeer, &peerList);
        writeFile(root + "/peers.json", QJsonDocument(peerList).toJson(QJsonDocument::Compact));
        int count = 0;
        for (const auto &entry :
             QDir(root + "/publish").entryInfoList({"*.object"}, QDir::Files, QDir::Name)) {
            if (++count > 8)
                break;
            const auto id = entry.completeBaseName();
            if (!QRegularExpression("^[a-f0-9-]{36}$").match(id).hasMatch() || entry.isSymLink())
                continue;
            QFile file(entry.absoluteFilePath());
            if (!file.open(QIODevice::ReadOnly))
                continue;
            const auto object = file.read(262145);
            file.close();
            auto hash = bm::Protocol::inventoryHash(object);
            bool accepted = bm::ProofOfWork::valid(object, now);
            auto rawHash = QByteArray::fromHex(hash.toLatin1());
            if (accepted) {
                accepted = ntb_network_submit(
                    nw, reinterpret_cast<const uint8_t *>(object.constData()), object.size());
            }
            // Keep the job until peers exist; re-offer after restart or a lost receipt.
            if (accepted && peers > 0)
                ntb_network_offer(nw, reinterpret_cast<const uint8_t *>(rawHash.constData()));
            const auto state = !accepted ? "rejected" : peers > 0 ? "offered" : "accepted";
            if (writeFile(
                    root + "/receipts/" + id + ".json",
                    QJsonDocument(QJsonObject{{"state", state}, {"hash", hash}, {"time", now}})
                        .toJson()) &&
                (!accepted || peers > 0))
                QFile::remove(entry.absoluteFilePath());
        }
    } catch (...) { /* Preserve queued jobs for a later attempt. */
    }
}
