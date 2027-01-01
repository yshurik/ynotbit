#include "group_invites_pane.h"
#include "letter_render.h"
#include "nick_client.h"
#include "session.h"
#include <QDateTime>
#include <QDialog>
#include <QHBoxLayout>
#include <QLabel>
#include <QLocale>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollArea>
#include <QToolButton>
#include <QVBoxLayout>

namespace bm {
namespace {
QString privacyNoticeText(bool isPublic) {
    return isPublic ? GroupInvitesPane::tr("Everybody will see your address.")
                    : GroupInvitesPane::tr(
                          "The members will see your address. If the owner makes the group public, "
                          "everybody will see it.");
}

QWidget *buildNameRow(Session &session, const QString &groupAddr, const QString &title,
                      const QString &name, bool confirmed, bool isPublic, bool dark,
                      QWidget *parent) {
    auto row = new QWidget(parent);
    auto layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(6);
    auto icon = new QLabel(row);
    icon->setPixmap(materialIcon(isPublic ? "globe" : "lock", iconColor(dark)).pixmap(16, 16));
    layout->addWidget(icon);
    auto titleLabel =
        new QLabel("<b>" + (title.isEmpty() ? groupAddr : title).toHtmlEscaped() + "</b>", row);
    titleLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(titleLabel);
    if (!name.isEmpty()) {
        auto nameLabel = new QLabel(name, row);
        nameLabel->setObjectName("inviteGroupName");
        nameLabel->setStyleSheet("color:palette(link);font-weight:600;");
        layout->addWidget(nameLabel);
        if (!confirmed) {
            auto ask = new QToolButton(row);
            ask->setObjectName("confirmGroupNameButton");
            ask->setText("?");
            ask->setToolTip(GroupInvitesPane::tr(
                "This name has not been confirmed by a nickbot yet. Click to ask."));
            ask->setCursor(Qt::PointingHandCursor);
            ask->setFixedSize(22, 22);
            QObject::connect(ask, &QToolButton::clicked, row, [&session, name, ask] {
                const auto problem = session.nicks().lookupGroupAddress(name);
                if (!problem.isEmpty())
                    QMessageBox::information(ask, GroupInvitesPane::tr("Check group name"),
                                             problem);
                else
                    ask->setEnabled(false);
            });
            layout->addWidget(ask);
        }
    }
    layout->addStretch();
    return row;
}
} // namespace

GroupInvitesPane::GroupInvitesPane(Session &session, QWidget *parent)
    : QWidget(parent), session_(session) {
    setObjectName("groupInvitesPane");
    auto outer = new QVBoxLayout(this);
    outer->setContentsMargins(16, 12, 16, 12);
    outer->setSpacing(10);

    auto heading = new QLabel("<b>" + tr("Group invitations").toHtmlEscaped() + "</b>");
    heading->setObjectName("groupInvitesHeading");
    heading->setStyleSheet("font-size:15px;");
    outer->addWidget(heading);

    auto scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    auto holder = new QWidget;
    cards_ = new QVBoxLayout(holder);
    cards_->setContentsMargins(0, 0, 0, 0);
    cards_->setSpacing(10);
    scroll->setWidget(holder);
    outer->addWidget(scroll, 1);

    refresh();
}

void GroupInvitesPane::setDark(bool dark) {
    if (dark_ == dark)
        return;
    dark_ = dark;
    refresh();
}

QWidget *GroupInvitesPane::makeCard(const QVariantMap &inv) {
    auto card = new QFrame;
    card->setObjectName("groupInviteCard");
    card->setFrameShape(QFrame::StyledPanel);
    card->setStyleSheet(QString("QFrame#groupInviteCard{border:1px solid %1;border-radius:8px;"
                                "background:%2;}")
                            .arg(dark_ ? "#354553" : "#dbe3e8", dark_ ? "#1b2530" : "#ffffff"));
    auto layout = new QVBoxLayout(card);
    layout->setContentsMargins(12, 10, 12, 10);
    layout->setSpacing(6);

    const auto groupAddr = inv["group"].toString();
    const auto title = inv["title"].toString();
    const auto gName = inv["name"].toString();
    const bool confirmed = inv["nameConfirmed"].toBool();
    const bool isPublic = inv["kind"].toString() == "public";
    layout->addWidget(
        buildNameRow(session_, groupAddr, title, gName, confirmed, isPublic, dark_, card));

    const auto inviterName = inv["inviterName"].toString();
    const auto inviter = inv["inviter"].toString();
    const auto meLabel = inv["meLabel"].toString();
    auto meta = new QLabel(
        tr("Invited by %1 · for %2").arg(inviterName.isEmpty() ? inviter : inviterName, meLabel));
    meta->setStyleSheet("color:palette(mid);font-size:12px;");
    meta->setWordWrap(true);
    layout->addWidget(meta);

    if (!inv["subject"].toString().trimmed().isEmpty()) {
        auto subj = new QLabel("<b>" + inv["subject"].toString().toHtmlEscaped() + "</b>");
        subj->setWordWrap(true);
        layout->addWidget(subj);
    }
    if (!inv["words"].toString().trimmed().isEmpty()) {
        auto words = new QLabel(inv["words"].toString());
        words->setWordWrap(true);
        words->setTextInteractionFlags(Qt::TextSelectableByMouse);
        layout->addWidget(words);
    }

    if (inv["duplicateTitle"].toBool()) {
        auto dup = new QLabel(
            tr("You already have another open group with this title. Check the inviter and "
               "address (%1) before joining.")
                .arg(groupAddr));
        dup->setObjectName("inviteDuplicateWarning");
        dup->setWordWrap(true);
        dup->setStyleSheet("color:#c98a1e;font-size:12px;");
        layout->addWidget(dup);
    }

    auto privacy = new QLabel(privacyNoticeText(isPublic));
    privacy->setObjectName("invitePrivacyNotice");
    privacy->setWordWrap(true);
    privacy->setStyleSheet("color:palette(mid);font-size:11px;");
    layout->addWidget(privacy);

    const auto state = inv["state"].toString();
    const bool expired = inv["expired"].toBool();
    const bool alreadyMember = inv["alreadyMember"].toBool();
    const bool received = inv["received"].toBool();
    const qint64 row = inv["row"].toLongLong();

    auto actions = new QHBoxLayout;
    actions->setSpacing(8);
    if (state == "joined") {
        auto status =
            new QLabel(received ? tr("Joined · inviter received your answer, waiting to be added")
                                : tr("Joined · waiting for inviter to receive your answer"));
        status->setStyleSheet("color:palette(link);font-size:12px;");
        actions->addWidget(status, 1);
    } else if (state == "noRight") {
        auto status = new QLabel(tr("This inviter can no longer add members to the group."));
        status->setStyleSheet("color:#c62828;font-size:12px;");
        actions->addWidget(status, 1);
    } else if (expired) {
        auto status = new QLabel(tr("This invitation has expired."));
        status->setStyleSheet("color:palette(mid);font-size:12px;");
        actions->addWidget(status, 1);
    } else if (alreadyMember) {
        auto status = new QLabel(tr("This identity is already in the group."));
        status->setStyleSheet("color:palette(mid);font-size:12px;");
        actions->addWidget(status, 1);
    } else {
        actions->addStretch();
    }

    if (state == "waits" && !expired && !alreadyMember) {
        auto joinBtn = new QPushButton(tr("Join"));
        joinBtn->setObjectName("inviteJoinButton");
        joinBtn->setDefault(false);
        connect(joinBtn, &QPushButton::clicked, this, [this, row, groupAddr] {
            if (session_.groupJoinInvitation(row)) {
                refresh();
                emit groupOpened(groupAddr);
            }
        });
        actions->addWidget(joinBtn);
    }
    auto declineBtn = new QPushButton(state == "joined" ? tr("Cancel") : tr("Decline"));
    declineBtn->setObjectName("inviteDeclineButton");
    connect(declineBtn, &QPushButton::clicked, this, [this, row] {
        session_.groupDeclineInvitation(row);
        refresh();
    });
    actions->addWidget(declineBtn);
    layout->addLayout(actions);
    return card;
}

void GroupInvitesPane::refresh() {
    while (auto item = cards_->takeAt(0)) {
        delete item->widget();
        delete item;
    }
    const auto all = session_.groupInvitations();
    QVariantList fromContacts, fromStrangers;
    for (const auto &v : all) {
        if (v.toMap()["inviterIsContact"].toBool())
            fromContacts << v;
        else
            fromStrangers << v;
    }
    if (all.isEmpty()) {
        auto empty = new QLabel(tr("No pending group invitations."));
        empty->setObjectName("groupInvitesEmpty");
        empty->setStyleSheet("color:palette(mid);");
        cards_->addWidget(empty);
        cards_->addStretch();
        return;
    }
    if (!fromContacts.isEmpty()) {
        auto hdr = new QLabel("<b>" + tr("From contacts").toHtmlEscaped() + "</b>");
        cards_->addWidget(hdr);
        for (const auto &v : fromContacts)
            cards_->addWidget(makeCard(v.toMap()));
    }
    if (!fromStrangers.isEmpty()) {
        auto row = new QWidget;
        auto hl = new QHBoxLayout(row);
        hl->setContentsMargins(0, fromContacts.isEmpty() ? 0 : 8, 0, 0);
        auto hdr = new QLabel("<b>" + tr("Requests from strangers (%1)").arg(fromStrangers.size()) +
                              "</b>");
        hl->addWidget(hdr);
        hl->addStretch();
        auto declineAll = new QPushButton(tr("Decline all"));
        declineAll->setObjectName("declineAllStrangersButton");
        connect(declineAll, &QPushButton::clicked, this, [this] {
            session_.groupDeclineAllStrangers();
            refresh();
        });
        hl->addWidget(declineAll);
        cards_->addWidget(row);
        for (const auto &v : fromStrangers)
            cards_->addWidget(makeCard(v.toMap()));
    }
    cards_->addStretch();
}

bool GroupInvitesPane::showInboxInviteDialog(Session &session, const QVariantMap &invite, bool dark,
                                             QWidget *parent) {
    QDialog dialog(parent);
    dialog.setObjectName("inboxInviteDialog");
    dialog.setWindowTitle(tr("Group invitation"));
    dialog.resize(440, 260);
    auto layout = new QVBoxLayout(&dialog);
    layout->setSpacing(10);

    const auto groupAddr = invite["group"].toString();
    const bool isPublic = invite["kind"].toString() == "public";
    layout->addWidget(buildNameRow(session, groupAddr, invite["title"].toString(),
                                   invite["name"].toString(), invite["nameConfirmed"].toBool(),
                                   isPublic, dark, &dialog));
    auto meta =
        new QLabel(tr("Invited by %1 · for %2")
                       .arg(invite["inviterName"].toString(), invite["meLabel"].toString()));
    meta->setStyleSheet("color:palette(mid);font-size:12px;");
    meta->setWordWrap(true);
    layout->addWidget(meta);

    if (!invite["words"].toString().trimmed().isEmpty()) {
        auto words = new QLabel(invite["words"].toString());
        words->setWordWrap(true);
        layout->addWidget(words);
    }
    auto privacy = new QLabel(privacyNoticeText(isPublic));
    privacy->setWordWrap(true);
    privacy->setStyleSheet("color:palette(mid);font-size:11px;");
    layout->addWidget(privacy);
    layout->addStretch();

    auto buttons = new QHBoxLayout;
    buttons->addStretch();
    auto closeBtn = new QPushButton(tr("Close"));
    auto joinBtn = new QPushButton(tr("Join"));
    joinBtn->setObjectName("inboxInviteJoinButton");
    joinBtn->setDefault(true);
    bool joined = false;
    QObject::connect(closeBtn, &QPushButton::clicked, &dialog, &QDialog::reject);
    QObject::connect(joinBtn, &QPushButton::clicked, &dialog, [&] {
        if (session.groupJoinFromInboxLetter(invite["hash"].toString())) {
            joined = true;
            dialog.accept();
        }
    });
    buttons->addWidget(closeBtn);
    buttons->addWidget(joinBtn);
    layout->addLayout(buttons);
    dialog.exec();
    return joined;
}
} // namespace bm
