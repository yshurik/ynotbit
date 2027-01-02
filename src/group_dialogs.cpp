#include "group_dialogs.h"
#include "card_view.h"
#include "nick_client.h"
#include "qt_bridge.h"
#include "session.h"
#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QScrollArea>
#include <QVBoxLayout>
#include <bmc/card.h>
#include <bmc/group_title.h>
#include <bmc/nickbot.h>
#include <bmc/wire.h>

namespace bm {
namespace {
void fillOwnIdentities(Session &session, QComboBox *combo) {
    combo->clear();
    int defaultIdx = 0;
    for (const auto &v : session.identities()) {
        const auto m = v.toMap();
        if (m["chan"].toBool())
            continue;
        const auto addr = m["address"].toString();
        const auto label = m["label"].toString();
        const QString text =
            label.isEmpty() || label == addr ? addr : QString("%1 (%2)").arg(label, addr.left(14));
        if (m["isDefault"].toBool())
            defaultIdx = combo->count();
        combo->addItem(text, addr);
    }
    if (combo->count() > 0)
        combo->setCurrentIndex(defaultIdx);
}

QString titleProblemText(const QString &title) {
    const auto fault = bmc::group::titleFault(bridge::toStd(title));
    switch (fault) {
    case bmc::group::TitleFault::None:
        return {};
    case bmc::group::TitleFault::Empty:
        return NewGroupDialog::tr("Enter a group title");
    case bmc::group::TitleFault::Long:
        return NewGroupDialog::tr("Title can be at most %1 characters").arg(bmc::group::kMaxTitle);
    case bmc::group::TitleFault::Character:
        return NewGroupDialog::tr("Title contains an unsupported character");
    }
    return {};
}

QString groupNameProblemText(const QString &name) {
    const auto trimmed = name.trimmed();
    if (trimmed.isEmpty())
        return {};
    const auto parsed = bmc::nickbot::parseNick(bridge::toStd(trimmed));
    if (!parsed || parsed->sigil != bmc::nickbot::Sigil::Group)
        return NewGroupDialog::tr(
            "Group name must start with + followed by 3 to 32 letters, digits, _ or -");
    return {};
}
} // namespace

// --- NewGroupDialog ------------------------------------------------------------------------------

NewGroupDialog::NewGroupDialog(Session &session, bool /*dark*/, QWidget *parent)
    : QDialog(parent), session_(session) {
    setObjectName("newGroupDialog");
    setWindowTitle(tr("New group"));
    resize(480, 340);

    auto outer = new QVBoxLayout(this);
    outer->setSpacing(10);

    auto form = new QFormLayout;
    form->setSpacing(8);

    title_ = new QLineEdit;
    title_->setObjectName("newGroupTitle");
    title_->setPlaceholderText(tr("Permanent title"));
    form->addRow(tr("Title"), title_);

    auto titleHint = new QLabel(
        tr("Permanent: restoring this group on another computer requires this title and the owner "
           "identity."));
    titleHint->setWordWrap(true);
    titleHint->setStyleSheet("color:palette(mid);font-size:11px;");
    form->addRow(QString(), titleHint);

    name_ = new QLineEdit;
    name_->setObjectName("newGroupName");
    name_->setPlaceholderText(tr("+name (optional)"));
    form->addRow(tr("Name"), name_);

    auto nameHint = new QLabel(
        tr("Optional, registered with your nickbot from the group's own address after its first "
           "state."));
    nameHint->setWordWrap(true);
    nameHint->setStyleSheet("color:palette(mid);font-size:11px;");
    form->addRow(QString(), nameHint);

    about_ = new QLineEdit;
    about_->setObjectName("newGroupAbout");
    about_->setPlaceholderText(tr("Short description (optional)"));
    about_->setMaxLength(500);
    form->addRow(tr("Description"), about_);

    owner_ = new QComboBox;
    owner_->setObjectName("newGroupOwner");
    fillOwnIdentities(session_, owner_);
    form->addRow(tr("Owner"), owner_);

    auto kindBox = new QVBoxLayout;
    kindBox->setSpacing(4);
    privateRadio_ = new QRadioButton(tr("Private — only members read and write"));
    privateRadio_->setObjectName("newGroupPrivateRadio");
    privateRadio_->setChecked(true);
    publicRadio_ = new QRadioButton(tr("Public — anyone reads, members write"));
    publicRadio_->setObjectName("newGroupPublicRadio");
    kindBox->addWidget(privateRadio_);
    kindBox->addWidget(publicRadio_);
    form->addRow(tr("Kind"), kindBox);

    requests_ = new QCheckBox(tr("People can ask to join"));
    requests_->setObjectName("newGroupRequests");
    requests_->setChecked(true);
    form->addRow(QString(), requests_);

    history_ = new QCheckBox(tr("New members see earlier messages"));
    history_->setObjectName("newGroupHistory");
    history_->setChecked(true);
    form->addRow(QString(), history_);

    connect(publicRadio_, &QRadioButton::toggled, this, [this](bool isPublic) {
        requests_->setText(isPublic ? tr("People can ask to write") : tr("People can ask to join"));
        history_->setVisible(!isPublic);
    });

    outer->addLayout(form);

    problem_ = new QLabel;
    problem_->setObjectName("newGroupProblem");
    problem_->setStyleSheet("color:#c62828;font-size:12px;");
    problem_->setWordWrap(true);
    outer->addWidget(problem_);

    outer->addStretch();

    auto buttons = new QHBoxLayout;
    auto restoreBtn = new QPushButton(tr("Restore group…"));
    restoreBtn->setObjectName("newGroupRestoreLink");
    connect(restoreBtn, &QPushButton::clicked, this, [this] {
        restoreRequested_ = true;
        reject();
    });
    buttons->addWidget(restoreBtn);
    buttons->addStretch();

    auto cancelBtn = new QPushButton(tr("Cancel"));
    createButton_ = new QPushButton(tr("Create"));
    createButton_->setObjectName("newGroupCreateButton");
    createButton_->setDefault(true);
    connect(cancelBtn, &QPushButton::clicked, this, &QDialog::reject);
    connect(createButton_, &QPushButton::clicked, this, &NewGroupDialog::create);
    buttons->addWidget(cancelBtn);
    buttons->addWidget(createButton_);
    outer->addLayout(buttons);

    connect(title_, &QLineEdit::textChanged, this, &NewGroupDialog::validate);
    connect(name_, &QLineEdit::textChanged, this, &NewGroupDialog::validate);
    connect(owner_, &QComboBox::currentIndexChanged, this, &NewGroupDialog::validate);
    validate();
}

void NewGroupDialog::validate() {
    QString err;
    if (owner_->count() == 0)
        err = tr("Create a personal identity first");
    else if (const auto t = titleProblemText(title_->text()); !t.isEmpty())
        err = t;
    else if (const auto n = groupNameProblemText(name_->text()); !n.isEmpty())
        err = n;
    problem_->setText(err);
    problem_->setVisible(!err.isEmpty());
    createButton_->setEnabled(err.isEmpty());
}

void NewGroupDialog::create() {
    const auto ownerAddr = owner_->currentData().toString();
    const auto created = session_.groupCreate(
        ownerAddr, title_->text().trimmed(), name_->text().trimmed(), about_->text().trimmed(),
        requests_->isChecked(), history_->isChecked(), publicRadio_->isChecked());
    if (created.isEmpty()) {
        problem_->setText(session_.error());
        problem_->setVisible(true);
        return;
    }
    created_ = created;
    accept();
}

// --- OpenGroupDialog -----------------------------------------------------------------------------

OpenGroupDialog::OpenGroupDialog(Session &session, bool dark, QWidget *parent)
    : QDialog(parent), session_(session), dark_(dark) {
    setObjectName("openGroupDialog");
    setWindowTitle(tr("Open a group"));
    resize(500, 420);

    auto outer = new QVBoxLayout(this);
    outer->setSpacing(10);

    auto inputRow = new QHBoxLayout;
    target_ = new QLineEdit;
    target_->setObjectName("openGroupTarget");
    target_->setPlaceholderText(tr("+name or BM- group address"));
    lookupButton_ = new QPushButton(tr("Find"));
    lookupButton_->setObjectName("openGroupFindButton");
    inputRow->addWidget(target_, 1);
    inputRow->addWidget(lookupButton_);
    outer->addLayout(inputRow);

    status_ = new QLabel;
    status_->setObjectName("openGroupStatus");
    status_->setWordWrap(true);
    status_->setStyleSheet("color:palette(mid);font-size:12px;");
    outer->addWidget(status_);

    preview_ = new QLabel;
    preview_->setObjectName("openGroupPreview");
    preview_->setWordWrap(true);
    preview_->setFrameShape(QFrame::StyledPanel);
    preview_->setMargin(8);
    preview_->hide();
    outer->addWidget(preview_);

    auto form = new QFormLayout;
    identity_ = new QComboBox;
    identity_->setObjectName("openGroupIdentity");
    fillOwnIdentities(session_, identity_);
    form->addRow(tr("Join as"), identity_);

    wordsLabel_ = new QLabel(tr("A few words about you"));
    words_ = new QPlainTextEdit;
    words_->setObjectName("openGroupWords");
    words_->setPlaceholderText(tr("Short note for the owner or admins (optional)"));
    words_->setFixedHeight(72);
    form->addRow(wordsLabel_, words_);
    outer->addLayout(form);

    doorCardView_ = new CardView;
    doorCardView_->setObjectName("openGroupDoorCard");
    doorCardView_->setDark(dark_);
    connect(doorCardView_, &CardView::buttonClicked, this,
            [this](const QString &, const QString &, const QString &, const QVariantMap &values) {
                askWithDoorValues(values);
            });
    doorScroll_ = new QScrollArea;
    doorScroll_->setObjectName("openGroupDoorScroll");
    doorScroll_->setWidgetResizable(true);
    doorScroll_->setFrameShape(QFrame::StyledPanel);
    doorScroll_->setWidget(doorCardView_);
    doorScroll_->setMinimumHeight(140);
    doorScroll_->hide();
    outer->addWidget(doorScroll_, 1);

    privacy_ = new QLabel(
        tr("All members can read your request. The members will see your address. If the owner "
           "makes the group public, everybody will see it."));
    privacy_->setObjectName("openGroupPrivacy");
    privacy_->setWordWrap(true);
    privacy_->setStyleSheet("color:palette(mid);font-size:11px;");
    outer->addWidget(privacy_);

    outer->addStretch();

    auto buttons = new QHBoxLayout;
    buttons->addStretch();
    auto cancelBtn = new QPushButton(tr("Cancel"));
    openButton_ = new QPushButton(tr("Open"));
    openButton_->setObjectName("openGroupOpenButton");
    openButton_->setEnabled(false);
    askButton_ = new QPushButton(tr("Ask to join"));
    askButton_->setObjectName("openGroupAskButton");
    askButton_->setEnabled(false);
    connect(cancelBtn, &QPushButton::clicked, this, &QDialog::reject);
    connect(openButton_, &QPushButton::clicked, this, [this] {
        if (!resolvedAddress_.isEmpty()) {
            opened_ = resolvedAddress_;
            accept();
        }
    });
    connect(askButton_, &QPushButton::clicked, this, &OpenGroupDialog::askToJoin);
    buttons->addWidget(cancelBtn);
    buttons->addWidget(openButton_);
    buttons->addWidget(askButton_);
    outer->addLayout(buttons);

    connect(lookupButton_, &QPushButton::clicked, this, &OpenGroupDialog::lookupOrInspect);
    connect(target_, &QLineEdit::returnPressed, this, &OpenGroupDialog::lookupOrInspect);
    connect(&session_, &Session::groupsChanged, this, &OpenGroupDialog::refreshPreview);
    connect(&session_, &Session::changed, this, &OpenGroupDialog::refreshPreview);
    connect(&session_.nicks(), &NickClient::lookupFinished, this,
            [this](const QString &kind, const QString &key, const QString & /*bot*/,
                   const QVariantMap &result) {
                if (kind != "address" || pendingNickKey_.isEmpty() || key != pendingNickKey_)
                    return;
                pendingNickKey_.clear();
                if (!result["error"].toString().isEmpty()) {
                    status_->setText(NickClient::errorText(result["error"].toString()));
                    return;
                }
                if (!result["found"].toBool() || result["address"].toString().isEmpty()) {
                    status_->setText(tr("No group is registered under that name."));
                    return;
                }
                resolvedAddress_ = result["address"].toString();
                status_->setText(tr("Found group address %1").arg(resolvedAddress_));
                session_.groupOpen(resolvedAddress_, identity_->currentData().toString());
                refreshPreview();
            });
}

void OpenGroupDialog::lookupOrInspect() {
    const auto text = target_->text().trimmed();
    if (text.isEmpty())
        return;
    if (text.startsWith('+')) {
        const auto parsed = bmc::nickbot::parseNick(bridge::toStd(text));
        if (!parsed || parsed->sigil != bmc::nickbot::Sigil::Group) {
            status_->setText(groupNameProblemText(text));
            return;
        }
        const auto problem = session_.nicks().lookupGroupAddress(text);
        if (!problem.isEmpty()) {
            status_->setText(problem);
            return;
        }
        pendingNickKey_ = bridge::fromStd(bmc::nickbot::keyOfAddressRequest(*parsed));
        status_->setText(tr("Asking the nickbot for %1…").arg(text));
        return;
    }
    if (!bmc::Wire::validAddress(bridge::toStd(text))) {
        status_->setText(tr("Enter a valid +name or BM- group address."));
        return;
    }
    resolvedAddress_ = text;
    if (!session_.groupOpen(resolvedAddress_, identity_->currentData().toString())) {
        status_->setText(session_.error());
        return;
    }
    refreshPreview();
}

void OpenGroupDialog::refreshPreview() {
    if (resolvedAddress_.isEmpty())
        return;
    const auto info = session_.groupInfo(resolvedAddress_);
    if (info.isEmpty())
        return;
    const bool hasState = info["hasState"].toBool();
    const bool hasNewest = info["hasNewest"].toBool();
    const bool receives = info["receives"].toBool();
    const bool catchingUp = info["catchingUp"].toBool();
    const bool closed = info["closed"].toBool();
    const bool requests = info["requests"].toBool();
    const auto title = info["title"].toString();
    const auto gName = info["name"].toString();
    const auto about = info["about"].toString();
    const auto doorJson = info["doorCard"].toString();

    if (!hasState && !hasNewest) {
        preview_->setText(
            catchingUp
                ? tr("Looking for the group's state in cached objects…")
                : (session_.nodeCaughtUp()
                       ? tr("No state has been found for this address yet. For a private group "
                            "without a public name, you can still wait or ask if a state arrives.")
                       : tr("Waiting to catch up with the network to find this group's state…")));
        preview_->show();
        doorScroll_->hide();
        wordsLabel_->show();
        words_->show();
        openButton_->setEnabled(true);
        askButton_->setVisible(true);
        askButton_->setEnabled(false);
        return;
    }

    const bool isPublic = info["isPublic"].toBool();
    const bool isMember = info["isMember"].toBool();
    QString summary;
    if (!title.isEmpty())
        summary += "<b>" + title.toHtmlEscaped() + "</b>";
    else
        summary +=
            "<b>" + (isPublic ? tr("Public group") : tr("Private group")).toHtmlEscaped() + "</b>";
    if (!gName.isEmpty())
        summary += " · " + gName.toHtmlEscaped();
    summary += "<br>" + (isPublic ? tr("Public · %1 members").arg(info["memberCount"].toInt())
                                  : tr("Private"));
    if (!about.isEmpty())
        summary += "<br>" + about.toHtmlEscaped();
    if (closed)
        summary += "<br><i>" + tr("This group is closed.").toHtmlEscaped() + "</i>";
    else if (receives && isMember)
        summary += "<br><i>" + tr("Your identity is already a member.").toHtmlEscaped() + "</i>";
    else if (!requests)
        summary +=
            "<br><i>" +
            (isPublic
                 ? tr("This group is not accepting requests to write; ask a member for an invite.")
                 : tr("This group is not accepting join requests; ask a member for an invite."))
                .toHtmlEscaped() +
            "</i>";
    preview_->setText(summary);
    preview_->show();

    openButton_->setText(isPublic && !isMember ? tr("Read") : tr("Open"));
    askButton_->setText(isPublic ? tr("Ask to write") : tr("Ask to join"));
    const bool canAsk = !closed && requests && !(receives && isMember) && identity_->count() > 0;

    bool showingDoor = false;
    if (!doorJson.isEmpty() && canAsk) {
        if (const auto parsed = bmc::parseCard(bridge::toStd(doorJson)); parsed) {
            showingDoor = true;
            if (renderedDoorJson_ != doorJson) {
                renderedDoorJson_ = doorJson;
                doorHasButton_ = false;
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
                doorHasButton_ = hasBtn(hasBtn, parsed.card->blocks);
                doorCardView_->setCard(*parsed.card);
            }
        }
    }
    doorScroll_->setVisible(showingDoor);
    wordsLabel_->setVisible(!showingDoor);
    words_->setVisible(!showingDoor);

    privacy_->setText(
        isPublic
            ? (showingDoor
                   ? tr("In a public group, everybody can read your answers. If allowed to write, "
                        "your address will appear in the open member list.")
                   : tr("Everybody can read your request. If allowed to write, your address will "
                        "appear in the open member list."))
            : tr("All members can read your request. The members will see your address. If the "
                 "owner makes the group public, everybody will see it."));

    openButton_->setEnabled(true);
    askButton_->setVisible(!showingDoor || !doorHasButton_);
    askButton_->setEnabled(canAsk);
}

void OpenGroupDialog::askWithDoorValues(const QVariantMap &values) {
    if (resolvedAddress_.isEmpty())
        return;
    const auto me = identity_->currentData().toString();
    if (session_.groupAskToJoinDoor(resolvedAddress_, me, values) > 0) {
        opened_ = resolvedAddress_;
        accept();
    } else if (!session_.error().isEmpty()) {
        status_->setText(session_.error());
    }
}

void OpenGroupDialog::askToJoin() {
    if (resolvedAddress_.isEmpty())
        return;
    if (doorScroll_->isVisible()) {
        askWithDoorValues(doorCardView_->values());
        return;
    }
    const auto me = identity_->currentData().toString();
    if (session_.groupAskToJoin(resolvedAddress_, me, words_->toPlainText().trimmed()) > 0) {
        opened_ = resolvedAddress_;
        accept();
    } else if (!session_.error().isEmpty()) {
        status_->setText(session_.error());
    }
}

// --- RestoreGroupDialog --------------------------------------------------------------------------

RestoreGroupDialog::RestoreGroupDialog(Session &session, bool /*dark*/, QWidget *parent)
    : QDialog(parent), session_(session) {
    setObjectName("restoreGroupDialog");
    setWindowTitle(tr("Restore group"));
    resize(500, 310);

    auto outer = new QVBoxLayout(this);
    outer->setSpacing(10);

    auto form = new QFormLayout;
    form->setSpacing(8);

    title_ = new QLineEdit;
    title_->setObjectName("restoreGroupTitle");
    title_->setPlaceholderText(tr("Exact title used when the group was created"));
    form->addRow(tr("Title"), title_);

    owner_ = new QComboBox;
    owner_->setObjectName("restoreGroupOwner");
    fillOwnIdentities(session_, owner_);
    form->addRow(tr("Owner"), owner_);

    coordinatorLabel_ = new QLabel("—");
    coordinatorLabel_->setObjectName("restoreCoordinatorAddress");
    coordinatorLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    form->addRow(tr("Coordinator"), coordinatorLabel_);

    auto coordHint = new QLabel(tr("Compare this address with what members see in group details."));
    coordHint->setStyleSheet("color:palette(mid);font-size:11px;");
    coordHint->setWordWrap(true);
    form->addRow(QString(), coordHint);

    auto newestRow = new QHBoxLayout;
    newestLabel_ = new QLabel(tr("Not restored yet"));
    newestLabel_->setObjectName("restoreNewestList");
    newestLabel_->setWordWrap(true);
    showButton_ = new QPushButton(tr("Show"));
    showButton_->setObjectName("restoreShowButton");
    showButton_->setEnabled(false);
    newestRow->addWidget(newestLabel_, 1);
    newestRow->addWidget(showButton_);
    form->addRow(tr("Newest list"), newestRow);

    outer->addLayout(form);

    problem_ = new QLabel;
    problem_->setStyleSheet("color:#c62828;font-size:12px;");
    problem_->setWordWrap(true);
    problem_->hide();
    outer->addWidget(problem_);

    outer->addStretch();

    auto buttons = new QHBoxLayout;
    buttons->addStretch();
    auto cancelBtn = new QPushButton(tr("Close"));
    goOnButton_ = new QPushButton(tr("Go on"));
    goOnButton_->setObjectName("restoreGoOnButton");
    goOnButton_->hide();
    restoreButton_ = new QPushButton(tr("Restore"));
    restoreButton_->setObjectName("restoreStartButton");
    restoreButton_->setDefault(true);
    connect(cancelBtn, &QPushButton::clicked, this, &QDialog::reject);
    connect(restoreButton_, &QPushButton::clicked, this, &RestoreGroupDialog::startRestore);
    connect(showButton_, &QPushButton::clicked, this, &RestoreGroupDialog::showMembers);
    connect(goOnButton_, &QPushButton::clicked, this, &RestoreGroupDialog::goOn);
    buttons->addWidget(cancelBtn);
    buttons->addWidget(goOnButton_);
    buttons->addWidget(restoreButton_);
    outer->addLayout(buttons);

    connect(title_, &QLineEdit::textChanged, this, &RestoreGroupDialog::updateCoordinator);
    connect(owner_, &QComboBox::currentIndexChanged, this, &RestoreGroupDialog::updateCoordinator);
    connect(&session_, &Session::groupsChanged, this, &RestoreGroupDialog::refreshState);
    connect(&session_, &Session::changed, this, &RestoreGroupDialog::refreshState);
    updateCoordinator();
}

void RestoreGroupDialog::updateCoordinator() {
    const auto ownerAddr = owner_->currentData().toString();
    const auto coord = session_.groupCoordinatorAddress(ownerAddr, title_->text());
    coordinatorLabel_->setText(coord.isEmpty() ? QStringLiteral("—") : coord);
    const auto err = owner_->count() == 0 ? tr("Create a personal identity first")
                                          : titleProblemText(title_->text());
    problem_->setText(err);
    problem_->setVisible(!err.isEmpty() && !title_->text().isEmpty());
    restoreButton_->setEnabled(err.isEmpty() && !coord.isEmpty());
    if (!coord.isEmpty() && !session_.groupInfo(coord).isEmpty()) {
        restored_ = coord;
        refreshState();
    }
}

void RestoreGroupDialog::startRestore() {
    const auto ownerAddr = owner_->currentData().toString();
    const auto addr = session_.groupRestore(ownerAddr, title_->text().trimmed());
    if (addr.isEmpty()) {
        problem_->setText(session_.error());
        problem_->setVisible(true);
        return;
    }
    restored_ = addr;
    problem_->hide();
    refreshState();
    accept();
}

void RestoreGroupDialog::refreshState() {
    if (restored_.isEmpty())
        return;
    const auto info = session_.groupInfo(restored_);
    if (info.isEmpty() || !info["hasState"].toBool()) {
        newestLabel_->setText(
            tr("Asking members and scanning cached objects for the latest list…"));
        showButton_->setEnabled(false);
        goOnButton_->hide();
        return;
    }
    const auto pub = info["published"].toLongLong();
    const auto dateStr = pub > 0 ? QLocale().toString(QDateTime::fromSecsSinceEpoch(pub).date(),
                                                      QLocale::ShortFormat)
                                 : tr("unknown date");
    const int count = info["memberCount"].toInt();
    const auto sentBy = info["sentByName"].toString();
    newestLabel_->setText(
        sentBy.isEmpty() ? tr("%1 · %2 members").arg(dateStr).arg(count)
                         : tr("%1 · %2 members · sent by %3").arg(dateStr).arg(count).arg(sentBy));
    showButton_->setEnabled(true);
    goOnButton_->setVisible(info["isSilent"].toBool() && !info["stateSha256"].toString().isEmpty());
}

void RestoreGroupDialog::showMembers() {
    if (restored_.isEmpty())
        return;
    const auto info = session_.groupInfo(restored_);
    QStringList lines;
    for (const auto &v : info["members"].toList()) {
        const auto m = v.toMap();
        lines << QString("%1 (%2) — %3")
                     .arg(m["displayName"].toString(), m["role"].toString(),
                          m["address"].toString());
    }
    QMessageBox::information(this, tr("Members in newest list"),
                             lines.isEmpty() ? tr("No members listed.") : lines.join("\n"));
}

void RestoreGroupDialog::goOn() {
    if (restored_.isEmpty())
        return;
    const auto info = session_.groupInfo(restored_);
    const auto hexStr = info["stateSha256"].toString();
    if (hexStr.isEmpty())
        return;
    const auto raw = QByteArray::fromHex(hexStr.toLatin1());
    bmc::group::Order order;
    order.takeOver.assign(reinterpret_cast<const unsigned char *>(raw.constData()),
                          reinterpret_cast<const unsigned char *>(raw.constData()) + raw.size());
    if (session_.groupSendOrder(restored_, order) > 0)
        accept();
}
} // namespace bm
