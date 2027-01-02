#include "session.h"
#include "appbox_client.h"
#include "appearance.h"
#include "chat_format.h"
#include "coolname.h"
#include "i18n.h"
#include "message_model.h"
#include "nick_client.h"
#include "pow.h"
#include "protocol.h"
#include "protocol_wire.h"
#include "qt_bridge.h"
#include "scanner.h"
#include "updates.h"
#include <QApplication>
#include <QClipboard>
#include <QDateTime>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QInputDialog>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QLocale>
#include <QMessageBox>
#include <QSet>
#include <QSettings>
#include <QStandardPaths>
#include <QUuid>
#include <algorithm>
#include <bmc/bot_trailer.h>
#include <bmc/clock.h>
#include <bmc/miniapp_store.h>
#include <bmc/path.h>
#include <bmc/pybitmessage.h>
#include <stdexcept>
namespace bm {
// A chat as the pane shows it. One we received that ends in a bot's line for programs ("id:
// {json}", bmc/bot_trailer.h) is shown without that line, from any peer: a bot is not always in
// the address book under a name, and the line is not lost, the JSON goes with the message. Our own
// card replies ("card: {...}") split the same way so the bubble shows the button text cleanly;
// everything else we sent is never changed.
struct ShownChat {
    QString body, json;
    bool hideJsonButton = false;
};
static ShownChat shownChat(const QString &body, bool outgoing) {
    if (const auto trailer = bmc::splitBotTrailer(bridge::toStd(body))) {
        if (!outgoing || trailer->id == bmc::kCardTrailerId ||
            trailer->id == bmc::kMiniAppTrailerId)
            return {bridge::fromStd(trailer->words), bridge::fromStd(trailer->json),
                    trailer->id == bmc::kMiniAppTrailerId};
    }
    return {body, {}, false};
}
// Messages arrive already translated (tr() at each call site).
static void check(bool b, const QString &m) {
    if (!b)
        throw std::runtime_error(m.toStdString());
}
struct Password {
    QByteArray bytes;
    ~Password() {
        if (!bytes.isEmpty())
            sodium_memzero(bytes.data(), bytes.size());
    }
};
static Password password(const QString &title, bool confirm = false) {
    bool ok = false;
    QString text = QInputDialog::getText(nullptr, title, Session::tr("Vault password"),
                                         QLineEdit::Password, {}, &ok);
    if (!ok)
        throw std::runtime_error("Cancelled");
    Password p{text.toUtf8()};
    text.fill(QChar(0));
    check(!p.bytes.isEmpty(), Session::tr("Password cannot be empty"));
    if (confirm) {
        auto repeated = QInputDialog::getText(nullptr, title, Session::tr("Repeat password"),
                                              QLineEdit::Password, {}, &ok);
        auto b = repeated.toUtf8();
        bool same = ok && b == p.bytes;
        sodium_memzero(b.data(), b.size());
        repeated.fill(QChar(0));
        check(same, Session::tr("Passwords do not match"));
    }
    return p;
}
static QString chooseSave(const QString &title, const QString &filter, const QString &suffix,
                          const QString &initialPath = {}) {
    auto p = QFileDialog::getSaveFileName(
        nullptr, title,
        initialPath.isEmpty() ? Session::defaultFolder() : initialPath,
        filter);
    if (!p.isEmpty() && !p.endsWith(suffix))
        p += suffix;
    return p;
}
// Where the dialog for a new mailbox starts: the folder of the vault, with a name made from the
// vault's own (itself a nickname-like name), that no file has yet.
static QString suggestedMailboxPath(const QString &vaultPath, const QString &suffix) {
    if (vaultPath.isEmpty())
        return {};
    const QFileInfo vault(vaultPath);
    const auto dir = vault.absolutePath();
    auto base = vault.completeBaseName();
    if (base.isEmpty())
        base = "mailbox";
    auto path = QDir(dir).filePath(base + suffix);
    for (int n = 2; QFileInfo::exists(path); ++n)
        path = QDir(dir).filePath(QString("%1-%2%3").arg(base).arg(n).arg(suffix));
    return path;
}
QString Session::defaultFolder() {
    const auto usable = [](const QString &dir) {
        if (dir.isEmpty())
            return false;
        QDir().mkpath(dir);
        return QFileInfo(dir).isDir() && QFileInfo(dir).isWritable();
    };
    for (const auto &dir : {QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation),
                            QDir::homePath()})
        if (usable(dir))
            return dir;
    // A sandbox may allow neither: the app's own data folder is always there.
    const auto own = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) +
                     "/vaults";
    QDir().mkpath(own);
    return own;
}
static QString documentsPath() { return Session::defaultFolder(); }
// The mailbox setting that says the Sent folder is in the address book (addSentRecipients).
static const QString kSentRecipientsSetting = "migrated:sent-recipients";
// The same for the senders of the Inbox (addInboxSenders).
static const QString kInboxSendersSetting = "migrated:inbox-senders";
// The same for the people the user deals with, listened to for broadcasts (watchKnownPeople).
static const QString kPendingSubscriptionsSetting = "migrated:pending-subscriptions";
// Followed by an address: the user took that person out of the address book, so writing does not
// bring them back (addArrivedPeople). Adding them again by hand lifts it.
static const QString kRemovedContactSetting = "removed-contact:";
// The mailbox setting that says the import of PyBitmessage's data has been dealt with: an import
// finished, or the user asked not to be offered it again. While it is not there, the import is
// offered each time the mailbox opens.
static const QString kPyBitmessageSettledSetting = "pybitmessage:import-settled";
Session::Session(QString root, bool offline, QObject *parent)
    : QObject(parent), root_(std::move(root)), offline_(offline) {
    messageModel_ = std::make_unique<MessageModel>(this, this);
    QDir().mkpath(root_);
    nodeLock_ = std::make_unique<QLockFile>(root_ + "/desktop.lock");
    check(nodeLock_->tryLock(), tr("Another app instance is using this node folder"));
    client_ = std::make_shared<bmc::Client>(vaultCore_, mailboxCore_, bridge::toStd(root_));
    client_->groups().takeLetters(true);
    client_->groups().setDoorChecker(
        [this](const std::string &code, const bmc::DoorCheckInput &input) -> bmc::DoorCheckResult {
            bmc::DoorCheckResult out;
            QJsonObject reqObj;
            reqObj["from"] = bridge::fromStd(input.from);
            const auto valsDoc = QJsonDocument::fromJson(
                QByteArray::fromStdString(input.valuesJson.empty() ? "{}" : input.valuesJson));
            reqObj["values"] = valsDoc.isObject() ? valsDoc.object() : QJsonObject{};
            reqObj["time"] = qint64(input.time);
            reqObj["contact"] = input.contact;

            QJsonObject cmd;
            cmd["cmd"] = QStringLiteral("check");
            cmd["code"] = bridge::fromStd(code);
            cmd["req"] = reqObj;

            const auto reply = appbox().request(cmd);
            if (reply.ok && reply.body.value("ok").toBool()) {
                out.ok = true;
                out.show = reply.body.value("show").toBool(true);
                out.note = bridge::toStd(reply.body.value("note").toString());
            }
            return out;
        });
    nicks_ = new NickClient(*this);
    connect(this, &Session::aboutToCloseMailbox, nicks_, &NickClient::mailboxClosing);
    // A nickname that came in, or a nickbot that moved (and its colour with it), changes what the
    // lists show for the people in them.
    connect(nicks_, &NickClient::changed, this, [this] {
        if (mailboxOpen())
            messageModel()->reload();
        emit changed();
    });
    QSettings recent(root_ + "/desktop.ini", QSettings::IniFormat);
    vaultPath_ = recent.value("vault").toString();
    mailPath_ = recent.value("mailbox").toString();
    recentVaultPaths_ = recent.value("recentVaults").toStringList();
    recentMailboxPaths_ = recent.value("recentMailboxes").toStringList();
    retentionMB_ = std::clamp(recent.value("retentionMB", 2048).toInt(), 64, 32768);
    retentionDays_ = std::clamp(recent.value("retentionDays", 90).toInt(), 1, 3650);
    // Not in the settings page: where a test's stand-in for Tor listens, and how often to look.
    tor_ = new TorDetector(quint16(recent.value("torPort", TorDetector::kPort).toUInt()),
                           recent.value("torCheckMs", 15000).toInt(), 2000, this);
    connect(tor_, &TorDetector::changed, this, &Session::torChanged);
    listenPort_ = configuredPort();
    restartSoon_.setSingleShot(true);
    restartSoon_.setInterval(1000);
    connect(&restartSoon_, &QTimer::timeout, this, &Session::restartNode);
    ProofOfWork::setGpuEnabled(QSettings().value("gpu", true).toBool());
    portMapper_ = std::make_unique<PortMapper>(miniupnpcBackend());
    connect(portMapper_.get(), &PortMapper::changed, this, &Session::changed);
    node_ = std::make_unique<bmc::NodeSupervisor>(nodeConfig());
    if (detectTor())
        tor_->start(); // its first look starts the node, so none of it goes round Tor
    startNode();
    connect(&timer_, &QTimer::timeout, this, &Session::tick);
    timer_.start(750);
    activity_ = tr("Waiting for network objects");
}
Session::~Session() {
    timer_.stop();
    tor_->stop();
    lock();
    // Idempotent, and a no-op when nothing runs; the node also stops on its own when the app is
    // gone (the relay bridge checks the parent). Even so, a killed node would not flush its store.
    if (node_)
        node_->stop();
}
QString Session::status() const {
    if (offline_)
        return tr("Offline · outgoing objects stay queued");
    if (!node_->running() && detectTor() && !tor_->known())
        return tr("Node starting · connecting to peers");
    if (!node_->running())
        return nodeError_.isEmpty()
                   ? tr("Node stopped · outgoing objects stay queued")
                   : tr("Node stopped: %1 · outgoing objects stay queued").arg(nodeError_);
    // Windows refuses the open for the instant the relay atomically replaces
    // the file; keep the last status read rather than flickering to "starting".
    if (const auto read =
            bmc::NodeStatus::fromFile(bmc::path(bridge::toStd(root_ + "/status.json"))))
        lastNodeStatus_ = read;
    else if (!lastNodeStatus_)
        return tr("Node starting · connecting to peers");
    const auto &status = *lastNodeStatus_;
    if (bmc::now() - status.time > 10)
        return tr("Node status unavailable");
    auto peers = status.peers;
    auto pending = status.pending;
    // "label: n" wording, so no language needs plural forms here.
    auto base = peers ? tr("Connected peers: %1 · receiving and relaying").arg(peers)
                      : tr("No connected peers · waiting for network");
    if (pending > 0)
        base += " · " + tr("objects downloading: %1").arg(pending);
    const int port = status.listenPort;
    if (port > 0 && port != configuredPort())
        base += " · " + tr("port %1 is taken, listening on %2").arg(configuredPort()).arg(port);
    if (std::abs(status.clockOff) > 5400)
        base += " · " + tr("system clock is off");
    return base;
}
bool Session::nodeCaughtUp() const {
    if (offline_ || !node_ || !node_->running() || !lastNodeStatus_)
        return false;
    const auto now = bmc::now();
    return lastNodeStatus_->fresh(now) && lastNodeStatus_->caughtUp &&
           std::abs(lastNodeStatus_->clockOff) <= 5400;
}
QString Session::clockWarning() const {
    if (offline_ || !node_ || !node_->running() || !lastNodeStatus_)
        return {};
    const auto now = bmc::now();
    if (!lastNodeStatus_->fresh(now))
        return {};
    if (std::abs(lastNodeStatus_->clockOff) > 5400)
        return tr("Your computer's clock is off by more than 90 minutes. Set the clock so "
                  "groups can sync.");
    if (noPeersSince_ > 0 && now - noPeersSince_ >= 180)
        return tr("No peers connected for several minutes. Check your connection and your "
                  "computer's clock.");
    return {};
}
// A service may ask for a port of its own (listenPort in its settings); a desktop listens on the
// protocol's.
quint16 Session::configuredPort() const {
    return quint16(nodeConfig().listenPort());
}
// The settings the node is started with, in the core's terms: the app's own binary, started with
// --node, so the node is this program and its behaviour is the one the desktop has always had.
bmc::NodeConfig Session::nodeConfig() const {
    QSettings config(root_ + "/desktop.ini", QSettings::IniFormat);
    bmc::NodeConfig node;
    node.root = bridge::toStd(root_);
    node.maildir = bridge::toStd(root_ + "/unused-maildir");
    node.bin = QCoreApplication::applicationFilePath().toStdString();
    node.listen = listenEnabled() && activeProxy().isEmpty();
    node.retentionMB = retentionMB_;
    node.retentionDays = retentionDays_;
    node.maxOutgoing = config.value("maxOutgoing").toInt();
    node.maxIncoming = config.value("maxIncoming").toInt();
    node.port = config.value("listenPort").toInt();
    node.peer = bridge::toStd(config.value("peer").toString());
    // Not in the settings page: the smoke test of a build links its node to its peer alone.
    node.linkOnly = config.value("linkOnly").toBool();
    node.proxy = bridge::toStd(activeProxy());
    return node;
}
// Lower layers throw English (see src/i18n/error_catalog.cpp); messages this
// class raised itself are already translated and pass through unchanged.
QString Session::errorText(const std::exception &e) {
    return QCoreApplication::translate("bm::Errors", e.what());
}
QString Session::document() const {
    return mailboxOpen() ? QFileInfo(mailPath_).fileName() : tr("No mailbox open");
}
QVariantList Session::identities() const {
    QVariantList result;
    // The chan the nickbot lookups go out from is the app's, not one of the user's.
    const auto lane = nicks_->laneAddress();
    for (const auto &i : vault_.identities())
        if (lane.isEmpty() || i.address != lane)
            result << QVariantMap{{"label", i.label},
                                  {"address", i.address},
                                  {"chan", i.chan},
                                  {"default", i.isDefault}};
    return result;
}
void Session::attempt(const std::function<void()> &f) {
    if (busy_)
        return;
    busy_ = true;
    try {
        error_.clear();
        f();
    } catch (const std::exception &e) {
        auto message = errorText(e);
        if (message != "Cancelled")
            error_ = message;
    }
    busy_ = false;
    emit changed();
}
std::pair<quint64, qint64> Session::mailboxStamp() const {
    if (!mailboxOpen())
        return {};
    try {
        return {mailbox_.messageRevision(), mailbox_.dataVersion()};
    } catch (const std::exception &) {
        return {};
    }
}
QString Session::forProgram(const std::function<void()> &f) {
    const auto shown = error_;
    // The window's action that is waiting (busy_) is not this one: attempt() would refuse it.
    const bool waiting = std::exchange(busy_, false);
    error_.clear();
    QString failure;
    try {
        f();
        failure = error_;
    } catch (const std::exception &e) {
        failure = errorText(e);
    }
    busy_ = waiting;
    if (error_ != shown) {
        error_ = shown;
        emit changed(); // the window shows its own line again
    }
    return failure;
}
void Session::acquireVault(const QString &p) {
    vaultLock_ = lockVaultFile(p);
}
std::unique_ptr<QLockFile> Session::lockVaultFile(const QString &p) {
    auto lock = std::make_unique<QLockFile>(p + ".lock");
    if (!lock->tryLock()) {
        // Only a lock held elsewhere is another instance; else the place is the problem.
        check(lock->error() != QLockFile::LockFailedError,
              tr("Vault is in use by another instance"));
        check(false, tr("Cannot write %1").arg(QDir::toNativeSeparators(p)));
    }
    return lock;
}
void Session::rememberVault(const QString &path) {
    recentVaultPaths_.removeAll(path);
    recentVaultPaths_.prepend(path);
    while (recentVaultPaths_.size() > 8)
        recentVaultPaths_.removeLast();
}
void Session::rememberMailbox(const QString &path) {
    recentMailboxPaths_.removeAll(path);
    recentMailboxPaths_.prepend(path);
    while (recentMailboxPaths_.size() > 8)
        recentMailboxPaths_.removeLast();
}
QVariantList Session::recentVaults() const {
    QVariantList result;
    for (const auto &p : recentVaultPaths_)
        if (QFileInfo::exists(p))
            result << QVariantMap{{"name", QFileInfo(p).fileName()}, {"path", p}};
    return result;
}
QVariantList Session::recentMailboxes() const {
    QVariantList result;
    for (const auto &p : recentMailboxPaths_)
        if (QFileInfo::exists(p))
            result << QVariantMap{{"name", QFileInfo(p).fileName()}, {"path", p}};
    return result;
}
bool Session::createVault(const QString &path, QString password, QString repeated,
                          const Identity &identity) {
    attempt([&] {
        check(!password.isEmpty(), tr("Password cannot be empty"));
        check(password == repeated, tr("Passwords do not match"));
        check(!QFile::exists(path),
              tr("Choose a new filename; existing vaults are never overwritten"));
        Password secret{password.toUtf8()};
        password.fill(QChar(0));
        repeated.fill(QChar(0));
        // The folder may not exist yet (a sandbox without Documents): made before the file, here
        // and not in lockVaultFile, which unlocking uses too and which must not make folders.
        QDir().mkpath(QFileInfo(path).absolutePath());
        // The new file reserved first: until then the open vault stays open.
        auto reserved = lockVaultFile(path);
        if (unlocked())
            lock();
        vaultLock_ = std::move(reserved);
        try {
            vault_.create(path, secret.bytes); // leaves whatever was at path alone
        } catch (...) {
            vaultLock_.reset();
            throw;
        }
        try {
            vault_.addIdentity(identity);
        } catch (...) {
            vault_.lock();
            QFile::remove(path); // made just above, without its identity
            vaultLock_.reset();
            throw;
        }
        vaultPath_ = path;
        mailPath_.clear();
        mailKey_.clear();
        rememberVault(path);
        activity_ = tr("Vault created with %1. Create a mailbox to start.").arg(identity.label);
    });
    return error_.isEmpty();
}
void Session::openVault() {
    attempt([&] {
        check(!unlocked(), tr("Lock the current vault first"));
        auto p = QFileDialog::getOpenFileName(nullptr, tr("Open vault"), documentsPath(),
                                              tr("Bitmessage vault (*.bmvault)"));
        if (p.isEmpty())
            return;
        auto pass = password(tr("Unlock vault"));
        acquireVault(p);
        try {
            vault_.unlock(p, pass.bytes);
            vaultPath_ = p;
            mailPath_.clear();
            mailKey_.clear();
            rememberVault(p);
            activity_ = tr("Vault unlocked. Open a mailbox to inspect cached objects.");
        } catch (...) {
            vaultLock_.reset();
            throw;
        }
    });
}
void Session::unlockVault() {
    if (vaultPath_.isEmpty()) {
        openVault();
        return;
    }
    attempt([&] {
        if (unlocked())
            return;
        auto pass = password(tr("Unlock vault"));
        acquireVault(vaultPath_);
        try {
            vault_.unlock(vaultPath_, pass.bytes);
            rememberVault(vaultPath_);
        } catch (...) {
            vaultLock_.reset();
            throw;
        }
        if (!mailPath_.isEmpty())
            openMailboxPath(mailPath_);
    });
}
void Session::askForVault(const QString &path) {
    if (unlocked()) {
        if (path == vaultPath_)
            return; // it is the open one
        lock();
    }
    pendingVaultPath_ = path;
    emit vaultPasswordRequired(path);
}
void Session::beginVaultOpen() {
    attempt([&] {
        // Locking, if there is a vault to lock, is after the file is chosen: Cancel keeps it.
        auto p = QFileDialog::getOpenFileName(nullptr, tr("Open vault"), documentsPath(),
                                              tr("Bitmessage vault (*.bmvault)"));
        if (!p.isEmpty())
            askForVault(p);
    });
}
void Session::beginVaultOpenAt(QString path) {
    attempt([&] { askForVault(path); });
}
void Session::beginVaultUnlock() {
    if (vaultPath_.isEmpty()) {
        beginVaultOpen();
        return;
    }
    attempt([&] {
        check(!unlocked(), tr("Vault is already unlocked"));
        pendingVaultPath_ = vaultPath_;
        emit vaultPasswordRequired(vaultPath_);
    });
}
void Session::submitVaultPassword(QString passphrase) {
    attempt([&] {
        check(!pendingVaultPath_.isEmpty(), tr("Choose a vault first"));
        check(!passphrase.isEmpty(), tr("Password cannot be empty"));
        const auto path = pendingVaultPath_;
        Password secret{passphrase.toUtf8()};
        auto &bytes = secret.bytes;
        passphrase.fill(QChar(0));
        acquireVault(path);
        try {
            vault_.unlock(path, bytes);
            if (vaultPath_ != path) {
                mailPath_.clear();
                mailKey_.clear();
            }
            vaultPath_ = path;
            rememberVault(path);
            activity_ = tr("Vault unlocked. Open a mailbox to inspect cached objects.");
        } catch (...) {
            vaultLock_.reset();
            sodium_memzero(bytes.data(), bytes.size());
            throw;
        }
        sodium_memzero(bytes.data(), bytes.size());
        pendingVaultPath_.clear();
        emit vaultPasswordAccepted();
        if (!mailPath_.isEmpty())
            openMailboxPath(mailPath_);
        emit changed();
    });
}
void Session::createMailbox() {
    emit aboutToCloseMailbox();
    attempt([&] {
        check(unlocked(), tr("Unlock a vault first"));

        auto p = chooseSave(tr("Create mailbox"), tr("Bitmessage mailbox (*.bmmail)"), ".bmmail",
                            suggestedMailboxPath(vaultPath_, ".bmmail"));
        if (p.isEmpty())
            return;
        check(!QFile::exists(p),
              tr("Choose a new filename; existing mailbox documents are never overwritten"));
        client_->delivery().stop();
        client_->groups().forget();
        mailbox_.close();
        clearMessages();
        mailLock_.reset();
        mailLock_ = std::make_unique<QLockFile>(p + ".lock");
        check(mailLock_->tryLock(), tr("Mailbox is in use"));
        try {
            auto id = vault_.addMailboxKey();
            try {
                mailbox_.create(p, id, vault_.mailboxKey(id));
            } catch (const std::exception &e) {
                // SQLite needs file locks; some drives (a network share, a VM's shared folder)
                // do not give them.
                if (QByteArray(e.what()).contains("locked"))
                    throw std::runtime_error(
                        tr("This location does not support the file locking a mailbox needs. "
                           "Choose a folder on a local drive.")
                            .toStdString());
                throw;
            }
            mailbox_.setSetting(kSentRecipientsSetting, "1"); // nothing was sent yet to add
            mailbox_.setSetting(kInboxSendersSetting, "1");   // nor received
            mailbox_.setSetting(kPendingSubscriptionsSetting, "1"); // nobody dealt with yet
            // A new mailbox starts with the built-in subscriptions and contacts, not at its next
            // opening.
            try {
                seedSubscriptions();
            } catch (...) {
                // Not added is no reason to refuse the mailbox.
            }
            try {
                seedContacts();
            } catch (...) {
                // Nor is this.
            }
            mailPath_ = p;
            mailKey_ = id;
            rememberMailbox(p);
            bindMailboxToCache();
            nicks_->mailboxOpened();
            considerPyBitmessageOffer();
            refresh();
        } catch (...) {
            mailLock_.reset();
            throw;
        }
    });
}
void Session::bindMailboxToCache() {
    client_->bindMailboxToCache();
}
void Session::openMailboxPath(const QString &p) {
    client_->delivery().stop();
    client_->groups().forget();
    check(unlocked(), tr("Unlock a vault first"));
    mailbox_.close();
    clearMessages();
    mailLock_.reset();
    mailLock_ = std::make_unique<QLockFile>(p + ".lock");
    check(mailLock_->tryLock(), tr("Mailbox is open in another instance"));
    for (const auto &id : vault_.mailboxIds()) {
        try {
            mailbox_.open(p, vault_.mailboxKey(id));
            check(mailbox_.keyId() == id, tr("Mailbox key identifier mismatch"));
            bindMailboxToCache();
            try {
                seedSubscriptions();
            } catch (...) {
                // A default subscription not added is no reason to refuse the mailbox.
            }
            // The built-in contacts first, so a letter once sent to one does not name it.
            try {
                seedContacts();
            } catch (...) {
                // Nor is a built-in contact not added; the next opening tries again.
            }
            try {
                addSentRecipients();
            } catch (...) {
                // Nor are the people written to; the next opening tries again.
            }
            try {
                addInboxSenders();
            } catch (...) {
                // Nor are the people who wrote; the next opening tries again.
            }
            // After the two above, which fill the address book that this one reads too.
            try {
                watchKnownPeopleOnce();
            } catch (...) {
                // Nor are the people dealt with; the next opening tries again.
            }
            // ynotbit opens on the first built-in subscription: the digest.
            if (const auto defaults = updates::defaultSubscriptions(); !defaults.isEmpty())
                welcomeSource_ = defaults.first().address;
            mailPath_ = p;
            mailKey_ = id;
            rememberMailbox(p);
            nicks_->mailboxOpened();
            considerPyBitmessageOffer();
            refresh();
            return;
        } catch (...) {
            mailbox_.close();
        }
    }
    mailLock_.reset();
    throw std::runtime_error(
        tr("This vault cannot open that mailbox, or the mailbox is damaged").toStdString());
}
void Session::openMailbox() {
    emit aboutToCloseMailbox();
    attempt([&] {
        check(unlocked(), tr("Unlock a vault first"));
        auto p = QFileDialog::getOpenFileName(nullptr, tr("Open mailbox"), documentsPath(),
                                              tr("Bitmessage mailbox (*.bmmail)"));
        if (!p.isEmpty())
            openMailboxPath(p);
    });
}
void Session::openMailboxAt(QString path) {
    emit aboutToCloseMailbox();
    attempt([&] { openMailboxPath(path); });
}
void Session::lock() {
    emit aboutToCloseMailbox();
    client_->delivery().stop();
    client_->groups().forget();
    groupReqNotified_.clear();
    seenGroupSeq_ = 0;
    QSettings recent(root_ + "/desktop.ini", QSettings::IniFormat);
    recent.setValue("vault", vaultPath_);
    recent.setValue("mailbox", mailPath_);
    recent.setValue("recentVaults", recentVaultPaths_);
    recent.setValue("recentMailboxes", recentMailboxPaths_);
    mailbox_.close();
    clearMessages();
    vault_.lock();
    mailLock_.reset();
    vaultLock_.reset();
    activity_ = tr("Vault locked. Objects remain cached for later inspection.");
    emit locked();
    emit changed();
}
bool Session::addIdentity(const Identity &identity) {
    attempt([&] {
        check(unlocked(), tr("Unlock a vault first"));
        vault_.addIdentity(identity);
        if (mailboxOpen())
            mailbox_.advance(0);
        activity_ = tr("Identity created. Retained objects will be inspected again.");
    });
    return error_.isEmpty();
}
bool Session::joinChannel(QString phrase, const QString &name, const QString &expected) {
    attempt([&] {
        check(unlocked(), tr("Unlock a vault first"));
        vault_.addChannel(phrase, name, expected);
        if (mailboxOpen())
            mailbox_.advance(0);
        activity_ = tr("Chan joined. The address appears in Identities.");
    });
    phrase.fill(QChar(0));
    return error_.isEmpty();
}
void Session::importIdentities() {
    attempt([&] {
        check(unlocked(), tr("Unlock a vault first"));
        auto p =
            QFileDialog::getOpenFileName(nullptr, tr("Import notbit / PyBitmessage identities"),
                                         documentsPath(), tr("Key files (*.dat);;All files (*)"));
        if (p.isEmpty())
            return;
        vault_.importKeys(p);
        if (mailboxOpen())
            mailbox_.advance(0);
        activity_ =
            tr("Identities imported into the encrypted vault. The source file was preserved.");
    });
}
void Session::setImporting(bool on) {
    if (importing_ == on)
        return;
    importing_ = on;
    if (on)
        return;
    // What the import stored is shown, and the counts on the icons are worked out again.
    refresh();
    unreadAt_.reset();
    emit changed();
}
void Session::changePassword() {
    attempt([&] {
        check(unlocked(), tr("Unlock a vault first"));
        auto pass = password(tr("Change vault password"), true);
        vault_.changePassword(pass.bytes);
    });
}
void Session::backup() {
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        auto dir =
            QFileDialog::getExistingDirectory(nullptr, tr("Choose backup folder"), documentsPath());
        if (dir.isEmpty())
            return;
        auto base =
            dir + "/bitmessage-" + QDateTime::currentDateTimeUtc().toString("yyyyMMdd-hhmmss");
        mailbox_.backup(base + ".bmmail", vault_.mailboxKey(mailKey_));
        check(QFile::copy(vaultPath_, base + ".bmvault"),
              tr("Mailbox backed up, but vault copy failed"));
        activity_ = tr("Mailbox and vault backup saved to %1").arg(dir);
    });
}
void Session::saveDraft(QString recipient, QString subject, QString body) {
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        check(body.toUtf8().size() <= kMaxDraftBytes, tr("Draft is too large"));
        mailbox_.saveDraft({}, {}, recipient, subject, body);
        refresh();
        activity_ = tr("Draft saved in the encrypted mailbox. It has not been sent.");
    });
}
void Session::rescan() {
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        mailbox_.advance(0);
    });
}
void Session::refresh() {
    checkArrivals();
    if (!mailboxOpen()) {
        clearMessages();
        return;
    }
    if (displayedRevision_ == mailbox_.messageRevision())
        return;
    displayedRevision_ = mailbox_.messageRevision();
    emit messagesChanged();
    if (messageModel_)
        messageModel_->reload();
}
QVariantList Session::channels() const {
    QMap<QString, QString> labels;
    if (mailboxOpen())
        for (const auto &address : mailbox_.channelAddresses())
            labels[address] = address;
    if (unlocked())
        for (const auto &i : vault_.identities())
            if (i.chan)
                labels[i.address] = i.label.isEmpty() ? i.address : i.label;
    QVariantList result;
    for (auto i = labels.cbegin(); i != labels.cend(); ++i)
        result << QVariantMap{{"address", i.key()}, {"label", i.value()}};
    return result;
}
// One row of the letter list.
static QVariantMap listRow(const Mailbox &mailbox, const Message &m,
                           const QHash<QString, QString> &names,
                           const QHash<QString, NickInfo> &nicks) {
    OutboxItem out;
    if (m.folder == "Outbox" || m.folder == "Sent") {
        try {
            out = mailbox.outgoing(m.hash);
        } catch (...) {
        }
    }
    const auto local = [&](const QString &address) {
        return names.value(address) == address ? QString() : names.value(address);
    };
    const auto from = shownName(m.from, local(m.from), nicks.value(m.from)),
               to = shownName(m.to, local(m.to), nicks.value(m.to));
    return QVariantMap{
        {"hash", m.hash},
        {"from", m.from},
        {"to", m.to},
        {"fromName", from.local},
        {"toName", to.local},
        {"fromNick", from.nick},
        {"fromNickColor", from.color},
        {"toNick", to.nick},
        {"toNickColor", to.color},
        {"subject", m.subject},
        {"preview", m.body},
        {"folder", m.folder},
        {"state", out.state},
        {"deliveryError", out.error},
        {"unread", mailbox.unread(m.hash)},
        {"starred", mailbox.starred(m.hash)},
        {"kind", out.kind.isEmpty() ? mailbox.setting("draftkind:" + m.hash, "direct") : out.kind},
        {"received", formatDateTime(QDateTime::fromSecsSinceEpoch(m.received))},
        {"storedAt", m.received}};
}
QVariantList Session::messagePage(const QString &folder, const QString &search, int offset,
                                  int limit, const QString &recipient, bool unreadOnly,
                                  bool anonymousOnly) const {
    QVariantList result;
    if (!mailboxOpen())
        return result;
    const auto names = this->names();
    const auto nicks = nicks_->nicknames();
    for (const auto &m : mailbox_.messageSummaries(folder, search, offset, limit, recipient,
                                                   unreadOnly, anonymousOnly))
        result << listRow(mailbox_, m, names, nicks);
    return result;
}
QVariantList Session::starredPage(int offset, int limit) const {
    QVariantList result;
    if (!mailboxOpen())
        return result;
    const auto names = this->names();
    const auto nicks = nicks_->nicknames();
    for (const auto &m : mailbox_.starredSummaries(offset, limit))
        result << listRow(mailbox_, m, names, nicks);
    return result;
}
QString Session::mailboxSetting(const QString &name, const QString &fallback) const {
    return mailboxOpen() ? mailbox_.setting(name, fallback) : fallback;
}
void Session::setMailboxSetting(const QString &name, const QString &value) {
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        mailbox_.setSetting(name, value);
    });
}
void Session::setStarred(QString hash, bool starred) {
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        mailbox_.setStarred(hash, starred);
        refresh();
    });
}
QHash<QString, QVariantMap> Session::messageRows(const QStringList &hashes) const {
    QHash<QString, QVariantMap> result;
    if (!mailboxOpen())
        return result;
    const auto names = this->names();
    const auto nicks = nicks_->nicknames();
    for (const auto &m : mailbox_.messageSummaries(hashes))
        result.insert(m.hash, listRow(mailbox_, m, names, nicks));
    return result;
}
QVariantMap Session::message(QString id) const {
    if (!mailboxOpen())
        return {};
    const auto m = mailbox_.message(id);
    OutboxItem out;
    try {
        out = mailbox_.outgoing(id);
    } catch (...) {
    }
    return {
        {"hash", m.hash},
        {"from", m.from},
        {"to", m.to},
        {"subject", m.subject},
        {"body", m.body},
        {"preview", m.body.left(240)},
        {"storedAt", m.received},
        {"folder", m.folder},
        {"state", out.state},
        {"deliveryError", out.error},
        {"unread", mailbox_.unread(m.hash)},
        {"starred", mailbox_.starred(m.hash)},
        {"kind", out.kind.isEmpty() ? mailbox_.setting("draftkind:" + m.hash, "direct") : out.kind},
        {"received", formatDateTime(QDateTime::fromSecsSinceEpoch(m.received))}};
}
void Session::checkArrivals() {
    if (!mailboxOpen()) {
        arrivalsPrimed_ = false;
        refusedLine_.clear(); // another mailbox has its own refusals
        return;
    }
    // Also before the first look: what came in while the app was closed is read when the mailbox
    // opens, and its writers are people too.
    addArrivedPeople();
    const quint64 letters = mailbox_.incomingLetterCount();
    const quint64 chats = mailbox_.incomingChatCount();
    // The first look at a freshly opened mailbox is the starting point: what an
    // existing mailbox already holds is not an arrival.
    if (!arrivalsPrimed_) {
        arrivalsPrimed_ = true;
        seenLetters_ = letters;
        seenChats_ = chats;
        return;
    }
    const bool letter = letters > seenLetters_;
    const bool chat = chats > seenChats_;
    seenLetters_ = letters;
    seenChats_ = chats;
    if (letter)
        emit incomingLetter();
    if (chat)
        emit incomingChat();
}
void Session::clearMessages() {
    displayedRevision_.reset();
    unreadAt_.reset(); // another mailbox, or none, has its own count
    if (messageModel_)
        messageModel_->reload();
    emit messagesChanged();
}
void Session::tick() {
    if (busy_)
        return;
    try {
        pollNode();
        // The node rewrites status.json every second; offline, its last values stand.
        const auto read =
            bmc::NodeStatus::fromFile(bmc::path(bridge::toStd(root_ + "/status.json")));
        if (read) {
            lastNodeStatus_ = read;
            objectCount_ = read->objects;
            objectBytes_ = read->objectBytes;
            incoming_ = read->establishedIncoming;
            if (read->peers == 0 && read->knownAddresses > 0) {
                if (noPeersSince_ == 0)
                    noPeersSince_ = bmc::now();
            } else {
                noPeersSince_ = 0;
            }
            // The node listens elsewhere while another program holds its port,
            // and moves back when the port frees: the router mapping follows.
            if (read->listenPort > 0 && read->listenPort != listenPort_) {
                listenPort_ = quint16(read->listenPort);
                updatePortMapping();
            }
        }
        // A node that runs but does no good (its status stopped, or no peer for too long) is
        // started again; a node that has exited is restarted by pollNode().
        if (!offline_ && node_->running()) {
            using Verdict = bmc::NodeWatch::Verdict;
            const auto now = bmc::now();
            const auto verdict = nodeWatch_.judge(now, lastNodeStatus_ ? lastNodeStatus_->time : 0,
                                                  lastNodeStatus_ ? lastNodeStatus_->peers : 0);
            if (verdict != Verdict::Fine) {
                // For logs, not for the window: not translated.
                watchdogNote_ =
                    verdict == Verdict::Hung
                        ? QString("its status stopped for %1 s").arg(nodeWatch_.hungAfter)
                        : QString("no peer for %1 minutes").arg(nodeWatch_.lonelyAfter / 60);
                ++watchdogRestarts_;
                restartNode();
            }
        }
        if (mailboxOpen() && !importing_) {
            const auto now = bmc::now();
            const bool online = !offline_ && node_->running();
            const bool caughtUp = nodeCaughtUp();
            const auto report = client_->step(now, online, caughtUp);
            unreadAt_.reset(); // group unreads may change inside step()
            if (report.open) {
                refresh();
                activity_ = report.upToDate ? tr("Mailbox up to date with retained objects")
                                            : tr("Inspecting cached objects · checkpoint %1")
                                                  .arg(qint64(report.checkpoint));
            }
            if (report.working)
                activity_ = tr("Preparing outgoing proof of work · locking pauses preparation");
            if (report.pruned)
                activity_ =
                    tr("Retention cleanup removed older objects · Some older letters may no "
                       "longer be recoverable");
            reportRefusedChats(); // last: it is on screen for a minute, over the lines above
            flushPendingGroupNames();
            checkGroupEvents();
            processPendingMiniAppUpdates();
            processDueFeedRepublishes();
            nicks_->tick();
        }
    } catch (const std::exception &e) {
        error_ = errorText(e);
    }
    emit changed();
}
QString Session::chatState(QString id) const {
    if (!mailboxOpen() || id.isEmpty())
        return {};
    try {
        return bridge::fromStd(client_->chatState(bridge::toStd(id)));
    } catch (const std::exception &) {
        return {};
    }
}
bool Session::sendChat(QString from, QString peer, QString body, QString *id) {
    bool queued = false;
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        const auto queuedId = client_->sendChat(bridge::toStd(from), bridge::toStd(peer),
                                                bridge::toStd(body), bmc::now());
        if (id)
            *id = bridge::fromStd(queuedId);
        refresh();
        queued = true;
    });
    return queued;
}
QVariantList Session::chatMessages(QString local, QString peer, int limit, bool *more) const {
    QVariantList result;
    if (more)
        *more = false;
    if (!mailboxOpen() || local.isEmpty() || peer.isEmpty())
        return result;
    for (const auto &message : mailbox_.chatMessages(local, peer, limit, more)) {
        // A bot's reply ends with a line for programs: the pane shows what a person reads, and
        // keeps the line as "json" for the button that copies it.
        const auto shown = shownChat(message.body, message.outgoing);
        QVariantMap item{{"id", message.id},
                         {"body", shown.body},
                         {"outgoing", message.outgoing},
                         {"seqno", message.seqno},
                         {"received", message.received},
                         {"expires", message.expires},
                         {"state", message.state}};
        if (!shown.json.isEmpty() && !shown.hideJsonButton)
            item["json"] = shown.json;
        if (const auto miniApp = miniAppBubbleData(message.id); !miniApp.isEmpty())
            item["miniapp"] = miniApp;
        result << item;
    }
    return result;
}
// Not through attempt(): this runs from the window's refresh, and attempt() would
// refresh it again.
int Session::markChatRead(QString local, QString peer) {
    if (!mailboxOpen() || local.isEmpty() || peer.isEmpty())
        return 0;
    try {
        int changed = mailbox_.markChatRead(local, peer);
        changed += bmc::MiniAppStore(*mailboxCore_)
                       .clearChatUnread(bridge::toStd(local), bridge::toStd(peer));
        if (changed > 0)
            unreadAt_.reset();
        return changed;
    } catch (const std::exception &) {
        return 0;
    }
}
QVariantList Session::unreadChats(int limit) const {
    QVariantList result;
    if (!mailboxOpen())
        return result;
    try {
        for (const auto &message : client_->unreadChats(limit))
            result << QVariantMap{{"id", bridge::fromStd(message.id)},
                                  {"local", bridge::fromStd(message.localAddress)},
                                  {"peer", bridge::fromStd(message.peerAddress)},
                                  {"body", bridge::fromStd(message.body)},
                                  // qint64, explicitly: QVariant's six integer constructors leave
                                  // the core's int64_t ambiguous where it is `long` (Linux), while
                                  // it is `long long` (macOS) and exact there.
                                  {"seqno", qint64(message.seqno)},
                                  {"received", qint64(message.received)}};
    } catch (const std::exception &) {
        result.clear();
    }
    return result;
}
// Not through attempt(), like markChatRead: a service calls it between polls.
bool Session::markChatMessageRead(QString id) {
    if (!mailboxOpen() || id.isEmpty())
        return false;
    try {
        return client_->markChatMessageRead(bridge::toStd(id));
    } catch (const std::exception &) {
        return false;
    }
}
// The chats of this vault's identities, the one with the newest message first. A chat is
// between one identity and a peer: one peer under two identities is two chats. Each has
// the peer's name, the identity's, its newest message and how many are unread.
QVariantList Session::chatConversations() const {
    QVariantList result;
    if (!mailboxOpen())
        return result;
    QSet<QString> mine;
    for (const auto &identity : vault_.identities())
        if (!identity.chan)
            mine.insert(identity.address);
    const auto labels = names();
    const auto nicks = nicks_->nicknames();
    for (const auto &summary : mailbox_.chatSummaries()) {
        if (!mine.contains(summary.local))
            continue;
        // What the user calls the peer and what it calls itself, in one line.
        const auto shown = shownName(summary.peer, labels.value(summary.peer, summary.peer),
                                     nicks.value(summary.peer));
        const int appUnread =
            bmc::MiniAppStore(*mailboxCore_)
                .unreadCount(bridge::toStd(summary.local), bridge::toStd(summary.peer));
        result << QVariantMap{{"key", chatKey(summary.local, summary.peer)},
                              {"address", summary.peer},
                              {"label", shown.empty() ? summary.peer : shown.plain()},
                              {"local", summary.local},
                              {"localLabel", labels.value(summary.local, summary.local)},
                              {"body", shownChat(summary.body, summary.outgoing).body},
                              {"received", summary.received},
                              {"outgoing", summary.outgoing},
                              {"state", summary.state},
                              {"unread", summary.unread + appUnread}};
    }
    return result;
}
QString Session::saveLetter(QString id, QString from, QString to, QString subject, QString body,
                            QString kind) {
    QString result;
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        result = mailbox_.saveDraft(id, from, to.trimmed(), subject, body);
        mailbox_.setSetting("draftkind:" + result, kind == "broadcast" ? "broadcast" : "direct");
        refresh();
    });
    return result;
}
bool Session::sendLetter(QString id) {
    bool sent = false;
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        const auto m = mailbox_.message(id);
        // The one rule with UI wording of its own: the client's refusal is a bare backstop.
        const int size = letterTextBytes(m.subject, m.body);
        check(size <= kMaxLetterText,
              tr("This letter is %1; Bitmessage carries at most %2. Shorten it, or trim the quote.")
                  .arg(QLocale().formattedDataSize(size, 0, QLocale::DataSizeTraditionalFormat),
                       QLocale().formattedDataSize(kMaxLetterText, 0,
                                                   QLocale::DataSizeTraditionalFormat)));
        client_->sendLetter(bridge::toStd(id), bmc::now());
        refresh();
        sent = true;
        activity_ = tr("Letter queued. Follow its progress in Outbox.");
    });
    return sent;
}
void Session::retryLetter(QString id) {
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        client_->delivery().retry(mailbox_.core(), bridge::toStd(id));
        refresh();
    });
}
void Session::cancelLetter(QString id) {
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        client_->delivery().cancel(mailbox_.core(), bridge::toStd(id));
        refresh();
    });
}
void Session::moveLetter(QString id, QString folder) {
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        mailbox_.moveMessage(id, folder);
        refresh();
    });
}
void Session::restoreLetter(QString id) {
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        mailbox_.restoreMessage(id);
        refresh();
    });
}
void Session::deleteLetter(QString id) {
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        if (QMessageBox::question(
                nullptr, tr("Delete letter permanently?"),
                tr("This removes the letter from this mailbox. Backups are unchanged.")) !=
            QMessageBox::Yes)
            return;
        mailbox_.deleteMessage(id);
        refresh();
    });
}
void Session::readLetter(QString id) {
    attempt([&] {
        if (mailboxOpen()) {
            // Catch up first only if another operation changed the mailbox. Marking
            // one row read must not reload all message bodies from SQLCipher.
            refresh();
            mailbox_.markRead(id);
            displayedRevision_ = mailbox_.messageRevision();
            messageModel_->markRead(id);
            emit messageRead(id);
        }
    });
}
UnreadCounts Session::unreadCounts() const {
    if (!mailboxOpen())
        return {};
    try {
        const std::pair<quint64, qint64> stamp{mailbox_.messageRevision(), mailbox_.dataVersion()};
        if (unreadAt_ != stamp) {
            const auto letters = mailbox_.unreadByFolder();
            unreadCounts_ = {letters.value("Inbox"), letters.value("Channels"),
                             letters.value("Broadcasts"),
                             mailbox_.chatUnread() + groupUnreadTotal() + miniAppUnreadTotal()};
            unreadAt_ = stamp;
        }
    } catch (const std::exception &) {
        // the last counts stand
    }
    return unreadCounts_;
}
int Session::unreadTotal() const {
    return unreadCounts().total();
}
int Session::markLettersRead(QStringList ids) {
    int changed = 0;
    attempt([&] {
        if (!mailboxOpen())
            return;
        changed = mailbox_.markRead(ids);
        refresh(); // the revision moved: the list and the channel rail follow
    });
    return changed;
}
int Session::markBroadcastsRead(QString address) {
    int changed = 0;
    attempt([&] {
        if (!mailboxOpen())
            return;
        changed = mailbox_.markAllRead("Broadcasts", address);
        refresh(); // the revision moved: the feed, the rail and the counts follow
    });
    return changed;
}
QVariantList Session::deliveryHistory(QString id) {
    QVariantList result;
    if (!mailboxOpen())
        return result;
    try {
        for (const auto &e : mailbox_.events(id))
            result << QVariantMap{
                {"time", formatDateTime(QDateTime::fromSecsSinceEpoch(e.timestamp), true)},
                {"timestamp", e.timestamp},
                {"state", e.state},
                {"detail", e.detail}};
    } catch (const std::exception &e) {
        error_ = errorText(e);
    }
    return result;
}
QVariantList Session::subscriptions() const {
    QVariantList result;
    if (mailboxOpen())
        for (const auto &s : mailbox_.subscriptions())
            result << QVariantMap{{"address", s.address}, {"label", s.label}};
    return result;
}
static std::function<QStringList()> &pyBitmessageSearch() {
    static std::function<QStringList()> search;
    return search;
}
QStringList Session::pyBitmessageFolders() const {
    if (const auto &search = pyBitmessageSearch(); search)
        return search();
    QStringList folders;
    for (const auto &folder : bmc::pybm::findFolders(bmc::pybm::Environment::current()))
        folders << bridge::fromStd(folder);
    return folders;
}
void Session::setPyBitmessageFoldersForTesting(std::function<QStringList()> search) {
    pyBitmessageSearch() = std::move(search);
}
bool Session::pyBitmessageImportSettled() const {
    return mailboxOpen() && !mailbox_.setting(kPyBitmessageSettledSetting).isEmpty();
}
void Session::settlePyBitmessageImport() {
    if (!mailboxOpen())
        return;
    try {
        mailbox_.setSetting(kPyBitmessageSettledSetting, "1");
    } catch (...) {
        // Not remembered is no harm: the mailbox is offered the import once more.
    }
}
// A mailbox that opens or is made without having dealt with PyBitmessage's data is to be offered
// the import, if that data is on this computer: the offer is the folder it is in.
void Session::considerPyBitmessageOffer() {
    pyBitmessageOffer_.clear();
    try {
        if (mailbox_.setting(kPyBitmessageSettledSetting).isEmpty())
            pyBitmessageOffer_ = pyBitmessageFolders().value(0);
    } catch (...) {
        // No offer is better than no mailbox.
    }
}
void Session::seedSubscriptions() {
    for (const auto &d : updates::defaultSubscriptions()) {
        const auto key = updates::kSeededSetting + d.address;
        if (!Wire::validAddress(d.address) || !mailbox_.setting(key).isEmpty())
            continue;
        bool known = false;
        for (const auto &s : mailbox_.subscriptions())
            known = known || s.address == d.address;
        if (!known)
            mailbox_.subscribe(d.address, tr(d.label));
        mailbox_.setSetting(key, "1");
    }
}
void Session::seedContacts() {
    Mailbox::Batch batch(mailbox_); // one commit
    for (const auto &d : updates::defaultContacts()) {
        const auto key = updates::kSeededContactSetting + d.address;
        // Not once more, nor for an address that cannot be a contact (one of the vault's own).
        if (!contactProblem(d.address).isEmpty() || !mailbox_.setting(key).isEmpty())
            continue;
        if (!isContact(d.address))
            mailbox_.saveContact(d.address, d.label.isEmpty() ? d.address : d.label);
        if (!d.nickname.isEmpty())
            mailbox_.setSetting(updates::kNicknameSetting + d.address, d.nickname);
        mailbox_.setSetting(key, "1");
    }
    batch.commit();
}
// What the two catch-up migrations leave out of the address book: those in it already, and the
// vault's own identities and chans.
static QSet<QString> addressesNotToAdd(const Mailbox &mailbox, const Vault &vault) {
    QSet<QString> known;
    for (const auto &c : mailbox.contacts())
        known << c.address;
    for (const auto &i : vault.identities())
        known << i.address;
    return known;
}
// Adds an address to the book, named from itself, unless it is known already or is no address;
// whether it was added.
static bool addToBook(Mailbox &mailbox, QSet<QString> &known, const QString &written) {
    const auto address = written.trimmed();
    if (known.contains(address) || !Wire::validAddress(address))
        return false;
    known << address;
    const auto name = addressTitle(address);
    mailbox.saveContact(address, name.isEmpty() ? address : name);
    return true;
}
void Session::addSentRecipients() {
    if (!mailbox_.setting(kSentRecipientsSetting).isEmpty())
        return;
    auto known = addressesNotToAdd(mailbox_, vault_);
    Mailbox::Batch batch(mailbox_); // one commit, however many are added
    // Sent, newest first, a page at a time: a long folder is not held whole.
    constexpr int kPage = 500;
    for (int offset = 0;; offset += kPage) {
        const auto page = mailbox_.messageSummaries("Sent", {}, offset, kPage);
        for (const auto &letter : page)
            addToBook(mailbox_, known, letter.to);
        if (page.size() < kPage)
            break;
    }
    mailbox_.setSetting(kSentRecipientsSetting, "1");
    batch.commit();
}
void Session::addInboxSenders() {
    if (!mailbox_.setting(kInboxSendersSetting).isEmpty())
        return;
    auto known = addressesNotToAdd(mailbox_, vault_);
    Mailbox::Batch batch(mailbox_); // one commit, however many are added
    for (const auto &sender : mailbox_.senders("Inbox"))
        addToBook(mailbox_, known, sender);
    mailbox_.setSetting(kInboxSendersSetting, "1");
    batch.commit();
}
void Session::watchKnownPeopleOnce() {
    if (!mailbox_.setting(kPendingSubscriptionsSetting).isEmpty())
        return;
    client_->watchKnownPeople();
    mailbox_.setSetting(kPendingSubscriptionsSetting, "1");
}
int Session::watchKnownPeople() {
    if (!mailboxOpen())
        return 0;
    try {
        return client_->watchKnownPeople();
    } catch (...) {
        return 0; // nothing was kept; the next run (the next import) tries again
    }
}
int Session::addToAddressBook(const QStringList &addresses) {
    if (!mailboxOpen())
        return 0;
    int added = 0;
    try {
        auto known = addressesNotToAdd(mailbox_, vault_);
        Mailbox::Batch batch(mailbox_); // one commit, however many are added
        for (const auto &address : addresses)
            added += addToBook(mailbox_, known, address);
        batch.commit();
    } catch (...) {
        return 0; // nothing was kept, and the people can be added by hand
    }
    return added;
}
int Session::addArrivedPeople() {
    if (!mailboxOpen())
        return 0;
    int added = 0;
    try {
        const auto senders = mailbox_.takeArrivalSenders();
        if (senders.isEmpty())
            return 0;
        auto known = addressesNotToAdd(mailbox_, vault_);
        Mailbox::Batch batch(mailbox_); // one commit, however many are added
        for (const auto &address : senders)
            if (mailbox_.setting(kRemovedContactSetting + address.trimmed()).isEmpty())
                added += addToBook(mailbox_, known, address);
        batch.commit();
    } catch (...) {
        return 0; // nothing was kept, and the people can be added by hand
    }
    if (added)
        messageModel()->reload(); // list rows carry correspondents' names
    return added;
}
int Session::reportRefusedChats() {
    if (!mailboxOpen())
        return 0;
    qint64 count = 0;
    try {
        const auto refused = mailboxCore_->takeChatRefusals();
        count = qint64(refused.list.size()) + refused.omitted;
        if (count > 0) {
            // The first is named; the core's reason is in English, as its other messages are.
            const auto &first = refused.list.front();
            const auto from = bridge::fromStd(first.sender);
            refusedLine_ = tr("A chat from %1 was not kept: %2")
                               .arg(names().value(from, from), bridge::fromStd(first.detail));
            if (count > 1)
                refusedLine_ = tr("%1 · %2 in all").arg(refusedLine_).arg(count);
            refusedUntil_ = bmc::now() + 60;
        }
    } catch (const std::exception &) {
        return 0; // a mailbox that cannot be read is said by the look that reads it
    }
    // The look of the timer writes its own line every time, so the refusal is put back on top
    // until it has been there long enough to be read.
    if (!refusedLine_.isEmpty() && bmc::now() < refusedUntil_)
        activity_ = refusedLine_;
    return int(count);
}
bool Session::askNickname(QString address) {
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        if (const auto problem = nicks_->lookupNicknames({address.trimmed()}); !problem.isEmpty())
            throw std::runtime_error(problem.toStdString());
        activity_ = tr("Asked the nickbot for a nickname. The answer takes a few minutes.");
    });
    return error_.isEmpty();
}
QVariantList Session::broadcastSources() const {
    QMap<QString, QVariantMap> sources;
    if (!mailboxOpen())
        return {};
    const auto names = this->names();
    const auto nicks = nicks_->nicknames();
    // What the other pages call an address, in one line: the name the vault, the address book or a
    // subscription gives it (names() has the order of those) and the nickname it goes by. A
    // subscription is not named as it was when it was made: the identity it follows may have been
    // renamed, or given a nickname, since.
    const auto called = [&](const QString &address) {
        const auto shown = shownName(address, names.value(address, address), nicks.value(address));
        return shown.empty() ? address : shown.plain();
    };
    for (const auto &address : mailbox_.channelAddresses("Broadcasts"))
        sources[address] = {{"address", address},
                            {"label", called(address)},
                            {"subscribed", false},
                            {"updates", false}};
    if (updateNotices())
        sources[updates::publisherAddress()] = {{"address", updates::publisherAddress()},
                                                {"label", tr("ynotbit updates")},
                                                {"subscribed", true},
                                                {"updates", true}};
    for (const auto &s : mailbox_.subscriptions())
        sources[s.address] = {{"address", s.address},
                              // The subscription's own name is the last of the names: one a post
                              // made plain has none, and takes the address book's, or else the
                              // address.
                              {"label", called(s.address)},
                              {"subscribed", true},
                              {"updates", s.address == updates::publisherAddress()}};
    // The newest poster first; those with no post (a subscription that has not posted yet) after
    // them, in order of name.
    const auto lastPosts = mailbox_.lastPosts();
    QVariantList result;
    for (auto v : sources) {
        v["lastPost"] = lastPosts.value(v["address"].toString());
        result << v;
    }
    std::stable_sort(result.begin(), result.end(), [](const QVariant &a, const QVariant &b) {
        const auto newer = a.toMap()["lastPost"].toLongLong(),
                   older = b.toMap()["lastPost"].toLongLong();
        if (newer != older)
            return newer > older;
        return a.toMap()["label"].toString().compare(b.toMap()["label"].toString(),
                                                     Qt::CaseInsensitive) < 0;
    });
    return result;
}
QString Session::availableUpdate() const {
    if (!mailboxOpen() || !updateNotices())
        return {};
    const auto latest = mailbox_.setting(updates::kLatestSetting);
    if (latest.isEmpty() || latest == mailbox_.setting(updates::kDismissedSetting) ||
        updates::compareVersions(latest, QCoreApplication::applicationVersion()) <= 0)
        return {};
    return latest;
}
void Session::dismissUpdate() {
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        mailbox_.setSetting(updates::kDismissedSetting, mailbox_.setting(updates::kLatestSetting));
    });
}
bool Session::updateNotices() const {
    return mailboxOpen() && !updates::publisherAddress().isEmpty() &&
           mailbox_.setting(updates::kNotifySetting) != "off";
}
void Session::setUpdateNotices(bool on) {
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        mailbox_.setSetting(updates::kNotifySetting, on ? "on" : "off");
    });
}
QVariantList Session::contacts() const {
    QVariantList result;
    if (!mailboxOpen())
        return result;
    const auto nicks = nicks_->nicknames(); // one read for all of them
    for (const auto &c : mailbox_.contacts()) {
        const auto info = nicks.value(c.address);
        result << QVariantMap{{"address", c.address},
                              {"label", c.label},
                              {"nickname", info.text},
                              {"nickColor", info.color},
                              {"nickBot", info.bot}};
    }
    return result;
}
QString Session::nickname(QString address) const {
    return mailboxOpen() ? mailbox_.setting(updates::kNicknameSetting + address.trimmed())
                         : QString();
}
void Session::setNickname(QString address, QString nickname) {
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        address = address.trimmed();
        check(Wire::validAddress(address), tr("That is not a valid Bitmessage address"));
        mailbox_.setSetting(updates::kNicknameSetting + address, nickname.trimmed());
    });
}
QString Session::contactProblem(QString address) const {
    address = address.trimmed();
    if (!mailboxOpen())
        return tr("Open a mailbox first");
    if (address.isEmpty())
        return tr("Enter a BM- address");
    if (!Wire::validAddress(address))
        return tr("That is not a valid Bitmessage address");
    for (const auto &i : vault_.identities())
        if (i.address == address)
            return i.chan ? tr("That is one of your chans")
                          : tr("That is one of your own identities");
    return {};
}
bool Session::addContact(QString address, QString label) {
    attempt([&] {
        address = address.trimmed();
        const auto problem = contactProblem(address);
        if (!problem.isEmpty())
            throw std::runtime_error(problem.toStdString());
        label = label.trimmed();
        mailbox_.saveContact(address, label.isEmpty() ? address : label);
        mailbox_.setSetting(kRemovedContactSetting + address, {}); // wanted again
        client_->watchPerson(bridge::toStd(address)); // a person the user deals with
        messageModel()->reload(); // list rows carry correspondents' names
        activity_ = tr("Contact saved.");
    });
    return error_.isEmpty();
}
void Session::removeContact(QString address) {
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        mailbox_.removeContact(address);
        mailbox_.setSetting(kRemovedContactSetting + address.trimmed(), "1");
        messageModel()->reload();
    });
}
bool Session::isContact(QString address) const {
    if (mailboxOpen())
        for (const auto &c : mailbox_.contacts())
            if (c.address == address)
                return true;
    return false;
}
QHash<QString, QString> Session::names() const {
    // Lowest precedence first, so later inserts win.
    QHash<QString, QString> result;
    if (!updates::publisherAddress().isEmpty())
        result[updates::publisherAddress()] = tr("ynotbit updates");
    if (mailboxOpen()) {
        for (const auto &s : mailbox_.subscriptions())
            if (!s.label.trimmed().isEmpty())
                result[s.address] = s.label.trimmed();
        for (const auto &c : mailbox_.contacts())
            result[c.address] = c.label;
    }
    if (unlocked())
        for (const auto &i : vault_.identities())
            if (!i.label.isEmpty())
                result[i.address] = i.label;
    return result;
}
QString Session::nameFor(QString address) const {
    const auto name = names().value(address);
    return name == address ? QString() : name;
}
void Session::subscribe(QString address, QString label, QString nickname, QString nickbot) {
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        address = address.trimmed();
        check(Wire::validAddress(address), tr("Invalid Bitmessage address"));
        mailbox_.subscribe(address, label.trimmed());
        // The address is listed now, so the book may keep the nickname that a nickbot said for it.
        if (!nickname.isEmpty())
            nicks_->adopt(address, nickname, nickbot);
        messageModel()->reload(); // a subscription's label names its letters
        activity_ = tr("Subscription saved. Retained broadcasts will be inspected.");
    });
}
void Session::unsubscribe(QString address) {
    attempt([&] {
        check(mailboxOpen(), tr("Open a mailbox first"));
        mailbox_.unsubscribe(address);
        messageModel()->reload();
    });
}
void Session::renameIdentity(QString address) {
    attempt([&] {
        check(unlocked(), tr("Unlock a vault first"));
        // The prompt starts from the name there is.
        QString current;
        for (const auto &identity : vault_.identities())
            if (identity.address == address)
                current = identity.label;
        bool ok = false;
        auto label = QInputDialog::getText(nullptr, tr("Rename identity"), tr("Label"),
                                           QLineEdit::Normal, current, &ok);
        if (ok)
            vault_.renameIdentity(address, label);
    });
}
void Session::relabelIdentity(QString address, QString label) {
    attempt([&] {
        check(unlocked(), tr("Unlock a vault first"));
        vault_.renameIdentity(address, label.trimmed());
    });
}
QString Session::createRandomIdentity(QString label) {
    QString address;
    attempt([&] {
        check(unlocked(), tr("Unlock a vault first"));
        address = vault_.addIdentity(label.trimmed());
        if (mailboxOpen())
            mailbox_.advance(0);
        activity_ = tr("Identity created. Retained objects will be inspected again.");
    });
    return address;
}
QStringList Session::importIdentitiesFrom(QString path) {
    QStringList added;
    attempt([&] {
        check(unlocked(), tr("Unlock a vault first"));
        QSet<QString> before;
        for (const auto &identity : vault_.identities())
            before.insert(identity.address);
        vault_.importKeys(path);
        for (const auto &identity : vault_.identities())
            if (!before.contains(identity.address))
                added << identity.address;
        if (mailboxOpen() && !added.isEmpty())
            mailbox_.advance(0);
        activity_ =
            tr("Identities imported into the encrypted vault. The source file was preserved.");
    });
    return added;
}
void Session::copyAddress(QString address) {
    QApplication::clipboard()->setText(address);
}
void Session::setDefaultIdentity(QString address) {
    attempt([&] {
        check(unlocked(), tr("Unlock a vault first"));
        vault_.setDefaultIdentity(address);
    });
}
void Session::deleteIdentity(QString address) {
    attempt([&] {
        check(unlocked(), tr("Unlock a vault first"));
        const auto owned = ownedOpenGroups(address);
        QString prompt =
            tr("This permanently removes the private key for this address. Mail already sent "
               "or received stays in your mailbox, but you will no longer be able to send as "
               "this address or read anything newly sent to it.");
        if (!owned.isEmpty())
            prompt = tr("This identity owns open groups: %1. Deleting it permanently loses "
                        "owner control of those groups.\n\n")
                         .arg(owned.join(", ")) +
                     prompt;
        if (QMessageBox::question(nullptr, tr("Delete identity permanently?"), prompt) !=
            QMessageBox::Yes)
            return;
        vault_.deleteIdentity(address);
        client_->groups().forget();
    });
}
void Session::closeMailbox() {
    emit aboutToCloseMailbox();
    client_->delivery().stop();
    client_->groups().forget();
    groupReqNotified_.clear();
    seenGroupSeq_ = 0;
    mailbox_.close();
    mailLock_.reset();
    clearMessages();
    mailPath_.clear();
    mailKey_.clear();
    emit changed();
}
QStringList Session::nodeArguments() const {
    QStringList args;
    for (const auto &argument : nodeConfig().nodeArguments())
        args << QString::fromStdString(argument);
    return args;
}
// What the node said, and when it went: what the three QProcess signals used to do here.
void Session::pollNode() {
    const auto line = QString::fromStdString(node_->standardError()).trimmed();
    if (!line.isEmpty() && line != lastStderrLine_) {
        lastStderrLine_ = line;
        nodeError_ = line;
        error_ = tr("Node: %1").arg(QString::fromStdString(node_->standardErrorChunk()));
        emit changed();
    }
    if (!node_->poll())
        return; // still running, or no exit since the last look
    if (nodeError_.isEmpty() && (node_->exitCode() || node_->crashed()))
        nodeError_ = node_->crashed() ? tr("crashed") : tr("exit code %1").arg(node_->exitCode());
    // What stopped it (a busy port, a locked store) may clear by itself.
    QTimer::singleShot(30000, this, [this] {
        if (!offline_ && !node_->running())
            startNode();
    });
    emit changed();
}
void Session::startNode() {
    node_->setConfig(nodeConfig()); // what the settings, and Tor, say now
    updatePortMapping();
    // Until the first look for Tor ends, nothing may go out directly; torChanged() starts the node.
    if (offline_ || (detectTor() && !tor_->known()))
        return;
    nodeWatch_.restarted(bmc::now());
    QFile::remove(root_ + "/status.json");
    QFile::remove(root_ + "/peers.json");
    lastNodeStatus_.reset();
    lastStderrLine_.clear();
    nodeError_.clear();
    // The environment is the app's own plus YNOTBIT_PARENT_PID, which the node supervisor adds:
    // the relay bridge stops the node when this process is gone.
    if (!node_->start())
        error_ = tr("Node: %1").arg(QString::fromStdString(node_->lastError()));
}
void Session::restartNode() {
    ++nodeRestarts_;
    attempt([&] {
        node_->stop();
        startNode(); // which does the bookkeeping: a new start, not a new process only
    });
}
void Session::setNodeWatchdog(int lonelyMinutes) {
    nodeWatch_.lonelyAfter = std::max(0, lonelyMinutes) * 60;
}
void Session::setNetworkEnabled(bool enabled) {
    offline_ = !enabled;
    restartNode();
}
bool Session::validEndpoint(const QString &text) {
    return bmc::validEndpoint(text.toStdString());
}
QString Session::peer() const {
    return QSettings(root_ + "/desktop.ini", QSettings::IniFormat).value("peer").toString();
}
QString Session::proxy() const {
    return QSettings(root_ + "/desktop.ini", QSettings::IniFormat).value("proxy").toString();
}
// Saves one IP:port node setting; see setPeer().
static bool saveEndpoint(const QString &root, const char *key, const QString &value,
                         bool *changed) {
    if (!Session::validEndpoint(value))
        return false;
    QSettings config(root + "/desktop.ini", QSettings::IniFormat);
    *changed = config.value(key).toString() != value;
    if (*changed)
        config.setValue(key, value);
    return true;
}
bool Session::setPeer(QString value) {
    bool changed = false;
    if (!saveEndpoint(root_, "peer", value.trimmed(), &changed))
        return false;
    if (changed) {
        scheduleRestart();
        emit this->changed();
    }
    return true;
}
bool Session::setProxy(QString value) {
    bool changed = false;
    if (!saveEndpoint(root_, "proxy", value.trimmed(), &changed))
        return false;
    if (changed) {
        scheduleRestart();
        emit this->changed();
    }
    return true;
}
void Session::setRetention(int mb, int days) {
    mb = std::clamp(mb, 64, 32768);
    days = std::clamp(days, 1, 3650);
    if (mb == retentionMB_ && days == retentionDays_)
        return;
    retentionMB_ = mb;
    retentionDays_ = days;
    QSettings config(root_ + "/desktop.ini", QSettings::IniFormat);
    config.setValue("retentionMB", mb);
    config.setValue("retentionDays", days);
    scheduleRestart();
    emit changed();
}
void Session::scheduleRestart() {
    restartSoon_.start();
}
bool Session::gpuEnabled() const {
    return QSettings().value("gpu", true).toBool();
}
void Session::setGpuEnabled(bool on) {
    QSettings().setValue("gpu", on);
    ProofOfWork::setGpuEnabled(on);
    emit changed();
}
bool Session::listenEnabled() const {
    return QSettings(root_ + "/desktop.ini", QSettings::IniFormat).value("listen", true).toBool();
}
void Session::setListenEnabled(bool on) {
    if (on == listenEnabled())
        return;
    QSettings(root_ + "/desktop.ini", QSettings::IniFormat).setValue("listen", on);
    scheduleRestart();
    emit changed();
}
bool Session::upnpEnabled() const {
    return QSettings(root_ + "/desktop.ini", QSettings::IniFormat).value("upnp", true).toBool();
}
void Session::setUpnpEnabled(bool on) {
    if (on == upnpEnabled())
        return;
    QSettings(root_ + "/desktop.ini", QSettings::IniFormat).setValue("upnp", on);
    updatePortMapping();
    emit changed();
}
void Session::updatePortMapping() {
    // Not while Tor is still being looked for: it may be in the way.
    if (!(detectTor() && !tor_->known()) &&
        wantsPortMapping(!offline_, listenEnabled(), upnpEnabled(), activeProxy()))
        portMapper_->start(listenPort_);
    else
        portMapper_->stop();
}
bool Session::detectTor() const {
    return QSettings(root_ + "/desktop.ini", QSettings::IniFormat)
        .value("detectTor", false)
        .toBool();
}
void Session::setDetectTor(bool on) {
    if (on == detectTor())
        return;
    QSettings(root_ + "/desktop.ini", QSettings::IniFormat).setValue("detectTor", on);
    if (on) {
        tor_->start(); // its first look starts the node again
    } else {
        tor_->stop();
        scheduleRestart();
    }
    updatePortMapping();
    emit changed();
}
bool Session::torKnown() const {
    return detectTor() && tor_->known();
}
bool Session::torFound() const {
    return detectTor() && tor_->found();
}
QString Session::torAddress() const {
    return tor_->address();
}
QString Session::activeProxy() const {
    if (!detectTor())
        return proxy();
    return tor_->found() ? tor_->address() : QString();
}
// Tor came or went (or the first look ended): the node is started again at once, whatever else is
// going on, so that it never goes on directly while the window says Tor.
void Session::torChanged() {
    node_->stop();
    startNode();
    emit changed();
}
std::vector<bmc::NodePeer> Session::peers() const {
    if (offline_ || !node_->running())
        return {};
    return bmc::readPeers(bmc::path(bridge::toStd(root_ + "/peers.json")));
}
} // namespace bm
