#include "card_view.h"
#include "chats_pane.h"
#include "desktop_window.h"
#include "group_about_dialog.h"
#include "group_dialogs.h"
#include "group_invites_pane.h"
#include "group_pane.h"
#include "nick_client.h"
#include "qt_bridge.h"
#include "session.h"
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QSpinBox>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QToolButton>
#include <bmc/chat_format.h>
#include <bmc/clock.h>
#include <bmc/group_keys.h>
#include <bmc/group_message.h>
#include <bmc/group_next.h>
#include <bmc/group_seal.h>
#include <bmc/group_server.h>
#include <bmc/group_state.h>
#include <bmc/group_store.h>
#include <bmc/hash.h>
#include <bmc/nickbot.h>
#include <bmc/protocol.h>
#include <bmc/wire.h>
#include <cstring>
#include <iostream>
#include <ntb-object-db.h>

using namespace bm;

static int gFailures = 0;
#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::cerr << "FAIL " << __FILE__ << ":" << __LINE__ << ": " #cond "\n";                \
            ++gFailures;                                                                           \
        }                                                                                          \
    } while (0)

struct TestEnv {
    QTemporaryDir dir;
    std::unique_ptr<Session> session;
    QString owner;

    TestEnv() {
        const auto root = dir.path() + "/node";
        QDir().mkpath(root);
        session = std::make_unique<Session>(root, true);
        const auto vaultPath = dir.path() + "/test.bmvault";
        const auto mailPath = dir.path() + "/test.bmmail";
        const auto pass = QByteArray("test-passphrase-123");
        session->coreVault().create(bridge::toStd(vaultPath), pass.toStdString());
        const auto id = session->coreVault().addMailboxKey();
        session->coreMailbox().create(bridge::toStd(mailPath), id,
                                      session->coreVault().mailboxKey(id));
        session->coreClient().bindMailboxToCache();
        owner = session->createRandomIdentity("Alice");
    }
};

static bmc::Identity makeTestIdentity(const std::string &name) {
    auto id = bmc::group::publicChan("ui-test-person-" + name, 1, 1);
    id.label = name;
    id.chan = false;
    return id;
}

static void putCacheObject(const QString &root, bmc::ByteView payload, int64_t received) {
    const auto path = bridge::toStd(root);
    auto *db = ntb_object_db_open(path.c_str());
    CHECK(db != nullptr);
    const auto hash = bmc::unhex(bmc::Protocol::inventoryHash(payload));
    const bool ok = ntb_object_db_save(db, hash.data(), payload.data(), payload.size(), received);
    ntb_object_db_close(db);
    CHECK(ok);
}

// Publishes a valid signed state broadcast for a group owned by `ownerId` directly into the
// node's cache and scans it so the group has a real state without waiting on PoW.
static QString publishState(TestEnv &env, const bmc::Identity &ownerId, const QString &title,
                            const QString &name, bmc::group::Kind kind,
                            const std::vector<bmc::IdentityRef> &extraMembers = {},
                            const std::vector<std::string> &admins = {}, int rev = 1,
                            int number = 1, bool requests = true, bool omitMemberKeys = false,
                            const std::vector<int> &memberDays = {},
                            const bmc::Bytes &serverId = {}, int64_t publishedOffsetSec = 0,
                            const std::string &doorCard = {}, const std::string &doorChecker = {}) {
    const auto now = bmc::now();
    const auto pub = now + publishedOffsetSec;
    const auto coord = bmc::group::coordinatorOf(ownerId, bridge::toStd(title));
    bmc::group::State st =
        bmc::group::newGroup(ownerId, coord, bridge::toStd(title), kind, now - 600);
    st.rev = rev;
    st.number = number;
    st.name = bridge::toStd(name);
    st.about = kind == bmc::group::Kind::Public ? "Public discussion" : "Private team chat";
    st.requests = requests;
    st.doorCard = doorCard;
    st.doorChecker = doorChecker;
    st.list.history = kind == bmc::group::Kind::Private;
    st.list.admins = admins;
    st.server = serverId;
    for (size_t i = 0; i < extraMembers.size(); ++i) {
        const auto &m = extraMembers[i];
        bmc::group::Member mem;
        mem.day = i < memberDays.size() ? memberDays[i] : int(now / 86400);
        mem.by = ownerId.address;
        if (kind == bmc::group::Kind::Private && !omitMemberKeys)
            mem.key = bmc::group::publicKeys(m).encryption;
        st.list.members[std::string(m.address)] = mem;
    }
    if (kind == bmc::group::Kind::Private) {
        std::vector<std::string> memberAddrs;
        for (const auto &[a, _] : st.list.members)
            memberAddrs.push_back(a);
        const auto chan = bmc::group::privateChan(coord, st.created, st.number, memberAddrs);
        bmc::group::ChanKeys ck;
        std::memcpy(ck.key.data(), chan.keys.data() + 32, 32);
        ck.signing = bmc::group::publicKey(bmc::ByteView(chan.keys.data(), 32));
        st.chan = std::move(ck);
    }

    const auto seal = bmc::group::Seal::draw();
    const auto body = bmc::group::writeState(st, coord, seal);
    const auto obj = bmc::Wire::encodeBroadcast(coord, {}, body, pub + bmc::group::kStateLife);
    putCacheObject(env.session->dataRoot(), obj, pub);
    env.session->coreClient().step(now, false, false);
    return bridge::fromStd(coord.address);
}

static void publishFirstState(TestEnv &env, const QString &title, const QString &name,
                              const std::vector<bmc::IdentityRef> &extraMembers = {},
                              const std::vector<std::string> &admins = {}) {
    const bmc::Identity *ownerId = nullptr;
    for (const auto &i : env.session->coreVault().identities())
        if (bridge::fromStd(i.address) == env.owner)
            ownerId = &i;
    CHECK(ownerId != nullptr);
    publishState(env, *ownerId, title, name, bmc::group::Kind::Private, extraMembers, admins);
}

static void testSessionAndCoreHooks() {
    TestEnv env;
    auto &s = *env.session;

    // 1. Invite letter in Inbox must not add stranger sender to address book.
    const auto stranger = makeTestIdentity("Stranger");
    bmc::group::Invite inv;
    inv.group = bmc::group::coordinatorOf(stranger, "Stranger Group").address;
    inv.title = "Stranger Group";
    inv.kind = bmc::group::Kind::Private;
    inv.token.assign(16, 0x42);
    const std::string invBody = "Join us\n" + bmc::group::writeInvite(inv);
    s.coreMailbox().store("inv-letter-1", stranger.address, bridge::toStd(env.owner), "Invite",
                          invBody, -1, "Inbox", "obj-1", "sig-1");
    CHECK(s.addArrivedPeople() == 0);
    CHECK(!s.isContact(bridge::fromStd(stranger.address)));
    const auto parsedInv = s.parseInboxInvite("inv-letter-1");
    CHECK(!parsedInv.isEmpty());
    CHECK(parsedInv["title"].toString() == "Stranger Group");

    // 2. Group creation + coordinator +name registration (never from user identity).
    const auto groupAddr = s.groupCreate(env.owner, "Core Team", "+coreteam", "Hello", true, true);
    CHECK(!groupAddr.isEmpty());
    CHECK(s.groupCoordinatorAddress(env.owner, "Core Team") == groupAddr);

    // Publish first state and verify coordinator identity & nickbot registration reply path.
    publishFirstState(env, "Core Team", "+coreteam");
    const auto botId = makeTestIdentity("Nickbot");
    const auto botAddr = bridge::fromStd(botId.address);
    QString err;
    CHECK(s.nicks().setBots({{botAddr, "TestBot"}}, &err));
    CHECK(s.nicks().registerGroupName(groupAddr, "+coreteam", botAddr).isEmpty());
    CHECK(s.nicks().groupRegistration(groupAddr)["state"].toString() == "waiting");
    // Ensure owner identity registration was NOT touched.
    CHECK(s.nicks().registration(env.owner)["state"].toString() == "none");

    // Deliver a signed nickbot reply addressed to the coordinator address.
    const auto *coord = s.coreClient().groups().coordinatorIdentity(s.coreMailbox(), s.coreVault(),
                                                                    bridge::toStd(groupAddr));
    CHECK(coord != nullptr);
    const auto replyText =
        std::string("Registered +coreteam\nnickbot: "
                    R"({"v":1,"cmd":"register","ok":true,"query":"+coreteam","nick":"+coreteam"})");
    const auto envMsg =
        bmc::Wire::encodeMessage(botId, bmc::Wire::publicIdentity(*coord), {},
                                 bmc::chatMessageBody(1, replyText), bmc::now() + 3600);
    putCacheObject(s.dataRoot(), envMsg, bmc::now());
    s.coreClient().step(bmc::now(), false, false);
    s.nicks().tick();
    CHECK(s.nicks().groupRegistration(groupAddr)["state"].toString() == "registered");
    CHECK(s.nicks().isGroupNameConfirmed(groupAddr, "+coreteam"));

    // 3. Duplicate name disambiguation.
    const auto dup1 = makeTestIdentity("SameName1");
    const auto dup2 = makeTestIdentity("SameName2");
    s.addContact(bridge::fromStd(dup1.address), "Pat");
    s.addContact(bridge::fromStd(dup2.address), "Pat");
    const auto dupAddr = s.groupCoordinatorAddress(env.owner, "Dup Room");
    CHECK(s.groupOpen(dupAddr, env.owner));
    publishFirstState(env, "Dup Room", {}, {dup1, dup2});
    const auto n1 = s.groupDisplayName(dupAddr, bridge::fromStd(dup1.address));
    const auto n2 = s.groupDisplayName(dupAddr, bridge::fromStd(dup2.address));
    CHECK(n1 != n2);
    CHECK(n1.contains(bridge::fromStd(dup1.address).right(6)));
    CHECK(n2.contains(bridge::fromStd(dup2.address).right(6)));

    // 4. Lock drops group memory cleanly.
    s.lock();
    CHECK(s.groups().isEmpty());
}

static void testDialogsAndPane() {
    TestEnv env;
    auto &s = *env.session;
    const auto bob = makeTestIdentity("Bob");
    const auto carol = makeTestIdentity("Carol");
    s.addContact(bridge::fromStd(bob.address), "Bob");
    s.addContact(bridge::fromStd(carol.address), "Carol");

    // NewGroupDialog validation + creation
    {
        NewGroupDialog dlg(s, false);
        auto *titleEdit = dlg.findChild<QLineEdit *>("newGroupTitle");
        auto *nameEdit = dlg.findChild<QLineEdit *>("newGroupName");
        auto *createBtn = dlg.findChild<QPushButton *>("newGroupCreateButton");
        CHECK(titleEdit && nameEdit && createBtn);
        CHECK(!createBtn->isEnabled());
        titleEdit->setText("Design Club");
        CHECK(createBtn->isEnabled());
        nameEdit->setText("badname");
        CHECK(!createBtn->isEnabled());
        nameEdit->setText("+designclub");
        CHECK(createBtn->isEnabled());
        createBtn->click();
        CHECK(!dlg.createdAddress().isEmpty());
    }
    const auto groupAddr = s.groupCoordinatorAddress(env.owner, "Design Club");
    publishFirstState(env, "Design Club", "+designclub", {bob, carol}, {bob.address});

    // RestoreGroupDialog computes exact live coordinator address
    {
        RestoreGroupDialog dlg(s, false);
        auto *titleEdit = dlg.findChild<QLineEdit *>("restoreGroupTitle");
        auto *coordLbl = dlg.findChild<QLabel *>("restoreCoordinatorAddress");
        CHECK(titleEdit && coordLbl);
        titleEdit->setText("Design Club");
        CHECK(coordLbl->text() == groupAddr);
    }

    // Store chat, post, reply, line, fold, and hidden message in GroupStore
    {
        bmc::GroupStore store(s.coreMailbox());
        const auto nowMs = bmc::now() * 1000;
        bmc::GroupMessage m1;
        m1.post = false;
        m1.author = bob.address;
        m1.body = "Hello everyone!";
        m1.time = nowMs - 5000;
        m1.arrived = bmc::now() - 5;
        m1.unread = true;
        m1.id = bmc::Bytes(32, 0x11);
        store.addMessage(bridge::toStd(groupAddr), m1);

        bmc::GroupMessage hidden;
        hidden.post = false;
        hidden.author = carol.address;
        hidden.body = "Hidden spam";
        hidden.time = nowMs - 4000;
        hidden.arrived = bmc::now() - 4;
        hidden.unread = false;
        hidden.hiddenBy = bob.address;
        hidden.id = bmc::Bytes(32, 0x22);
        store.addMessage(bridge::toStd(groupAddr), hidden);

        bmc::GroupMessage p1;
        p1.post = true;
        p1.author = bridge::toStd(env.owner);
        p1.subject = "Release 0.9.1";
        p1.body = "First line of release notes.\n\nMore details here.";
        p1.time = nowMs - 3000;
        p1.arrived = bmc::now() - 3;
        p1.unread = true;
        p1.id = bmc::Bytes(32, 0x33);
        store.addMessage(bridge::toStd(groupAddr), p1);

        bmc::GroupMessage p2;
        p2.post = true;
        p2.author = bob.address;
        p2.subject = "Re: Release 0.9.1";
        p2.body = "Looks great!";
        p2.time = nowMs - 2000;
        p2.arrived = bmc::now() - 2;
        p2.unread = false;
        p2.id = bmc::Bytes(32, 0x44);
        store.addMessage(bridge::toStd(groupAddr), p2);

        store.addLine(bridge::toStd(groupAddr),
                      {bmc::group::Change::Removed, carol.address, {}, nowMs - 1000});
        store.addFold(bridge::toStd(groupAddr), bmc::Bytes(32, 0x55), "obj-fold", "chan-1",
                      carol.address, bmc::now() / 86400, false, false, nowMs - 500);
    }

    // Unread counts include unmuted group chat + post unreads, and respect mutes
    CHECK(s.unreadCounts().chats == 2);
    s.setGroupMuted(groupAddr, false, true);
    CHECK(s.unreadCounts().chats == 1);
    s.setGroupMuted(groupAddr, false, false);
    CHECK(s.unreadCounts().chats == 2);

    // GroupPane UI checks
    GroupPane pane(s);
    pane.setGroup(groupAddr);
    CHECK(pane.findChild<QLabel *>("groupTitleLabel")->text() == "Design Club");
    CHECK(pane.findChild<QLabel *>("groupNameLabel")->text() == "+designclub");
    CHECK(!pane.findChild<QToolButton *>("groupConfirmNameButton")->isHidden());
    CHECK(pane.findChild<QPushButton *>("groupChatTabButton")->text().contains("1"));
    CHECK(pane.findChild<QPushButton *>("groupPostsTabButton")->text().contains("1"));
    CHECK(pane.findChild<QLabel *>("groupHiddenPlaceholder") != nullptr);
    CHECK(pane.findChild<QFrame *>("groupPostCard") != nullptr);
    CHECK(pane.findChild<QWidget *>("groupFoldRow") != nullptr);

    // Clicking Open on inline Post card switches to Posts tab and selects the post
    auto *openPostBtn = pane.findChild<QPushButton *>("groupPostCardOpenButton");
    CHECK(openPostBtn != nullptr);
    openPostBtn->click();
    CHECK(pane.currentTab() == 1);
    CHECK(pane.findChild<QLabel *>("groupPostSubject")->text() == "Release 0.9.1");

    // 4 KB chat cap triggers "Make it a post" bar
    pane.showTab(0);
    auto *input = pane.findChild<QPlainTextEdit *>("groupChatInput");
    auto *tooLong = pane.findChild<QWidget *>("groupTooLongBar");
    auto *sendBtn = pane.findChild<QPushButton *>("groupChatSendButton");
    CHECK(input && tooLong && sendBtn);
    input->setPlainText(QString(5000, 'a'));
    CHECK(!tooLong->isHidden());
    CHECK(!sendBtn->isEnabled());
    input->setPlainText("Short message");
    CHECK(tooLong->isHidden());
    CHECK(sendBtn->isEnabled());

    // GroupAboutDialog + GroupLimitsDialog + GroupUndoDialog checks
    {
        GroupAboutDialog about(s, groupAddr, false);
        CHECK(about.findChild<QLabel *>("aboutCoordinatorAddress")->text() == groupAddr);
        // Save button in Settings must be disabled when nothing changed
        CHECK(!about.findChild<QPushButton *>("settingsSaveButton")->isEnabled());
    }
    {
        GroupLimitsDialog ro(s, groupAddr, false);
        CHECK(ro.findChild<QPushButton *>("limitsSaveButton") == nullptr);
        CHECK(ro.findChild<QSpinBox *>("limitChatHour")->isReadOnly());

        GroupLimitsDialog rw(s, groupAddr, true);
        auto *saveBtn = rw.findChild<QPushButton *>("limitsSaveButton");
        auto *chatHour = rw.findChild<QSpinBox *>("limitChatHour");
        CHECK(saveBtn && chatHour);
        CHECK(!saveBtn->isEnabled()); // no-op save disabled
        chatHour->setValue(chatHour->value() + 5);
        CHECK(saveBtn->isEnabled());
        rw.findChild<QPushButton *>("limitsDefaultsButton")->click();
        CHECK(!saveBtn->isEnabled());
    }
    {
        GroupUndoDialog undo(s, groupAddr, bridge::fromStd(bob.address), "Bob");
        CHECK(undo.findChild<QLabel *>("undoPreviewLabel") != nullptr);
        CHECK(undo.findChild<QCheckBox *>("undoAlsoDismiss")->isChecked());
    }

    // GroupInvitesPane: contact vs stranger invites + Decline all
    {
        bmc::GroupStore store(s.coreMailbox());
        const auto stranger = makeTestIdentity("Stranger");
        bmc::GroupStore::Invitation i1;
        i1.me = bridge::toStd(env.owner);
        i1.group = bmc::group::coordinatorOf(bob, "Friends").address;
        i1.inviter = bob.address;
        i1.token.assign(16, 0x01);
        i1.title = "Friends";
        i1.until = bmc::now() + 86400;
        i1.sha.assign(32, 0x01);
        i1.subject = "Join Friends";
        i1.words = "Come hang out";
        store.addInvitation(i1);

        bmc::GroupStore::Invitation i2 = i1;
        i2.group = bmc::group::coordinatorOf(stranger, "Design Club").address; // duplicate title!
        i2.inviter = stranger.address;
        i2.token.assign(16, 0x02);
        i2.title = "Design Club";
        i2.sha.assign(32, 0x02);
        store.addInvitation(i2);

        GroupInvitesPane invPane(s);
        CHECK(invPane.findChild<QLabel *>("inviteDuplicateWarning") != nullptr);
        auto *declineAll = invPane.findChild<QPushButton *>("declineAllStrangersButton");
        CHECK(declineAll != nullptr);
        declineAll->click();
        // Contact invite survives; stranger invite declined.
        CHECK(s.groupInvitations().size() == 1);
        CHECK(s.groupInvitations().first().toMap()["inviter"].toString() ==
              bridge::fromStd(bob.address));
    }

    // DesktopWindow integration: Chats rail shows groups + Requests + New/Open group buttons.
    {
        DesktopWindow win(s);
        win.show();
        QCoreApplication::processEvents();
        if (auto *chatsBtn = win.findChild<QToolButton *>("folderIcon_Chats"))
            chatsBtn->click();
        QCoreApplication::processEvents();
        CHECK(win.findChild<QPushButton *>("newGroupButton") != nullptr);
        CHECK(win.findChild<QPushButton *>("openGroupButton") != nullptr);
        bool sawGroup = false, sawRequests = false;
        for (auto *row : win.findChildren<ChatRow *>()) {
            const auto key = row->property("key").toString();
            if (key == "group:" + groupAddr)
                sawGroup = true;
            if (key == "group-requests")
                sawRequests = true;
        }
        CHECK(sawGroup);
        CHECK(sawRequests);
    }
}

static void testPublicGroupsAndSwitching() {
    TestEnv env;
    auto &s = *env.session;
    const bmc::Identity *ownerId = nullptr;
    for (const auto &i : s.coreVault().identities())
        if (bridge::fromStd(i.address) == env.owner)
            ownerId = &i;
    CHECK(ownerId != nullptr);

    const auto bob = makeTestIdentity("PubBob");
    const auto carol = makeTestIdentity("PubCarol");
    const auto remoteOwner = makeTestIdentity("RemoteAlice");
    s.addContact(bridge::fromStd(bob.address), "Bob");
    s.addContact(bridge::fromStd(carol.address), "Carol");
    s.addContact(bridge::fromStd(remoteOwner.address), "RemoteAlice");

    // 1. NewGroupDialog Public radio hides history, adapts request label, and creates a public
    // group.
    QString createdPub;
    {
        NewGroupDialog dlg(s, false);
        auto *titleEdit = dlg.findChild<QLineEdit *>("newGroupTitle");
        auto *privRadio = dlg.findChild<QRadioButton *>("newGroupPrivateRadio");
        auto *pubRadio = dlg.findChild<QRadioButton *>("newGroupPublicRadio");
        auto *reqBox = dlg.findChild<QCheckBox *>("newGroupRequests");
        auto *histBox = dlg.findChild<QCheckBox *>("newGroupHistory");
        auto *createBtn = dlg.findChild<QPushButton *>("newGroupCreateButton");
        CHECK(titleEdit && privRadio && pubRadio && reqBox && histBox && createBtn);
        CHECK(privRadio->isChecked());
        CHECK(!histBox->isHidden());
        CHECK(reqBox->text().contains("join", Qt::CaseInsensitive));

        pubRadio->setChecked(true);
        CHECK(histBox->isHidden());
        CHECK(reqBox->text().contains("write", Qt::CaseInsensitive));
        titleEdit->setText("Town Square");
        createBtn->click();
        createdPub = dlg.createdAddress();
        CHECK(!createdPub.isEmpty());
    }
    publishState(env, *ownerId, "Town Square", "+townsq", bmc::group::Kind::Public, {bob});
    const auto pubInfo = s.groupInfo(createdPub);
    CHECK(pubInfo["isPublic"].toBool());
    CHECK(pubInfo["kind"].toString() == "public");
    CHECK(!pubInfo["isFollower"].toBool());

    // 2. OpenGroupDialog preview for a public group shows "Read", "Ask to write", and public
    // privacy wording.
    const auto remotePub = publishState(env, remoteOwner, "Public Forum", "+pubforum",
                                        bmc::group::Kind::Public, {bob});
    {
        OpenGroupDialog dlg(s, false);
        auto *target = dlg.findChild<QLineEdit *>("openGroupTarget");
        auto *findBtn = dlg.findChild<QPushButton *>("openGroupFindButton");
        auto *openBtn = dlg.findChild<QPushButton *>("openGroupOpenButton");
        auto *askBtn = dlg.findChild<QPushButton *>("openGroupAskButton");
        auto *preview = dlg.findChild<QLabel *>("openGroupPreview");
        auto *privacy = dlg.findChild<QLabel *>("openGroupPrivacy");
        CHECK(target && findBtn && openBtn && askBtn && preview && privacy);
        target->setText(remotePub);
        findBtn->click();
        QTest::qWait(1200); // let Session::tick() catch up the newly opened group's state
        CHECK(preview->text().contains("Public", Qt::CaseInsensitive));
        CHECK(openBtn->text() == "Read");
        CHECK(askBtn->text() == "Ask to write");
        CHECK(privacy->text().contains("open member list", Qt::CaseInsensitive));
        openBtn->click();
    }

    // 3. Follower UX: counts work, notifications stay silent, Ask to write bar in both Chat &
    // Posts tabs, full member list & Unfollow button in About dialog.
    const auto followInfo = s.groupInfo(remotePub);
    CHECK(followInfo["isPublic"].toBool());
    CHECK(followInfo["isFollower"].toBool());
    CHECK(!followInfo["isMember"].toBool());
    CHECK(followInfo["receives"].toBool());
    CHECK(followInfo["memberCount"].toInt() == 2);

    int soundSignals = 0;
    QObject::connect(&s, &Session::incomingChat, &s, [&] { ++soundSignals; });
    QTest::qWait(1200); // prime arrivals baseline
    soundSignals = 0;
    {
        bmc::GroupStore store(s.coreMailbox());
        const auto nowMs = bmc::now() * 1000;
        bmc::GroupMessage m;
        m.post = false;
        m.author = bob.address;
        m.body = "Welcome readers!";
        m.time = nowMs - 2000;
        m.arrived = bmc::now() - 2;
        m.unread = true;
        m.id = bmc::Bytes(32, 0x61);
        store.addMessage(bridge::toStd(remotePub), m);

        bmc::GroupMessage p;
        p.post = true;
        p.author = remoteOwner.address;
        p.subject = "Public Welcome";
        p.body = "Everyone can read this post.";
        p.time = nowMs - 1000;
        p.arrived = bmc::now() - 1;
        p.unread = true;
        p.id = bmc::Bytes(32, 0x62);
        store.addMessage(bridge::toStd(remotePub), p);
    }
    CHECK(s.unreadCounts().chats == 2);
    QTest::qWait(1200);       // let Session::tick() run checkGroupEvents()
    CHECK(soundSignals == 0); // followers get counts and no notifications

    // Verify members DO still get notifications in public groups they belong to.
    {
        bmc::GroupStore store(s.coreMailbox());
        bmc::GroupMessage m;
        m.post = false;
        m.author = bob.address;
        m.body = "Member ping";
        m.time = bmc::now() * 1000;
        m.arrived = bmc::now();
        m.unread = true;
        m.id = bmc::Bytes(32, 0x63);
        store.addMessage(bridge::toStd(createdPub), m);
    }
    QTest::qWait(1200);
    CHECK(soundSignals >= 1);

    {
        GroupPane pane(s);
        pane.setGroup(remotePub);
        CHECK(pane.findChild<QWidget *>("groupComposeBox")->isHidden());
        CHECK(!pane.findChild<QWidget *>("followerChatBar")->isHidden());
        CHECK(pane.findChild<QPushButton *>("followerChatAskButton")->isEnabled());

        pane.showTab(1);
        CHECK(pane.findChild<QPushButton *>("groupNewPostButton")->isHidden());
        CHECK(pane.findChild<QPushButton *>("groupPostReplyButton")->isHidden());
        CHECK(!pane.findChild<QWidget *>("followerPostsBar")->isHidden());
        CHECK(pane.findChild<QPushButton *>("followerPostsAskButton")->isEnabled());
    }
    {
        GroupAboutDialog about(s, remotePub, false);
        CHECK(about.findChild<QLabel *>("aboutKindMeta")->text().contains("Public"));
        CHECK(about.findChild<QPushButton *>("aboutUnfollowGroupButton") != nullptr);
        CHECK(about.findChild<QPushButton *>("aboutLeaveGroupButton") == nullptr);
        CHECK(about.findChild<QPushButton *>("aboutRemoveGroupButton") == nullptr);
        // Full member list is visible to followers in public groups.
        bool sawBob = false;
        for (auto *lbl : about.findChildren<QLabel *>())
            if (lbl->text().contains("Bob"))
                sawBob = true;
        CHECK(sawBob);
    }

    // 4. Public invite card in GroupInvitesPane shows public privacy note.
    {
        bmc::GroupStore store(s.coreMailbox());
        bmc::GroupStore::Invitation pubInv;
        pubInv.me = bridge::toStd(env.owner);
        pubInv.group = bmc::group::coordinatorOf(bob, "Open Talk").address;
        pubInv.inviter = bob.address;
        pubInv.token.assign(16, 0x77);
        pubInv.title = "Open Talk";
        pubInv.kind = bmc::group::Kind::Public;
        pubInv.until = bmc::now() + 86400;
        pubInv.sha.assign(32, 0x77);
        pubInv.subject = "Join Open Talk";
        pubInv.words = "Write with us";
        store.addInvitation(pubInv);

        GroupInvitesPane invPane(s);
        bool sawPublicNotice = false;
        for (auto *lbl : invPane.findChildren<QLabel *>())
            if (lbl->text().contains("Everybody will see your address."))
                sawPublicNotice = true;
        CHECK(sawPublicNotice);
    }

    // 5. Private -> Public switch: SwitchKindDialog warning & member removal + post-switch guards.
    const auto switchAddr = s.groupCreate(env.owner, "Switch Room", {}, "Going public", true, true);
    CHECK(!switchAddr.isEmpty());
    const int today = int(bmc::now() / 86400);
    publishState(env, *ownerId, "Switch Room", {}, bmc::group::Kind::Private, {bob, carol}, {}, 1,
                 1, true, false, {today - 10, today - 1});

    {
        GroupAboutDialog about(s, switchAddr, false, 3);
        auto *switchBtn = about.findChild<QPushButton *>("settingsSwitchKindButton");
        CHECK(switchBtn && switchBtn->text().contains("public", Qt::CaseInsensitive));
        CHECK(about.findChild<QCheckBox *>("settingsHistoryBox") != nullptr);
        CHECK(about.findChild<QPushButton *>("settingsChangeKeyButton") != nullptr);
    }
    {
        SwitchKindDialog dlg(s, switchAddr, true);
        auto *warn = dlg.findChild<QLabel *>("switchKindWarning");
        auto *list = dlg.findChild<QListWidget *>("switchKindMembersList");
        auto *confirm = dlg.findChild<QPushButton *>("switchKindConfirmButton");
        CHECK(warn && list && confirm);
        CHECK(warn->text().contains("Everybody will see the addresses of all members"));
        CHECK(list->count() == 3);
        // Newest member (Carol, today-1) must appear above older member (Bob, today-10).
        CHECK(list->item(0)->data(Qt::UserRole).toString() == bridge::fromStd(carol.address));
        // Owner item cannot be unchecked.
        for (int i = 0; i < list->count(); ++i) {
            if (list->item(i)->data(Qt::UserRole + 1).toString() == "owner")
                CHECK(!(list->item(i)->flags() & Qt::ItemIsUserCheckable));
        }
        // Uncheck Carol before confirming switch.
        list->item(0)->setCheckState(Qt::Unchecked);
        confirm->click();
    }
    bool sawRemoveCarol = false, sawSwitchOrder = false;
    for (const auto &v : s.groupOutgoing(switchAddr)) {
        const auto m = v.toMap();
        if (m["cmd"].toString() == "remove")
            sawRemoveCarol = true;
        if (m["cmd"].toString() == "order")
            sawSwitchOrder = true;
    }
    CHECK(sawRemoveCarol);
    CHECK(sawSwitchOrder);

    // Simulate the group after switching to Public: rev=2 Public state, Change::Public line,
    // a pre-switch private post, and a pending private chat failed with why="public".
    publishState(env, *ownerId, "Switch Room", {}, bmc::group::Kind::Public, {bob}, {}, 2, 2);
    const qint64 switchMs = s.groupInfo(switchAddr)["switchedToPublicAt"].toLongLong() > 0
                                ? s.groupInfo(switchAddr)["switchedToPublicAt"].toLongLong()
                                : (bmc::now() * 1000);
    {
        bmc::GroupStore store(s.coreMailbox());
        if (s.groupInfo(switchAddr)["switchedToPublicAt"].toLongLong() == 0)
            store.addLine(bridge::toStd(switchAddr),
                          {bmc::group::Change::Public, {}, {}, switchMs});

        bmc::GroupMessage oldPost;
        oldPost.post = true;
        oldPost.author = bob.address;
        oldPost.subject = "Secret Private Plan";
        oldPost.body = "Do not leak this!";
        oldPost.time = switchMs - 10000;
        oldPost.arrived = bmc::now() - 15;
        oldPost.unread = false;
        oldPost.id = bmc::Bytes(32, 0x81);
        store.addMessage(bridge::toStd(switchAddr), oldPost);

        bmc::group::Message draftMsg;
        draftMsg.cmd = bmc::group::Cmd::Chat;
        draftMsg.group = bridge::toStd(switchAddr);
        draftMsg.id = bmc::Bytes(8, 0x44);
        draftMsg.time = switchMs - 2000;
        draftMsg.body = "Private draft message";

        bmc::GroupOut stopped;
        stopped.group = bridge::toStd(switchAddr);
        stopped.cmd = bmc::group::Cmd::Chat;
        stopped.kind = bmc::group::Kind::Private;
        stopped.body = bmc::group::writeMessage(draftMsg);
        stopped.time = switchMs - 2000;
        stopped.state = bmc::GroupOut::State::Failed;
        stopped.why = bmc::GroupOut::Why::Public;
        store.addOut(stopped);
    }

    {
        GroupPane pane(s);
        pane.setGroup(switchAddr);
        // Composer warning visible until user writes in public.
        CHECK(!pane.findChild<QWidget *>("publicSwitchComposerNote")->isHidden());

        // Outgoing row stopped by public switch shows exact status & "Send" button.
        bool sawPublicStopText = false, sawSendBtn = false;
        for (auto *row : pane.findChildren<QFrame *>("groupOutgoingRow")) {
            for (auto *lbl : row->findChildren<QLabel *>())
                if (lbl->text().contains("Not sent: the group is public now"))
                    sawPublicStopText = true;
            if (auto *btn = row->findChild<QPushButton *>("groupOutgoingRetryButton"))
                if (btn->text() == "Send")
                    sawSendBtn = true;
        }
        CHECK(sawPublicStopText);
        CHECK(sawSendBtn);

        // Replying to a pre-switch private post must NOT quote its subject or body.
        pane.showTab(1);
        QString replySubj = "NOT_CHECKED";
        bool sawPrivateNote = false;
        QTimer::singleShot(0, &pane, [&] {
            if (auto *dlg = pane.findChild<QDialog *>("groupNewPostDialog")) {
                if (auto *se = dlg->findChild<QLineEdit *>("groupPostSubjectEdit"))
                    replySubj = se->text();
                sawPrivateNote = dlg->findChild<QLabel *>("groupPostNoteLabel") != nullptr;
                dlg->reject();
            }
        });
        auto *replyBtn = pane.findChild<QPushButton *>("groupPostReplyButton");
        CHECK(replyBtn != nullptr);
        replyBtn->click();
        CHECK(replySubj.isEmpty());
        CHECK(sawPrivateNote);

        // Settings tab hides history & Change key when public, offers Switch to private.
        GroupAboutDialog about(s, switchAddr, false, 3);
        CHECK(about.findChild<QCheckBox *>("settingsHistoryBox") == nullptr);
        CHECK(about.findChild<QPushButton *>("settingsChangeKeyButton") == nullptr);
        auto *switchPrivBtn = about.findChild<QPushButton *>("settingsSwitchKindButton");
        CHECK(switchPrivBtn && switchPrivBtn->text().contains("private", Qt::CaseInsensitive));

        // Once owner writes after switchMs, the composer warning disappears.
        bmc::GroupStore store(s.coreMailbox());
        bmc::GroupMessage afterMsg;
        afterMsg.post = false;
        afterMsg.author = bridge::toStd(env.owner);
        afterMsg.body = "First public message";
        afterMsg.time = switchMs + 1000;
        afterMsg.arrived = bmc::now();
        afterMsg.id = bmc::Bytes(32, 0x82);
        store.addMessage(bridge::toStd(switchAddr), afterMsg);
        pane.refresh();
        CHECK(pane.findChild<QWidget *>("publicSwitchComposerNote")->isHidden());
    }

    // 6. Public -> Private switch: 200-member cap enforcement, missing-key note, and former
    // follower banner.
    const auto bigPub = s.groupCreate(env.owner, "Big Public", {}, {}, true, false, true);
    std::vector<bmc::Identity> crowdIds;
    std::vector<bmc::IdentityRef> crowdRefs;
    crowdIds.reserve(201);
    crowdRefs.reserve(201);
    for (int i = 0; i < 201; ++i) {
        crowdIds.push_back(makeTestIdentity("Crowd" + std::to_string(i)));
        crowdRefs.push_back(crowdIds.back());
    }
    publishState(env, *ownerId, "Big Public", {}, bmc::group::Kind::Public, crowdRefs);
    {
        SwitchKindDialog dlg(s, bigPub, false);
        auto *warn = dlg.findChild<QLabel *>("switchKindWarning");
        auto *list = dlg.findChild<QListWidget *>("switchKindMembersList");
        auto *confirm = dlg.findChild<QPushButton *>("switchKindConfirmButton");
        CHECK(warn && list && confirm);
        CHECK(warn->text().contains("Earlier messages and posts stay public."));
        CHECK(list->count() == 202);
        CHECK(!confirm->isEnabled()); // 202 > 200 cap
        int unchecked = 0;
        for (int i = 0; i < list->count() && unchecked < 2; ++i) {
            if (list->item(i)->flags() & Qt::ItemIsUserCheckable) {
                list->item(i)->setCheckState(Qt::Unchecked);
                ++unchecked;
            }
        }
        CHECK(confirm->isEnabled()); // 200 <= 200 cap
    }

    // Former follower sees "This group is now private." + Ask to join button after Public->Private
    // (detected directly from bmclient receiving the closed private state).
    publishState(env, remoteOwner, "Public Forum", "+pubforum", bmc::group::Kind::Private, {bob},
                 {}, 2, 2, true);
    {
        GroupPane pane(s);
        pane.setGroup(remotePub);
        auto *banner = pane.findChild<QFrame *>("noReceiveBanner");
        CHECK(banner != nullptr);
        bool sawNowPrivate = false;
        for (auto *lbl : banner->findChildren<QLabel *>())
            if (lbl->text().contains("This group is now private."))
                sawNowPrivate = true;
        CHECK(sawNowPrivate);
        CHECK(banner->findChild<QPushButton *>("bannerAskToJoinButton") != nullptr);
    }

    // Member missing an encryption key after Public->Private shows "waiting for encryption key".
    const auto keyWaitAddr = s.groupCreate(env.owner, "Key Wait", {}, {}, true, true);
    publishState(env, *ownerId, "Key Wait", {}, bmc::group::Kind::Private, {bob}, {}, 1, 1, true,
                 true);
    {
        GroupAboutDialog about(s, keyWaitAddr, false, 1);
        bool sawWaitingKey = false;
        for (auto *lbl : about.findChildren<QLabel *>())
            if (lbl->text().contains("waiting for encryption key"))
                sawWaitingKey = true;
        CHECK(sawWaitingKey);
    }
}

static void testCoordinatorOnServer() {
    TestEnv env;
    auto &s = *env.session;
    const bmc::Identity *ownerId = nullptr;
    for (const auto &i : s.coreVault().identities())
        if (bridge::fromStd(i.address) == env.owner)
            ownerId = &i;
    CHECK(ownerId != nullptr);

    const auto bob = makeTestIdentity("SrvBob");
    s.addContact(bridge::fromStd(bob.address), "Bob");

    // 1. Owner opens CoordinatorDialog from Settings, sees exact Section 8 warning, and exports a
    // valid coordinator file.
    const auto groupAddr = s.groupCreate(env.owner, "Server Club", {}, "Always on", true, true);
    CHECK(!groupAddr.isEmpty());
    publishState(env, *ownerId, "Server Club", {}, bmc::group::Kind::Private, {bob});
    {
        GroupAboutDialog about(s, groupAddr, false, 3);
        auto *coordBtn = about.findChild<QPushButton *>("settingsCoordinatorButton");
        CHECK(coordBtn != nullptr && coordBtn->isEnabled());
        CHECK(about.findChild<QLabel *>("aboutServerNotice") == nullptr);
    }
    const QString savedPath = env.dir.path() + "/server-club-coord.json";
    {
        CoordinatorDialog dlg(s, groupAddr);
        auto *inApp = dlg.findChild<QRadioButton *>("coordInAppRadio");
        auto *onSrv = dlg.findChild<QRadioButton *>("coordOnServerRadio");
        auto *warn = dlg.findChild<QLabel *>("coordWarningLabel");
        auto *saveBtn = dlg.findChild<QPushButton *>("coordSaveFileButton");
        CHECK(inApp && onSrv && warn && saveBtn);
        CHECK(inApp->isChecked());
        CHECK(saveBtn->isHidden());
        CHECK(warn->text().contains("Whoever gets into the server runs this group for good"));
        onSrv->setChecked(true);
        CHECK(!saveBtn->isHidden());
        CHECK(dlg.saveFileTo(savedPath));
    }
    {
        QFile f(savedPath);
        CHECK(f.open(QIODevice::ReadOnly));
        const auto parsed = bmc::group::readServerFile(f.readAll().toStdString());
        CHECK(parsed.has_value());
        CHECK(bridge::fromStd(parsed->group) == groupAddr);
    }

    // 2. Private group running on a server shows notice in Details; 15-day silent server shows
    // GroupPane banner with "Run it here".
    const bmc::Bytes srvId = {9, 8, 7, 6, 5, 4, 3, 2};
    publishState(env, *ownerId, "Server Club", {}, bmc::group::Kind::Private, {bob}, {}, 2, 1, true,
                 false, {}, srvId, -16 * 86400);
    const auto srvInfo = s.groupInfo(groupAddr);
    CHECK(srvInfo["serverRun"].toBool());
    CHECK(!srvInfo["runsHere"].toBool());
    CHECK(srvInfo["serverSilentDays"].toInt() >= 15);
    {
        GroupAboutDialog about(s, groupAddr, false, 0);
        auto *srvNotice = about.findChild<QLabel *>("aboutServerNotice");
        CHECK(srvNotice != nullptr);
        CHECK(srvNotice->text().contains("read this private group"));
        auto *coordStatus = about.findChild<QLabel *>("aboutCoordinatorStatus");
        CHECK(coordStatus != nullptr && coordStatus->text().contains("silent"));
    }
    {
        GroupPane pane(s);
        pane.setGroup(groupAddr);
        auto *banner = pane.findChild<QFrame *>("serverSilentBanner");
        CHECK(banner != nullptr);
        auto *runBtn = banner->findChild<QPushButton *>("bannerRunHereButton");
        CHECK(runBtn != nullptr);
        runBtn->click();
    }

    // 3. Public group on a server does NOT show the private-group server readability warning.
    const auto pubSrvAddr =
        s.groupCreate(env.owner, "Public Server Club", {}, {}, true, false, true);
    publishState(env, *ownerId, "Public Server Club", {}, bmc::group::Kind::Public, {bob}, {}, 1, 1,
                 true, false, {}, srvId);
    {
        GroupAboutDialog about(s, pubSrvAddr, false, 0);
        CHECK(about.findChild<QLabel *>("aboutServerNotice") == nullptr);
    }
}

static QString gAppboxBin;

static void testGroupDoor() {
    TestEnv env;
    auto &s = *env.session;
    if (!gAppboxBin.isEmpty())
        s.setAppboxProgram(gAppboxBin);

    const bmc::Identity *ownerId = nullptr;
    for (const auto &i : s.coreVault().identities())
        if (bridge::fromStd(i.address) == env.owner)
            ownerId = &i;
    CHECK(ownerId != nullptr);

    const auto groupAddr = s.groupCreate(env.owner, "Door Guild", {}, "Gated club", true, true);
    CHECK(!groupAddr.isEmpty());
    publishState(env, *ownerId, "Door Guild", {}, bmc::group::Kind::Private);

    // 1. Settings tab exposes Door… button; owner edits rules, questions, and JS checker, tests it
    // via real sandboxed --appbox, and saves an Order containing doorCard + doorChecker.
    {
        GroupAboutDialog about(s, groupAddr, false, 3);
        auto *doorBtn = about.findChild<QPushButton *>("settingsDoorButton");
        CHECK(doorBtn != nullptr && doorBtn->isEnabled());
    }
    const QString checkerJs = QStringLiteral(
        "function check(req) {\n"
        "  if (req.values.q1 === 'boom') throw new Error('boom');\n"
        "  if (req.values.q1 === 'open-sesame') return { show: true, note: 'Passphrase ok' };\n"
        "  return { show: false, note: 'Missing passphrase' };\n"
        "}");
    {
        GroupDoorDialog dlg(s, groupAddr, true);
        auto *rules = dlg.findChild<QPlainTextEdit *>("doorRulesEdit");
        auto *addQ = dlg.findChild<QPushButton *>("doorAddQuestionButton");
        auto *checker = dlg.findChild<QPlainTextEdit *>("doorCheckerEdit");
        auto *testBtn = dlg.findChild<QPushButton *>("doorTestCheckerButton");
        auto *testLbl = dlg.findChild<QLabel *>("doorTestResultLabel");
        auto *saveBtn = dlg.findChild<QPushButton *>("doorSaveButton");
        CHECK(rules && addQ && checker && testBtn && testLbl && saveBtn);

        rules->setPlainText("Welcome! Please answer below.");
        addQ->click();
        auto *q0Label = dlg.findChild<QLineEdit *>("doorQuestionLabel_0");
        CHECK(q0Label != nullptr);
        q0Label->setText("Passphrase");
        addQ->click();
        auto *q1Type = dlg.findChild<QComboBox *>("doorQuestionType_1");
        auto *q1Label = dlg.findChild<QLineEdit *>("doorQuestionLabel_1");
        auto *q1Opts = dlg.findChild<QLineEdit *>("doorQuestionOptions_1");
        CHECK(q1Type && q1Label && q1Opts);
        q1Type->setCurrentIndex(1); // Single choice
        q1Label->setText("Role");
        q1Opts->setText("Reader, Builder");

        checker->setPlainText(checkerJs);
        testBtn->click();
        CHECK(!testLbl->isHidden());
        CHECK(testLbl->text().contains("Missing passphrase"));

        CHECK(saveBtn->isEnabled());
        saveBtn->click();
    }

    // Grab the queued Order's doorCard and doorChecker and publish state rev 2 with them.
    std::string doorCardJson, doorCheckerStr;
    {
        bmc::GroupStore store(s.coreMailbox());
        for (const auto &row : store.outs(bridge::toStd(groupAddr))) {
            if (row.cmd == bmc::group::Cmd::Order) {
                const auto msg = bmc::group::readMessage(row.body);
                if (msg && msg->order.doorCard) {
                    doorCardJson = *msg->order.doorCard;
                    if (msg->order.doorChecker)
                        doorCheckerStr = *msg->order.doorChecker;
                }
            }
        }
    }
    CHECK(!doorCardJson.empty());
    CHECK(!doorCheckerStr.empty());
    publishState(env, *ownerId, "Door Guild", {}, bmc::group::Kind::Private, {}, {}, 2, 1, true,
                 false, {}, {}, 10, doorCardJson, doorCheckerStr);

    // 2. Deliver three signed join requests to the coordinator: good (show:true), spam
    // (show:false), and broken (throws -> shown with "The check failed").
    const auto coord = bmc::group::coordinatorOf(*ownerId, "Door Guild");
    const auto goodId = makeTestIdentity("DoorGood");
    const auto spamId = makeTestIdentity("DoorSpam");
    const auto failId = makeTestIdentity("DoorFail");
    const auto now = bmc::now();
    const auto deliverReq = [&](const bmc::Identity &who, const std::string &vals) {
        bmc::group::Message req;
        req.cmd = bmc::group::Cmd::Request;
        req.group = coord.address;
        req.values = vals;
        const auto obj = bmc::Wire::encodeMessage(who, bmc::Wire::publicIdentity(coord), "",
                                                  bmc::group::writeMessage(req), now + 7 * 86400);
        putCacheObject(s.dataRoot(), obj, now);
    };
    deliverReq(goodId, R"({"q1":"open-sesame","q2":"o2"})");
    deliverReq(spamId, R"({"q1":"buy-coins","q2":"o1"})");
    deliverReq(failId, R"({"q1":"boom","q2":"o1"})");
    s.coreClient().step(now, false, false);

    // Verify Waiting tab shows good + broken with notes, and puts spam into folded Set aside by
    // the check where Allow still works!
    const auto reqs = s.groupRequests(groupAddr);
    CHECK(reqs.size() == 3);
    int visible = 0, aside = 0;
    bool sawGoodNote = false, sawFailNote = false, sawAnswers = false;
    for (const auto &v : reqs) {
        const auto m = v.toMap();
        if (m["setAside"].toBool())
            ++aside;
        else
            ++visible;
        if (m["person"].toString() == bridge::fromStd(goodId.address)) {
            sawGoodNote = m["note"].toString() == "Passphrase ok";
            sawAnswers = m["answersText"].toString().contains("Passphrase: open-sesame") &&
                         m["answersText"].toString().contains("Role: Builder");
        }
        if (m["person"].toString() == bridge::fromStd(failId.address))
            sawFailNote = m["note"].toString() == "The check failed";
    }
    CHECK(visible == 2);
    CHECK(aside == 1);
    CHECK(sawGoodNote);
    CHECK(sawFailNote);
    CHECK(sawAnswers);

    {
        GroupAboutDialog about(s, groupAddr, false, 2); // Waiting tab
        auto *toggle = about.findChild<QToolButton *>("setAsideToggleButton");
        auto *asideBox = about.findChild<QWidget *>("setAsideContainer");
        CHECK(toggle != nullptr && asideBox != nullptr);
        CHECK(toggle->text().contains("(1)"));
        CHECK(asideBox->isHidden());
        toggle->click();
        CHECK(!asideBox->isHidden());
        auto *allowAside = asideBox->findChild<QPushButton *>("setAsideAllowRequestButton");
        CHECK(allowAside != nullptr);
        allowAside->click();
    }
    // After clicking Allow on the set-aside applicant, they are no longer in set-aside!
    int asideAfter = 0;
    for (const auto &v : s.groupRequests(groupAddr))
        if (v.toMap()["setAside"].toBool())
            ++asideAfter;
    CHECK(asideAfter == 0);

    // 3. Outsider opens a second session, sees the open door card of the private group (box
    // closed!) rendered in OpenGroupDialog via CardView without running any JS, fills q1, and
    // submits via the door card's button!
    TestEnv outsider;
    auto &os = *outsider.session;
    // Copy the private state broadcast into the outsider's cache.
    const auto stateObjs = s.coreClient().cache().after(0, 500);
    for (const auto &o : stateObjs) {
        if (const auto h = bmc::Wire::header(o.payload); h && h->type == 3)
            putCacheObject(os.dataRoot(), o.payload, o.received);
    }
    {
        OpenGroupDialog dlg(os, false);
        auto *target = dlg.findChild<QLineEdit *>("openGroupTarget");
        auto *findBtn = dlg.findChild<QPushButton *>("openGroupFindButton");
        auto *doorCard = dlg.findChild<CardView *>("openGroupDoorCard");
        auto *doorScroll = dlg.findChild<QWidget *>("openGroupDoorScroll");
        CHECK(target && findBtn && doorCard && doorScroll);
        target->setText(groupAddr);
        findBtn->click();
        os.coreClient().step(now, false, false);
        // Trigger refreshPreview after scan reads the open state header.
        QMetaObject::invokeMethod(&os, "groupsChanged");
        QCoreApplication::processEvents();
        CHECK(!doorScroll->isHidden());
        // Fill the text field inside CardView and click the door's Ask to join button.
        auto *field = doorCard->findChild<QLineEdit *>();
        auto *submit = doorCard->findChild<QPushButton *>();
        CHECK(field != nullptr && submit != nullptr);
        field->setText("open-sesame");
        submit->click();
    }
    // Verify outsider queued a Cmd::Request with JSON values!
    bool queuedDoorReq = false;
    {
        bmc::GroupStore store(os.coreMailbox());
        for (const auto &row : store.outs(bridge::toStd(groupAddr))) {
            if (row.cmd == bmc::group::Cmd::Request) {
                const auto msg = bmc::group::readMessage(row.body);
                if (msg && msg->values.find("open-sesame") != std::string::npos)
                    queuedDoorReq = true;
            }
        }
    }
    CHECK(queuedDoorReq);

    // 4. Public group door displays the public-group visibility warning in OpenGroupDialog.
    const auto pubAddr =
        s.groupCreate(env.owner, "Public Door", {}, "Open club", true, false, true);
    publishState(env, *ownerId, "Public Door", {}, bmc::group::Kind::Public, {}, {}, 1, 1, true,
                 false, {}, {}, 20, doorCardJson, {});
    for (const auto &o : s.coreClient().cache().after(0, 500)) {
        if (const auto h = bmc::Wire::header(o.payload); h && h->type == 3)
            putCacheObject(os.dataRoot(), o.payload, o.received);
    }
    {
        OpenGroupDialog dlg(os, false);
        auto *target = dlg.findChild<QLineEdit *>("openGroupTarget");
        auto *findBtn = dlg.findChild<QPushButton *>("openGroupFindButton");
        auto *privacy = dlg.findChild<QLabel *>("openGroupPrivacy");
        CHECK(target && findBtn && privacy);
        target->setText(pubAddr);
        findBtn->click();
        os.coreClient().step(now, false, false);
        QMetaObject::invokeMethod(&os, "groupsChanged");
        QCoreApplication::processEvents();
        CHECK(privacy->text().contains("In a public group, everybody can read your answers."));
    }
}

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    if (argc > 1)
        gAppboxBin = QString::fromLocal8Bit(argv[1]);
    testSessionAndCoreHooks();
    testDialogsAndPane();
    testPublicGroupsAndSwitching();
    testCoordinatorOnServer();
    testGroupDoor();
    if (gFailures == 0)
        std::cout << "PASS: groups_ui_tests\n";
    return gFailures ? 1 : 0;
}
