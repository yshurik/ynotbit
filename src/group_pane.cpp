#include "group_pane.h"
#include "card_view.h"
#include "group_about_dialog.h"
#include "letter_document.h"
#include "letter_render.h"
#include "markdown_edit.h"
#include "nick_client.h"
#include "post_box.h"
#include "session.h"
#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDateTime>
#include <QDialog>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLocale>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSplitter>
#include <QStackedWidget>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>
#include <bmc/card.h>
#include <bmc/clock.h>
#include <bmc/group_message.h>
#include <bmc/group_state.h>

namespace bm {
namespace {
void clearBox(QLayout *layout) {
    while (auto item = layout->takeAt(0)) {
        if (auto w = item->widget())
            delete w;
        else if (auto sub = item->layout())
            clearBox(sub);
        delete item;
    }
}

QString shortTime(qint64 ms) {
    const auto dt = QDateTime::fromMSecsSinceEpoch(ms);
    const QLocale loc;
    if (dt.date() == QDate::currentDate())
        return loc.toString(dt.time(), QLocale::ShortFormat);
    return loc.toString(dt, QLocale::ShortFormat);
}

QString baseSubject(const QString &subject) {
    QString s = subject.trimmed();
    while (s.startsWith("Re:", Qt::CaseInsensitive))
        s = s.mid(3).trimmed();
    return s;
}

QFrame *makeBanner(const QString &objectName, const QString &text, const QString &bg,
                   const QString &fg, QWidget *action = nullptr, QWidget *action2 = nullptr) {
    auto frame = new QFrame;
    frame->setObjectName(objectName);
    frame->setStyleSheet(
        QString("QFrame#%1{background:%2;border-radius:6px;padding:4px 8px;}").arg(objectName, bg));
    auto hl = new QHBoxLayout(frame);
    hl->setContentsMargins(10, 6, 10, 6);
    hl->setSpacing(8);
    auto lbl = new QLabel(text);
    lbl->setWordWrap(true);
    lbl->setStyleSheet(QString("color:%1;font-size:12px;").arg(fg));
    hl->addWidget(lbl, 1);
    if (action)
        hl->addWidget(action);
    if (action2)
        hl->addWidget(action2);
    return frame;
}
} // namespace

GroupPane::GroupPane(Session &session, QWidget *parent) : QWidget(parent), session_(session) {
    setObjectName("groupPane");
    auto outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);

    // Header
    auto header = new QWidget;
    header->setObjectName("groupHeader");
    auto hl = new QHBoxLayout(header);
    hl->setContentsMargins(14, 8, 14, 8);
    hl->setSpacing(8);

    lockIcon_ = new QLabel;
    hl->addWidget(lockIcon_);

    titleLabel_ = new QLabel;
    titleLabel_->setObjectName("groupTitleLabel");
    titleLabel_->setStyleSheet("font-size:15px;font-weight:700;");
    hl->addWidget(titleLabel_);

    nameLabel_ = new QLabel;
    nameLabel_->setObjectName("groupNameLabel");
    nameLabel_->setStyleSheet("color:palette(link);font-weight:600;");
    hl->addWidget(nameLabel_);

    confirmNameBtn_ = new QToolButton;
    confirmNameBtn_->setObjectName("groupConfirmNameButton");
    confirmNameBtn_->setText("?");
    confirmNameBtn_->setFixedSize(22, 22);
    confirmNameBtn_->setToolTip(
        tr("This name has not been confirmed by a nickbot yet. Click to ask."));
    confirmNameBtn_->hide();
    connect(confirmNameBtn_, &QToolButton::clicked, this, [this] {
        const auto name = nameLabel_->text().trimmed();
        if (name.isEmpty())
            return;
        const auto problem = session_.nicks().lookupGroupAddress(name);
        if (!problem.isEmpty())
            QMessageBox::information(this, tr("Check group name"), problem);
        else
            confirmNameBtn_->setEnabled(false);
    });
    hl->addWidget(confirmNameBtn_);

    hl->addSpacing(8);

    chatTabBtn_ = new QPushButton(tr("Chat"));
    chatTabBtn_->setObjectName("groupChatTabButton");
    chatTabBtn_->setCheckable(true);
    chatTabBtn_->setChecked(true);
    postsTabBtn_ = new QPushButton(tr("Posts"));
    postsTabBtn_->setObjectName("groupPostsTabButton");
    postsTabBtn_->setCheckable(true);
    connect(chatTabBtn_, &QPushButton::clicked, this, [this] { showTab(0); });
    connect(postsTabBtn_, &QPushButton::clicked, this, [this] { showTab(1); });
    hl->addWidget(chatTabBtn_);
    hl->addWidget(postsTabBtn_);

    hl->addStretch();

    newPostBtn_ = new QPushButton(tr("New post"));
    newPostBtn_->setObjectName("groupNewPostButton");
    newPostBtn_->hide();
    connect(newPostBtn_, &QPushButton::clicked, this, [this] { openNewPostDialog(); });
    hl->addWidget(newPostBtn_);

    aboutBtn_ = new QPushButton(tr("About…"));
    aboutBtn_->setObjectName("groupAboutButton");
    connect(aboutBtn_, &QPushButton::clicked, this, [this] { openAboutDialog(0); });
    hl->addWidget(aboutBtn_);

    outer->addWidget(header);

    // Status banners holder
    auto bannersWidget = new QWidget;
    bannersLayout_ = new QVBoxLayout(bannersWidget);
    bannersLayout_->setContentsMargins(14, 2, 14, 4);
    bannersLayout_->setSpacing(4);
    outer->addWidget(bannersWidget);

    stack_ = new QStackedWidget;
    outer->addWidget(stack_, 1);

    // --- Tab 0: Chat ---
    auto chatPage = new QWidget;
    auto chatPageLayout = new QVBoxLayout(chatPage);
    chatPageLayout->setContentsMargins(0, 0, 0, 0);
    chatPageLayout->setSpacing(0);

    chatScroll_ = new QScrollArea;
    chatScroll_->setObjectName("groupChatScroll");
    chatScroll_->setWidgetResizable(true);
    chatScroll_->setFrameShape(QFrame::NoFrame);
    auto chatHolder = new QWidget;
    chatLayout_ = new QVBoxLayout(chatHolder);
    chatLayout_->setContentsMargins(14, 8, 14, 8);
    chatLayout_->setSpacing(6);
    chatScroll_->setWidget(chatHolder);
    chatPageLayout->addWidget(chatScroll_, 1);

    // 4 KB cap -> "Make it a post" bar
    tooLongBar_ = new QWidget;
    tooLongBar_->setObjectName("groupTooLongBar");
    auto tl = new QHBoxLayout(tooLongBar_);
    tl->setContentsMargins(14, 4, 14, 4);
    tooLongLabel_ = new QLabel;
    tooLongLabel_->setStyleSheet("color:#c98a1e;font-size:12px;");
    makePostBtn_ = new QPushButton(tr("Make it a post"));
    makePostBtn_->setObjectName("groupMakePostButton");
    connect(makePostBtn_, &QPushButton::clicked, this, [this] {
        const auto text = composer_->toPlainText();
        const auto subj = PostBox::subjectOf(text);
        openNewPostDialog(subj, text);
    });
    tl->addWidget(tooLongLabel_, 1);
    tl->addWidget(makePostBtn_);
    tooLongBar_->hide();
    chatPageLayout->addWidget(tooLongBar_);

    // Chat composer
    composeBox_ = new QWidget;
    composeBox_->setObjectName("groupComposeBox");
    auto cl = new QHBoxLayout(composeBox_);
    cl->setContentsMargins(14, 8, 14, 10);
    cl->setSpacing(8);
    composer_ = new QPlainTextEdit;
    composer_->setObjectName("groupChatInput");
    composer_->setPlaceholderText(tr("Write a message…"));
    composer_->setFixedHeight(58);
    composer_->installEventFilter(this);
    sendBtn_ = new QPushButton(tr("Send"));
    sendBtn_->setObjectName("groupChatSendButton");
    sendBtn_->setEnabled(false);
    connect(composer_, &QPlainTextEdit::textChanged, this, &GroupPane::updateComposerState);
    connect(sendBtn_, &QPushButton::clicked, this, &GroupPane::sendChat);
    cl->addWidget(composer_, 1);
    cl->addWidget(sendBtn_);

    publicSwitchNote_ = new QFrame;
    publicSwitchNote_->setObjectName("publicSwitchComposerNote");
    publicSwitchNote_->setStyleSheet(
        "QFrame#publicSwitchComposerNote{background:#fff4db;border-radius:6px;}");
    auto psnl = new QHBoxLayout(publicSwitchNote_);
    psnl->setContentsMargins(10, 5, 10, 5);
    auto psnLbl = new QLabel(
        tr("The group is public now: anyone can see your address in the list and read what you "
           "write."));
    psnLbl->setWordWrap(true);
    psnLbl->setStyleSheet("color:#7a4f00;font-size:12px;");
    psnl->addWidget(psnLbl);
    publicSwitchNote_->hide();
    chatPageLayout->addWidget(publicSwitchNote_);

    chatPageLayout->addWidget(composeBox_);

    // Follower bar on Chat tab (where composer would be)
    followerChatBar_ = new QWidget;
    followerChatBar_->setObjectName("followerChatBar");
    auto fcbl = new QHBoxLayout(followerChatBar_);
    fcbl->setContentsMargins(14, 8, 14, 10);
    fcbl->setSpacing(8);
    followerChatLabel_ = new QLabel;
    followerChatLabel_->setWordWrap(true);
    followerChatLabel_->setStyleSheet("color:palette(mid);font-size:12px;");
    followerChatAskBtn_ = new QPushButton(tr("Ask to write"));
    followerChatAskBtn_->setObjectName("followerChatAskButton");
    connect(followerChatAskBtn_, &QPushButton::clicked, this, [this] { openAskDialog(true); });
    fcbl->addWidget(followerChatLabel_, 1);
    fcbl->addWidget(followerChatAskBtn_);
    followerChatBar_->hide();
    chatPageLayout->addWidget(followerChatBar_);

    stack_->addWidget(chatPage);

    // --- Tab 1: Posts ---
    auto postsPage = new QWidget;
    auto postsPageLayout = new QVBoxLayout(postsPage);
    postsPageLayout->setContentsMargins(0, 0, 0, 0);
    postsPageLayout->setSpacing(0);

    auto postsSplit = new QSplitter(Qt::Horizontal);
    postsSplit->setObjectName("groupPostsSplit");

    postList_ = new QListWidget;
    postList_->setObjectName("groupPostList");
    postList_->setMinimumWidth(220);
    connect(postList_, &QListWidget::currentRowChanged, this, [this](int) { showSelectedPost(); });
    postsSplit->addWidget(postList_);

    auto postReader = new QWidget;
    auto prl = new QVBoxLayout(postReader);
    prl->setContentsMargins(12, 8, 12, 10);
    prl->setSpacing(6);

    auto postTop = new QHBoxLayout;
    postSubject_ = new QLabel;
    postSubject_->setObjectName("groupPostSubject");
    postSubject_->setStyleSheet("font-size:15px;font-weight:700;");
    postSubject_->setWordWrap(true);
    postReplyBtn_ = new QPushButton(tr("Reply"));
    postReplyBtn_->setObjectName("groupPostReplyButton");
    postReplyBtn_->hide();
    connect(postReplyBtn_, &QPushButton::clicked, this, [this] {
        qint64 postTime = 0;
        for (const auto &v : postsCache_)
            if (v.toMap()["seq"].toLongLong() == selectedPostSeq_) {
                postTime = v.toMap()["time"].toLongLong();
                break;
            }
        // Section 9: replying to an earlier private post after the group became public opens a
        // fresh post without the private subject or text.
        if (isPublic_ && switchedToPublicAt_ > 0 && postTime < switchedToPublicAt_) {
            openNewPostDialog(
                {}, {},
                tr("That post was written while the group was private, so its subject and text "
                   "were not quoted."));
            return;
        }
        const auto subj = postSubject_->text().trimmed();
        const auto replySubj =
            subj.startsWith("Re:", Qt::CaseInsensitive) ? subj : QString("Re: ") + subj;
        openNewPostDialog(replySubj, {});
    });
    postHideBtn_ = new QPushButton(tr("Hide for everyone"));
    postHideBtn_->setObjectName("groupPostHideButton");
    postHideBtn_->hide();
    connect(postHideBtn_, &QPushButton::clicked, this, [this] {
        for (const auto &v : postsCache_) {
            const auto m = v.toMap();
            if (m["seq"].toLongLong() == selectedPostSeq_) {
                const bool isHidden = !m["hiddenBy"].toString().isEmpty();
                session_.groupHideMessage(group_, m["idHex"].toString(), !isHidden);
                refresh();
                break;
            }
        }
    });
    postTop->addWidget(postSubject_, 1);
    postTop->addWidget(postReplyBtn_);
    postTop->addWidget(postHideBtn_);
    prl->addLayout(postTop);

    postMeta_ = new QLabel;
    postMeta_->setObjectName("groupPostMeta");
    postMeta_->setStyleSheet("color:palette(mid);font-size:12px;");
    prl->addWidget(postMeta_);

    postBody_ = new LetterView;
    postBody_->setObjectName("groupPostBody");
    postBody_->setDocument(new SafeDocument(postBody_));
    postBody_->setOpenLinks(false);
    connect(postBody_, &QTextBrowser::anchorClicked, this,
            [this](const QUrl &url) { emit linkClicked(url); });
    prl->addWidget(postBody_, 1);

    postsSplit->addWidget(postReader);
    postsSplit->setStretchFactor(0, 1);
    postsSplit->setStretchFactor(1, 2);
    postsPageLayout->addWidget(postsSplit, 1);

    // Follower bar on Posts tab as well (Section 13: Ask to write in both tabs)
    followerPostsBar_ = new QWidget;
    followerPostsBar_->setObjectName("followerPostsBar");
    auto fpbl = new QHBoxLayout(followerPostsBar_);
    fpbl->setContentsMargins(14, 8, 14, 10);
    fpbl->setSpacing(8);
    followerPostsLabel_ = new QLabel;
    followerPostsLabel_->setWordWrap(true);
    followerPostsLabel_->setStyleSheet("color:palette(mid);font-size:12px;");
    followerPostsAskBtn_ = new QPushButton(tr("Ask to write"));
    followerPostsAskBtn_->setObjectName("followerPostsAskButton");
    connect(followerPostsAskBtn_, &QPushButton::clicked, this, [this] { openAskDialog(true); });
    fpbl->addWidget(followerPostsLabel_, 1);
    fpbl->addWidget(followerPostsAskBtn_);
    followerPostsBar_->hide();
    postsPageLayout->addWidget(followerPostsBar_);

    stack_->addWidget(postsPage);
}

bool GroupPane::eventFilter(QObject *watched, QEvent *event) {
    if (watched == composer_ && event->type() == QEvent::KeyPress) {
        auto *ke = static_cast<QKeyEvent *>(event);
        if ((ke->key() == Qt::Key_Return || ke->key() == Qt::Key_Enter) &&
            !(ke->modifiers() & Qt::ShiftModifier)) {
            if (sendBtn_->isEnabled())
                sendChat();
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}

void GroupPane::setDark(bool dark) {
    if (dark_ == dark)
        return;
    dark_ = dark;
    refresh();
}

void GroupPane::setGroup(const QString &address) {
    if (group_ != address) {
        group_ = address;
        revealedHidden_.clear();
        selectedPostSeq_ = 0;
        composer_->clear();
        showTab(0);
    }
    refresh();
}

int GroupPane::currentTab() const {
    return stack_->currentIndex();
}

void GroupPane::showTab(int tab) {
    const int idx = tab == 1 ? 1 : 0;
    stack_->setCurrentIndex(idx);
    chatTabBtn_->setChecked(idx == 0);
    postsTabBtn_->setChecked(idx == 1);
    newPostBtn_->setVisible(idx == 1 && canWrite_);
    if (!group_.isEmpty() && isVisible())
        session_.markGroupRead(group_, idx == 1);
}

void GroupPane::openPostBySeq(qint64 seq) {
    selectedPostSeq_ = seq;
    showTab(1);
    for (int i = 0; i < postList_->count(); ++i) {
        if (postList_->item(i)->data(Qt::UserRole).toLongLong() == seq) {
            postList_->setCurrentRow(i);
            break;
        }
    }
    showSelectedPost();
}

void GroupPane::focusComposer() {
    if (currentTab() == 0 && composeBox_->isVisible())
        composer_->setFocus();
}

void GroupPane::refresh() {
    if (group_.isEmpty()) {
        lockIcon_->setPixmap(materialIcon("lock", iconColor(dark_)).pixmap(18, 18));
        return;
    }
    const auto info = session_.groupInfo(group_);
    if (info.isEmpty()) {
        lockIcon_->setPixmap(materialIcon("lock", iconColor(dark_)).pixmap(18, 18));
        return;
    }
    isPublic_ = info["isPublic"].toBool();
    switchedToPublicAt_ = info["switchedToPublicAt"].toLongLong();
    lockIcon_->setPixmap(
        materialIcon(isPublic_ ? "globe" : "lock", iconColor(dark_)).pixmap(18, 18));

    const auto title = info["title"].toString();
    const auto gName = info["name"].toString();
    const bool confirmed = info["nameConfirmed"].toBool();
    titleLabel_->setText(title.isEmpty() ? group_ : title);
    nameLabel_->setText(gName);
    nameLabel_->setVisible(!gName.isEmpty());
    confirmNameBtn_->setVisible(!gName.isEmpty() && !confirmed);
    confirmNameBtn_->setEnabled(true);

    const int unreadChat = info["unreadChat"].toInt();
    const int unreadPosts = info["unreadPosts"].toInt();
    chatTabBtn_->setText(unreadChat > 0 ? tr("Chat %1").arg(unreadChat) : tr("Chat"));
    postsTabBtn_->setText(unreadPosts > 0 ? tr("Posts %1").arg(unreadPosts) : tr("Posts"));

    const int waitCount = info["waitingCount"].toInt();
    aboutBtn_->setText(waitCount > 0 ? tr("About (%1)…").arg(waitCount) : tr("About…"));

    const auto lim = info["limits"].toMap();
    chatByteLimit_ = lim.value("chatBytes", qint64(4096)).toLongLong();
    if (chatByteLimit_ <= 0)
        chatByteLimit_ = 4096;
    postByteLimit_ = lim.value("postBytes", qint64(261000)).toLongLong();
    if (postByteLimit_ <= 0)
        postByteLimit_ = 261000;

    canWrite_ = info["hasState"].toBool() && info["receives"].toBool() &&
                info["isMember"].toBool() && !info["closed"].toBool();
    composeBox_->setVisible(canWrite_);
    newPostBtn_->setEnabled(canWrite_);
    newPostBtn_->setVisible(currentTab() == 1 && canWrite_);

    const bool showPublicSwitchNote = canWrite_ && isPublic_ && switchedToPublicAt_ > 0 &&
                                      !info["hasWrittenSincePublicSwitch"].toBool();
    publicSwitchNote_->setStyleSheet(
        QString("QFrame#publicSwitchComposerNote{background:%1;border-radius:6px;}")
            .arg(dark_ ? "#3d2f18" : "#fff4db"));
    publicSwitchNote_->setVisible(showPublicSwitchNote);

    const bool isFollower = info["isFollower"].toBool() && !info["closed"].toBool();
    bool hasPendingReq = false;
    for (const auto &v : session_.groupOutgoing(group_))
        if (v.toMap()["cmd"].toString() == "request" && v.toMap()["state"].toString() != "failed")
            hasPendingReq = true;
    const bool canAskWrite = isFollower && info["requests"].toBool() && !hasPendingReq;
    const QString followerText =
        hasPendingReq
            ? tr("Request to write sent — waiting for the owner or an admin to allow you.")
            : (info["requests"].toBool()
                   ? tr("You are following this public group.")
                   : tr("You are following this public group. Requests to write are closed; ask a "
                        "member for an invite."));
    followerChatLabel_->setText(followerText);
    followerPostsLabel_->setText(followerText);
    followerChatAskBtn_->setEnabled(canAskWrite);
    followerPostsAskBtn_->setEnabled(canAskWrite);
    followerChatBar_->setVisible(isFollower);
    followerPostsBar_->setVisible(isFollower);

    rebuildBanners(info);
    rebuildChat(info);
    rebuildPosts(info);
    updateComposerState();

    if (isVisible() && isActiveWindow())
        session_.markGroupRead(group_, currentTab() == 1);
}

void GroupPane::rebuildBanners(const QVariantMap &info) {
    clearBox(bannersLayout_);
    const QString warnBg = dark_ ? "#3d2f18" : "#fff4db";
    const QString warnFg = dark_ ? "#ffd580" : "#7a4f00";
    const QString errBg = dark_ ? "#421e1e" : "#fde8e8";
    const QString errFg = dark_ ? "#ff9e9e" : "#9b1c1c";
    const QString infoBg = dark_ ? "#1d3240" : "#e6f2f5";
    const QString infoFg = dark_ ? "#a8dcf0" : "#125263";

    if (const auto cw = session_.clockWarning(); !cw.isEmpty())
        bannersLayout_->addWidget(makeBanner("clockWarningBanner", cw, errBg, errFg));

    if (const auto mm = info["nameMismatch"].toString(); !mm.isEmpty()) {
        auto dismissBtn = new QPushButton(tr("Dismiss"));
        connect(dismissBtn, &QPushButton::clicked, this,
                [this] { session_.setGroupNameMismatchWarning(group_, {}); });
        bannersLayout_->addWidget(makeBanner("nameMismatchBanner", mm, warnBg, warnFg, dismissBtn));
    }

    if (info["isOwner"].toBool() && info["leakedChan"].toLongLong() > 0 &&
        !info["closed"].toBool()) {
        auto changeBtn = new QPushButton(tr("Change key"));
        changeBtn->setObjectName("bannerChangeKeyButton");
        connect(changeBtn, &QPushButton::clicked, this, [this] {
            bmc::group::Order order;
            order.changeKey = true;
            session_.groupSendOrder(group_, order);
        });
        bannersLayout_->addWidget(makeBanner(
            "leakedKeyBanner", tr("The key has leaked: an outsider writes into the chan."), errBg,
            errFg, changeBtn));
    }

    if (info["isOwner"].toBool() && info["isSilent"].toBool() && !info["closed"].toBool()) {
        const qint64 asked = info["asked"].toLongLong();
        const auto sentBy = info["sentByName"].toString();
        const qint64 pub = info["published"].toLongLong();
        QString msg = asked > 0
                          ? tr("This group has been silent; asking members for a newer list since "
                               "%1.")
                                .arg(QLocale().toString(QDateTime::fromSecsSinceEpoch(asked),
                                                        QLocale::ShortFormat))
                          : tr("This group has been silent; preparing to ask members for a newer "
                               "list.");
        if (!sentBy.isEmpty() && pub > 0)
            msg +=
                " " + tr("Newest list from %1 (%2).")
                          .arg(sentBy, QLocale().toString(QDateTime::fromSecsSinceEpoch(pub).date(),
                                                          QLocale::ShortFormat));
        QPushButton *goBtn = nullptr;
        const auto shaHex = info["stateSha256"].toString();
        if (!shaHex.isEmpty()) {
            goBtn = new QPushButton(tr("Go on"));
            goBtn->setObjectName("bannerGoOnButton");
            connect(goBtn, &QPushButton::clicked, this, [this, shaHex] {
                const auto raw = QByteArray::fromHex(shaHex.toLatin1());
                bmc::group::Order order;
                order.takeOver.assign(reinterpret_cast<const unsigned char *>(raw.constData()),
                                      reinterpret_cast<const unsigned char *>(raw.constData()) +
                                          raw.size());
                session_.groupSendOrder(group_, order);
            });
        }
        QPushButton *rmBtn = nullptr;
        if (asked > 0 && bmc::now() - asked >= 14 * 86400) {
            rmBtn = new QPushButton(tr("Remove group"));
            connect(rmBtn, &QPushButton::clicked, this, [this] {
                if (QMessageBox::question(this, tr("Remove silent group?"),
                                          tr("No member answered for weeks. Remove this group so "
                                             "you can recreate it?")) == QMessageBox::Yes &&
                    session_.groupRemove(group_))
                    emit groupRemoved(group_);
            });
        }
        bannersLayout_->addWidget(
            makeBanner("silentGroupBanner", msg, warnBg, warnFg, goBtn, rmBtn));
    }

    if (info["isOwner"].toBool() && info["serverRun"].toBool() && !info["closed"].toBool() &&
        info["serverSilentDays"].toInt() >= 15) {
        auto runHereBtn = new QPushButton(tr("Run it here"));
        runHereBtn->setObjectName("bannerRunHereButton");
        connect(runHereBtn, &QPushButton::clicked, this, [this] {
            session_.groupRunCoordinatorHere(group_);
            refresh();
        });
        bannersLayout_->addWidget(
            makeBanner("serverSilentBanner",
                       tr("The server running this group has been silent for %1 days.")
                           .arg(info["serverSilentDays"].toInt()),
                       warnBg, warnFg, runHereBtn));
    }

    if (info["ownerSilentDays"].toInt() >= 21 && !info["closed"].toBool() &&
        !info["isOwner"].toBool()) {
        bannersLayout_->addWidget(makeBanner(
            "ownerSilentBanner",
            tr("The owner has been silent for 3 weeks. In another week nobody new can join."),
            warnBg, warnFg));
    }

    if (const auto removed = info["removedReading"].toStringList();
        !removed.isEmpty() && !info["closed"].toBool()) {
        bannersLayout_->addWidget(
            makeBanner("removedReadingBanner",
                       tr("%1 can still read until the key changes.").arg(removed.join(", ")),
                       warnBg, warnFg));
    }

    if (info["tookOverOtherIdentity"].toBool()) {
        bannersLayout_->addWidget(makeBanner(
            "tookOverIdentityBanner",
            tr("The owner identity took over this group; pending messages from the previous "
               "identity failed and can be copied below."),
            infoBg, infoFg));
    }

    if (info["closed"].toBool()) {
        bannersLayout_->addWidget(
            makeBanner("closedGroupBanner", tr("This group is closed."), infoBg, infoFg));
    } else if (!info["hasState"].toBool()) {
        bannersLayout_->addWidget(makeBanner("waitingStateBanner",
                                             info["catchingUp"].toBool()
                                                 ? tr("Catching up with the group…")
                                                 : tr("Waiting for the group's first state…"),
                                             infoBg, infoFg));
    } else if (!info["isFollower"].toBool() &&
               (!info["receives"].toBool() || !info["isMember"].toBool())) {
        bool hasReq = false;
        for (const auto &v : session_.groupOutgoing(group_))
            if (v.toMap()["cmd"].toString() == "request" &&
                v.toMap()["state"].toString() != "failed")
                hasReq = true;
        const bool becamePrivate = info["becamePrivate"].toBool() ||
                                   (!isPublic_ && info["switchedToPrivateAt"].toLongLong() > 0);
        QPushButton *askJoinBtn = nullptr;
        if (becamePrivate && !hasReq && info["requests"].toBool()) {
            askJoinBtn = new QPushButton(tr("Ask to join"));
            askJoinBtn->setObjectName("bannerAskToJoinButton");
            connect(askJoinBtn, &QPushButton::clicked, this, [this] { openAskDialog(false); });
        }
        bannersLayout_->addWidget(makeBanner(
            "noReceiveBanner",
            hasReq ? tr("Join request sent — waiting for the owner or an admin to allow you in.")
                   : (becamePrivate ? tr("This group is now private.")
                                    : tr("You no longer receive this group.")),
            infoBg, infoFg, askJoinBtn));
    }
}

QString GroupPane::lineText(const QVariantMap &line) const {
    const auto change = line["change"].toString();
    const auto person = line["personName"].toString();
    const auto by = line["byName"].toString();
    if (change == "added")
        return by.isEmpty() ? tr("%1 joined the group").arg(person)
                            : tr("%1 added %2").arg(by, person);
    if (change == "removed")
        return by.isEmpty() ? tr("%1 was removed from the group").arg(person)
                            : tr("%1 removed %2").arg(by, person);
    if (change == "left")
        return tr("%1 left the group").arg(person);
    if (change == "banned")
        return by.isEmpty() ? tr("%1 was banned").arg(person) : tr("%1 banned %2").arg(by, person);
    if (change == "unbanned")
        return by.isEmpty() ? tr("%1 was unbanned").arg(person)
                            : tr("%1 unbanned %2").arg(by, person);
    if (change == "appointed")
        return tr("%1 became an admin").arg(person);
    if (change == "dismissed")
        return tr("%1 is no longer an admin").arg(person);
    if (change == "limits")
        return tr("Group limits were updated");
    if (change == "public")
        return tr("The group is public now: anyone can see your address in the list and read what "
                  "you write");
    if (change == "private")
        return tr("This group is now private");
    if (change == "closed")
        return tr("The group was closed");
    return tr("Group updated");
}

QString GroupPane::outgoingStatusText(const QVariantMap &out) const {
    const auto state = out["state"].toString();
    const auto why = out["why"].toString();
    if (state == "waits") {
        if (why == "network")
            return tr("Waits for the network");
        if (why == "members")
            return tr("Waits for members");
        if (why == "room")
            return tr("Waits for rate limit");
        if (why == "later")
            return tr("Waits to retry");
        return tr("Waiting to send");
    }
    if (state == "works")
        return tr("Preparing proof of work…");
    if (state == "out")
        return tr("Sent to network…");
    if (state == "done")
        return tr("Done");
    if (state == "failed") {
        if (why == "public")
            return tr("Not sent: the group is public now");
        if (why == "closed")
            return tr("Failed: group is closed");
        if (why == "gone")
            return tr("Failed: no longer allowed to send");
        if (why == "long")
            return tr("Failed: exceeds current group size limit");
        if (why == "old")
            return tr("Failed: expired before sending");
        if (why == "lost")
            return tr("Failed: never appeared on the network");
        if (why == "crowd")
            return tr("Failed: too many members for a private group");
        if (why == "exists")
            return tr("Failed: a group with this title already exists");
        if (why == "noAnswer")
            return tr("Failed: join request timed out after 7 days");
        return tr("Failed");
    }
    return state;
}

void GroupPane::rebuildChat(const QVariantMap &info) {
    clearBox(chatLayout_);
    const bool isBoss = info["isBoss"].toBool();
    const auto chats = session_.groupMessages(group_, false);
    const auto posts = session_.groupMessages(group_, true);
    const auto lines = session_.groupLines(group_);
    const auto folds = session_.groupFolds(group_);
    const auto outs = session_.groupOutgoing(group_);

    // Count replies per base subject for inline Post cards.
    QHash<QString, int> replyCounts;
    for (const auto &v : posts) {
        const auto m = v.toMap();
        const auto subj = m["subject"].toString().trimmed();
        if (subj.startsWith("Re:", Qt::CaseInsensitive))
            replyCounts[baseSubject(subj).toLower()] += 1;
    }

    struct Entry {
        qint64 time = 0;
        int kind = 0; // 0=chat, 1=postCard, 2=line, 3=fold
        QVariantMap data;
    };
    QList<Entry> stream;
    for (const auto &v : chats)
        stream.push_back({v.toMap()["time"].toLongLong(), 0, v.toMap()});
    for (const auto &v : posts) {
        const auto m = v.toMap();
        if (!m["subject"].toString().trimmed().startsWith("Re:", Qt::CaseInsensitive))
            stream.push_back({m["time"].toLongLong(), 1, m});
    }
    for (const auto &v : lines)
        stream.push_back({v.toMap()["time"].toLongLong(), 2, v.toMap()});
    for (const auto &v : folds) {
        const auto f = v.toMap();
        stream.push_back({f["day"].toLongLong() * 86400 * 1000 + 86399000, 3, f});
    }
    std::stable_sort(stream.begin(), stream.end(),
                     [](const Entry &a, const Entry &b) { return a.time < b.time; });

    for (const auto &e : stream) {
        if (e.kind == 2) {
            auto lbl = new QLabel(lineText(e.data));
            lbl->setObjectName("groupEventLine");
            lbl->setAlignment(Qt::AlignCenter);
            lbl->setStyleSheet("color:palette(mid);font-size:11px;padding:3px 0;");
            chatLayout_->addWidget(lbl);
            continue;
        }
        if (e.kind == 3) {
            auto row = new QWidget;
            row->setObjectName("groupFoldRow");
            auto rl = new QHBoxLayout(row);
            rl->setContentsMargins(0, 2, 0, 2);
            auto lbl = new QLabel(tr("%1: %2 more")
                                      .arg(e.data["authorName"].toString())
                                      .arg(e.data["count"].toInt()));
            lbl->setStyleSheet("color:palette(mid);font-size:12px;");
            auto showBtn = new QPushButton(tr("Show"));
            showBtn->setObjectName("groupUnfoldButton");
            const auto foldData = e.data;
            connect(showBtn, &QPushButton::clicked, this,
                    [this, foldData] { showUnfolded(foldData); });
            rl->addWidget(lbl, 1);
            rl->addWidget(showBtn);
            chatLayout_->addWidget(row);
            continue;
        }
        if (e.kind == 1) {
            // Inline Post card in Chat tab
            auto card = new QFrame;
            card->setObjectName("groupPostCard");
            card->setStyleSheet(
                QString(
                    "QFrame#groupPostCard{border:1px solid %1;border-radius:8px;background:%2;}")
                    .arg(dark_ ? "#354553" : "#dbe3e8", dark_ ? "#1b2530" : "#ffffff"));
            auto cl = new QVBoxLayout(card);
            cl->setContentsMargins(10, 8, 10, 8);
            cl->setSpacing(4);
            const auto subj = e.data["subject"].toString();
            const int replies = replyCounts.value(baseSubject(subj).toLower());
            auto top = new QHBoxLayout;
            auto title = new QLabel("<b>" + tr("Post").toHtmlEscaped() + ": " +
                                    subj.toHtmlEscaped() + "</b>");
            title->setWordWrap(true);
            top->addWidget(title, 1);
            if (replies > 0) {
                auto rep = new QLabel(tr("%1 replies").arg(replies));
                rep->setStyleSheet("color:palette(mid);font-size:11px;");
                top->addWidget(rep);
            }
            cl->addLayout(top);
            const QString authorText =
                e.data["authorName"].toString() + (e.data["authorIsBoss"].toBool() ? "*" : "");
            const auto firstLine = PostBox::firstLine(e.data["body"].toString());
            auto snippet = new QLabel(QString("%1: %2").arg(authorText, firstLine.left(140)));
            snippet->setWordWrap(true);
            snippet->setStyleSheet("color:palette(mid);font-size:12px;");
            cl->addWidget(snippet);
            auto bottom = new QHBoxLayout;
            auto ts = new QLabel(shortTime(e.time));
            ts->setStyleSheet("color:palette(mid);font-size:11px;");
            auto openBtn = new QPushButton(tr("Open"));
            openBtn->setObjectName("groupPostCardOpenButton");
            const qint64 seq = e.data["seq"].toLongLong();
            connect(openBtn, &QPushButton::clicked, this, [this, seq] { openPostBySeq(seq); });
            bottom->addWidget(ts);
            bottom->addStretch();
            bottom->addWidget(openBtn);
            cl->addLayout(bottom);
            chatLayout_->addWidget(card);
            continue;
        }
        // Regular chat message
        const auto idHex = e.data["idHex"].toString();
        const auto hiddenByName = e.data["hiddenByName"].toString();
        const bool isHidden = !e.data["hiddenBy"].toString().isEmpty();
        const bool isMuted = e.data["muted"].toBool();
        const bool revealed = revealedHidden_.contains(idHex);

        auto row = new QFrame;
        row->setObjectName("groupChatMessage");
        row->setStyleSheet(QString("QFrame#groupChatMessage{background:%1;border-radius:8px;}")
                               .arg(e.data["isMe"].toBool() ? (dark_ ? "#234b46" : "#dcebe8")
                                                            : (dark_ ? "#1b2530" : "#ffffff")));
        auto rl = new QVBoxLayout(row);
        rl->setContentsMargins(10, 6, 10, 6);
        rl->setSpacing(2);

        const QString sender =
            e.data["authorName"].toString() + (e.data["authorIsBoss"].toBool() ? "*" : "");
        auto top = new QHBoxLayout;
        auto who = new QLabel("<b>" + sender.toHtmlEscaped() + "</b>");
        auto ts = new QLabel(shortTime(e.time));
        ts->setStyleSheet("color:palette(mid);font-size:11px;");
        top->addWidget(who);
        top->addStretch();
        top->addWidget(ts);
        rl->addLayout(top);

        if ((isHidden || isMuted) && !revealed) {
            auto hrow = new QHBoxLayout;
            auto hlbl = new QLabel(isHidden ? tr("Hidden by %1").arg(hiddenByName)
                                            : tr("Muted message from %1").arg(sender));
            hlbl->setObjectName(isHidden ? "groupHiddenPlaceholder" : "groupMutedPlaceholder");
            hlbl->setStyleSheet("color:palette(mid);font-style:italic;font-size:12px;");
            auto showBtn = new QPushButton(tr("Show"));
            showBtn->setObjectName("groupRevealHiddenButton");
            connect(showBtn, &QPushButton::clicked, this, [this, idHex] {
                revealedHidden_.insert(idHex);
                refresh();
            });
            hrow->addWidget(hlbl, 1);
            hrow->addWidget(showBtn);
            rl->addLayout(hrow);
        } else {
            auto body = new QLabel(e.data["body"].toString());
            body->setWordWrap(true);
            body->setTextInteractionFlags(Qt::TextSelectableByMouse);
            rl->addWidget(body);
        }

        row->setContextMenuPolicy(Qt::CustomContextMenu);
        const auto authorAddr = e.data["author"].toString();
        const auto bodyText = e.data["body"].toString();
        connect(
            row, &QWidget::customContextMenuRequested, this,
            [this, row, isBoss, isHidden, isMuted, idHex, authorAddr, bodyText](const QPoint &pt) {
                QMenu menu(this);
                auto copyAct = menu.addAction(tr("Copy text"));
                QAction *hideAct = nullptr;
                if (isBoss)
                    hideAct = menu.addAction(isHidden ? tr("Unhide") : tr("Hide for everyone"));
                auto muteAct = menu.addAction(isMuted ? tr("Unmute person") : tr("Mute person"));
                const auto chosen = menu.exec(row->mapToGlobal(pt));
                if (chosen == copyAct)
                    QApplication::clipboard()->setText(bodyText);
                else if (hideAct && chosen == hideAct)
                    session_.groupHideMessage(group_, idHex, !isHidden);
                else if (chosen == muteAct)
                    session_.setGroupPersonMuted(group_, authorAddr, !isMuted);
            });
        chatLayout_->addWidget(row);
    }

    // Outgoing rows
    for (const auto &v : outs) {
        const auto out = v.toMap();
        const auto cmd = out["cmd"].toString();
        if (cmd == "state" || cmd == "asks")
            continue;
        auto row = new QFrame;
        row->setObjectName("groupOutgoingRow");
        row->setStyleSheet(
            QString("QFrame#groupOutgoingRow{border:1px dashed %1;border-radius:8px;}")
                .arg(dark_ ? "#4d6070" : "#b8c7d1"));
        auto rl = new QHBoxLayout(row);
        rl->setContentsMargins(10, 6, 10, 6);
        rl->setSpacing(6);

        QString preview;
        if (cmd == "chat")
            preview = out["body"].toString().left(120);
        else if (cmd == "post")
            preview = tr("Post: %1").arg(out["subject"].toString());
        else if (cmd == "request")
            preview = tr("Join request");
        else if (cmd == "order")
            preview = tr("Group change");
        else
            preview = tr("Group action (%1)").arg(cmd);

        auto lbl =
            new QLabel(QString("%1 — <i>%2</i>")
                           .arg(preview.toHtmlEscaped(), outgoingStatusText(out).toHtmlEscaped()));
        lbl->setWordWrap(true);
        rl->addWidget(lbl, 1);

        const qint64 rowId = out["row"].toLongLong();
        if (out["canRetry"].toBool()) {
            const bool wasPublicStop = out["why"].toString() == "public";
            auto retryBtn = new QPushButton(wasPublicStop ? tr("Send") : tr("Retry"));
            retryBtn->setObjectName("groupOutgoingRetryButton");
            connect(retryBtn, &QPushButton::clicked, this,
                    [this, rowId] { session_.groupRetryOutgoing(rowId); });
            rl->addWidget(retryBtn);
        } else if (out["state"].toString() == "failed" &&
                   (!out["body"].toString().isEmpty() || !out["words"].toString().isEmpty())) {
            const auto copyText =
                out["body"].toString().isEmpty() ? out["words"].toString() : out["body"].toString();
            auto copyBtn = new QPushButton(tr("Copy"));
            copyBtn->setObjectName("groupOutgoingCopyButton");
            connect(copyBtn, &QPushButton::clicked, this,
                    [copyText] { QApplication::clipboard()->setText(copyText); });
            rl->addWidget(copyBtn);
        }
        if (out["canCancel"].toBool()) {
            auto cancelBtn = new QPushButton(tr("Cancel"));
            cancelBtn->setObjectName("groupOutgoingCancelButton");
            connect(cancelBtn, &QPushButton::clicked, this,
                    [this, rowId] { session_.groupCancelOutgoing(rowId); });
            rl->addWidget(cancelBtn);
        }
        chatLayout_->addWidget(row);
    }

    chatLayout_->addStretch();
    if (auto *sb = chatScroll_->verticalScrollBar())
        sb->setValue(sb->maximum());
}

void GroupPane::rebuildPosts(const QVariantMap &info) {
    postsCache_ = session_.groupMessages(group_, true);
    const bool isBoss = info["isBoss"].toBool();
    postList_->blockSignals(true);
    postList_->clear();
    int restoreRow = -1;
    // Show newest first
    for (int i = postsCache_.size() - 1; i >= 0; --i) {
        const auto m = postsCache_[i].toMap();
        const qint64 seq = m["seq"].toLongLong();
        const QString author = m["authorName"].toString() + (m["authorIsBoss"].toBool() ? "*" : "");
        const bool isHidden = !m["hiddenBy"].toString().isEmpty();
        const QString subj =
            isHidden ? tr("[Hidden] %1").arg(m["subject"].toString()) : m["subject"].toString();
        auto item = new QListWidgetItem(
            QString("%1\n%2 · %3").arg(subj, author, shortTime(m["time"].toLongLong())));
        item->setData(Qt::UserRole, seq);
        if (m["unread"].toBool()) {
            auto f = item->font();
            f.setBold(true);
            item->setFont(f);
        }
        postList_->addItem(item);
        if (seq == selectedPostSeq_)
            restoreRow = postList_->count() - 1;
    }
    postList_->blockSignals(false);
    postHideBtn_->setProperty("isBoss", isBoss);
    if (restoreRow >= 0)
        postList_->setCurrentRow(restoreRow);
    else if (postList_->count() > 0)
        postList_->setCurrentRow(0);
    showSelectedPost();
}

void GroupPane::showSelectedPost() {
    const auto *item = postList_->currentItem();
    if (!item) {
        selectedPostSeq_ = 0;
        postSubject_->setText(tr("No posts yet"));
        postMeta_->clear();
        postBody_->clear();
        postReplyBtn_->hide();
        postHideBtn_->hide();
        return;
    }
    selectedPostSeq_ = item->data(Qt::UserRole).toLongLong();
    for (const auto &v : postsCache_) {
        const auto m = v.toMap();
        if (m["seq"].toLongLong() != selectedPostSeq_)
            continue;
        const auto subj = m["subject"].toString();
        const QString author = m["authorName"].toString() + (m["authorIsBoss"].toBool() ? "*" : "");
        const bool isHidden = !m["hiddenBy"].toString().isEmpty();
        postSubject_->setText(subj);
        postMeta_->setText(QString("%1 · %2").arg(author, shortTime(m["time"].toLongLong())));
        if (isHidden) {
            postBody_->setPlainText(tr("Hidden by %1").arg(m["hiddenByName"].toString()));
        } else {
            const auto body = m["body"].toString();
            renderBody(postBody_, body, detectBodyView(subj, body));
        }
        postReplyBtn_->setVisible(canWrite_);
        const bool isBoss = postHideBtn_->property("isBoss").toBool();
        postHideBtn_->setVisible(isBoss);
        postHideBtn_->setText(isHidden ? tr("Unhide") : tr("Hide for everyone"));
        return;
    }
}

void GroupPane::updateComposerState() {
    const auto text = composer_->toPlainText();
    const qint64 bytes = text.toUtf8().size();
    const bool tooLong = bytes > chatByteLimit_;
    tooLongBar_->setVisible(tooLong);
    if (tooLong)
        tooLongLabel_->setText(tr("This message is %1 bytes; chat messages are limited to %2 KB.")
                                   .arg(bytes)
                                   .arg(qMax<qint64>(1, chatByteLimit_ / 1024)));
    sendBtn_->setEnabled(!text.trimmed().isEmpty() && !tooLong && canWrite_);
}

void GroupPane::sendChat() {
    const auto text = composer_->toPlainText();
    if (text.trimmed().isEmpty() || text.toUtf8().size() > chatByteLimit_)
        return;
    if (session_.groupSendChat(group_, text) > 0) {
        composer_->clear();
        refresh();
    }
}

void GroupPane::showUnfolded(const QVariantMap &fold) {
    const auto msgs = session_.groupUnfold(group_, fold, 50);
    QDialog dlg(this);
    dlg.setObjectName("groupUnfoldDialog");
    dlg.setWindowTitle(tr("Folded messages from %1").arg(fold["authorName"].toString()));
    dlg.resize(520, 400);
    auto layout = new QVBoxLayout(&dlg);
    auto list = new QListWidget;
    for (const auto &v : msgs) {
        const auto m = v.toMap();
        list->addItem(
            QString("[%1] %2").arg(shortTime(m["time"].toLongLong()), m["body"].toString()));
    }
    if (msgs.isEmpty())
        list->addItem(tr("These messages are no longer in the node's cache."));
    layout->addWidget(list, 1);
    auto closeBtn = new QPushButton(tr("Close"));
    connect(closeBtn, &QPushButton::clicked, &dlg, &QDialog::accept);
    layout->addWidget(closeBtn);
    dlg.exec();
}

void GroupPane::openAskDialog(bool forPublicWrite) {
    if (group_.isEmpty())
        return;
    const auto info = session_.groupInfo(group_);
    const auto doorJson = info["doorCard"].toString();
    const auto parsedDoor =
        doorJson.isEmpty() ? bmc::CardParseResult{} : bmc::parseCard(doorJson.toStdString());
    const bool hasDoor = bool(parsedDoor);

    QDialog dlg(this);
    dlg.setObjectName("groupAskDialog");
    dlg.setWindowTitle(forPublicWrite ? tr("Ask to write") : tr("Ask to join"));
    dlg.resize(hasDoor ? 500 : 440, hasDoor ? 420 : 260);
    auto layout = new QVBoxLayout(&dlg);
    auto form = new QFormLayout;

    auto idCombo = new QComboBox;
    idCombo->setObjectName("groupAskIdentity");
    int defIdx = 0;
    for (const auto &v : session_.identities()) {
        const auto m = v.toMap();
        if (m["chan"].toBool())
            continue;
        const auto addr = m["address"].toString();
        const auto lbl = m["label"].toString();
        if (m["isDefault"].toBool())
            defIdx = idCombo->count();
        idCombo->addItem(
            lbl.isEmpty() || lbl == addr ? addr : QString("%1 (%2)").arg(lbl, addr.left(14)), addr);
    }
    if (idCombo->count() > 0)
        idCombo->setCurrentIndex(defIdx);
    form->addRow(tr("Identity"), idCombo);

    QPlainTextEdit *wordsEdit = nullptr;
    CardView *cardView = nullptr;
    bool doorHasButton = false;
    if (!hasDoor) {
        wordsEdit = new QPlainTextEdit;
        wordsEdit->setObjectName("groupAskWords");
        wordsEdit->setPlaceholderText(tr("Short note for the owner or admins (optional)"));
        wordsEdit->setFixedHeight(76);
        form->addRow(tr("A few words about you"), wordsEdit);
    }
    layout->addLayout(form);

    auto problem = new QLabel;
    problem->setObjectName("groupAskProblem");
    problem->setStyleSheet("color:#c62828;font-size:12px;");
    problem->setWordWrap(true);
    problem->hide();

    const auto submitDoor = [&](const QVariantMap &values) {
        if (idCombo->count() == 0)
            return;
        if (session_.groupAskToJoinDoor(group_, idCombo->currentData().toString(), values) > 0) {
            dlg.accept();
            refresh();
        } else if (!session_.error().isEmpty()) {
            problem->setText(session_.error());
            problem->show();
        }
    };

    if (hasDoor) {
        const auto hasBtn = [&](const auto &self,
                                const std::vector<bmc::CardBlock> &blocks) -> bool {
            for (const auto &b : blocks) {
                if (b.type == bmc::CardBlockType::Button)
                    return true;
                if (b.type == bmc::CardBlockType::Row && self(self, b.children))
                    return true;
            }
            return false;
        };
        doorHasButton = hasBtn(hasBtn, parsedDoor.card->blocks);
        cardView = new CardView;
        cardView->setObjectName("groupAskDoorCard");
        cardView->setDark(dark_);
        cardView->setCard(*parsedDoor.card);
        connect(cardView, &CardView::buttonClicked, &dlg,
                [&](const QString &, const QString &, const QString &, const QVariantMap &values) {
                    submitDoor(values);
                });
        auto scroll = new QScrollArea;
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::StyledPanel);
        scroll->setWidget(cardView);
        layout->addWidget(scroll, 1);
    }

    auto privacy = new QLabel(
        forPublicWrite
            ? (hasDoor ? tr("In a public group, everybody can read your answers. If allowed to "
                            "write, your address will appear in the open member list.")
                       : tr("Everybody can read your request. If allowed to write, your address "
                            "will appear in the open member list."))
            : tr("All members can read your request. The members will see your address. If the "
                 "owner makes the group public, everybody will see it."));
    privacy->setObjectName("groupAskPrivacy");
    privacy->setWordWrap(true);
    privacy->setStyleSheet("color:palette(mid);font-size:11px;");
    layout->addWidget(privacy);

    layout->addWidget(problem);

    auto buttons = new QHBoxLayout;
    buttons->addStretch();
    auto cancelBtn = new QPushButton(tr("Cancel"));
    connect(cancelBtn, &QPushButton::clicked, &dlg, &QDialog::reject);
    buttons->addWidget(cancelBtn);
    if (!hasDoor || !doorHasButton) {
        auto sendBtn = new QPushButton(forPublicWrite ? tr("Ask to write") : tr("Ask to join"));
        sendBtn->setObjectName("groupAskSubmitButton");
        sendBtn->setDefault(true);
        sendBtn->setEnabled(idCombo->count() > 0);
        connect(sendBtn, &QPushButton::clicked, &dlg, [&] {
            if (hasDoor && cardView) {
                submitDoor(cardView->values());
            } else if (wordsEdit &&
                       session_.groupAskToJoin(group_, idCombo->currentData().toString(),
                                               wordsEdit->toPlainText().trimmed()) > 0) {
                dlg.accept();
                refresh();
            } else if (!session_.error().isEmpty()) {
                problem->setText(session_.error());
                problem->show();
            }
        });
        buttons->addWidget(sendBtn);
    }
    layout->addLayout(buttons);
    dlg.exec();
}

void GroupPane::openNewPostDialog(const QString &initialSubject, const QString &initialBody,
                                  const QString &note) {
    if (group_.isEmpty())
        return;
    QDialog dlg(this);
    dlg.setObjectName("groupNewPostDialog");
    dlg.setWindowTitle(tr("New group post"));
    dlg.resize(560, 460);

    auto layout = new QVBoxLayout(&dlg);
    layout->setSpacing(8);

    if (!note.isEmpty()) {
        auto noteLbl = new QLabel(note);
        noteLbl->setObjectName("groupPostNoteLabel");
        noteLbl->setWordWrap(true);
        noteLbl->setStyleSheet("color:#c98a1e;font-size:12px;");
        layout->addWidget(noteLbl);
    }

    auto subjEdit = new QLineEdit(initialSubject);
    subjEdit->setObjectName("groupPostSubjectEdit");
    subjEdit->setPlaceholderText(tr("Post subject"));
    layout->addWidget(subjEdit);

    auto editor = new MarkdownEdit;
    editor->setObjectName("groupPostBodyEdit");
    if (!initialBody.isEmpty())
        loadLetter(editor->document(), initialBody, false);
    layout->addWidget(editor, 1);

    auto tools = new QHBoxLayout;
    auto imgBtn = new QPushButton(tr("Add image…"));
    auto fileBtn = new QPushButton(tr("Attach file…"));
    auto sizeLbl = new QLabel;
    sizeLbl->setStyleSheet("color:palette(mid);font-size:11px;");
    tools->addWidget(imgBtn);
    tools->addWidget(fileBtn);
    tools->addStretch();
    tools->addWidget(sizeLbl);
    layout->addLayout(tools);

    auto buttons = new QHBoxLayout;
    buttons->addStretch();
    auto cancelBtn = new QPushButton(tr("Cancel"));
    auto postBtn = new QPushButton(tr("Post"));
    postBtn->setObjectName("groupPostSubmitButton");
    postBtn->setDefault(true);
    buttons->addWidget(cancelBtn);
    buttons->addWidget(postBtn);
    layout->addLayout(buttons);

    const auto currentBytes = [&]() -> qint64 {
        return subjEdit->text().trimmed().toUtf8().size() +
               letterMarkdown(editor->document()).toUtf8().size();
    };
    const auto refreshSize = [&] {
        const qint64 b = currentBytes();
        sizeLbl->setText(tr("%1 / %2 KB").arg(b / 1024).arg(postByteLimit_ / 1024));
        postBtn->setEnabled(!subjEdit->text().trimmed().isEmpty() &&
                            !editor->toPlainText().trimmed().isEmpty() && b <= postByteLimit_);
    };
    connect(subjEdit, &QLineEdit::textChanged, &dlg, refreshSize);
    connect(editor, &QTextEdit::textChanged, &dlg, refreshSize);
    connect(imgBtn, &QPushButton::clicked, &dlg, [&] {
        if (const auto path = choosePicture(&dlg); !path.isEmpty()) {
            const int room = int(qMax<qint64>(0, postByteLimit_ - currentBytes()));
            insertPictureFile(editor, path, room);
            refreshSize();
        }
    });
    connect(fileBtn, &QPushButton::clicked, &dlg, [&] {
        if (const auto paths = chooseAttachments(&dlg); !paths.isEmpty()) {
            attachFiles(editor, paths,
                        [&] { return int(qMax<qint64>(0, postByteLimit_ - currentBytes())); });
            refreshSize();
        }
    });
    connect(cancelBtn, &QPushButton::clicked, &dlg, &QDialog::reject);
    connect(postBtn, &QPushButton::clicked, &dlg, [&] {
        const auto body = letterMarkdown(editor->document());
        if (session_.groupSendPost(group_, subjEdit->text().trimmed(), body) > 0) {
            if (!initialBody.isEmpty() && composer_->toPlainText() == initialBody)
                composer_->clear();
            dlg.accept();
            refresh();
        } else if (!session_.error().isEmpty()) {
            QMessageBox::warning(&dlg, tr("Could not post"), session_.error());
        }
    });
    refreshSize();
    dlg.exec();
}

void GroupPane::openAboutDialog(int initialTab) {
    if (group_.isEmpty())
        return;
    GroupAboutDialog dlg(session_, group_, dark_, initialTab, this);
    dlg.exec();
    if (dlg.groupWasRemoved())
        emit groupRemoved(group_);
    else
        refresh();
}
} // namespace bm
