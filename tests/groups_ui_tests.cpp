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
#include <QSpinBox>
#include <QTemporaryDir>
#include <QToolButton>
#include <bmc/chat_format.h>
#include <bmc/clock.h>
#include <bmc/group_keys.h>
#include <bmc/group_message.h>
#include <bmc/group_next.h>
#include <bmc/group_seal.h>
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

// Publishes a valid signed state broadcast for a group owned by `env.owner` directly into the
// node's cache and scans it so the group has a real first state without waiting on PoW.
static void publishFirstState(TestEnv &env, const QString &title, const QString &name,
                              const std::vector<bmc::IdentityRef> &extraMembers = {},
                              const std::vector<std::string> &admins = {}) {
    const auto now = bmc::now();
    const bmc::Identity *ownerId = nullptr;
    for (const auto &i : env.session->coreVault().identities())
        if (bridge::fromStd(i.address) == env.owner)
            ownerId = &i;
    CHECK(ownerId != nullptr);
    const auto coord = bmc::group::coordinatorOf(*ownerId, bridge::toStd(title));
    bmc::group::State st = bmc::group::newGroup(*ownerId, coord, bridge::toStd(title),
                                                bmc::group::Kind::Private, now - 60);
    st.rev = 1;
    st.name = bridge::toStd(name);
    st.about = "Private team chat";
    st.requests = true;
    st.list.history = true;
    st.list.admins = admins;
    for (const auto &m : extraMembers) {
        bmc::group::Member mem;
        mem.day = int(now / 86400);
        mem.by = ownerId->address;
        mem.key = bmc::group::publicKeys(m).encryption;
        st.list.members[std::string(m.address)] = mem;
    }
    std::vector<std::string> memberAddrs;
    for (const auto &[a, _] : st.list.members)
        memberAddrs.push_back(a);
    const auto chan = bmc::group::privateChan(coord, st.created, st.number, memberAddrs);
    bmc::group::ChanKeys ck;
    std::memcpy(ck.key.data(), chan.keys.data() + 32, 32);
    ck.signing = bmc::group::publicKey(bmc::ByteView(chan.keys.data(), 32));
    st.chan = std::move(ck);

    const auto seal = bmc::group::Seal::draw();
    const auto body = bmc::group::writeState(st, coord, seal);
    const auto obj = bmc::Wire::encodeBroadcast(coord, {}, body, now + bmc::group::kStateLife);
    putCacheObject(env.session->dataRoot(), obj, now);
    env.session->coreClient().step(now, false, false);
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

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    testSessionAndCoreHooks();
    testDialogsAndPane();
    if (gFailures == 0)
        std::cout << "PASS: groups_ui_tests\n";
    return gFailures ? 1 : 0;
}
