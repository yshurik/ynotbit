#include "group_about_dialog.h"
#include "letter_render.h"
#include "nick_client.h"
#include "qt_bridge.h"
#include "session.h"
#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QFile>
#include <QFileDialog>
#include <QFontDatabase>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLocale>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QTabWidget>
#include <QTimeZone>
#include <QToolButton>
#include <QVBoxLayout>
#include <bmc/card.h>
#include <bmc/group_state.h>
#include <bmc/nickbot.h>
#include <bmc/wire.h>

namespace bm {
namespace {
void clearLayout(QLayout *layout) {
    while (auto item = layout->takeAt(0)) {
        if (auto w = item->widget())
            delete w;
        else if (auto sub = item->layout())
            clearLayout(sub);
        delete item;
    }
}

QSpinBox *makeSpin(int minVal, int maxVal, bool editable) {
    auto sp = new QSpinBox;
    sp->setRange(minVal, maxVal);
    sp->setReadOnly(!editable);
    sp->setButtonSymbols(editable ? QAbstractSpinBox::UpDownArrows : QAbstractSpinBox::NoButtons);
    return sp;
}

QString formatDay(qint64 day) {
    const auto dt = QDateTime::fromSecsSinceEpoch(day * 86400, QTimeZone::utc());
    return QLocale().toString(dt.date(), QLocale::ShortFormat);
}
} // namespace

// --- GroupLimitsDialog ---------------------------------------------------------------------------

GroupLimitsDialog::GroupLimitsDialog(Session &session, const QString &group, bool editable,
                                     QWidget *parent)
    : QDialog(parent), session_(session), group_(group), editable_(editable) {
    setObjectName("groupLimitsDialog");
    const auto info = session_.groupInfo(group_);
    const auto label =
        info["name"].toString().isEmpty() ? info["title"].toString() : info["name"].toString();
    setWindowTitle(tr("Limits of %1").arg(label));
    resize(480, 380);

    initial_ = info["limits"].toMap();
    const bmc::group::Limits def;

    auto outer = new QVBoxLayout(this);
    outer->setSpacing(10);

    auto grid = new QGridLayout;
    grid->setSpacing(8);
    grid->addWidget(new QLabel("<b>" + tr("One person may write").toHtmlEscaped() + "</b>"), 0, 0);
    grid->addWidget(new QLabel("<b>" + tr("Chat").toHtmlEscaped() + "</b>"), 0, 1);
    grid->addWidget(new QLabel("<b>" + tr("Posts").toHtmlEscaped() + "</b>"), 0, 2);

    chatHour_ = makeSpin(0, int(def.chat.hour * 10), editable_);
    chatHour_->setObjectName("limitChatHour");
    postHour_ = makeSpin(0, int(def.post.hour * 10), editable_);
    postHour_->setObjectName("limitPostHour");
    grid->addWidget(new QLabel(tr("In an hour")), 1, 0);
    grid->addWidget(chatHour_, 1, 1);
    grid->addWidget(postHour_, 1, 2);

    chatDay_ = makeSpin(0, int(def.chat.day * 10), editable_);
    chatDay_->setObjectName("limitChatDay");
    postDay_ = makeSpin(0, int(def.post.day * 10), editable_);
    postDay_->setObjectName("limitPostDay");
    grid->addWidget(new QLabel(tr("In a day")), 2, 0);
    grid->addWidget(chatDay_, 2, 1);
    grid->addWidget(postDay_, 2, 2);

    chatFirst_ = makeSpin(0, int(def.chat.first * 10), editable_);
    chatFirst_->setObjectName("limitChatFirst");
    postFirst_ = makeSpin(0, int(def.post.first * 10), editable_);
    postFirst_->setObjectName("limitPostFirst");
    grid->addWidget(new QLabel(tr("In a day, first week")), 3, 0);
    grid->addWidget(chatFirst_, 3, 1);
    grid->addWidget(postFirst_, 3, 2);

    chatKb_ = makeSpin(0, 16, editable_);
    chatKb_->setObjectName("limitChatKb");
    postKb_ = makeSpin(0, 255, editable_);
    postKb_->setObjectName("limitPostKb");
    grid->addWidget(new QLabel(tr("Size of one (KB)")), 4, 0);
    grid->addWidget(chatKb_, 4, 1);
    grid->addWidget(postKb_, 4, 2);

    grid->addWidget(new QLabel("<b>" + tr("One admin may in a day").toHtmlEscaped() + "</b>"), 5, 0,
                    1, 3);

    adminAdd_ = makeSpin(0, int(def.add * 10), editable_);
    adminAdd_->setObjectName("limitAdminAdd");
    grid->addWidget(new QLabel(tr("Let in (people)")), 6, 0);
    grid->addWidget(adminAdd_, 6, 1);

    removePct_ = makeSpin(0, 100, editable_);
    removePct_->setObjectName("limitRemovePercent");
    removeMin_ = makeSpin(0, int(def.removeMin * 10), editable_);
    removeMin_->setObjectName("limitRemoveMin");
    grid->addWidget(new QLabel(tr("Remove and ban (% / min)")), 7, 0);
    grid->addWidget(removePct_, 7, 1);
    grid->addWidget(removeMin_, 7, 2);

    keyChanges_ = makeSpin(0, int(def.keyChanges * 10), editable_);
    keyChanges_->setObjectName("limitKeyChanges");
    grid->addWidget(new QLabel(tr("Automatic key changes per day")), 8, 0);
    grid->addWidget(keyChanges_, 8, 1);

    outer->addLayout(grid);
    if (!editable_) {
        auto note = new QLabel(tr("Only the group owner can change limits."));
        note->setStyleSheet("color:palette(mid);font-size:12px;");
        outer->addWidget(note);
    }
    outer->addStretch();

    auto buttons = new QHBoxLayout;
    if (editable_) {
        auto defaultsBtn = new QPushButton(tr("Defaults"));
        defaultsBtn->setObjectName("limitsDefaultsButton");
        connect(defaultsBtn, &QPushButton::clicked, this, &GroupLimitsDialog::resetDefaults);
        buttons->addWidget(defaultsBtn);
    }
    buttons->addStretch();
    auto closeBtn = new QPushButton(editable_ ? tr("Cancel") : tr("Close"));
    connect(closeBtn, &QPushButton::clicked, this, &QDialog::reject);
    buttons->addWidget(closeBtn);
    if (editable_) {
        saveButton_ = new QPushButton(tr("Save"));
        saveButton_->setObjectName("limitsSaveButton");
        saveButton_->setDefault(true);
        connect(saveButton_, &QPushButton::clicked, this, &GroupLimitsDialog::save);
        buttons->addWidget(saveButton_);
    }
    outer->addLayout(buttons);

    loadFrom(initial_);
    for (auto *sp : {chatHour_, chatDay_, chatFirst_, chatKb_, postHour_, postDay_, postFirst_,
                     postKb_, adminAdd_, removePct_, removeMin_, keyChanges_})
        connect(sp, &QSpinBox::valueChanged, this, &GroupLimitsDialog::updateSaveEnabled);
    updateSaveEnabled();
}

void GroupLimitsDialog::loadFrom(const QVariantMap &l) {
    const bmc::group::Limits def;
    chatHour_->setValue(l.value("chatHour", qint64(def.chat.hour)).toInt());
    chatDay_->setValue(l.value("chatDay", qint64(def.chat.day)).toInt());
    chatFirst_->setValue(l.value("chatFirst", qint64(def.chat.first)).toInt());
    chatKb_->setValue(int(l.value("chatBytes", qint64(def.chat.bytes)).toLongLong() / 1024));
    postHour_->setValue(l.value("postHour", qint64(def.post.hour)).toInt());
    postDay_->setValue(l.value("postDay", qint64(def.post.day)).toInt());
    postFirst_->setValue(l.value("postFirst", qint64(def.post.first)).toInt());
    const qint64 pb = l.value("postBytes", qint64(def.post.bytes)).toLongLong();
    postKb_->setValue(pb >= 261000 ? 255 : int(pb / 1024));
    adminAdd_->setValue(l.value("add", qint64(def.add)).toInt());
    removePct_->setValue(l.value("removePercent", qint64(def.removePercent)).toInt());
    removeMin_->setValue(l.value("removeMin", qint64(def.removeMin)).toInt());
    keyChanges_->setValue(l.value("keyChanges", qint64(def.keyChanges)).toInt());
}

bool GroupLimitsDialog::hasChanges() const {
    const bmc::group::Limits def;
    const auto cur = [&](const char *k, qint64 fb) { return initial_.value(k, fb).toLongLong(); };
    const qint64 curChatKb = cur("chatBytes", def.chat.bytes) / 1024;
    const qint64 curPostB = cur("postBytes", def.post.bytes);
    const qint64 curPostKb = curPostB >= 261000 ? 255 : curPostB / 1024;
    return chatHour_->value() != cur("chatHour", def.chat.hour) ||
           chatDay_->value() != cur("chatDay", def.chat.day) ||
           chatFirst_->value() != cur("chatFirst", def.chat.first) ||
           chatKb_->value() != curChatKb || postHour_->value() != cur("postHour", def.post.hour) ||
           postDay_->value() != cur("postDay", def.post.day) ||
           postFirst_->value() != cur("postFirst", def.post.first) ||
           postKb_->value() != curPostKb || adminAdd_->value() != cur("add", def.add) ||
           removePct_->value() != cur("removePercent", def.removePercent) ||
           removeMin_->value() != cur("removeMin", def.removeMin) ||
           keyChanges_->value() != cur("keyChanges", def.keyChanges);
}

void GroupLimitsDialog::updateSaveEnabled() {
    if (saveButton_)
        saveButton_->setEnabled(editable_ && hasChanges());
}

void GroupLimitsDialog::resetDefaults() {
    const bmc::group::Limits def;
    loadFrom({{"chatHour", qint64(def.chat.hour)},
              {"chatDay", qint64(def.chat.day)},
              {"chatFirst", qint64(def.chat.first)},
              {"chatBytes", qint64(def.chat.bytes)},
              {"postHour", qint64(def.post.hour)},
              {"postDay", qint64(def.post.day)},
              {"postFirst", qint64(def.post.first)},
              {"postBytes", qint64(def.post.bytes)},
              {"add", qint64(def.add)},
              {"removePercent", qint64(def.removePercent)},
              {"removeMin", qint64(def.removeMin)},
              {"keyChanges", qint64(def.keyChanges)}});
    updateSaveEnabled();
}

void GroupLimitsDialog::save() {
    if (!editable_ || !hasChanges())
        return;
    bmc::group::Limits lim;
    lim.chat.hour = chatHour_->value();
    lim.chat.day = chatDay_->value();
    lim.chat.first = chatFirst_->value();
    lim.chat.bytes = qint64(chatKb_->value()) * 1024;
    lim.post.hour = postHour_->value();
    lim.post.day = postDay_->value();
    lim.post.first = postFirst_->value();
    lim.post.bytes = postKb_->value() >= 255 ? 261000 : qint64(postKb_->value()) * 1024;
    lim.add = adminAdd_->value();
    lim.removePercent = removePct_->value();
    lim.removeMin = removeMin_->value();
    lim.keyChanges = keyChanges_->value();
    bmc::group::Order order;
    order.limits = lim;
    if (session_.groupSendOrder(group_, order) > 0)
        accept();
}

// --- GroupUndoDialog -----------------------------------------------------------------------------

GroupUndoDialog::GroupUndoDialog(Session &session, const QString &group, const QString &admin,
                                 const QString &adminName, QWidget *parent)
    : QDialog(parent), session_(session), group_(group), admin_(admin) {
    setObjectName("groupUndoDialog");
    setWindowTitle(tr("Undo actions of %1").arg(adminName));
    resize(500, 440);

    statements_ = session_.groupUndoableStatements(group_, admin_);

    auto outer = new QVBoxLayout(this);
    outer->setSpacing(10);

    auto dayRow = new QHBoxLayout;
    dayRow->addWidget(new QLabel(tr("Undo actions from day")));
    sinceCombo_ = new QComboBox;
    sinceCombo_->setObjectName("undoSinceCombo");
    QList<qint64> days;
    for (const auto &v : statements_) {
        const qint64 d = v.toMap()["day"].toLongLong();
        if (!days.contains(d))
            days << d;
    }
    std::sort(days.begin(), days.end(), std::greater<qint64>());
    for (const qint64 d : days)
        sinceCombo_->addItem(formatDay(d), qint64(d * 86400));
    dayRow->addWidget(sinceCombo_, 1);
    outer->addLayout(dayRow);

    outer->addWidget(new QLabel(tr("Checked actions will be undone (uncheck to keep):")));
    items_ = new QListWidget;
    items_->setObjectName("undoItemsList");
    outer->addWidget(items_, 1);

    alsoDismiss_ = new QCheckBox(tr("Also dismiss %1 as admin").arg(adminName));
    alsoDismiss_->setObjectName("undoAlsoDismiss");
    alsoDismiss_->setChecked(true);
    outer->addWidget(alsoDismiss_);

    auto previewHdr =
        new QLabel("<b>" + tr("Preview of resulting membership").toHtmlEscaped() + "</b>");
    outer->addWidget(previewHdr);

    preview_ = new QLabel;
    preview_->setObjectName("undoPreviewLabel");
    preview_->setWordWrap(true);
    preview_->setFrameShape(QFrame::StyledPanel);
    preview_->setMargin(8);
    outer->addWidget(preview_);

    auto buttons = new QHBoxLayout;
    buttons->addStretch();
    auto cancelBtn = new QPushButton(tr("Cancel"));
    applyButton_ = new QPushButton(tr("Undo selected"));
    applyButton_->setObjectName("undoApplyButton");
    applyButton_->setDefault(true);
    connect(cancelBtn, &QPushButton::clicked, this, &QDialog::reject);
    connect(applyButton_, &QPushButton::clicked, this, &GroupUndoDialog::applyUndo);
    buttons->addWidget(cancelBtn);
    buttons->addWidget(applyButton_);
    outer->addLayout(buttons);

    connect(sinceCombo_, &QComboBox::currentIndexChanged, this, &GroupUndoDialog::rebuildItems);
    connect(items_, &QListWidget::itemChanged, this, &GroupUndoDialog::updatePreview);
    connect(alsoDismiss_, &QCheckBox::toggled, this, &GroupUndoDialog::updatePreview);
    rebuildItems();
}

void GroupUndoDialog::rebuildItems() {
    items_->blockSignals(true);
    items_->clear();
    const qint64 since = sinceCombo_->currentData().toLongLong();
    for (const auto &v : statements_) {
        const auto m = v.toMap();
        if (m["arrived"].toLongLong() < since)
            continue;
        const auto act = m["act"].toString();
        const auto person = m["person"].toString();
        const auto personName = m["personName"].toString();
        const auto when = formatDay(m["day"].toLongLong());
        auto item = new QListWidgetItem(QString("%1 %2 (%3)").arg(act, personName, when));
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(Qt::Checked);
        item->setData(Qt::UserRole, person);
        items_->addItem(item);
    }
    items_->blockSignals(false);
    updatePreview();
}

void GroupUndoDialog::updatePreview() {
    if (sinceCombo_->count() == 0) {
        preview_->setText(tr("This admin has no recent counted actions to undo."));
        applyButton_->setEnabled(false);
        return;
    }
    const qint64 since = sinceCombo_->currentData().toLongLong();
    QStringList except;
    for (int i = 0; i < items_->count(); ++i) {
        const auto *it = items_->item(i);
        if (it->checkState() != Qt::Checked)
            except << it->data(Qt::UserRole).toString();
    }
    const auto prev =
        session_.groupPreviewUndo(group_, admin_, since, except, alsoDismiss_->isChecked());
    const auto ret = prev["willReturn"].toStringList();
    const auto rem = prev["willRemove"].toStringList();
    const auto ban = prev["willBan"].toStringList();
    const auto unban = prev["willUnban"].toStringList();

    QStringList lines;
    if (!ret.isEmpty())
        lines << tr("Will come back: %1").arg(ret.join(", "));
    if (!rem.isEmpty())
        lines << tr("Will be removed: %1").arg(rem.join(", "));
    if (!ban.isEmpty())
        lines << tr("Will be banned again: %1").arg(ban.join(", "));
    if (!unban.isEmpty())
        lines << tr("Will be unbanned: %1").arg(unban.join(", "));
    if (lines.isEmpty())
        lines << tr("No membership changes will result from this undo.");
    preview_->setText(lines.join("\n"));
    applyButton_->setEnabled(true);
}

void GroupUndoDialog::applyUndo() {
    if (sinceCombo_->count() == 0)
        return;
    const qint64 since = sinceCombo_->currentData().toLongLong();
    QStringList except;
    for (int i = 0; i < items_->count(); ++i) {
        const auto *it = items_->item(i);
        if (it->checkState() != Qt::Checked)
            except << it->data(Qt::UserRole).toString();
    }
    bmc::group::Order order;
    bmc::group::Undo u;
    u.admin = bridge::toStd(admin_);
    u.since = since;
    for (const auto &p : except)
        u.except.push_back(bridge::toStd(p));
    order.undo = std::move(u);
    if (alsoDismiss_->isChecked()) {
        const auto info = session_.groupInfo(group_);
        std::vector<std::string> admins;
        for (const auto &v : info["members"].toList()) {
            const auto m = v.toMap();
            if (m["role"].toString() == "admin" && m["address"].toString() != admin_)
                admins.push_back(bridge::toStd(m["address"].toString()));
        }
        order.admins = std::move(admins);
    }
    if (session_.groupSendOrder(group_, order) > 0)
        accept();
}

// --- GroupAboutDialog ----------------------------------------------------------------------------

GroupAboutDialog::GroupAboutDialog(Session &session, const QString &group, bool dark,
                                   int initialTab, QWidget *parent)
    : QDialog(parent), session_(session), group_(group), dark_(dark) {
    setObjectName("groupAboutDialog");
    resize(580, 520);

    auto outer = new QVBoxLayout(this);
    outer->setSpacing(10);

    tabs_ = new QTabWidget;
    tabs_->setObjectName("groupAboutTabs");

    const auto makeScrollTab = [](const QString &name, QVBoxLayout **target) {
        auto scroll = new QScrollArea;
        scroll->setObjectName(name);
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        auto inner = new QWidget;
        *target = new QVBoxLayout(inner);
        (*target)->setContentsMargins(10, 10, 10, 10);
        (*target)->setSpacing(10);
        scroll->setWidget(inner);
        return scroll;
    };

    tabs_->addTab(makeScrollTab("groupDetailsTab", &detailsLayout_), tr("Details"));
    tabs_->addTab(makeScrollTab("groupMembersTab", &membersLayout_), tr("Members"));
    tabs_->addTab(makeScrollTab("groupWaitingTab", &waitingLayout_), tr("Waiting"));
    tabs_->addTab(makeScrollTab("groupSettingsTab", &settingsLayout_), tr("Settings"));
    outer->addWidget(tabs_, 1);

    auto buttons = new QHBoxLayout;
    buttons->addStretch();
    auto closeBtn = new QPushButton(tr("Close"));
    connect(closeBtn, &QPushButton::clicked, this, &QDialog::accept);
    buttons->addWidget(closeBtn);
    outer->addLayout(buttons);

    connect(tabs_, &QTabWidget::currentChanged, this, [this](int idx) {
        if (idx == 2)
            session_.markGroupWaitingOpened(group_);
    });
    connect(&session_, &Session::groupsChanged, this, &GroupAboutDialog::refresh);
    connect(&session_.nicks(), &NickClient::changed, this, &GroupAboutDialog::refresh);

    refresh();
    if (initialTab >= 0 && initialTab < tabs_->count()) {
        tabs_->setCurrentIndex(initialTab);
        if (initialTab == 2)
            session_.markGroupWaitingOpened(group_);
    }
}

void GroupAboutDialog::refresh() {
    const auto info = session_.groupInfo(group_);
    if (info.isEmpty())
        return;
    const auto title = info["title"].toString();
    const auto gName = info["name"].toString();
    setWindowTitle(tr("About %1").arg(gName.isEmpty() ? title : gName));

    const int waitCount = info["waitingCount"].toInt();
    tabs_->setTabText(2, waitCount > 0 ? tr("Waiting (%1)").arg(waitCount) : tr("Waiting"));
    const bool isBoss = info["isBoss"].toBool();
    tabs_->setTabVisible(2, isBoss);

    rebuildDetails(info);
    rebuildMembers(info);
    if (isBoss)
        rebuildWaiting(info);
    rebuildSettings(info);
}

void GroupAboutDialog::rebuildDetails(const QVariantMap &info) {
    clearLayout(detailsLayout_);
    const auto title = info["title"].toString();
    const auto gName = info["name"].toString();
    const bool confirmed = info["nameConfirmed"].toBool();
    const auto about = info["about"].toString();
    const bool hasState = info["hasState"].toBool();
    const bool closed = info["closed"].toBool();
    const bool isBoss = info["isBoss"].toBool();
    const bool isOwner = info["isOwner"].toBool();
    const bool isPublic = info["isPublic"].toBool();
    const bool isFollower = info["isFollower"].toBool();
    const bool serverRun = info["serverRun"].toBool();
    const int serverSilentDays = info["serverSilentDays"].toInt();
    const bool runsHere = info["runsHere"].toBool();
    const qint64 pub = info["published"].toLongLong();

    auto titleRow = new QHBoxLayout;
    auto iconLbl = new QLabel;
    iconLbl->setObjectName("aboutKindIcon");
    iconLbl->setPixmap(materialIcon(isPublic ? "globe" : "lock", iconColor(dark_)).pixmap(18, 18));
    titleRow->addWidget(iconLbl);
    auto titleLbl = new QLabel("<b>" + (title.isEmpty() ? group_ : title).toHtmlEscaped() + "</b>");
    titleLbl->setStyleSheet("font-size:15px;");
    titleLbl->setTextInteractionFlags(Qt::TextSelectableByMouse);
    titleRow->addWidget(titleLbl);
    if (!gName.isEmpty()) {
        auto nameLbl = new QLabel(gName);
        nameLbl->setStyleSheet("color:palette(link);font-weight:600;");
        titleRow->addWidget(nameLbl);
        if (!confirmed) {
            auto askBtn = new QToolButton;
            askBtn->setObjectName("aboutConfirmNameButton");
            askBtn->setText("?");
            askBtn->setToolTip(tr("Unconfirmed group name. Click to ask the nickbot."));
            connect(askBtn, &QToolButton::clicked, this, [this, gName, askBtn] {
                const auto problem = session_.nicks().lookupGroupAddress(gName);
                if (!problem.isEmpty())
                    QMessageBox::information(this, tr("Check group name"), problem);
                else
                    askBtn->setEnabled(false);
            });
            titleRow->addWidget(askBtn);
        }
    }
    titleRow->addStretch();
    detailsLayout_->addLayout(titleRow);

    if (!about.isEmpty()) {
        auto aboutLbl = new QLabel(about);
        aboutLbl->setWordWrap(true);
        detailsLayout_->addWidget(aboutLbl);
    }

    auto meta =
        new QLabel((isPublic ? tr("Public · %1 members · last updated %2")
                             : tr("Private · %1 members · last updated %2"))
                       .arg(info["memberCount"].toInt())
                       .arg(pub > 0 ? QLocale().toString(QDateTime::fromSecsSinceEpoch(pub).date(),
                                                         QLocale::ShortFormat)
                                    : tr("waiting for first state")));
    meta->setObjectName("aboutKindMeta");
    meta->setStyleSheet("color:palette(mid);font-size:12px;");
    detailsLayout_->addWidget(meta);

    if (serverRun && !isPublic) {
        auto srvNote = new QLabel(
            tr("A server runs this group's coordinator (whoever runs the server can read this "
               "private group)."));
        srvNote->setObjectName("aboutServerNotice");
        srvNote->setWordWrap(true);
        srvNote->setStyleSheet("color:#c98a1e;font-size:12px;");
        detailsLayout_->addWidget(srvNote);
    }
    if (isOwner && serverRun) {
        const auto pubStr = pub > 0 ? QLocale().toString(QDateTime::fromSecsSinceEpoch(pub).date(),
                                                         QLocale::ShortFormat)
                                    : tr("unknown");
        auto coordNote =
            new QLabel(serverSilentDays >= 15
                           ? tr("Coordinator: on a server · silent for %1 days (last state %2)")
                                 .arg(serverSilentDays)
                                 .arg(pubStr)
                           : tr("Coordinator: on a server · last state %1").arg(pubStr));
        coordNote->setObjectName("aboutCoordinatorStatus");
        coordNote->setWordWrap(true);
        coordNote->setStyleSheet(serverSilentDays >= 15 ? "color:#c98a1e;font-size:12px;"
                                                        : "color:palette(mid);font-size:12px;");
        detailsLayout_->addWidget(coordNote);
    }

    auto addrRow = new QHBoxLayout;
    auto addrLbl = new QLabel(group_);
    addrLbl->setObjectName("aboutCoordinatorAddress");
    addrLbl->setTextInteractionFlags(Qt::TextSelectableByMouse);
    addrLbl->setStyleSheet("font-family:monospace;font-size:12px;");
    auto copyBtn = new QPushButton(tr("Copy address"));
    copyBtn->setObjectName("aboutCopyAddressButton");
    connect(copyBtn, &QPushButton::clicked, this, [this] { session_.copyAddress(group_); });
    addrRow->addWidget(addrLbl, 1);
    addrRow->addWidget(copyBtn);
    detailsLayout_->addLayout(addrRow);

    auto muteChat = new QCheckBox(tr("Mute chat notifications and unread count"));
    muteChat->setObjectName("aboutMuteChat");
    muteChat->setChecked(info["mutedChat"].toBool());
    connect(muteChat, &QCheckBox::toggled, this,
            [this](bool on) { session_.setGroupMuted(group_, false, on); });
    detailsLayout_->addWidget(muteChat);

    auto mutePosts = new QCheckBox(tr("Mute post notifications and unread count"));
    mutePosts->setObjectName("aboutMutePosts");
    mutePosts->setChecked(info["mutedPosts"].toBool());
    connect(mutePosts, &QCheckBox::toggled, this,
            [this](bool on) { session_.setGroupMuted(group_, true, on); });
    detailsLayout_->addWidget(mutePosts);

    if (isBoss && !closed) {
        auto addRow = new QHBoxLayout;
        auto addBtn = new QPushButton(tr("Add people…"));
        addBtn->setObjectName("aboutAddPeopleButton");
        addBtn->setEnabled(hasState);
        connect(addBtn, &QPushButton::clicked, this, &GroupAboutDialog::openInviteDialog);
        addRow->addWidget(addBtn);
        addRow->addStretch();
        detailsLayout_->addLayout(addRow);
    }

    const auto invitedList = session_.groupInvited(group_);
    if (!invitedList.isEmpty()) {
        detailsLayout_->addWidget(new QLabel("<b>" + tr("Invited").toHtmlEscaped() + "</b>"));
        for (const auto &v : invitedList) {
            const auto inv = v.toMap();
            const auto person = inv["person"].toString();
            auto row = new QHBoxLayout;
            const auto untilStr =
                QLocale().toString(QDateTime::fromSecsSinceEpoch(inv["until"].toLongLong()).date(),
                                   QLocale::ShortFormat);
            auto lbl = new QLabel(
                tr("%1 · %2 · until %3")
                    .arg(inv["personName"].toString(),
                         inv["received"].toBool() ? tr("invite received") : tr("invite sent"),
                         untilStr));
            lbl->setWordWrap(true);
            auto cancelBtn = new QPushButton(tr("Cancel invite"));
            cancelBtn->setObjectName("cancelInviteButton");
            connect(cancelBtn, &QPushButton::clicked, this,
                    [this, person] { session_.groupUninvite(group_, person); });
            row->addWidget(lbl, 1);
            row->addWidget(cancelBtn);
            detailsLayout_->addLayout(row);
        }
    }

    detailsLayout_->addStretch();

    auto dangerRow = new QHBoxLayout;
    if (isFollower) {
        auto unfollowBtn = new QPushButton(tr("Unfollow"));
        unfollowBtn->setObjectName("aboutUnfollowGroupButton");
        connect(unfollowBtn, &QPushButton::clicked, this, [this] {
            if (QMessageBox::question(
                    this, tr("Unfollow group?"),
                    tr("Stop following this group and remove its local history from this "
                       "mailbox?")) == QMessageBox::Yes) {
                if (session_.groupRemove(group_)) {
                    removed_ = true;
                    accept();
                }
            }
        });
        dangerRow->addWidget(unfollowBtn);
    } else {
        if (info["isMember"].toBool() && !isOwner && !closed) {
            auto leaveBtn = new QPushButton(tr("Leave group"));
            leaveBtn->setObjectName("aboutLeaveGroupButton");
            connect(leaveBtn, &QPushButton::clicked, this, [this] {
                if (QMessageBox::question(
                        this, tr("Leave group?"),
                        tr("You will stop receiving new messages in this group.")) ==
                    QMessageBox::Yes) {
                    session_.groupSendStatement(group_, "leave", {});
                }
            });
            dangerRow->addWidget(leaveBtn);
        }
        auto removeBtn = new QPushButton(tr("Remove group"));
        removeBtn->setObjectName("aboutRemoveGroupButton");
        connect(removeBtn, &QPushButton::clicked, this, [this, runsHere, closed] {
            const QString msg =
                runsHere && !closed
                    ? tr("This app runs this group as its coordinator. Removing it deletes the "
                         "local copy and stops publishing states until you restore it with its "
                         "exact title and owner identity. Remove anyway?")
                    : tr("Remove this group and its local history from this mailbox?");
            if (QMessageBox::question(this, tr("Remove group?"), msg) == QMessageBox::Yes) {
                if (session_.groupRemove(group_)) {
                    removed_ = true;
                    accept();
                }
            }
        });
        dangerRow->addWidget(removeBtn);
    }
    dangerRow->addStretch();
    detailsLayout_->addLayout(dangerRow);
}

void GroupAboutDialog::rebuildMembers(const QVariantMap &info) {
    clearLayout(membersLayout_);
    const bool hasState = info["hasState"].toBool();
    const bool closed = info["closed"].toBool();
    const bool isOwner = info["isOwner"].toBool();
    const bool isAdmin = info["isAdmin"].toBool();
    const bool isBoss = info["isBoss"].toBool();
    const bool isPublic = info["isPublic"].toBool();

    if (isAdmin && !isOwner && info.contains("adminAddLimit")) {
        auto headsUp = new QLabel(
            tr("Your daily admin allowance: %1 / %2 added · %3 / %4 removed or banned today.")
                .arg(info["adminAddsToday"].toInt())
                .arg(info["adminAddLimit"].toLongLong())
                .arg(info["adminRemovesToday"].toInt())
                .arg(info["adminRemoveLimit"].toLongLong()));
        headsUp->setObjectName("adminLimitHeadsUp");
        headsUp->setStyleSheet("color:palette(mid);font-size:12px;");
        headsUp->setWordWrap(true);
        membersLayout_->addWidget(headsUp);
    }

    const auto members = info["members"].toList();
    if (members.isEmpty()) {
        membersLayout_->addWidget(new QLabel(tr("No member list available yet.")));
    }
    const int adminCount = info["adminCount"].toInt();
    for (const auto &v : members) {
        const auto m = v.toMap();
        const auto addr = m["address"].toString();
        const auto disp = m["displayName"].toString();
        const auto role = m["role"].toString();
        const bool isMe = m["isMe"].toBool();
        const bool hasWritten = m["hasWritten"].toBool();
        const bool keyMissing = m["keyMissing"].toBool();
        const bool muted = m["muted"].toBool();

        auto row = new QHBoxLayout;
        QString text = "<b>" + disp.toHtmlEscaped() + "</b>";
        if (role == "owner")
            text += " · " + tr("owner").toHtmlEscaped();
        else if (role == "admin")
            text += " · " + tr("admin").toHtmlEscaped();
        if (!hasWritten)
            text += " · <i>" + tr("added, has not written yet").toHtmlEscaped() + "</i>";
        if (!isPublic && keyMissing)
            text += " · <i>" + tr("waiting for encryption key").toHtmlEscaped() + "</i>";
        if (muted)
            text += " · <i>" + tr("muted").toHtmlEscaped() + "</i>";
        auto lbl = new QLabel(text);
        lbl->setToolTip(addr);
        lbl->setWordWrap(true);
        row->addWidget(lbl, 1);

        if (!isMe) {
            auto muteBtn = new QPushButton(muted ? tr("Unmute") : tr("Mute"));
            connect(muteBtn, &QPushButton::clicked, this,
                    [this, addr, muted] { session_.setGroupPersonMuted(group_, addr, !muted); });
            row->addWidget(muteBtn);
        }

        if (hasState && !closed && !isMe) {
            if (isOwner && role == "member") {
                auto promote = new QPushButton(tr("Make admin"));
                promote->setObjectName("memberMakeAdminButton");
                promote->setEnabled(adminCount < int(bmc::group::kMaxAdmins));
                connect(promote, &QPushButton::clicked, this, [this, addr, members] {
                    std::vector<std::string> nextAdmins;
                    for (const auto &entry : members) {
                        const auto em = entry.toMap();
                        if (em["role"].toString() == "admin")
                            nextAdmins.push_back(bridge::toStd(em["address"].toString()));
                    }
                    nextAdmins.push_back(bridge::toStd(addr));
                    bmc::group::Order order;
                    order.admins = std::move(nextAdmins);
                    session_.groupSendOrder(group_, order);
                });
                row->addWidget(promote);
            }
            if (isOwner && role == "admin") {
                auto dismiss = new QPushButton(tr("Dismiss"));
                dismiss->setObjectName("memberDismissButton");
                connect(dismiss, &QPushButton::clicked, this, [this, addr, members] {
                    std::vector<std::string> nextAdmins;
                    for (const auto &entry : members) {
                        const auto em = entry.toMap();
                        if (em["role"].toString() == "admin" && em["address"].toString() != addr)
                            nextAdmins.push_back(bridge::toStd(em["address"].toString()));
                    }
                    bmc::group::Order order;
                    order.admins = std::move(nextAdmins);
                    session_.groupSendOrder(group_, order);
                });
                row->addWidget(dismiss);

                auto undoBtn = new QPushButton(tr("Undo…"));
                undoBtn->setObjectName("memberUndoButton");
                connect(undoBtn, &QPushButton::clicked, this, [this, addr, disp] {
                    GroupUndoDialog dlg(session_, group_, addr, disp, this);
                    dlg.exec();
                });
                row->addWidget(undoBtn);
            }
            if ((isOwner && role != "owner") || (isAdmin && role == "member")) {
                auto remBtn = new QPushButton(tr("Remove"));
                remBtn->setObjectName("memberRemoveButton");
                connect(remBtn, &QPushButton::clicked, this,
                        [this, addr] { session_.groupSendStatement(group_, "remove", addr); });
                row->addWidget(remBtn);

                auto banBtn = new QPushButton(tr("Ban"));
                banBtn->setObjectName("memberBanButton");
                connect(banBtn, &QPushButton::clicked, this,
                        [this, addr] { session_.groupSendStatement(group_, "ban", addr); });
                row->addWidget(banBtn);
            }
        }
        membersLayout_->addLayout(row);
    }

    const auto banned = info["banned"].toList();
    if (!banned.isEmpty()) {
        membersLayout_->addWidget(new QLabel("<b>" + tr("Banned").toHtmlEscaped() + "</b>"));
        for (const auto &v : banned) {
            const auto b = v.toMap();
            const auto addr = b["address"].toString();
            auto row = new QHBoxLayout;
            auto lbl = new QLabel(b["displayName"].toString());
            lbl->setToolTip(addr);
            row->addWidget(lbl, 1);
            if (hasState && isBoss && !closed) {
                auto unbanBtn = new QPushButton(tr("Unban"));
                unbanBtn->setObjectName("memberUnbanButton");
                connect(unbanBtn, &QPushButton::clicked, this,
                        [this, addr] { session_.groupSendStatement(group_, "unban", addr); });
                row->addWidget(unbanBtn);
            }
            membersLayout_->addLayout(row);
        }
    }
    membersLayout_->addStretch();
}

void GroupAboutDialog::rebuildWaiting(const QVariantMap &info) {
    clearLayout(waitingLayout_);
    const bool isOwner = info["isOwner"].toBool();
    const bool hasState = info["hasState"].toBool();
    const auto reqs = session_.groupRequests(group_);
    const auto waitStmts = info["waitingStatements"].toList();
    const auto sentBack = isOwner ? session_.groupSentBack(group_) : QVariantMap();

    if (reqs.isEmpty() && waitStmts.isEmpty() && sentBack.isEmpty()) {
        waitingLayout_->addWidget(new QLabel(tr("Nothing is waiting for review.")));
        waitingLayout_->addStretch();
        return;
    }

    QVariantList shownReqs, asideReqs;
    for (const auto &v : reqs) {
        if (v.toMap()["setAside"].toBool())
            asideReqs << v;
        else
            shownReqs << v;
    }

    const auto addRequestRow = [this](QVBoxLayout *target, const QVariantMap &r, bool isAside) {
        const auto person = r["person"].toString();
        const auto words = r["words"].toString();
        const auto answers = r["answersText"].toString();
        const auto rawNote = r["note"].toString();
        auto row = new QHBoxLayout;
        QString text = "<b>" + r["personName"].toString().toHtmlEscaped() + "</b>";
        if (!answers.isEmpty())
            text += "<br>" + answers.toHtmlEscaped().replace('\n', "<br>");
        else if (!words.isEmpty())
            text += "<br>“" + words.toHtmlEscaped() + "”";
        if (!rawNote.isEmpty()) {
            const bool failed = rawNote == QStringLiteral("The check failed");
            const QString displayNote = failed ? tr("The check failed") : rawNote;
            const QString color = failed ? QStringLiteral("#c98a1e") : QStringLiteral("#7a7a7a");
            text += QStringLiteral("<br><span style=\"color:%1;font-size:12px;\">%2</span>")
                        .arg(color, displayNote.toHtmlEscaped());
        }
        auto lbl = new QLabel(text);
        lbl->setObjectName(isAside ? "setAsideRequestLabel" : "waitingRequestLabel");
        lbl->setToolTip(person);
        lbl->setWordWrap(true);
        auto allowBtn = new QPushButton(tr("Allow"));
        allowBtn->setObjectName(isAside ? "setAsideAllowRequestButton"
                                        : "waitingAllowRequestButton");
        connect(allowBtn, &QPushButton::clicked, this,
                [this, person] { session_.groupAllowRequest(group_, person); });
        auto refuseBtn = new QPushButton(tr("Refuse"));
        refuseBtn->setObjectName(isAside ? "setAsideRefuseRequestButton"
                                         : "waitingRefuseRequestButton");
        connect(refuseBtn, &QPushButton::clicked, this,
                [this, person] { session_.groupRefuseRequest(group_, person); });
        row->addWidget(lbl, 1);
        row->addWidget(allowBtn);
        row->addWidget(refuseBtn);
        target->addLayout(row);
    };

    if (!shownReqs.isEmpty()) {
        auto hdrRow = new QHBoxLayout;
        hdrRow->addWidget(
            new QLabel("<b>" + tr("Join requests (%1)").arg(shownReqs.size()) + "</b>"));
        hdrRow->addStretch();
        auto refuseAll = new QPushButton(tr("Refuse all requests"));
        refuseAll->setObjectName("refuseAllRequestsButton");
        connect(refuseAll, &QPushButton::clicked, this,
                [this] { session_.groupRefuseAllRequests(group_); });
        hdrRow->addWidget(refuseAll);
        waitingLayout_->addLayout(hdrRow);

        for (const auto &v : shownReqs)
            addRequestRow(waitingLayout_, v.toMap(), false);
    }

    if (!asideReqs.isEmpty()) {
        auto toggle = new QToolButton;
        toggle->setObjectName("setAsideToggleButton");
        toggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        toggle->setArrowType(Qt::RightArrow);
        toggle->setAutoRaise(true);
        toggle->setCheckable(true);
        toggle->setChecked(false);
        toggle->setText(tr("Set aside by the check (%1)").arg(asideReqs.size()));
        waitingLayout_->addWidget(toggle);

        auto asideBox = new QWidget;
        asideBox->setObjectName("setAsideContainer");
        auto asideLayout = new QVBoxLayout(asideBox);
        asideLayout->setContentsMargins(16, 4, 0, 4);
        asideLayout->setSpacing(6);
        for (const auto &v : asideReqs)
            addRequestRow(asideLayout, v.toMap(), true);
        asideBox->hide();
        waitingLayout_->addWidget(asideBox);

        connect(toggle, &QToolButton::toggled, asideBox, [toggle, asideBox](bool expanded) {
            toggle->setArrowType(expanded ? Qt::DownArrow : Qt::RightArrow);
            asideBox->setVisible(expanded);
        });
    }

    if (isOwner && !waitStmts.isEmpty()) {
        waitingLayout_->addWidget(
            new QLabel("<b>" + tr("Admin actions over daily limit").toHtmlEscaped() + "</b>"));
        for (const auto &v : waitStmts) {
            const auto s = v.toMap();
            const auto tag = bmc::group::Tag(s["tag"].toULongLong());
            const auto targetNames = s["targetNames"].toStringList();
            auto row = new QHBoxLayout;
            auto lbl = new QLabel(tr("%1 · %2 (%3 people)")
                                      .arg(s["authorName"].toString(), s["act"].toString())
                                      .arg(s["count"].toInt()));
            lbl->setWordWrap(true);
            auto showBtn = new QPushButton(tr("Show"));
            connect(showBtn, &QPushButton::clicked, this, [this, targetNames] {
                QMessageBox::information(this, tr("Waiting action details"),
                                         targetNames.join("\n"));
            });
            auto allowBtn = new QPushButton(tr("Allow"));
            allowBtn->setObjectName("waitingAllowStmtButton");
            allowBtn->setEnabled(hasState);
            connect(allowBtn, &QPushButton::clicked, this, [this, tag] {
                bmc::group::Order order;
                order.allow.push_back(tag);
                session_.groupSendOrder(group_, order);
            });
            auto refuseBtn = new QPushButton(tr("Refuse"));
            refuseBtn->setObjectName("waitingRefuseStmtButton");
            refuseBtn->setEnabled(hasState);
            connect(refuseBtn, &QPushButton::clicked, this, [this, tag] {
                bmc::group::Order order;
                order.refuse.push_back(tag);
                session_.groupSendOrder(group_, order);
            });
            row->addWidget(lbl, 1);
            row->addWidget(showBtn);
            row->addWidget(allowBtn);
            row->addWidget(refuseBtn);
            waitingLayout_->addLayout(row);
        }
    }

    if (isOwner && !sentBack.isEmpty()) {
        waitingLayout_->addWidget(
            new QLabel("<b>" + tr("Newer list sent by a member").toHtmlEscaped() + "</b>"));
        const auto pub = sentBack["published"].toLongLong();
        const auto dateStr =
            QLocale().toString(QDateTime::fromSecsSinceEpoch(pub).date(), QLocale::ShortFormat);
        const bool canTake = sentBack["canTakeOver"].toBool();
        auto lbl = new QLabel(tr("%1 sent a newer list of %2 (%3 members)")
                                  .arg(sentBack["senderName"].toString(), dateStr)
                                  .arg(sentBack["memberCount"].toInt()));
        lbl->setWordWrap(true);
        waitingLayout_->addWidget(lbl);

        QStringList diffLines;
        if (const auto a = sentBack["addedMembers"].toStringList(); !a.isEmpty())
            diffLines << tr("Added members: %1").arg(a.join(", "));
        if (const auto r = sentBack["removedMembers"].toStringList(); !r.isEmpty())
            diffLines << tr("Removed members: %1").arg(r.join(", "));
        if (const auto a = sentBack["addedAdmins"].toStringList(); !a.isEmpty())
            diffLines << tr("Added admins: %1").arg(a.join(", "));
        if (const auto r = sentBack["removedAdmins"].toStringList(); !r.isEmpty())
            diffLines << tr("Removed admins: %1").arg(r.join(", "));
        if (const auto a = sentBack["addedBanned"].toStringList(); !a.isEmpty())
            diffLines << tr("Added bans: %1").arg(a.join(", "));
        if (const auto r = sentBack["removedBanned"].toStringList(); !r.isEmpty())
            diffLines << tr("Removed bans: %1").arg(r.join(", "));

        auto btnRow = new QHBoxLayout;
        auto showBtn = new QPushButton(tr("Show"));
        connect(showBtn, &QPushButton::clicked, this, [this, diffLines] {
            QMessageBox::information(this, tr("Differences in member list"),
                                     diffLines.isEmpty() ? tr("No membership differences.")
                                                         : diffLines.join("\n"));
        });
        auto takeBtn = new QPushButton(tr("Take it over"));
        takeBtn->setObjectName("waitingTakeOverButton");
        takeBtn->setEnabled(canTake && hasState);
        if (!canTake)
            takeBtn->setToolTip(tr("This computer does not know where the two lists parted. "
                                   "Inspect the differences and update the list by hand."));
        const auto shaHex = sentBack["sha256Hex"].toString();
        connect(takeBtn, &QPushButton::clicked, this, [this, shaHex] {
            const auto raw = QByteArray::fromHex(shaHex.toLatin1());
            bmc::group::Order order;
            order.takeOver.assign(reinterpret_cast<const unsigned char *>(raw.constData()),
                                  reinterpret_cast<const unsigned char *>(raw.constData()) +
                                      raw.size());
            session_.groupSendOrder(group_, order);
        });
        auto keepBtn = new QPushButton(tr("Keep the list"));
        keepBtn->setObjectName("waitingKeepListButton");
        connect(keepBtn, &QPushButton::clicked, this, [this] { session_.groupKeepList(group_); });
        btnRow->addWidget(showBtn);
        btnRow->addWidget(takeBtn);
        btnRow->addWidget(keepBtn);
        btnRow->addStretch();
        waitingLayout_->addLayout(btnRow);
    }

    waitingLayout_->addStretch();
}

void GroupAboutDialog::rebuildSettings(const QVariantMap &info) {
    clearLayout(settingsLayout_);
    const bool isOwner = info["isOwner"].toBool();
    const bool hasState = info["hasState"].toBool();
    const bool closed = info["closed"].toBool();
    const bool isPublic = info["isPublic"].toBool();
    const bool canOrder = isOwner && hasState && !closed;

    if (isOwner && !hasState) {
        auto note = new QLabel(
            tr("Settings can be changed once the group's first state has been published."));
        note->setObjectName("settingsWaitFirstState");
        note->setStyleSheet("color:#c98a1e;font-size:12px;");
        note->setWordWrap(true);
        settingsLayout_->addWidget(note);
    }

    const auto curName = info["name"].toString();
    const auto curAbout = info["about"].toString();
    const bool curRequests = info["requests"].toBool();
    const bool curHistory = info["history"].toBool();

    auto form = new QFormLayout;
    auto nameEdit = new QLineEdit(curName);
    nameEdit->setObjectName("settingsNameEdit");
    nameEdit->setPlaceholderText(tr("+name (optional)"));
    nameEdit->setReadOnly(!canOrder);
    form->addRow(tr("Group name"), nameEdit);

    auto aboutEdit = new QLineEdit(curAbout);
    aboutEdit->setObjectName("settingsAboutEdit");
    aboutEdit->setMaxLength(500);
    aboutEdit->setReadOnly(!canOrder);
    form->addRow(tr("Description"), aboutEdit);

    auto reqBox =
        new QCheckBox(isPublic ? tr("People can ask to write") : tr("People can ask to join"));
    reqBox->setObjectName("settingsRequestsBox");
    reqBox->setChecked(curRequests);
    reqBox->setEnabled(canOrder);
    form->addRow(QString(), reqBox);

    QCheckBox *histBox = nullptr;
    if (!isPublic) {
        histBox = new QCheckBox(tr("New members see earlier messages"));
        histBox->setObjectName("settingsHistoryBox");
        histBox->setChecked(curHistory);
        histBox->setEnabled(canOrder);
        form->addRow(QString(), histBox);
    }
    settingsLayout_->addLayout(form);

    auto saveBtn = new QPushButton(tr("Save changes"));
    saveBtn->setObjectName("settingsSaveButton");
    saveBtn->setEnabled(false);
    const auto checkDirty = [saveBtn, canOrder, nameEdit, aboutEdit, reqBox, histBox, curName,
                             curAbout, curRequests, curHistory] {
        const bool dirty =
            nameEdit->text().trimmed() != curName || aboutEdit->text().trimmed() != curAbout ||
            reqBox->isChecked() != curRequests || (histBox && histBox->isChecked() != curHistory);
        saveBtn->setEnabled(canOrder && dirty);
    };
    connect(nameEdit, &QLineEdit::textChanged, this, checkDirty);
    connect(aboutEdit, &QLineEdit::textChanged, this, checkDirty);
    connect(reqBox, &QCheckBox::toggled, this, checkDirty);
    if (histBox)
        connect(histBox, &QCheckBox::toggled, this, checkDirty);
    connect(
        saveBtn, &QPushButton::clicked, this,
        [this, nameEdit, aboutEdit, reqBox, histBox, curName, curAbout, curRequests, curHistory] {
            const auto nextName = nameEdit->text().trimmed();
            const auto nextAbout = aboutEdit->text().trimmed();
            if (!nextName.isEmpty()) {
                const auto parsed = bmc::nickbot::parseNick(bridge::toStd(nextName));
                if (!parsed || parsed->sigil != bmc::nickbot::Sigil::Group) {
                    QMessageBox::warning(
                        this, tr("Invalid group name"),
                        tr("Group name must start with + followed by 3 to 32 letters, digits, "
                           "_ or -."));
                    return;
                }
            }
            if (!curName.isEmpty() && nextName.compare(curName, Qt::CaseInsensitive) != 0) {
                const auto warn =
                    tr("Anybody can take %1 at once, and people who use the old name will "
                       "then find that address. Continue?")
                        .arg(curName);
                if (QMessageBox::warning(this, tr("Change group name?"), warn,
                                         QMessageBox::Yes | QMessageBox::No) != QMessageBox::Yes)
                    return;
            }
            bmc::group::Order order;
            bool any = false;
            if (nextName != curName) {
                order.name = bridge::toStd(nextName);
                any = true;
            }
            if (nextAbout != curAbout) {
                order.about = bridge::toStd(nextAbout);
                any = true;
            }
            if (reqBox->isChecked() != curRequests) {
                order.requests = reqBox->isChecked();
                any = true;
            }
            if (histBox && histBox->isChecked() != curHistory) {
                order.history = histBox->isChecked();
                any = true;
            }
            if (!any)
                return;
            if (session_.groupSendOrder(group_, order) > 0) {
                if (!curName.isEmpty() && nextName.compare(curName, Qt::CaseInsensitive) != 0) {
                    if (nextName.isEmpty())
                        session_.nicks().unregisterGroupName(group_, curName);
                    else
                        session_.nicks().registerGroupName(group_, nextName);
                } else if (curName.isEmpty() && !nextName.isEmpty()) {
                    session_.nicks().registerGroupName(group_, nextName);
                }
            }
        });
    auto saveRow = new QHBoxLayout;
    saveRow->addWidget(saveBtn);
    saveRow->addStretch();
    settingsLayout_->addLayout(saveRow);

    auto actionsRow = new QHBoxLayout;
    auto limitsBtn = new QPushButton(tr("Limits…"));
    limitsBtn->setObjectName("settingsLimitsButton");
    limitsBtn->setEnabled(hasState);
    connect(limitsBtn, &QPushButton::clicked, this, [this, canOrder] {
        GroupLimitsDialog dlg(session_, group_, canOrder, this);
        dlg.exec();
    });
    actionsRow->addWidget(limitsBtn);

    auto doorBtn = new QPushButton(tr("Door…"));
    doorBtn->setObjectName("settingsDoorButton");
    doorBtn->setEnabled(hasState);
    connect(doorBtn, &QPushButton::clicked, this, [this, canOrder] {
        GroupDoorDialog dlg(session_, group_, canOrder, this);
        dlg.exec();
    });
    actionsRow->addWidget(doorBtn);

    if (isOwner) {
        auto switchBtn =
            new QPushButton(isPublic ? tr("Switch to private…") : tr("Switch to public…"));
        switchBtn->setObjectName("settingsSwitchKindButton");
        switchBtn->setEnabled(canOrder);
        connect(switchBtn, &QPushButton::clicked, this, [this, isPublic] {
            SwitchKindDialog dlg(session_, group_, !isPublic, this);
            dlg.exec();
        });
        actionsRow->addWidget(switchBtn);

        if (!isPublic) {
            auto keyBtn = new QPushButton(tr("Change key"));
            keyBtn->setObjectName("settingsChangeKeyButton");
            keyBtn->setEnabled(canOrder);
            connect(keyBtn, &QPushButton::clicked, this, [this] {
                bmc::group::Order order;
                order.changeKey = true;
                session_.groupSendOrder(group_, order);
            });
            actionsRow->addWidget(keyBtn);
        }

        auto coordBtn = new QPushButton(tr("Coordinator…"));
        coordBtn->setObjectName("settingsCoordinatorButton");
        coordBtn->setEnabled(canOrder);
        connect(coordBtn, &QPushButton::clicked, this, [this] {
            CoordinatorDialog dlg(session_, group_, this);
            dlg.exec();
        });
        actionsRow->addWidget(coordBtn);

        auto closeBtn = new QPushButton(tr("Close group"));
        closeBtn->setObjectName("settingsCloseGroupButton");
        closeBtn->setEnabled(canOrder);
        connect(closeBtn, &QPushButton::clicked, this, [this] {
            if (QMessageBox::warning(
                    this, tr("Close group permanently?"),
                    tr("Closing the group stops all new messages, invites, and changes "
                       "permanently. This cannot be undone."),
                    QMessageBox::Yes | QMessageBox::No) == QMessageBox::Yes) {
                bmc::group::Order order;
                order.close = true;
                session_.groupSendOrder(group_, order);
            }
        });
        actionsRow->addWidget(closeBtn);
    }
    actionsRow->addStretch();
    settingsLayout_->addLayout(actionsRow);
    settingsLayout_->addStretch();
}

void GroupAboutDialog::openInviteDialog() {
    QDialog dlg(this);
    dlg.setObjectName("inviteToGroupDialog");
    dlg.setWindowTitle(tr("Invite to group"));
    dlg.resize(440, 280);
    auto layout = new QVBoxLayout(&dlg);
    auto form = new QFormLayout;

    auto addrEdit = new QLineEdit;
    addrEdit->setObjectName("inviteAddressEdit");
    addrEdit->setPlaceholderText(tr("BM- address"));
    auto contactCombo = new QComboBox;
    contactCombo->addItem(tr("Pick a contact…"), QString());
    for (const auto &v : session_.contacts()) {
        const auto c = v.toMap();
        contactCombo->addItem(
            QString("%1 (%2)").arg(c["label"].toString(), c["address"].toString().left(14)),
            c["address"].toString());
    }
    connect(contactCombo, &QComboBox::currentIndexChanged, &dlg, [contactCombo, addrEdit] {
        if (const auto a = contactCombo->currentData().toString(); !a.isEmpty())
            addrEdit->setText(a);
    });
    form->addRow(tr("Contact"), contactCombo);
    form->addRow(tr("Address"), addrEdit);

    const auto info = session_.groupInfo(group_);
    auto subjEdit = new QLineEdit(tr("Invitation to %1").arg(info["title"].toString()));
    subjEdit->setObjectName("inviteSubjectEdit");
    form->addRow(tr("Subject"), subjEdit);

    auto wordsEdit = new QPlainTextEdit(info["isPublic"].toBool() ? tr("Join our public group.")
                                                                  : tr("Join our private group."));
    wordsEdit->setObjectName("inviteWordsEdit");
    wordsEdit->setFixedHeight(72);
    form->addRow(tr("Message"), wordsEdit);
    layout->addLayout(form);

    auto problem = new QLabel;
    problem->setStyleSheet("color:#c62828;font-size:12px;");
    problem->hide();
    layout->addWidget(problem);

    auto buttons = new QHBoxLayout;
    buttons->addStretch();
    auto cancelBtn = new QPushButton(tr("Cancel"));
    auto sendBtn = new QPushButton(tr("Send invite"));
    sendBtn->setObjectName("inviteSendButton");
    sendBtn->setDefault(true);
    connect(cancelBtn, &QPushButton::clicked, &dlg, &QDialog::reject);
    connect(sendBtn, &QPushButton::clicked, &dlg, [&] {
        if (session_.groupInvite(group_, addrEdit->text().trimmed(), subjEdit->text().trimmed(),
                                 wordsEdit->toPlainText())) {
            dlg.accept();
        } else {
            problem->setText(session_.error());
            problem->show();
        }
    });
    buttons->addWidget(cancelBtn);
    buttons->addWidget(sendBtn);
    layout->addLayout(buttons);
    dlg.exec();
}

// --- SwitchKindDialog ----------------------------------------------------------------------------

SwitchKindDialog::SwitchKindDialog(Session &session, const QString &group, bool toPublic,
                                   QWidget *parent)
    : QDialog(parent), session_(session), group_(group), toPublic_(toPublic) {
    setObjectName("switchKindDialog");
    setWindowTitle(toPublic_ ? tr("Switch to public") : tr("Switch to private"));
    resize(520, 460);

    auto outer = new QVBoxLayout(this);
    outer->setSpacing(10);

    auto warn = new QLabel(
        toPublic_
            ? tr("Anyone will be able to read the title, the description and everything written "
                 "from now on, and see who wrote it. Everybody will see the addresses of all "
                 "members, also of those who have never written, and this cannot be undone. The "
                 "members are not asked. What was written before stays private.")
            : tr("Earlier messages and posts stay public."));
    warn->setObjectName("switchKindWarning");
    warn->setWordWrap(true);
    warn->setStyleSheet("color:#c98a1e;font-size:12px;");
    outer->addWidget(warn);

    auto caption = new QLabel(
        toPublic_
            ? tr("Members whose addresses will become public (uncheck to remove first):")
            : tr("Members who will be able to read and write (uncheck to remove first, up to %1):")
                  .arg(int(bmc::group::kMaxPrivateMembers)));
    caption->setWordWrap(true);
    outer->addWidget(caption);

    membersList_ = new QListWidget;
    membersList_->setObjectName("switchKindMembersList");
    auto members = session_.groupInfo(group_)["members"].toList();
    // Section 9: newest removable members at the top, owner locked at the bottom.
    std::stable_sort(members.begin(), members.end(), [](const QVariant &a, const QVariant &b) {
        const auto ma = a.toMap(), mb = b.toMap();
        const bool oa = ma["role"].toString() == "owner";
        const bool ob = mb["role"].toString() == "owner";
        if (oa != ob)
            return !oa;
        const qint64 da = ma["day"].toLongLong(), db = mb["day"].toLongLong();
        if (da != db)
            return da > db;
        return ma["displayName"].toString().compare(mb["displayName"].toString(),
                                                    Qt::CaseInsensitive) < 0;
    });
    for (const auto &v : members) {
        const auto m = v.toMap();
        const auto addr = m["address"].toString();
        const auto disp = m["displayName"].toString();
        const auto role = m["role"].toString();
        const qint64 day = m["day"].toLongLong();
        QString label = disp;
        if (role == "owner")
            label += QString(" (%1)").arg(tr("owner"));
        else if (role == "admin")
            label += QString(" (%1)").arg(tr("admin"));
        if (day > 0)
            label += QString(" · %1").arg(formatDay(day));
        auto item = new QListWidgetItem(label);
        item->setData(Qt::UserRole, addr);
        item->setData(Qt::UserRole + 1, role);
        item->setToolTip(addr);
        if (role == "owner") {
            item->setFlags(item->flags() & ~Qt::ItemIsUserCheckable);
            item->setCheckState(Qt::Checked);
        } else {
            item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
            item->setCheckState(Qt::Checked);
        }
        membersList_->addItem(item);
    }
    outer->addWidget(membersList_, 1);

    countLabel_ = new QLabel;
    countLabel_->setObjectName("switchKindCountLabel");
    countLabel_->setWordWrap(true);
    outer->addWidget(countLabel_);

    auto buttons = new QHBoxLayout;
    buttons->addStretch();
    auto cancelBtn = new QPushButton(tr("Cancel"));
    confirmButton_ = new QPushButton(toPublic_ ? tr("Switch to public") : tr("Switch to private"));
    confirmButton_->setObjectName("switchKindConfirmButton");
    confirmButton_->setDefault(true);
    connect(cancelBtn, &QPushButton::clicked, this, &QDialog::reject);
    connect(confirmButton_, &QPushButton::clicked, this, &SwitchKindDialog::apply);
    buttons->addWidget(cancelBtn);
    buttons->addWidget(confirmButton_);
    outer->addLayout(buttons);

    connect(membersList_, &QListWidget::itemChanged, this, &SwitchKindDialog::updateState);
    updateState();
}

void SwitchKindDialog::updateState() {
    int kept = 0, removed = 0;
    for (int i = 0; i < membersList_->count(); ++i) {
        const auto *it = membersList_->item(i);
        if (it->checkState() == Qt::Checked)
            ++kept;
        else
            ++removed;
    }
    const int maxPriv = int(bmc::group::kMaxPrivateMembers);
    if (!toPublic_ && kept > maxPriv) {
        countLabel_->setStyleSheet("color:#c62828;font-size:12px;");
        countLabel_->setText(tr("Selected: %1 of %2 max — uncheck %3 more to switch to private.")
                                 .arg(kept)
                                 .arg(maxPriv)
                                 .arg(kept - maxPriv));
        confirmButton_->setEnabled(false);
        return;
    }
    countLabel_->setStyleSheet("color:palette(mid);font-size:12px;");
    countLabel_->setText(removed > 0
                             ? tr("%1 members will stay, %2 will be removed before switching.")
                                   .arg(kept)
                                   .arg(removed)
                             : tr("%1 members will stay.").arg(kept));
    confirmButton_->setEnabled(true);
}

void SwitchKindDialog::apply() {
    int kept = 0;
    QStringList toRemove;
    for (int i = 0; i < membersList_->count(); ++i) {
        const auto *it = membersList_->item(i);
        if (it->checkState() == Qt::Checked)
            ++kept;
        else if (it->data(Qt::UserRole + 1).toString() != "owner")
            toRemove << it->data(Qt::UserRole).toString();
    }
    if (!toPublic_ && kept > int(bmc::group::kMaxPrivateMembers))
        return;
    for (const auto &addr : toRemove)
        session_.groupSendStatement(group_, "remove", addr);
    bmc::group::Order order;
    order.kind = toPublic_ ? bmc::group::Kind::Public : bmc::group::Kind::Private;
    if (session_.groupSendOrder(group_, order) > 0)
        accept();
}

// --- CoordinatorDialog ---------------------------------------------------------------------------

CoordinatorDialog::CoordinatorDialog(Session &session, const QString &group, QWidget *parent)
    : QDialog(parent), session_(session), group_(group) {
    setObjectName("coordinatorDialog");
    const auto info = session_.groupInfo(group_);
    title_ = info["title"].toString();
    serverRun_ = info["serverRun"].toBool();
    const qint64 pub = info["published"].toLongLong();
    const int silentDays = info["serverSilentDays"].toInt();

    setWindowTitle(tr("Coordinator of \"%1\"").arg(title_.isEmpty() ? group_ : title_));
    resize(500, 320);

    auto outer = new QVBoxLayout(this);
    outer->setSpacing(10);

    inAppRadio_ = new QRadioButton(tr("In this app — works while this computer is on"));
    inAppRadio_->setObjectName("coordInAppRadio");
    onServerRadio_ = new QRadioButton(tr("On a server — the group goes on while you are away"));
    onServerRadio_->setObjectName("coordOnServerRadio");
    inAppRadio_->setChecked(!serverRun_);
    onServerRadio_->setChecked(serverRun_);
    outer->addWidget(inAppRadio_);
    outer->addWidget(onServerRadio_);

    if (serverRun_) {
        const auto pubStr = pub > 0 ? QLocale().toString(QDateTime::fromSecsSinceEpoch(pub).date(),
                                                         QLocale::ShortFormat)
                                    : tr("unknown");
        auto statusLbl =
            new QLabel(silentDays >= 15
                           ? tr("The server has been silent for %1 days (last state %2). Take the "
                                "coordinator back to keep the group going.")
                                 .arg(silentDays)
                                 .arg(pubStr)
                           : tr("Currently running on a server · last state %1").arg(pubStr));
        statusLbl->setObjectName("coordServerStatus");
        statusLbl->setWordWrap(true);
        statusLbl->setStyleSheet(silentDays >= 15 ? "color:#c98a1e;font-size:12px;"
                                                  : "color:palette(mid);font-size:12px;");
        outer->addWidget(statusLbl);
    }

    auto warn = new QLabel(
        tr("Whoever gets into the server runs this group for good, because its keys cannot be "
           "changed. Whoever runs the server can read a private group. Your identity stays safe."));
    warn->setObjectName("coordWarningLabel");
    warn->setWordWrap(true);
    warn->setStyleSheet("color:#c98a1e;font-size:12px;");
    outer->addWidget(warn);

    errorLabel_ = new QLabel;
    errorLabel_->setStyleSheet("color:#c62828;font-size:12px;");
    errorLabel_->setWordWrap(true);
    errorLabel_->hide();
    outer->addWidget(errorLabel_);

    outer->addStretch();

    auto buttons = new QHBoxLayout;
    buttons->addStretch();
    auto cancelBtn = new QPushButton(tr("Cancel"));
    runHereButton_ = new QPushButton(tr("Run it here"));
    runHereButton_->setObjectName("coordRunHereButton");
    saveButton_ = new QPushButton(serverRun_ ? tr("Save a new file…") : tr("Save the file…"));
    saveButton_->setObjectName("coordSaveFileButton");
    connect(cancelBtn, &QPushButton::clicked, this, &QDialog::reject);
    connect(runHereButton_, &QPushButton::clicked, this, &CoordinatorDialog::runHere);
    connect(saveButton_, &QPushButton::clicked, this, &CoordinatorDialog::saveFile);
    buttons->addWidget(cancelBtn);
    buttons->addWidget(runHereButton_);
    buttons->addWidget(saveButton_);
    outer->addLayout(buttons);

    connect(inAppRadio_, &QRadioButton::toggled, this, &CoordinatorDialog::updateButtons);
    connect(onServerRadio_, &QRadioButton::toggled, this, &CoordinatorDialog::updateButtons);
    updateButtons();
}

void CoordinatorDialog::updateButtons() {
    const bool wantServer = onServerRadio_->isChecked();
    saveButton_->setVisible(wantServer);
    saveButton_->setDefault(wantServer);
    runHereButton_->setVisible(!wantServer && serverRun_);
    runHereButton_->setDefault(!wantServer && serverRun_);
}

bool CoordinatorDialog::saveFileTo(const QString &path) {
    const QString json = session_.groupExportServerFile(group_);
    if (json.isEmpty()) {
        errorLabel_->setText(session_.error());
        errorLabel_->show();
        return false;
    }
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        errorLabel_->setText(tr("Cannot write to %1").arg(path));
        errorLabel_->show();
        return false;
    }
    f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    const QByteArray bytes = json.toUtf8();
    if (f.write(bytes) != bytes.size() || !f.flush()) {
        errorLabel_->setText(tr("Failed while writing %1").arg(path));
        errorLabel_->show();
        return false;
    }
    f.close();
    return true;
}

void CoordinatorDialog::saveFile() {
    QString safe = title_.trimmed();
    for (QChar &c : safe)
        if (!c.isLetterOrNumber() && c != '-' && c != '_')
            c = '_';
    if (safe.isEmpty())
        safe = "group";
    const QString path =
        QFileDialog::getSaveFileName(this, tr("Save coordinator file"), safe + "-coordinator.json",
                                     tr("Coordinator files (*.json);;All files (*)"));
    if (path.isEmpty())
        return;
    if (saveFileTo(path))
        accept();
}

void CoordinatorDialog::runHere() {
    if (session_.groupRunCoordinatorHere(group_))
        accept();
    else {
        errorLabel_->setText(session_.error());
        errorLabel_->show();
    }
}

// --- GroupDoorDialog -----------------------------------------------------------------------------

GroupDoorDialog::GroupDoorDialog(Session &session, const QString &group, bool editable,
                                 QWidget *parent)
    : QDialog(parent), session_(session), group_(group), editable_(editable) {
    setObjectName("groupDoorDialog");
    const auto info = session_.groupInfo(group_);
    isPublic_ = info["isPublic"].toBool();
    initialCard_ = info["doorCard"].toString();
    initialChecker_ = info["doorChecker"].toString();
    const auto label =
        info["name"].toString().isEmpty() ? info["title"].toString() : info["name"].toString();
    setWindowTitle(tr("Door of %1").arg(label));
    resize(600, 620);

    auto outer = new QVBoxLayout(this);
    outer->setSpacing(10);

    auto scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    auto body = new QWidget;
    auto layout = new QVBoxLayout(body);
    layout->setContentsMargins(0, 0, 6, 0);
    layout->setSpacing(10);

    auto intro =
        new QLabel(tr("Set the rules and up to 5 questions that people answer when asking to join. "
                      "No code runs at the outsider."));
    intro->setWordWrap(true);
    intro->setStyleSheet("color:palette(mid);font-size:12px;");
    layout->addWidget(intro);

    layout->addWidget(new QLabel("<b>" + tr("Rules (Markdown)").toHtmlEscaped() + "</b>"));
    rulesEdit_ = new QPlainTextEdit;
    rulesEdit_->setObjectName("doorRulesEdit");
    rulesEdit_->setPlaceholderText(
        tr("Describe your group and what applicants should know before asking to join."));
    rulesEdit_->setFixedHeight(88);
    rulesEdit_->setReadOnly(!editable_);
    layout->addWidget(rulesEdit_);

    auto qHdr = new QHBoxLayout;
    qHdr->addWidget(new QLabel("<b>" + tr("Questions (up to 5)").toHtmlEscaped() + "</b>"));
    qHdr->addStretch();
    if (editable_) {
        addQuestionButton_ = new QPushButton(tr("Add question"));
        addQuestionButton_->setObjectName("doorAddQuestionButton");
        connect(addQuestionButton_, &QPushButton::clicked, this, [this] { addQuestionRow(); });
        qHdr->addWidget(addQuestionButton_);
    }
    layout->addLayout(qHdr);

    questionsLayout_ = new QVBoxLayout;
    questionsLayout_->setSpacing(6);
    layout->addLayout(questionsLayout_);

    cardSizeLabel_ = new QLabel;
    cardSizeLabel_->setObjectName("doorCardSizeLabel");
    cardSizeLabel_->setStyleSheet("color:palette(mid);font-size:11px;");
    layout->addWidget(cardSizeLabel_);

    auto checkerHdr = new QHBoxLayout;
    checkerHdr->addWidget(
        new QLabel("<b>" + tr("Checker (JavaScript, optional)").toHtmlEscaped() + "</b>"));
    checkerHdr->addStretch();
    testCheckerButton_ = new QPushButton(tr("Test checker"));
    testCheckerButton_->setObjectName("doorTestCheckerButton");
    connect(testCheckerButton_, &QPushButton::clicked, this, &GroupDoorDialog::testChecker);
    checkerHdr->addWidget(testCheckerButton_);
    layout->addLayout(checkerHdr);

    auto checkerHint = new QLabel(
        tr("Kept encrypted inside the group's state. Define function check(req) returning "
           "{show: true|false, note: \"...\"}. The checker never lets anybody in by itself."));
    checkerHint->setWordWrap(true);
    checkerHint->setStyleSheet("color:palette(mid);font-size:11px;");
    layout->addWidget(checkerHint);

    checkerEdit_ = new QPlainTextEdit;
    checkerEdit_->setObjectName("doorCheckerEdit");
    checkerEdit_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    checkerEdit_->setPlaceholderText(
        QStringLiteral("function check(req) {\n  return { show: true, note: \"\" };\n}"));
    checkerEdit_->setFixedHeight(120);
    checkerEdit_->setReadOnly(!editable_);
    layout->addWidget(checkerEdit_);

    checkerSizeLabel_ = new QLabel;
    checkerSizeLabel_->setObjectName("doorCheckerSizeLabel");
    checkerSizeLabel_->setStyleSheet("color:palette(mid);font-size:11px;");
    layout->addWidget(checkerSizeLabel_);

    testResultLabel_ = new QLabel;
    testResultLabel_->setObjectName("doorTestResultLabel");
    testResultLabel_->setWordWrap(true);
    testResultLabel_->hide();
    layout->addWidget(testResultLabel_);

    if (!editable_) {
        auto note = new QLabel(tr("Only the group owner can change the door."));
        note->setStyleSheet("color:palette(mid);font-size:12px;");
        layout->addWidget(note);
    }
    layout->addStretch();

    scroll->setWidget(body);
    outer->addWidget(scroll, 1);

    errorLabel_ = new QLabel;
    errorLabel_->setObjectName("doorErrorLabel");
    errorLabel_->setStyleSheet("color:#c62828;font-size:12px;");
    errorLabel_->setWordWrap(true);
    errorLabel_->hide();
    outer->addWidget(errorLabel_);

    auto buttons = new QHBoxLayout;
    if (editable_) {
        clearButton_ = new QPushButton(tr("Clear door"));
        clearButton_->setObjectName("doorClearButton");
        connect(clearButton_, &QPushButton::clicked, this, &GroupDoorDialog::clearDoor);
        buttons->addWidget(clearButton_);
    }
    buttons->addStretch();
    auto closeBtn = new QPushButton(editable_ ? tr("Cancel") : tr("Close"));
    connect(closeBtn, &QPushButton::clicked, this, &QDialog::reject);
    buttons->addWidget(closeBtn);
    if (editable_) {
        saveButton_ = new QPushButton(tr("Save"));
        saveButton_->setObjectName("doorSaveButton");
        saveButton_->setDefault(true);
        connect(saveButton_, &QPushButton::clicked, this, &GroupDoorDialog::save);
        buttons->addWidget(saveButton_);
    }
    outer->addLayout(buttons);

    // Populate existing door card and checker.
    if (!initialCard_.isEmpty()) {
        if (const auto parsed = bmc::parseCard(bridge::toStd(initialCard_)); parsed) {
            bool rulesLoaded = false;
            const auto loadBlocks = [&](const auto &self,
                                        const std::vector<bmc::CardBlock> &blocks) -> void {
                for (const auto &b : blocks) {
                    if (b.type == bmc::CardBlockType::Row) {
                        self(self, b.children);
                    } else if (b.type == bmc::CardBlockType::Text && !rulesLoaded) {
                        rulesEdit_->setPlainText(bridge::fromStd(b.text));
                        rulesLoaded = true;
                    } else if (b.type == bmc::CardBlockType::Field) {
                        addQuestionRow("field", bridge::fromStd(b.label));
                    } else if (b.type == bmc::CardBlockType::Choice) {
                        QStringList opts;
                        for (const auto &o : b.options)
                            opts << bridge::fromStd(o.text);
                        addQuestionRow(b.multi ? "multi" : "choice", bridge::fromStd(b.label),
                                       opts.join(", "));
                    } else if (b.type == bmc::CardBlockType::Check) {
                        addQuestionRow("check", bridge::fromStd(b.label));
                    }
                }
            };
            loadBlocks(loadBlocks, parsed.card->blocks);
        }
    }
    checkerEdit_->setPlainText(initialChecker_);
    if (!initialCard_.isEmpty())
        initialCard_ = buildDoorCardJson();

    connect(rulesEdit_, &QPlainTextEdit::textChanged, this, &GroupDoorDialog::updateCounts);
    connect(checkerEdit_, &QPlainTextEdit::textChanged, this, &GroupDoorDialog::updateCounts);
    updateCounts();
}

void GroupDoorDialog::addQuestionRow(const QString &type, const QString &label,
                                     const QString &options) {
    if (questions_.size() >= int(bmc::group::kMaxDoorQuestions))
        return;
    auto container = new QFrame;
    container->setFrameShape(QFrame::StyledPanel);
    auto rowLayout = new QVBoxLayout(container);
    rowLayout->setContentsMargins(6, 6, 6, 6);
    rowLayout->setSpacing(4);

    auto top = new QHBoxLayout;
    auto typeCombo = new QComboBox;
    typeCombo->setObjectName(QStringLiteral("doorQuestionType_%1").arg(questions_.size()));
    typeCombo->addItem(tr("Text field"), "field");
    typeCombo->addItem(tr("Single choice"), "choice");
    typeCombo->addItem(tr("Multiple choice"), "multi");
    typeCombo->addItem(tr("Checkbox"), "check");
    if (const int idx = typeCombo->findData(type); idx >= 0)
        typeCombo->setCurrentIndex(idx);
    typeCombo->setEnabled(editable_);

    auto labelEdit = new QLineEdit(label);
    labelEdit->setObjectName(QStringLiteral("doorQuestionLabel_%1").arg(questions_.size()));
    labelEdit->setPlaceholderText(tr("Question text"));
    labelEdit->setReadOnly(!editable_);

    QPushButton *removeBtn = nullptr;
    top->addWidget(typeCombo);
    top->addWidget(labelEdit, 1);
    if (editable_) {
        removeBtn = new QPushButton(QStringLiteral("×"));
        removeBtn->setFixedWidth(28);
        removeBtn->setToolTip(tr("Remove question"));
        connect(removeBtn, &QPushButton::clicked, this,
                [this, container] { removeQuestionRow(container); });
        top->addWidget(removeBtn);
    }
    rowLayout->addLayout(top);

    auto optionsEdit = new QLineEdit(options);
    optionsEdit->setObjectName(QStringLiteral("doorQuestionOptions_%1").arg(questions_.size()));
    optionsEdit->setPlaceholderText(tr("Options, separated by commas (e.g. Yes, No, Maybe)"));
    optionsEdit->setReadOnly(!editable_);
    const auto updateOptsVisible = [typeCombo, optionsEdit] {
        const auto t = typeCombo->currentData().toString();
        optionsEdit->setVisible(t == "choice" || t == "multi");
    };
    updateOptsVisible();
    rowLayout->addWidget(optionsEdit);

    connect(typeCombo, &QComboBox::currentIndexChanged, this, [this, updateOptsVisible] {
        updateOptsVisible();
        updateCounts();
    });
    connect(labelEdit, &QLineEdit::textChanged, this, &GroupDoorDialog::updateCounts);
    connect(optionsEdit, &QLineEdit::textChanged, this, &GroupDoorDialog::updateCounts);

    questionsLayout_->addWidget(container);
    questions_.push_back({container, typeCombo, labelEdit, optionsEdit, removeBtn});
    updateCounts();
}

void GroupDoorDialog::removeQuestionRow(QWidget *container) {
    for (int i = 0; i < questions_.size(); ++i) {
        if (questions_[i].container == container) {
            questions_.removeAt(i);
            questionsLayout_->removeWidget(container);
            container->deleteLater();
            break;
        }
    }
    updateCounts();
}

QString GroupDoorDialog::buildDoorCardJson() const {
    const QString rules = rulesEdit_->toPlainText().trimmed();
    QJsonArray blocks;
    if (!rules.isEmpty()) {
        blocks.append(QJsonObject{
            {"type", "text"},
            {"text", rules},
        });
    }
    int qIndex = 0;
    for (const auto &q : questions_) {
        const QString lbl = q.labelEdit->text().trimmed();
        if (lbl.isEmpty())
            continue;
        ++qIndex;
        const QString id = QStringLiteral("q%1").arg(qIndex);
        const QString t = q.typeCombo->currentData().toString();
        if (t == "field") {
            blocks.append(QJsonObject{
                {"type", "field"},
                {"id", id},
                {"label", lbl},
                {"max", 400},
            });
        } else if (t == "check") {
            blocks.append(QJsonObject{
                {"type", "check"},
                {"id", id},
                {"label", lbl},
            });
        } else if (t == "choice" || t == "multi") {
            QJsonArray opts;
            int optIdx = 0;
            for (const QString &part : q.optionsEdit->text().split(',', Qt::SkipEmptyParts)) {
                const QString text = part.trimmed();
                if (text.isEmpty())
                    continue;
                ++optIdx;
                opts.append(QJsonObject{
                    {"id", QStringLiteral("o%1").arg(optIdx)},
                    {"text", text},
                });
            }
            if (opts.isEmpty()) {
                opts.append(QJsonObject{{"id", "o1"}, {"text", tr("Option 1")}});
                opts.append(QJsonObject{{"id", "o2"}, {"text", tr("Option 2")}});
            }
            QJsonObject blk{
                {"type", "choice"},
                {"id", id},
                {"label", lbl},
                {"options", opts},
            };
            if (t == "multi")
                blk["multi"] = true;
            blocks.append(blk);
        }
    }
    if (blocks.isEmpty())
        return {};
    blocks.append(QJsonObject{
        {"type", "button"},
        {"id", "ask"},
        {"text", isPublic_ ? tr("Ask to write") : tr("Ask to join")},
        {"style", "primary"},
    });
    const QJsonObject card{
        {"v", 1},
        {"id", "door"},
        {"blocks", blocks},
    };
    return QString::fromUtf8(QJsonDocument(card).toJson(QJsonDocument::Compact));
}

QVariantMap GroupDoorDialog::sampleValues() const {
    QVariantMap values;
    int qIndex = 0;
    for (const auto &q : questions_) {
        const QString lbl = q.labelEdit->text().trimmed();
        if (lbl.isEmpty())
            continue;
        ++qIndex;
        const QString id = QStringLiteral("q%1").arg(qIndex);
        const QString t = q.typeCombo->currentData().toString();
        if (t == "field")
            values[id] = QStringLiteral("Sample answer");
        else if (t == "check")
            values[id] = true;
        else if (t == "choice")
            values[id] = QStringLiteral("o1");
        else if (t == "multi")
            values[id] = QStringList{QStringLiteral("o1")};
    }
    return values;
}

void GroupDoorDialog::updateCounts() {
    if (addQuestionButton_)
        addQuestionButton_->setEnabled(questions_.size() < int(bmc::group::kMaxDoorQuestions));
    const QString cardJson = buildDoorCardJson();
    const qsizetype cardBytes = cardJson.toUtf8().size();
    const bool cardOver = cardBytes > qsizetype(bmc::group::kMaxDoorCardBytes);
    cardSizeLabel_->setText(
        tr("Door form size: %1 / %2 bytes").arg(cardBytes).arg(bmc::group::kMaxDoorCardBytes));
    cardSizeLabel_->setStyleSheet(cardOver ? "color:#c62828;font-size:11px;"
                                           : "color:palette(mid);font-size:11px;");

    const QString checker = checkerEdit_->toPlainText();
    const qsizetype checkerBytes = checker.toUtf8().size();
    const bool checkerOver = checkerBytes > qsizetype(bmc::group::kMaxDoorCheckerBytes);
    checkerSizeLabel_->setText(
        tr("Checker size: %1 / %2 bytes").arg(checkerBytes).arg(bmc::group::kMaxDoorCheckerBytes));
    checkerSizeLabel_->setStyleSheet(checkerOver ? "color:#c62828;font-size:11px;"
                                                 : "color:palette(mid);font-size:11px;");
    testCheckerButton_->setEnabled(!checker.trimmed().isEmpty() && !checkerOver);
    if (saveButton_) {
        const bool dirty = cardJson != initialCard_ || checker != initialChecker_;
        saveButton_->setEnabled(editable_ && dirty && !cardOver && !checkerOver);
    }
}

void GroupDoorDialog::testChecker() {
    const QString code = checkerEdit_->toPlainText();
    if (code.trimmed().isEmpty())
        return;
    const auto res = session_.testGroupDoorChecker(code, sampleValues());
    if (!res["ok"].toBool()) {
        testResultLabel_->setStyleSheet("color:#c62828;font-size:12px;");
        testResultLabel_->setText(tr("Checker error: %1").arg(res["error"].toString()));
    } else {
        const bool show = res["show"].toBool();
        const QString note = res["note"].toString();
        testResultLabel_->setStyleSheet("color:#2e7d32;font-size:12px;");
        QString msg = show ? tr("Result: show in Waiting") : tr("Result: set aside by the check");
        if (!note.isEmpty())
            msg += tr(" — note: “%1”").arg(note);
        testResultLabel_->setText(msg);
    }
    testResultLabel_->show();
}

void GroupDoorDialog::clearDoor() {
    rulesEdit_->clear();
    while (!questions_.isEmpty())
        removeQuestionRow(questions_.last().container);
    checkerEdit_->clear();
    testResultLabel_->hide();
    updateCounts();
}

void GroupDoorDialog::save() {
    if (!editable_)
        return;
    errorLabel_->hide();
    const QString cardJson = buildDoorCardJson();
    const QString checker = checkerEdit_->toPlainText();
    if (!cardJson.isEmpty() && !bmc::group::validDoorCard(bridge::toStd(cardJson))) {
        errorLabel_->setText(tr("The door form is not valid or exceeds 8 KiB."));
        errorLabel_->show();
        return;
    }
    if (checker.toUtf8().size() > qsizetype(bmc::group::kMaxDoorCheckerBytes)) {
        errorLabel_->setText(tr("The checker exceeds 16 KiB."));
        errorLabel_->show();
        return;
    }
    bmc::group::Order order;
    bool any = false;
    if (cardJson != initialCard_) {
        order.doorCard = bridge::toStd(cardJson);
        any = true;
    }
    if (checker != initialChecker_) {
        order.doorChecker = bridge::toStd(checker);
        any = true;
    }
    if (!any) {
        accept();
        return;
    }
    if (session_.groupSendOrder(group_, order) > 0) {
        accept();
    } else if (!session_.error().isEmpty()) {
        errorLabel_->setText(session_.error());
        errorLabel_->show();
    }
}
} // namespace bm
