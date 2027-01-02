#include "miniapp_dev_dialog.h"
#include "appbox_client.h"
#include "card_view.h"
#include "i18n.h"
#include "qt_bridge.h"
#include "session.h"
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QVBoxLayout>
#include <bmc/card.h>
#include <bmc/clock.h>
#include <bmc/random.h>

namespace bm {
MiniAppDevDialog::MiniAppDevDialog(Session &session, const QString &folderPath, bool dark,
                                   QWidget *parent)
    : QDialog(parent), session_(session), folderPath_(folderPath),
      instanceId_(QStringLiteral("dev-") + bridge::fromStd(bmc::uuid())), dark_(dark) {
    setObjectName("miniAppDevDialog");
    setWindowTitle(tr("Mini app developer preview"));
    resize(620, 600);

    auto *outer = new QVBoxLayout(this);
    auto *top = new QHBoxLayout;
    status_ = new QLabel(this);
    status_->setObjectName("miniAppDevStatus");
    status_->setWordWrap(true);
    top->addWidget(status_, 1);
    reload_ = new QPushButton(tr("Reload"), this);
    reload_->setObjectName("miniAppDevReload");
    connect(reload_, &QPushButton::clicked, this, &MiniAppDevDialog::reloadFolder);
    top->addWidget(reload_);
    outer->addLayout(top);

    auto *scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    cardView_ = new CardView(scroll);
    cardView_->setDark(dark_);
    cardView_->setAssetLoader([this](const QString &path) -> QByteArray {
        if (!pkg_)
            return {};
        const auto data = pkg_->file(bridge::toStd(path));
        if (!data)
            return {};
        return QByteArray(reinterpret_cast<const char *>(data->data()), qsizetype(data->size()));
    });
    connect(cardView_, &CardView::buttonClicked, this,
            [this](const QString &, const QString &buttonId, const QString &,
                   const QVariantMap &values) {
                handleEvent({{"type", "button"}, {"id", buttonId}, {"values", values}});
            });
    connect(cardView_, &CardView::boardClicked, this,
            [this](const QString &, const QString &boardId, int cell, const QString &,
                   const QVariantMap &values) {
                handleEvent(
                    {{"type", "board"}, {"id", boardId}, {"cell", cell}, {"values", values}});
            });
    scroll->setWidget(cardView_);
    outer->addWidget(scroll, 2);

    auto *logLabel = new QLabel(tr("Console log (nothing is sent over the network)"), this);
    outer->addWidget(logLabel);

    logs_ = new QPlainTextEdit(this);
    logs_->setObjectName("miniAppDevLogs");
    logs_->setReadOnly(true);
    QFont mono("Monospace");
    mono.setStyleHint(QFont::Monospace);
    logs_->setFont(mono);
    outer->addWidget(logs_, 1);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    outer->addWidget(buttons);

    reloadFolder();
}

MiniAppDevDialog::~MiniAppDevDialog() {
    if (session_.appbox().isRunning())
        session_.appbox().request(QJsonObject{{"cmd", "unload"}, {"id", instanceId_}});
}

QString MiniAppDevDialog::logsText() const {
    return logs_->toPlainText();
}

void MiniAppDevDialog::appendLine(const QString &line) {
    logs_->appendPlainText(line);
}

void MiniAppDevDialog::appendLogs(const QJsonObject &replyBody) {
    for (const auto &v : replyBody.value("logs").toArray())
        appendLine(v.toString());
}

void MiniAppDevDialog::reloadFolder() {
    logs_->clear();
    pkg_.reset();
    const auto packed = bmc::packAppFolder(bridge::toStd(folderPath_));
    if (!packed) {
        status_->setText(tr("Package error: %1").arg(bridge::fromStd(packed.error)));
        appendLine(status_->text());
        return;
    }
    pkg_ = *packed.package;
    if (pkg_->needsNewerApp()) {
        status_->setText(tr("Needs a newer ynotbit"));
        appendLine(status_->text());
        return;
    }
    status_->setText(tr("%1 %2 · %3")
                         .arg(bridge::fromStd(pkg_->manifest.name),
                              bridge::fromStd(pkg_->manifest.versionStr),
                              QLocale().formattedDataSize(qint64(pkg_->zipBytes.size()))));

    const auto reply = session_.appbox().request(QJsonObject{
        {"cmd", "load"},
        {"id", instanceId_},
        {"from", "BM-dev-local"},
        {"time", qint64(bmc::now())},
        {"me", "BM-dev-local"},
        {"lang", resolveLanguage(savedLanguage())},
        {"readOnly", false},
        {"code", bridge::fromStd(pkg_->appJs)},
    });
    appendLogs(reply.body);
    if (!reply.ok) {
        appendLine(tr("Error: %1").arg(reply.error));
        return;
    }
    if (reply.body.contains("card") && reply.body.value("card").isObject()) {
        const auto bytes =
            QJsonDocument(reply.body.value("card").toObject()).toJson(QJsonDocument::Compact);
        if (const auto parsed =
                bmc::parseCard(std::string_view(bytes.constData(), size_t(bytes.size()))))
            cardView_->setCard(*parsed.card);
    }
}

void MiniAppDevDialog::handleEvent(const QVariantMap &event) {
    if (!pkg_)
        return;
    const auto reply = session_.appbox().request(QJsonObject{
        {"cmd", "event"},
        {"id", instanceId_},
        {"event", QJsonObject::fromVariantMap(event)},
    });
    appendLogs(reply.body);
    if (!reply.ok) {
        appendLine(tr("Error: %1").arg(reply.error));
        return;
    }
    if (reply.body.contains("card") && reply.body.value("card").isObject()) {
        const auto bytes =
            QJsonDocument(reply.body.value("card").toObject()).toJson(QJsonDocument::Compact);
        if (const auto parsed =
                bmc::parseCard(std::string_view(bytes.constData(), size_t(bytes.size()))))
            cardView_->setCard(*parsed.card);
    }
    if (reply.body.value("openChat").toBool())
        appendLine(tr("[local] openChat() requested"));

    // Mirror any sends locally so the developer can test update logic without sending on-network.
    const auto sends = reply.body.value("sends").toArray();
    if (!sends.isEmpty()) {
        QJsonArray localUpdates;
        for (const auto &sv : sends) {
            const auto sObj = sv.toObject();
            const auto payloadJson = QString::fromUtf8(
                QJsonDocument(QJsonArray{sObj.value("payload")}).toJson(QJsonDocument::Compact));
            appendLine(tr("[local send, not transmitted] %1 %2")
                           .arg(sObj.value("words").toString(), payloadJson));
            localUpdates.append(QJsonObject{
                {"from", "BM-dev-local"},
                {"self", true},
                {"time", qint64(bmc::now())},
                {"payload", sObj.value("payload")},
                {"snapshot", false},
            });
        }
        const auto upd = session_.appbox().request(QJsonObject{
            {"cmd", "updates"},
            {"id", instanceId_},
            {"updates", localUpdates},
        });
        appendLogs(upd.body);
        if (!upd.ok) {
            appendLine(tr("Error: %1").arg(upd.error));
            return;
        }
        if (upd.body.contains("card") && upd.body.value("card").isObject()) {
            const auto bytes =
                QJsonDocument(upd.body.value("card").toObject()).toJson(QJsonDocument::Compact);
            if (const auto parsed =
                    bmc::parseCard(std::string_view(bytes.constData(), size_t(bytes.size()))))
                cardView_->setCard(*parsed.card);
        }
    }
}
} // namespace bm
