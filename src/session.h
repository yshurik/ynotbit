#pragma once
#include "message_model.h"
#include "port_mapper.h"
#include "storage.h"
#include "tor_detector.h"
#include <QLockFile>
#include <QObject>
#include <QTimer>
#include <QVariantList>
#include <bmc/client.h>
#include <bmc/group_message.h>
#include <bmc/node_config.h>
#include <bmc/node_status.h>
#include <bmc/node_supervisor.h>
#include <bmc/node_watch.h>
#include <utility>
namespace bm {
class AppboxClient;
class NickClient;
// What is unread, by the rail's pages: the letters of Inbox, Channels and Subscriptions (the
// Broadcasts folder), and the chat messages.
struct UnreadCounts {
    int inbox = 0, channels = 0, broadcasts = 0, chats = 0;
    int total() const {
        return inbox + channels + broadcasts + chats;
    }
};
class Session : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool networkEnabled READ networkEnabled NOTIFY changed)
    Q_PROPERTY(bool unlocked READ unlocked NOTIFY changed)
    Q_PROPERTY(bool mailboxOpen READ mailboxOpen NOTIFY changed)
    Q_PROPERTY(QString status READ status NOTIFY changed)
    Q_PROPERTY(QString document READ document NOTIFY changed)
    Q_PROPERTY(QString error READ error NOTIFY changed)
    Q_PROPERTY(MessageModel *messageModel READ messageModel CONSTANT)
    Q_PROPERTY(QVariantList identities READ identities NOTIFY changed)
    Q_PROPERTY(qint64 objectCount READ objectCount NOTIFY changed)
    Q_PROPERTY(qint64 cacheBytes READ cacheBytes NOTIFY changed)
    Q_PROPERTY(QString activity READ activity NOTIFY changed)
    Q_PROPERTY(QVariantList subscriptions READ subscriptions NOTIFY changed)
    // The cores a bmc::Client shares with the two wrapper objects: one vault, one mailbox and
    // one node store, whether the app or a bot is driving them.
    std::shared_ptr<bmc::Vault> vaultCore_ = std::make_shared<bmc::Vault>();
    std::shared_ptr<bmc::Mailbox> mailboxCore_ = std::make_shared<bmc::Mailbox>();
    std::shared_ptr<bmc::Client> client_;
    Vault vault_{vaultCore_};
    Mailbox mailbox_{mailboxCore_};
    NickClient *nicks_ = nullptr; // a child of this object: see nicks()
    QString welcomeSource_;
    QString pyBitmessageOffer_; // see takePyBitmessageOffer()
    std::unique_ptr<MessageModel> messageModel_;
    QString root_, vaultPath_, mailPath_, mailKey_, pendingVaultPath_, error_, activity_;
    QStringList recentVaultPaths_, recentMailboxPaths_;
    std::optional<quint64> displayedRevision_;
    // The mailbox's revision and data version that unreadCounts_ is of.
    mutable std::optional<std::pair<quint64, qint64>> unreadAt_;
    mutable UnreadCounts unreadCounts_;
    // The node process, and what it last said: the core owns how to start and stop it, this class
    // owns when (the timers below) and what the window shows.
    std::unique_ptr<bmc::NodeSupervisor> node_;
    QTimer timer_;
    std::unique_ptr<QLockFile> nodeLock_, vaultLock_, mailLock_;
    bool busy_ = false;
    bool importing_ = false;
    bool offline_ = false;
    QString nodeError_;         // why the node last stopped, shown in status()
    quint16 listenPort_ = 8444; // the node's actual listen port, from status.json
    mutable std::optional<bmc::NodeStatus> lastNodeStatus_; // last status.json read, see status()
    QString lastStderrLine_; // the last line of the node's stderr shown, see pollNode()
    // The last chat the mailbox refused, as the activity line says it, and until when (seconds):
    // the timer rewrites the line every look, so a refusal said once would be gone before it could
    // be read. See reportRefusedChats().
    QString refusedLine_;
    qint64 refusedUntil_ = 0;
    int retentionMB_ = 2048, retentionDays_ = 90;
    QTimer restartSoon_; // see scheduleRestart()
    int nodeRestarts_ = 0;
    bmc::NodeWatch nodeWatch_; // see setNodeWatchdog(): a node that runs but does no good
    QString watchdogNote_;     // why the watchdog last restarted the node
    int watchdogRestarts_ = 0;
    quint16 configuredPort() const;     // the listen port the node is asked for (8444 by default)
    bmc::NodeConfig nodeConfig() const; // what the node is started with, in the core's terms
    qint64 objectCount_ = 0, objectBytes_ = 0;
    int incoming_ = 0; // established_incoming from the node's status.json
    std::unique_ptr<PortMapper> portMapper_;
    TorDetector *tor_ = nullptr; // a child of this object; looks only while detectTor()
    void torChanged();
    void updatePortMapping();
    // Arrival notifications: the counts the mailbox was last watched at, and
    // whether the first look (which is not an arrival) has happened.
    quint64 seenLetters_ = 0, seenChats_ = 0;
    quint64 seenGroupSeq_ = 0;
    bool arrivalsPrimed_ = false;
    qint64 noPeersSince_ = 0; // seconds when peers==0 with knownAddresses>0 began; 0 otherwise
    QSet<QString> groupReqNotified_;
    void flushPendingGroupNames();
    void checkGroupEvents();
    int groupUnreadTotal() const;
    int miniAppUnreadTotal() const;
    bool runMiniAppFullReplay(const std::string &instanceId, bool markUnread,
                              int rollbackSends = 0);
    std::unique_ptr<AppboxClient> appbox_;
    QHash<QString, QString> miniAppErrors_;
    std::function<bool(int estimatedSeconds, int postCount)> feedPowConfirmer_;
    QStringList ownedOpenGroups(const QString &address) const;
    void bindMailboxToCache();
    void startNode();
    void pollNode();
    void attempt(const std::function<void()> &f);
    void refresh();
    void clearMessages();
    void tick();
    void checkArrivals();
    void acquireVault(const QString &);
    std::unique_ptr<QLockFile> lockVaultFile(const QString &); // or throws why there is none
    void openMailboxPath(const QString &);
    void askForVault(const QString &path);
    void rememberVault(const QString &path);
    void rememberMailbox(const QString &path);

  public:
    Session(QString dataRoot, bool offline = false, QObject *parent = nullptr);
    ~Session();
    // The node folder: desktop.ini and the node's data live there.
    QString dataRoot() const {
        return root_;
    }
    // Runs an action for a program (the local API, an assistant): its failure, in the user's
    // language, is returned rather than shown in the window's error line, which stays as it was;
    // empty on success. It runs even while an action of the window waits on a dialog, whose
    // nested event loop is where the program's request is answered.
    QString forProgram(const std::function<void()> &f);
    // Changes whenever the open mailbox does, by this app or by another connection to its file
    // (the node): a cheap way to know that looking at it again can find nothing new.
    std::pair<quint64, qint64> mailboxStamp() const;
    bool unlocked() const {
        return vault_.unlocked();
    }
    bool mailboxOpen() const {
        return mailbox_.isOpen();
    }
    QString status() const;
    // Non-empty when the node reports a wrong system clock or prolonged lack of peers despite
    // known addresses (suggesting a clock issue).
    QString clockWarning() const;
    bool nodeCaughtUp() const;
    QString document() const;
    QString error() const {
        return error_;
    }
    QString activity() const {
        return activity_;
    }
    MessageModel *messageModel() const {
        return messageModel_.get();
    }
    QVariantList identities() const;
    qint64 objectCount() const {
        return objectCount_;
    }
    qint64 cacheBytes() const {
        return objectBytes_;
    }
    bool networkEnabled() const {
        return !offline_;
    }
    Q_INVOKABLE void setNetworkEnabled(bool enabled);
    Q_INVOKABLE void restartNode();
    QStringList nodeArguments() const;
    // An empty string or IP:port, as the node accepts for -P and -r.
    // Where file dialogs start and new vaults go: the Documents folder if it can be used (made if
    // missing), else the home folder, else a folder in the app's own data. Always an existing,
    // writable folder.
    static QString defaultFolder();
    static bool validEndpoint(const QString &text);
    QString peer() const;
    QString proxy() const;
    // Save a valid value (trimmed; empty clears it) and restart the node soon.
    // false, and nothing saved, when the value is not an IP:port.
    bool setPeer(QString value);
    bool setProxy(QString value);
    // "Detect Tor" (default off): the node goes through Tor on this computer while it answers, and
    // directly while it does not; the SOCKS5 proxy above is kept but not used.
    bool detectTor() const;
    void setDetectTor(bool on);
    // Detecting, and whether the first look has ended and found Tor.
    bool torKnown() const;
    bool torFound() const;
    // Found, with the network on.
    bool torInUse() const {
        return torFound() && !offline_;
    }
    QString torAddress() const;
    // The proxy the node is started with: Tor's address while detecting finds it, none while it
    // does not, else the saved proxy.
    QString activeProxy() const;
    // The node's connected peers, as it last listed them; none while it is not running.
    std::vector<bmc::NodePeer> peers() const;
    int retentionMB() const {
        return retentionMB_;
    }
    int retentionDays() const {
        return retentionDays_;
    }
    void setRetention(int mb, int days);
    // One node restart 1 s after the last call, so a burst of changes restarts once.
    void scheduleRestart();
    int nodeRestarts() const {
        return nodeRestarts_;
    }
    // A node whose status stopped coming is restarted, always. With lonelyMinutes above zero a node
    // that has had no peer that long is too (a service that must keep its network asks for it; a
    // desktop that is simply offline does not). Never twice within five minutes.
    void setNodeWatchdog(int lonelyMinutes);
    // Why the watchdog last restarted the node ("" if it has not), and how many times.
    QString watchdogNote() const {
        return watchdogNote_;
    }
    int watchdogRestarts() const {
        return watchdogRestarts_;
    }
    bool gpuEnabled() const;
    Q_INVOKABLE void setGpuEnabled(bool on);
    // Incoming connections (default on); never while a proxy is set.
    bool listenEnabled() const;
    Q_INVOKABLE void setListenEnabled(bool on);
    // Open the node's port on the router with UPnP (default on).
    bool upnpEnabled() const;
    Q_INVOKABLE void setUpnpEnabled(bool on);
    int incomingConnections() const {
        return incoming_;
    }
    PortMapper &portMapper() {
        return *portMapper_;
    }
    static bool wantsPortMapping(bool online, bool listen, bool upnp, const QString &proxy) {
        return bmc::wantsPortMapping(online, listen, upnp, proxy.toStdString());
    }
    // A new vault at path holding identity, its first and default, in place of
    // the open vault, which stays open when the new file cannot be reserved;
    // true when made, else error() says why.
    bool createVault(const QString &path, QString password, QString repeated,
                     const Identity &identity);
    Q_INVOKABLE void openVault();
    Q_INVOKABLE void unlockVault();
    Q_INVOKABLE void beginVaultOpen();
    // Asks for the password of the vault at path, as Open vault… does once a file is chosen. An
    // open vault is closed first, as a new vault or a mailbox takes the open one's place; asking
    // for the open vault itself changes nothing.
    Q_INVOKABLE void beginVaultOpenAt(QString path);
    Q_INVOKABLE void beginVaultUnlock();
    Q_INVOKABLE void submitVaultPassword(QString password);
    Q_INVOKABLE void choosePendingVault(QString path) {
        pendingVaultPath_ = path;
    }
    Q_INVOKABLE void createMailbox();
    Q_INVOKABLE void openMailbox();
    Q_INVOKABLE void openMailboxAt(QString path);
    QString vaultPath() const {
        return vaultPath_;
    }
    QString mailPath() const {
        return mailPath_;
    }
    QVariantList recentVaults() const;
    QVariantList recentMailboxes() const;
    Q_INVOKABLE void lock();
    // Adds identity to the open vault; true when added, else error() says why.
    bool addIdentity(const Identity &identity);
    // A chan from its shared phrase, listed as name ("#<name>"); expected, when given,
    // must be the address the phrase makes.
    bool joinChannel(QString phrase, const QString &name, const QString &expected);
    Q_INVOKABLE void importIdentities();
    // The vault and the mailbox as the core works on them, for the import of another client's data.
    bmc::Vault &coreVault() {
        return *vaultCore_;
    }
    bmc::Mailbox &coreMailbox() {
        return *mailboxCore_;
    }
    bmc::Client &coreClient() {
        return *client_;
    }
    // The nickbots of the open mailbox: the list, the lookups, the registrations (docs/nickbot.md).
    NickClient &nicks() const {
        return *nicks_;
    }
    // While an import runs the scan of the node's objects waits: the import stores letters with the
    // date and read state they had, and then starts the scan over for the identities that came in,
    // which must not get to the same letters first. Ending it shows what the import stored.
    void setImporting(bool on);
    bool importing() const {
        return importing_;
    }
    Q_INVOKABLE void changePassword();
    Q_INVOKABLE void backup();
    Q_INVOKABLE void saveDraft(QString recipient, QString subject, QString body);
    Q_INVOKABLE void rescan();
    Q_INVOKABLE QString saveLetter(QString id, QString from, QString to, QString subject,
                                   QString body, QString kind);
    Q_INVOKABLE bool sendLetter(QString id);
    Q_INVOKABLE void retryLetter(QString id);
    Q_INVOKABLE void cancelLetter(QString id);
    Q_INVOKABLE void moveLetter(QString id, QString folder);
    Q_INVOKABLE void restoreLetter(QString id);
    Q_INVOKABLE void deleteLetter(QString id);
    Q_INVOKABLE void readLetter(QString id);
    // A value kept with the open mailbox under a name (the mailbox's settings): the fallback when
    // there is none, or no mailbox is open.
    QString mailboxSetting(const QString &name, const QString &fallback = {}) const;
    void setMailboxSetting(const QString &name, const QString &value);
    // A reader's star on a message (a post of the Feed), kept in the mailbox by its hash: it stays
    // through Archive, Trash and restore. Starring a message that is gone is an error.
    Q_INVOKABLE void setStarred(QString hash, bool starred);
    // The given letters read at once, in one write (the list's "Mark all as read"); how many of
    // them were unread.
    Q_INVOKABLE int markLettersRead(QStringList ids);
    // Every unread post of a subscription read, or of every sender (an empty address: the Feed's
    // "Mark all as read"), in one statement; how many were unread.
    Q_INVOKABLE int markBroadcastsRead(QString address = {});
    Q_INVOKABLE QVariantMap message(QString id) const;
    QHash<QString, QString> names() const;
    static QString errorText(const std::exception &e);
    // Queues a chat; *id, if asked for, is the new message's id, to follow it with chatState().
    bool sendChat(QString from, QString peer, QString body, QString *id = nullptr);
    // Where the delivery of a chat of ours has got to ("queued", "awaiting_ack",
    // "acknowledged"...); empty if there is no such chat.
    QString chatState(QString id) const;
    // A conversation, oldest first; with a limit, only its newest messages (a window of it),
    // and in *more whether older ones are kept.
    QVariantList chatMessages(QString local, QString peer, int limit = 0,
                              bool *more = nullptr) const;
    // The chats of this vault's identities, the one with the newest message first. A chat
    // is between one identity and a peer: one peer under two identities is two chats.
    QVariantList chatConversations() const;
    // A chat's key in lists: its identity and its peer.
    static QString chatKey(const QString &local, const QString &peer) {
        return local + '|' + peer;
    }
    static QString chatLocal(const QString &key) {
        return key.section('|', 0, 0);
    }
    static QString chatPeer(const QString &key) {
        return key.section('|', 1);
    }
    int chatUnread() const {
        return mailboxOpen() ? mailbox_.chatUnread() : 0;
    }
    // What is unread on each page of the rail, all zero with no mailbox open. Worked out again
    // only when the mailbox has changed (by this program or by another connection to the file), so
    // asking after every change of the window costs nothing.
    UnreadCounts unreadCounts() const;
    // The unread letters (of the folders that receive mail) and chat messages together: the
    // number on the app's icon.
    int unreadTotal() const;
    // What has come in this conversation is looked at. How many messages were not.
    int markChatRead(QString local, QString peer);
    // The chats still to be answered, oldest first across every conversation, at most limit:
    // id, local, peer, body, seqno, received. What a service works through.
    QVariantList unreadChats(int limit) const;
    // One received chat looked at, by its id: false if it is not there or was read already.
    bool markChatMessageRead(QString id);
    QVariantList messagePage(const QString &folder, const QString &search, int offset, int limit,
                             const QString &recipient = {}, bool unreadOnly = false,
                             bool anonymousOnly = false) const;
    // The starred messages that are not in Trash (archived ones stay), the one starred last first,
    // as rows of the lists.
    QVariantList starredPage(int offset, int limit) const;
    int messageCount(const QString &folder, const QString &search, const QString &recipient = {},
                     bool unreadOnly = false, bool anonymousOnly = false) const {
        return mailboxOpen()
                   ? mailbox_.messageCount(folder, search, recipient, unreadOnly, anonymousOnly)
                   : 0;
    }
    QStringList messageHashes(const QString &folder, const QString &recipient = {},
                              bool unreadOnly = false, bool anonymousOnly = false) const {
        return mailboxOpen() ? mailbox_.messageHashes(folder, recipient, unreadOnly, anonymousOnly)
                             : QStringList();
    }
    int messagePosition(const QString &hash, const QString &folder, const QString &recipient = {},
                        bool unreadOnly = false, bool anonymousOnly = false) const {
        return mailboxOpen()
                   ? mailbox_.messagePosition(hash, folder, recipient, unreadOnly, anonymousOnly)
                   : -1;
    }
    // List rows for the given letters, keyed by hash.
    QHash<QString, QVariantMap> messageRows(const QStringList &hashes) const;
    // The open mailbox's key, for a second (search) connection; null when closed.
    const Secret *mailboxSecret() const {
        return mailboxOpen() ? &vault_.mailboxKey(mailKey_) : nullptr;
    }
    QVariantList channels() const;
    bool channelUnread(QString address) const {
        return mailboxOpen() && mailbox_.channelUnread(address);
    }
    // The Broadcasts page's sources: subscriptions (not the pending ones, which have not posted),
    // ynotbit's release announcements while notices are on, and any other sender whose broadcasts
    // are still kept. Each: address, label, subscribed, updates (the built-in one), lastPost (the
    // time of its newest post, 0 for none). The newest poster is first, then those with no post
    // in order of name.
    QVariantList broadcastSources() const;
    // The built-in subscriptions (updates.h), once per mailbox.
    void seedSubscriptions();
    // Sets pyBitmessageOffer_ for the mailbox that has just opened or been made.
    void considerPyBitmessageOffer();
    // The built-in contacts (updates.h), once per mailbox each: deleting one sticks. One that is
    // already there keeps its name; the address gets its nickname either way.
    void seedContacts();
    // Everyone a letter in Sent went to joins the address book, named from the address, once
    // per mailbox: for those made before the book was filled this way. A mailbox made now starts
    // marked, so whom it writes to later stays out until the user adds them.
    void addSentRecipients();
    // The same for everyone who wrote a letter in the Inbox: the user knows them. Once per
    // mailbox, and a mailbox made now starts marked too: whoever writes to it later is added as
    // their letter comes in (addArrivedPeople), not by looking through the Inbox.
    void addInboxSenders();
    // The same, now, for people met in letters that have just come in (an import): each named from
    // its address, unless it is in the book already, is one of the vault's own or is no address.
    // How many were added.
    int addToAddressBook(const QStringList &addresses);
    // The people whose letters and chats have come in since the last look join the address book,
    // named from their addresses, as the mail arrives (the session does it at every look): a letter
    // to one of the identities or a chat, new to the mailbox; not a broadcast or a chan's post.
    // Not those in the book already, the vault's own, what is no address, or whom the user took
    // out of the book (removeContact; adding them again by hand lifts that). How many were added.
    int addArrivedPeople();
    // A chat the mailbox was given and did not keep (no text, a number taken by another text, its
    // object already expired) is not lost without a word: the activity line names the sender and
    // says why, for a minute, and says how many when there are more than one. How many were
    // refused since the last look; the session does it at every look.
    int reportRefusedChats();
    // Asks the default nickbot for the nickname of an address (the "?" beside it); the answer comes
    // minutes later and is kept with the contact. False, with error() saying why, when nothing can
    // be asked: no mailbox, nickbots off, none listed.
    bool askNickname(QString address);
    // Everyone the user has dealt with (the address book, the letters and chats received and sent)
    // is listened to for broadcasts without being listed as a subscription until they post: a
    // pending subscription (bmc::Client::watchKnownPeople). Run once for a mailbox from before,
    // which is marked as caught up, and a mailbox made now starts marked; again, with no mark, for
    // the people an import has brought. How many were made pending.
    int watchKnownPeople();
    void watchKnownPeopleOnce();
    // Where the window opens after a mailbox opens, once per opening: the
    // Subscriptions page on the Bitmessage digest.
    QString takeWelcomeSource() {
        return std::exchange(welcomeSource_, {});
    }
    // Where PyBitmessage's data is on this computer: its folders that hold some.
    QStringList pyBitmessageFolders() const;
    // Tests name the folders themselves, so that a PyBitmessage on the machine they run on is not
    // found. An empty function brings the real search back.
    static void setPyBitmessageFoldersForTesting(std::function<QStringList()> search);
    // The mailbox's flag for the import of PyBitmessage's data. A mailbox starts with it not set;
    // it is set when an import finishes, or when the user asks not to be offered the import
    // again. Until then the import is offered each time the mailbox opens or is made, if
    // PyBitmessage's data is on this computer.
    bool pyBitmessageImportSettled() const;
    void settlePyBitmessageImport();
    // Once per opening, like takeWelcomeSource(): the folder of PyBitmessage's data that the window
    // should offer to import now, or empty when it has nothing to offer.
    QString takePyBitmessageOffer() {
        return std::exchange(pyBitmessageOffer_, {});
    }
    bool broadcastUnread(QString address) const {
        return mailboxOpen() && mailbox_.channelUnread(address, "Broadcasts");
    }
    // Whether the Subscriptions page lists the address (a subscription, or a post kept from it):
    // the senders a nickname may be asked for from there.
    bool isBroadcastSource(QString address) const {
        return mailboxOpen() && mailbox_.isBroadcastSource(address);
    }
    Q_INVOKABLE QVariantList deliveryHistory(QString id);
    // Follows an address's broadcasts under a name (empty: none). When a nickbot said the address
    // goes by a nickname, that is kept as the nickbot's, so the Subscriptions page shows it.
    Q_INVOKABLE void subscribe(QString address, QString label, QString nickname = {},
                               QString nickbot = {});
    Q_INVOKABLE void unsubscribe(QString address);
    Q_INVOKABLE void renameIdentity(QString address);
    // The window's identity actions without their dialogs, for programs (see forProgram()).
    void relabelIdentity(QString address, QString label);
    // A new identity with random keys: its address, or empty when it failed.
    QString createRandomIdentity(QString label);
    // The identities of a notbit or PyBitmessage keys.dat: the addresses that were not in the
    // vault before.
    QStringList importIdentitiesFrom(QString path);
    Q_INVOKABLE void deleteIdentity(QString address);
    Q_INVOKABLE void setDefaultIdentity(QString address);
    Q_INVOKABLE void copyAddress(QString address);
    Q_INVOKABLE void closeMailbox();
    QVariantList subscriptions() const;
    // ynotbit release announcements: the newer version announced and not yet
    // dismissed, or empty.
    QString availableUpdate() const;
    Q_INVOKABLE void dismissUpdate();
    bool updateNotices() const;
    Q_INVOKABLE void setUpdateNotices(bool on);
    // The address book (kept in the open mailbox). Names are local and private. Each contact:
    // address, label (its name) and nickname (what it goes by, /bot, @person or #chan; often
    // empty).
    QVariantList contacts() const;
    // An address's nickname, empty when it has none. Setting an empty one takes it away.
    QString nickname(QString address) const;
    void setNickname(QString address, QString nickname);
    // Why the address cannot be added as a contact, or empty when it can.
    QString contactProblem(QString address) const;
    // Adds or renames a contact; an empty name falls back to the address.
    // Returns false (with error() set) when the address is refused.
    Q_INVOKABLE bool addContact(QString address, QString label);
    Q_INVOKABLE void removeContact(QString address);
    bool isContact(QString address) const;
    // Best local name for an address -- own identity or chan, then contact,
    // then subscription -- or empty when it has none.
    Q_INVOKABLE QString nameFor(QString address) const;

    // --- Private groups (bmc::Groups) ------------------------------------------------------------
    // Open private groups with state, unread counts, mute flags, and activity summary.
    QVariantList groups() const;
    // Full details of one open group (members, admins, banned, limits, waiting statements, etc.).
    QVariantMap groupInfo(const QString &address) const;
    QVariantList groupMessages(const QString &address, bool post) const;
    QVariantList groupFolds(const QString &address) const;
    QVariantList groupUnfold(const QString &address, const QVariantMap &fold, int limit = 50);
    QVariantList groupLines(const QString &address) const;
    QVariantList groupOutgoing(const QString &address) const;
    QVariantList groupInvitations() const;
    QVariantList groupInvited(const QString &address) const;
    QVariantList groupRequests(const QString &address) const;
    QString groupRequestWords(const QString &address, const QString &person) const;
    QVariantMap groupSentBack(const QString &address) const;
    qint64 groupLeakedChan(const QString &address) const;
    // Statements by an admin that actually counted (grouped with UTC day) for the Undo dialog.
    QVariantList groupUndoableStatements(const QString &address, const QString &admin) const;
    // Preview of an Undo order via bmc::group::planNext(), comparing before vs after.
    QVariantMap groupPreviewUndo(const QString &address, const QString &admin, qint64 sinceSeconds,
                                 const QStringList &exceptPeople, bool alsoDismiss = false) const;
    // Computes the deterministic coordinator address for (owner, title) without modifying state.
    QString groupCoordinatorAddress(const QString &owner, const QString &title) const;
    // Parses a kept Inbox letter for a group invite trailer; empty map if none.
    QVariantMap parseInboxInvite(const QString &letterHash) const;
    // Disambiguated display name for a member in a group (appends address tail on duplicates).
    QString groupDisplayName(const QString &group, const QString &person) const;

    QString groupCreate(const QString &owner, const QString &title, const QString &name = {},
                        const QString &about = {}, bool requests = true, bool history = true,
                        bool isPublic = false);
    bool groupOpen(const QString &address, const QString &me = {});
    QString groupRestore(const QString &owner, const QString &title);
    bool groupRemove(const QString &address);
    qint64 groupSendChat(const QString &address, const QString &body);
    qint64 groupSendPost(const QString &address, const QString &subject, const QString &body);
    qint64 groupSendStatement(const QString &address, const QString &cmd, const QString &person);
    qint64 groupHideMessage(const QString &address, const QString &idHex, bool hide);
    qint64 groupSendOrder(const QString &address, const bmc::group::Order &order);
    bool groupCancelOutgoing(qint64 row);
    qint64 groupRetryOutgoing(qint64 row);
    bool groupInvite(const QString &address, const QString &person, const QString &subject,
                     const QString &words);
    bool groupUninvite(const QString &address, const QString &person);
    bool groupJoinInvitation(qint64 row);
    bool groupDeclineInvitation(qint64 row);
    bool groupDeclineAllStrangers();
    // Joins a kept Inbox invite letter by importing/opening the group and accepting if possible.
    bool groupJoinFromInboxLetter(const QString &letterHash);
    qint64 groupAskToJoin(const QString &address, const QString &me, const QString &words);
    qint64 groupAskToJoinDoor(const QString &address, const QString &me, const QVariantMap &values);
    QVariantMap testGroupDoorChecker(const QString &code, const QVariantMap &sampleValues);
    bool groupAllowRequest(const QString &address, const QString &person);
    bool groupRefuseRequest(const QString &address, const QString &person);
    bool groupRefuseAllRequests(const QString &address);
    bool groupKeepList(const QString &address);
    QString groupExportServerFile(const QString &address);
    bool groupRunCoordinatorHere(const QString &address);
    void markGroupRead(const QString &address, bool post);
    void markGroupWaitingOpened(const QString &address);
    bool groupLeakWarned(const QString &address, qint64 chanNumber) const;
    void markGroupLeakWarned(const QString &address, qint64 chanNumber);

    bool isGroupMuted(const QString &address, bool post) const;
    void setGroupMuted(const QString &address, bool post, bool muted);
    bool isGroupPersonMuted(const QString &address, const QString &person) const;
    void setGroupPersonMuted(const QString &address, const QString &person, bool muted);
    QString groupNameMismatchWarning(const QString &address) const;
    void setGroupNameMismatchWarning(const QString &address, const QString &warning);

    // Mini apps (docs/mini-apps.md).
    using FeedPowConfirmer = std::function<bool(int estimatedSeconds, int postCount)>;
    AppboxClient &appbox();
    void setAppboxProgram(const QString &program, const QStringList &args = {"--appbox"});
    void setFeedPowConfirmer(FeedPowConfirmer confirmer);
    bool developerMode() const;
    void setDeveloperMode(bool on);
    QVariantMap miniAppBubbleData(const QString &messageId) const;
    QVariantMap inspectMiniAppFile(const QString &filePath);
    bool sendMiniAppFile(const QString &from, const QString &peer, const QString &filePath,
                         QString *instanceIdOut = nullptr);
    QVariantMap inspectBuiltinMiniApp(const QString &builtinId);
    bool sendBuiltinMiniApp(const QString &from, const QString &peer, const QString &builtinId,
                            QString *instanceIdOut = nullptr);
    QVariantMap inspectFeedMiniAppFile(const QString &filePath);
    QVariantMap inspectFeedBuiltinMiniApp(const QString &builtinId);
    bool publishFeedMiniAppFile(const QString &from, const QString &filePath,
                                bool republishEvery21Days = false,
                                QString *instanceIdOut = nullptr);
    bool publishFeedBuiltinMiniApp(const QString &from, const QString &builtinId,
                                   bool republishEvery21Days = false,
                                   QString *instanceIdOut = nullptr);
    bool republishFeedMiniApp(const QString &instanceId);
    int processDueFeedRepublishes();
    qint64 freeFeedMiniAppSpace(const QString &instanceId);
    bool removeFeedMiniApp(const QString &instanceId);
    bool setFeedMiniAppRepublish(const QString &instanceId, bool enabled);
    bool openMiniApp(const QString &instanceId);
    bool triggerMiniAppEvent(const QString &instanceId, const QVariantMap &event);
    void processPendingMiniAppUpdates(bool markUnread = true);
    QByteArray miniAppAsset(const QString &instanceId, const QString &assetPath) const;
    bool deleteMiniAppMessage(const QString &messageId);

    Q_INVOKABLE void clearError() {
        error_.clear();
        emit changed();
    }
  signals:
    void changed();
    void messagesChanged();
    // A letter or a chat this mailbox had not seen before, once per arrival.
    void incomingLetter();
    void incomingChat();
    void incomingGroupRequest(QString group);
    void groupKeyLeaked(QString group, qint64 chanNumber);
    void groupsChanged();
    void miniAppOpenChatRequested(QString local, QString peer);
    void messageRead(QString id);
    void locked();
    void aboutToCloseMailbox();
    void vaultPasswordRequired(QString path);
    void vaultPasswordAccepted();
};
} // namespace bm
