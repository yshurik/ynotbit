#pragma once
#include "appearance.h"
#include "letter_render.h"
#include "sound_notifier.h"
#include <QHash>
#include <QMainWindow>
#include <QVariantMap>
#include <functional>
class QListView;
class QListWidget;
class QLabel;
class QProgressBar;
class QTextBrowser;
class QTextEdit;
class QWidget;
class QAction;
class QMenu;
class QVBoxLayout;
class QLineEdit;
class QPushButton;
class QStackedWidget;
class QAbstractItemDelegate;
class QSortFilterProxyModel;
class QStandardItemModel;
class QToolButton;
class QTreeView;
namespace bm {
class Session;
class LocalApi;
class FeedView;
class ChatsPane;
class GroupPane;
class GroupInvitesPane;
class SettingsPane;
class LetterPane;
class TrayIcon;
class DesktopWindow : public QMainWindow {
    Q_OBJECT
  public:
    explicit DesktopWindow(Session &session, QString soundThemesDir = {});
    void compose(QVariantMap letter = {}, bool reply = false, bool forward = false);
    void selectMessage(const QString &id);
    // The sound theme preferences and playback, for the settings page and tests.
    SoundNotifier &soundNotifier() { return sounds_; }
    // Opens a chat between one of the vault's identities and a peer: listed first and
    // empty until the first message, which makes it a chat of the mailbox.
    void startChat(const QString &local, const QString &peer);
    // Brings the window forward from wherever it is: hidden in the notification area, minimized,
    // behind others.
    void bringToFront();
    // The local API and MCP server (owned by the caller, alive as long as the window): Settings
    // gets an API & AI page for it, and an assistant's questions to the user show as dialogs.
    void setLocalApi(LocalApi *api);
    // The icon in the notification area, where the window goes when it is closed.
    TrayIcon *trayIcon() const { return tray_; }
    // For tests: what Quit does, in place of ending the app. Empty is the real thing.
    static void setQuitHandlerForTesting(std::function<void()> handler);
    // What a row of the identities table carries beyond its text.
    static constexpr int kIdentityDefaultRole = Qt::UserRole + 1; // local name: the default one
    static constexpr int kIdentityChanRole = Qt::UserRole + 2;    // local name: a chan
    static constexpr int kIdentityHintRole =
        Qt::UserRole + 3; // nickname: what an empty cell offers

  protected:
    void closeEvent(QCloseEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    void changeEvent(QEvent *event) override;

  private:
    Session &session_;
    TrayIcon *tray_ = nullptr;
    Appearance appearance_;
    SoundNotifier sounds_;
    QListView *letters_;
    QListWidget *folders_;
    int lastFolder_ = 0; // the folder Settings goes back to without a mailbox
    QWidget *channelRail_;
    QVBoxLayout *channelChipLayout_;
    QString railShown_; // which chans the rail's chips were made for, and how
    QString activeChannelAddress_, activeBroadcastAddress_;
    QString activeChatKey_;    // the open chat: its identity and its peer (Session::chatKey)
    QString chatWindowKey_;    // the chat that chatWindow_ is the window of
    int chatWindow_ = 0;       // how many of its newest messages the open chat shows
    QStringList startedChats_; // chats started here and not yet written in, newest first
    QString listDensity_;
    QHash<QString, bool> railCollapsed_; // for each page of the rail (railPage()): is it collapsed
    QAbstractItemDelegate *letterDelegate_ = nullptr;
    QLabel *listCountLabel_;
    QLineEdit *search_;
    QProgressBar *searchProgress_;
    QVariantList channelIdentities_;
    QVariantList shownContacts_; // the address book the views were last drawn with
    QVariantList shownSubscriptions_; // the subscriptions the views were last drawn with
    QVariantList shownBroadcastSources_; // the Broadcasts rail's senders, last drawn
    QVariantList shownChats_; // the Chats rail's peers and the open conversation, last drawn
    QVariantList shownGroups_; // open groups + invitations last drawn on the Chats rail
    QLabel *heading_, *status_, *error_, *updateLabel_;
    QWidget *updateBanner_;
    QAction *networkEnabledAction_, *createIdentityAction_;
    // The File menu's items that follow the vault and the mailbox, and its two recent lists.
    QAction *closeVaultAction_ = nullptr, *newMailboxAction_ = nullptr,
            *openMailboxAction_ = nullptr, *closeMailboxAction_ = nullptr, *backupAction_ = nullptr,
            *importPyBitmessageAction_ = nullptr;
    QMenu *recentVaultsMenu_ = nullptr, *recentMailboxesMenu_ = nullptr;
    QVariantList shownRecentVaults_, shownRecentMailboxes_; // what the two lists were filled with
    SettingsPane *settings_ = nullptr; // made when Settings is first opened
    LocalApi *api_ = nullptr;
    LetterPane *pane_; // the selected letter
    QWidget *reader_, *identities_, *contacts_;
    ChatsPane *chats_ = nullptr;
    GroupPane *groupPane_ = nullptr;
    GroupInvitesPane *groupInvitesPane_ = nullptr;
    QPushButton *newGroupButton_ = nullptr;
    QPushButton *openGroupButton_ = nullptr;
    FeedView *feed_ = nullptr; // the Subscriptions page: one sender's posts as a feed
    QLineEdit *contactsFilter_;
    QTreeView *contactsTree_;
    QStandardItemModel *contactsModel_;     // the address book's rows: Address, Nickname, Local name
    QSortFilterProxyModel *contactsSorted_; // the same rows, sorted by a click on a header
    QLabel *contactsEmpty_;                 // stands in for the tree when no row is listed
    QToolButton *contactsCheck_;            // asks the nickbot for every contact's nickname
    QToolButton *contactFind_, *contactAdd_; // the address book's other two buttons
    QWidget *contactTools_;                  // their pill
    QLabel *contactsCheckNote_;             // says that a check is under way, or why it is not
    bool contactsChecking_ = false;         // a check this window asked for is under way
    // The buttons for the selected contact, in the toolbar before the address book's own.
    QToolButton *contactWrite_, *contactChat_;
    QToolButton *contactCopy_, *contactRename_, *contactDelete_;
    QWidget *contactActions_; // the pill of the five
    // The identities and chans: a table like the address book's, and the buttons for its selected
    // row in the toolbar beside New identity.
    QLineEdit *identitiesFilter_;
    QTreeView *identitiesTree_;
    QStandardItemModel *identitiesModel_;     // Address, Nickname, Local name
    QSortFilterProxyModel *identitiesSorted_; // the same rows, sorted by a click on a header
    QLabel *identitiesEmpty_;                 // stands in for the table when no row is listed
    QToolButton *identityNickname_;
    QToolButton *identityCopy_, *identityQr_, *identityDefault_, *identityRename_, *identityDelete_;
    QToolButton *identitiesCheck_;             // asks the nickbot for every identity's nickname
    QToolButton *identityJoin_, *identityNew_; // the page's other two: Join a channel, New identity
    QWidget *identityActions_;                 // the pill of the six for the selected row
    QWidget *identityTools_;                   // the pill of the page's own three
    QLabel *identitiesCheckNote_;              // says that a check is under way, or why it is not
    bool identitiesChecking_ = false;          // a check this window asked for is under way
    // What the table was last drawn from: it is drawn again only when this is not what it would be
    // drawn from now, so that a tick that changes nothing does not cost the user the selection.
    QVariantList shownIdentities_;
    QStringList shownIdentityAddresses_;
    QWidget *listColumn_;
    QStackedWidget *welcomeStack_;
    QWidget *lockedPage_, *noMailboxPage_;
    QLabel *lockedVaultName_, *lockedVaultPath_;
    QLineEdit *vaultPasswordField_;
    QPushButton *vaultUnlockButton_;
    QVBoxLayout *lockedRecentsLayout_, *noMailboxRecentsLayout_;
    QString targetVaultPath_;
    void updateState();
    void updateTray(); // the icon's menu follows the window and the mailbox
    void quitApp();
    void updateTheme();
    // Add (or, with a label, rename) an address-book entry; true when saved.
    bool editContact(QString address, QString label = {});
    // Draws the identities table; with force, even if nothing it shows has changed.
    void refreshIdentities(bool force = false);
    // The selected identity's address (column 0), nickname (1) or local name (2); empty with no
    // row selected.
    QString selectedIdentity(int column = 0) const;
    void updateIdentityActions(); // the toolbar's buttons follow the selected row
    void identityMenu(const QPoint &at);
    void showAddressQr(const QString &address, const QString &label);
    void askForNickname(const QString &address);
    void refreshContacts();
    // The selected contact's address (column 0) or local name (column 2); empty with no row
    // selected.
    QString selectedContact(int column) const;
    void updateContactActions(); // the toolbar's buttons are on while a row is selected
    // A bot is a contact called "/something", by the user or by a nickbot: bots answer chats.
    static bool isBot(const QString &nickname, const QString &localName);
    // A letter to a person; to a bot, the chat with it.
    void writeToContact();
    // The chat with a contact: the one there is (under its identity), else a new one under the
    // vault's only identity, else the dialog asks which identity.
    void chatWithContact(const QString &address);
    void checkContactNicknames();
    void updateContactsCheck(); // the check's button and note follow the nickbot client
    void setContactsNote(const QString &text, bool problem);
    void checkIdentityNicknames();
    void updateIdentitiesCheck(); // the same for the identities page
    void setIdentitiesNote(const QString &text, bool problem);
    void refreshChannels();
    // The open chat's header offers what can be done about the peer: adding them to the address
    // book when they are not in it, asking a nickbot for the nickname of a contact who has none.
    void updateChatOffers();
    // The open chat's messages: a window of its newest ones; *older says more are kept.
    QVariantList chatThread(bool *older);
    void updateRailTexts(); // the rail's width, heading and buttons for its page
    // The page the one rail is for, by the name of its folder: Channels, Broadcasts (shown as
    // Subscriptions) or Chats. Each keeps its own collapse.
    QString railPage() const;
    // Whether the rail is collapsed on the page now shown.
    bool railCollapsed() const;
    void updateRailBadges(bool force = false); // the unread counts on the rail's icons
    void setListDensity(QString density);
    void openSettings();
    void setChannelRailCollapsed(bool collapsed); // for the page now shown; the others keep theirs
    void updateListCount();
    void showVaultPasswordFor(QString path);
    void newVault();    // the new vault dialog
    void newIdentity(); // the same dialog, for an identity alone
    void newChat();     // who to, and from which identity, then startChat()
    void newGroup();    // NewGroupDialog -> opens created group (or RestoreGroupDialog)
    void openGroup();   // OpenGroupDialog -> opens group or sends join request
    void restoreGroup(); // RestoreGroupDialog -> restores group by title and owner identity
    void openGroupAddress(const QString &address); // switches to Chats rail and selects group
    void joinChannel(); // public or secret, then Session::joinChannel
    void subscribe();   // the Subscribe dialog: an address or a @nickname
    void updateLockedScreen();
    void refreshRecentVaults();
    void refreshRecentMailboxes();
    // What the File menu offers follows the session: an item with nothing to work on is grey,
    // and the recent lists are the session's.
    void updateFileMenu();
    void importPyBitmessage();
    void offerPyBitmessageImport(const QString &folder);
    void fillRecentMenu(QMenu *menu, const QVariantList &recent, const QString &none,
                        const std::function<void(const QString &)> &open);
};
} // namespace bm
