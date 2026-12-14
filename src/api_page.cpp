#include "api_page.h"
#include "api_access.h"
#include "local_api.h"
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QCoreApplication>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFontDatabase>
#include <QFormLayout>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLocale>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTableWidget>
#include <QUrl>
#include <QVBoxLayout>

namespace bm {
namespace {
QLabel *heading(const QString &text) {
    auto label = new QLabel(text);
    auto font = label->font();
    font.setBold(true);
    label->setFont(font);
    return label;
}
QLabel *note(const QString &text, const QString &name = {}) {
    auto label = new QLabel(text);
    label->setObjectName(name);
    label->setWordWrap(true);
    label->setStyleSheet("color:palette(mid);");
    return label;
}
// Text that came from a program or an assistant: never read as HTML.
QLabel *plain(const QString &text) {
    auto label = new QLabel(text);
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    return label;
}
QString when(qint64 seconds) {
    return QLocale().toString(QDateTime::fromSecsSinceEpoch(seconds).toLocalTime(),
                              QLocale::ShortFormat);
}
// A read-only line with a Copy button beside it.
QLineEdit *copyLine(QBoxLayout *into, const QString &text) {
    auto row = new QHBoxLayout;
    auto edit = new QLineEdit(text);
    edit->setObjectName("apiTokenEdit");
    edit->setReadOnly(true);
    edit->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    edit->setMinimumWidth(420);
    auto copy = new QPushButton(ApiPage::tr("Copy"));
    QObject::connect(copy, &QPushButton::clicked, edit,
                     [edit] { QApplication::clipboard()->setText(edit->text()); });
    row->addWidget(edit, 1);
    row->addWidget(copy);
    into->addLayout(row);
    return edit;
}
// A snippet to paste somewhere else: its title, the text, and a Copy button. A one-line command
// is wrapped where it is shown (what is copied stays one line).
void snippet(QBoxLayout *into, const QString &title, const QString &text, bool wrap = false) {
    into->addWidget(heading(title));
    auto row = new QHBoxLayout;
    auto edit = new QPlainTextEdit(text);
    edit->setReadOnly(true);
    edit->setLineWrapMode(wrap ? QPlainTextEdit::WidgetWidth : QPlainTextEdit::NoWrap);
    edit->setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    edit->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    const int lines = wrap ? 3 : int(text.count('\n')) + 1;
    edit->setFixedHeight(edit->fontMetrics().lineSpacing() * (lines + 1) + 12);
    auto copy = new QPushButton(ApiPage::tr("Copy"));
    QObject::connect(copy, &QPushButton::clicked, edit,
                     [edit] { QApplication::clipboard()->setText(edit->toPlainText()); });
    row->addWidget(edit, 1);
    row->addWidget(copy, 0, Qt::AlignTop);
    into->addLayout(row);
}
// How an assistant starts this app to forward its requests: the program and its arguments, for
// each way the app is installed.
std::pair<QString, QStringList> stdioCommand() {
    const auto flatpak = qEnvironmentVariable("FLATPAK_ID");
    if (!flatpak.isEmpty())
        return {"flatpak", {"run", flatpak, "--mcp-stdio"}};
    const auto snap = qEnvironmentVariable("SNAP_INSTANCE_NAME");
    if (!snap.isEmpty())
        return {"/snap/bin/" + snap, {"--mcp-stdio"}};
    const auto appImage = qEnvironmentVariable("APPIMAGE"); // the file, not its mount
    if (!appImage.isEmpty())
        return {appImage, {"--mcp-stdio"}};
    return {QDir::toNativeSeparators(QCoreApplication::applicationFilePath()), {"--mcp-stdio"}};
}
// A JSON string, quoted and escaped. (The settings below are written by hand: QJsonObject would
// sort their keys, and "type" and "command" read best first.)
QString quoted(const QString &text) {
    const auto array = QJsonDocument(QJsonArray{text}).toJson(QJsonDocument::Compact);
    return QString::fromUtf8(array.mid(1, array.size() - 2));
}
} // namespace

// --- ScopeEditor ---------------------------------------------------------------------------------

ScopeEditor::ScopeEditor(QWidget *parent) : QWidget(parent) {
    auto column = new QVBoxLayout(this);
    column->setContentsMargins(0, 0, 0, 0);
    auto row = new QHBoxLayout;
    preset_ = new QComboBox;
    preset_->setObjectName("scopePreset");
    preset_->addItem(tr("Read only"), "read");
    preset_->addItem(tr("Full access"), "full");
    preset_->addItem(tr("Custom"), "custom");
    row->addWidget(new QLabel(tr("Access:")));
    row->addWidget(preset_);
    row->addStretch(1);
    column->addLayout(row);
    auto grid = new QGridLayout;
    grid->setHorizontalSpacing(12);
    grid->setColumnStretch(1, 1);
    int line = 0;
    for (const auto &scope : api::kScopes) {
        auto box = new QCheckBox(title(scope));
        box->setObjectName("scope_" + scope);
        boxes_.insert(scope, box);
        grid->addWidget(box, line, 0);
        grid->addWidget(note(description(scope)), line, 1);
        ++line;
        connect(box, &QCheckBox::clicked, this, [this] {
            showPreset();
            emit changed();
        });
    }
    column->addLayout(grid);
    connect(preset_, &QComboBox::activated, this, [this](int index) {
        const auto chosen = preset_->itemData(index).toString();
        if (chosen == "custom")
            return; // the boxes stay as they are, to be changed one by one
        setScopes(chosen == "full" ? api::fullAccess() : api::readOnly());
        emit changed();
    });
    setScopes(api::readOnly());
}
void ScopeEditor::setScopes(const QStringList &scopes) {
    const auto wanted = api::normalized(scopes);
    for (auto it = boxes_.cbegin(); it != boxes_.cend(); ++it)
        it.value()->setChecked(wanted.contains(it.key()));
    showPreset();
}
QStringList ScopeEditor::scopes() const {
    QStringList on;
    for (const auto &scope : api::kScopes)
        if (boxes_.value(scope)->isChecked())
            on << scope;
    return on;
}
void ScopeEditor::showPreset() {
    const auto now = scopes();
    const QString which = now == api::readOnly()     ? "read"
                          : now == api::fullAccess() ? "full"
                                                     : "custom";
    preset_->setCurrentIndex(preset_->findData(which));
}
QString ScopeEditor::title(const QString &scope) {
    if (scope == "read")
        return tr("Read");
    if (scope == "messages")
        return tr("Letters and chats");
    if (scope == "posts")
        return tr("Posts");
    if (scope == "identities")
        return tr("Identities");
    if (scope == "chans")
        return tr("Chans");
    if (scope == "subscriptions")
        return tr("Subscriptions");
    if (scope == "contacts")
        return tr("Contacts");
    if (scope == "nickbots")
        return tr("Nickbots");
    return scope;
}
QString ScopeEditor::description(const QString &scope) {
    if (scope == "read")
        return tr("See letters, chats, posts, contacts and identities");
    if (scope == "messages")
        return tr("Send letters and chats; mark, move and star them");
    if (scope == "posts")
        return tr("Publish posts to your subscribers");
    if (scope == "identities")
        return tr("Make, import and rename identities");
    if (scope == "chans")
        return tr("Join chans");
    if (scope == "subscriptions")
        return tr("Subscribe and unsubscribe");
    if (scope == "contacts")
        return tr("Add, rename and remove contacts");
    if (scope == "nickbots")
        return tr("Look up nicknames, and register one for an identity");
    return {};
}
QString ScopeEditor::summary(const QStringList &scopes) {
    const auto list = api::normalized(scopes);
    if (list == api::fullAccess())
        return tr("Full access");
    if (list == api::readOnly())
        return tr("Read only");
    if (list.isEmpty())
        return tr("Nothing");
    QStringList titles;
    for (const auto &scope : list)
        titles << title(scope);
    return titles.join(QString::fromUtf8(" · "));
}

// --- ApiPage -------------------------------------------------------------------------------------

ApiPage::ApiPage(LocalApi &api, QWidget *parent) : QWidget(parent), api_(api) {
    setObjectName("apiPage");
    auto column = new QVBoxLayout(this);
    column->addWidget(note(tr("Programs and AI assistants on this computer can use ynotbit: read "
                              "your mail and, as far as you allow, send letters, chats and posts. "
                              "Other computers and web pages cannot connect.")));
    auto docs = new QLabel(QString("<a href=\"https://github.com/yshurik/ynotbit/blob/main/docs/"
                                   "local-api.md\">%1</a>")
                               .arg(tr("How programs and assistants use it").toHtmlEscaped()));
    docs->setOpenExternalLinks(true);
    column->addWidget(docs);
    auto portRow = new QHBoxLayout;
    portRow->addWidget(new QLabel(tr("Port")));
    port_ = new QSpinBox;
    port_->setObjectName("apiPortSpin");
    port_->setRange(1024, 65535);
    portRow->addWidget(port_);
    status_ = plain({});
    status_->setObjectName("apiStatus");
    portRow->addWidget(status_, 1);
    column->addLayout(portRow);

    column->addWidget(heading(tr("REST API")));
    rest_ = new QCheckBox(tr("Let programs use the REST API and the event stream"));
    rest_->setObjectName("restEnabledCheck");
    column->addWidget(rest_);
    column->addWidget(note(tr("A program sends one of these keys with each request and may do only "
                              "what its key allows. Revoke a key and the program can no longer "
                              "connect.")));
    keys_ = new QTableWidget(0, 4);
    keys_->setObjectName("apiKeysTable");
    keys_->setHorizontalHeaderLabels({tr("Name"), tr("Access"), tr("Made"), tr("Last used")});
    keys_->verticalHeader()->hide();
    keys_->setSelectionBehavior(QAbstractItemView::SelectRows);
    keys_->setSelectionMode(QAbstractItemView::SingleSelection);
    keys_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    keys_->setWordWrap(false);
    keys_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    keys_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    keys_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    keys_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    keys_->setMinimumHeight(110);
    keys_->setMaximumHeight(180);
    column->addWidget(keys_);
    auto keyButtons = new QHBoxLayout;
    const auto button = [](QHBoxLayout *row, const QString &text, const char *name) {
        auto b = new QPushButton(text);
        b->setObjectName(name);
        row->addWidget(b);
        return b;
    };
    newKey_ = button(keyButtons, tr("New key…"), "apiNewKeyButton");
    editKey_ = button(keyButtons, tr("Change access…"), "apiEditKeyButton");
    revoke_ = button(keyButtons, tr("Revoke"), "apiRevokeButton");
    keyButtons->addStretch(1);
    // The API's documentation, with Swagger UI to try it, served by the app itself.
    explorer_ = button(keyButtons, tr("Open the API explorer"), "apiExplorerButton");
    explorer_->setToolTip(tr("Read the REST API's documentation and try it, in your browser"));
    column->addLayout(keyButtons);

    column->addWidget(heading(tr("AI assistants (MCP)")));
    mcp_ = new QCheckBox(tr("Let AI assistants use ynotbit (MCP)"));
    mcp_->setObjectName("mcpEnabledCheck");
    column->addWidget(mcp_);
    column->addWidget(note(tr("Claude and other assistants that speak MCP may do what you allow "
                              "here. No tool can see or make private keys.")));
    mcpScopes_ = new ScopeEditor;
    mcpScopes_->setObjectName("mcpScopes");
    column->addWidget(mcpScopes_);
    confirm_ = new QCheckBox(tr("Ask me before an assistant sends a letter, a chat or a post, or "
                                "registers a nickname"));
    confirm_->setObjectName("mcpConfirmCheck");
    column->addWidget(confirm_);
    auto mcpButtons = new QHBoxLayout;
    connect_ = button(mcpButtons, tr("Connect an assistant…"), "mcpConnectButton");
    mcpButtons->addStretch(1);
    column->addLayout(mcpButtons);

    column->addWidget(heading(tr("Recent activity")));
    activity_ = new QListWidget;
    activity_->setObjectName("apiActivityList");
    activity_->setMinimumHeight(110);
    activity_->setMaximumHeight(200);
    activity_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    column->addWidget(activity_);
    column->addWidget(note(tr("The last requests, kept until the app quits")));

    auto &access = api_.access();
    connect(port_, &QSpinBox::editingFinished, this, [this] {
        if (port_->value() != api_.access().port())
            api_.access().setPort(port_->value());
    });
    connect(rest_, &QCheckBox::toggled, this, [this](bool on) { api_.access().setRestEnabled(on); });
    connect(mcp_, &QCheckBox::toggled, this, [this](bool on) { api_.access().setMcpEnabled(on); });
    connect(confirm_, &QCheckBox::toggled, this,
            [this](bool on) { api_.access().setMcpConfirm(on); });
    connect(mcpScopes_, &ScopeEditor::changed, this,
            [this] { api_.access().setMcpScopes(mcpScopes_->scopes()); });
    connect(newKey_, &QPushButton::clicked, this, &ApiPage::newKey);
    connect(editKey_, &QPushButton::clicked, this, &ApiPage::editKey);
    connect(revoke_, &QPushButton::clicked, this, &ApiPage::revokeKey);
    connect(explorer_, &QPushButton::clicked, this, [this] {
        QDesktopServices::openUrl(QUrl(QString("http://127.0.0.1:%1/docs/").arg(api_.port())));
    });
    connect(keys_, &QTableWidget::cellDoubleClicked, this, &ApiPage::editKey);
    connect(keys_, &QTableWidget::itemSelectionChanged, this, [this] {
        const bool chosen = !selectedKey().isEmpty();
        editKey_->setEnabled(chosen);
        revoke_->setEnabled(chosen);
    });
    connect(connect_, &QPushButton::clicked, this, &ApiPage::connectAssistant);
    connect(&access, &ApiAccess::changed, this, &ApiPage::refresh);
    connect(&api_, &LocalApi::stateChanged, this, &ApiPage::refresh);
    connect(&access, &ApiAccess::activityAdded, this, &ApiPage::refreshActivity);
    refresh();
    refreshActivity();
}

void ApiPage::refresh() {
    auto &access = api_.access();
    if (!port_->hasFocus()) {
        QSignalBlocker block(port_);
        port_->setValue(access.port());
    }
    for (const auto &[box, on] : {std::pair{rest_, access.restEnabled()},
                                  std::pair{mcp_, access.mcpEnabled()},
                                  std::pair{confirm_, access.mcpConfirm()}}) {
        QSignalBlocker block(box);
        box->setChecked(on);
    }
    mcpScopes_->setScopes(access.mcpScopes());
    connect_->setEnabled(access.mcpEnabled());
    explorer_->setEnabled(access.restEnabled() && api_.listening());
    if (!api_.problem().isEmpty())
        status_->setText(api_.problem());
    else if (api_.listening())
        status_->setText(tr("On, at http://127.0.0.1:%1 (this computer only)").arg(api_.port()));
    else
        status_->setText(tr("Off"));
    // The keys, the selection kept.
    const auto selected = selectedKey();
    const auto list = access.keys();
    {
        QSignalBlocker block(keys_);
        keys_->clearSelection();
        keys_->setRowCount(int(list.size()));
        for (int row = 0; row < list.size(); ++row) {
            const auto &key = list[row];
            auto name = new QTableWidgetItem(key.name);
            name->setData(Qt::UserRole, key.id);
            keys_->setItem(row, 0, name);
            keys_->setItem(row, 1, new QTableWidgetItem(ScopeEditor::summary(key.scopes)));
            keys_->setItem(row, 2, new QTableWidgetItem(when(key.created)));
            keys_->setItem(row, 3,
                           new QTableWidgetItem(key.lastUsed ? when(key.lastUsed) : tr("Never")));
            if (key.id == selected)
                keys_->selectRow(row);
        }
    }
    const bool chosen = !selectedKey().isEmpty();
    editKey_->setEnabled(chosen);
    revoke_->setEnabled(chosen);
}
void ApiPage::showEvent(QShowEvent *event) {
    QWidget::showEvent(event);
    if (activityStale_)
        refreshActivity();
}
void ApiPage::refreshActivity() {
    // A program may ask many times a second: the list is made again only when it can be seen.
    activityStale_ = !isVisible();
    if (activityStale_)
        return;
    activity_->clear();
    for (const auto &entry : api_.access().activity())
        activity_->addItem(QString("%1  %2  %3  %4")
                               .arg(QLocale().toString(
                                   QDateTime::fromSecsSinceEpoch(entry.time).toLocalTime().time(),
                                   QLocale::ShortFormat))
                               .arg(entry.status)
                               .arg(entry.client, entry.action));
}
QString ApiPage::selectedKey() const {
    const auto rows = keys_->selectionModel()->selectedRows();
    if (rows.isEmpty())
        return {};
    const auto item = keys_->item(rows.first().row(), 0);
    return item ? item->data(Qt::UserRole).toString() : QString();
}

bool ApiPage::askKey(const QString &title, QString &name, QStringList &scopes) {
    QDialog dialog(this);
    dialog.setObjectName("apiKeyDialog");
    dialog.setWindowTitle(title);
    auto column = new QVBoxLayout(&dialog);
    auto form = new QFormLayout;
    auto nameEdit = new QLineEdit(name);
    nameEdit->setObjectName("apiKeyNameEdit");
    nameEdit->setPlaceholderText(tr("What uses it, such as Backup script"));
    form->addRow(tr("Name"), nameEdit);
    column->addLayout(form);
    auto editor = new ScopeEditor;
    editor->setObjectName("apiKeyScopes");
    editor->setScopes(scopes);
    column->addWidget(editor);
    auto buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    column->addWidget(buttons);
    dialog.setMinimumWidth(540);
    const auto ok = buttons->button(QDialogButtonBox::Ok);
    const auto check = [=] {
        ok->setEnabled(!nameEdit->text().trimmed().isEmpty() && !editor->scopes().isEmpty());
    };
    connect(nameEdit, &QLineEdit::textChanged, &dialog, check);
    connect(editor, &ScopeEditor::changed, &dialog, check);
    check();
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted)
        return false;
    if (nameEdit->text().trimmed().isEmpty() || editor->scopes().isEmpty())
        return false;
    name = nameEdit->text().trimmed();
    scopes = editor->scopes();
    return true;
}
void ApiPage::newKey() {
    QString name;
    QStringList scopes = api::readOnly();
    if (!askKey(tr("New key"), name, scopes))
        return;
    const auto token = api_.access().createKey(name, scopes);
    QDialog dialog(this);
    dialog.setObjectName("apiTokenDialog");
    dialog.setWindowTitle(tr("The new key"));
    auto column = new QVBoxLayout(&dialog);
    column->addWidget(note(tr("Copy the key now and give it to the program: it is shown only this "
                              "once. ynotbit keeps only a fingerprint of it.")));
    copyLine(column, token);
    const auto port = api_.port() ? api_.port() : api_.access().port();
    snippet(column, tr("To try it:"),
            QString("curl -H \"Authorization: Bearer %1\" http://127.0.0.1:%2/v1/status")
                .arg(token)
                .arg(port));
    auto buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    column->addWidget(buttons);
    dialog.exec();
}
void ApiPage::editKey() {
    const auto id = selectedKey();
    for (const auto &key : api_.access().keys()) {
        if (key.id != id)
            continue;
        auto name = key.name;
        auto scopes = key.scopes;
        if (askKey(tr("Change access"), name, scopes))
            api_.access().setKeyAccess(id, name, scopes);
        return;
    }
}
void ApiPage::revokeKey() {
    const auto id = selectedKey();
    QString name;
    for (const auto &key : api_.access().keys())
        if (key.id == id)
            name = key.name;
    if (id.isEmpty())
        return;
    QMessageBox box(QMessageBox::Question, tr("Revoke the key"),
                    tr("Revoke the key “%1”? A program that uses it can no longer connect.")
                        .arg(name),
                    QMessageBox::Yes | QMessageBox::Cancel, this);
    box.setTextFormat(Qt::PlainText);
    box.button(QMessageBox::Yes)->setText(tr("Revoke"));
    box.setDefaultButton(QMessageBox::Cancel);
    if (box.exec() == QMessageBox::Yes)
        api_.access().revokeKey(id);
}
void ApiPage::connectAssistant() {
    auto &access = api_.access();
    if (access.hasMcpToken()) {
        QMessageBox box(QMessageBox::Question, tr("Connect an assistant"),
                        tr("Make a new token? The assistant you gave the last one to can no "
                           "longer connect until you give it the new one."),
                        QMessageBox::Yes | QMessageBox::Cancel, this);
        box.button(QMessageBox::Yes)->setText(tr("Make a new token"));
        box.setDefaultButton(QMessageBox::Yes);
        if (box.exec() != QMessageBox::Yes)
            return;
    }
    const auto token = access.newMcpToken();
    const auto port = QString::number(api_.port() ? api_.port() : access.port());
    const auto url = "http://127.0.0.1:" + port + "/mcp";
    QDialog dialog(this);
    dialog.setObjectName("mcpSetupDialog");
    dialog.setWindowTitle(tr("Connect an assistant"));
    auto column = new QVBoxLayout(&dialog);
    column->addWidget(note(tr("Give your assistant this token: it is shown only this once. The "
                              "assistant can use ynotbit while the app runs with the vault "
                              "unlocked.")));
    copyLine(column, token);
    snippet(column, tr("Claude Code: run in a terminal"),
            QString("claude mcp add --transport http ynotbit %1 --header \"Authorization: Bearer "
                    "%2\"")
                .arg(url, token),
            true);
    snippet(column, tr("Assistants that connect over HTTP (a JSON setting)"),
            QString("{\n"
                    "  \"mcpServers\": {\n"
                    "    \"ynotbit\": {\n"
                    "      \"type\": \"http\",\n"
                    "      \"url\": %1,\n"
                    "      \"headers\": { \"Authorization\": %2 }\n"
                    "    }\n"
                    "  }\n"
                    "}")
                .arg(quoted(url), quoted("Bearer " + token)));
    const auto [program, arguments] = stdioCommand();
    QStringList args;
    for (const auto &argument : arguments)
        args << quoted(argument);
    snippet(column, tr("Assistants that start a program, such as Claude Desktop (a JSON setting)"),
            QString("{\n"
                    "  \"mcpServers\": {\n"
                    "    \"ynotbit\": {\n"
                    "      \"command\": %1,\n"
                    "      \"args\": [%2],\n"
                    "      \"env\": {\n"
                    "        \"YNOTBIT_MCP_TOKEN\": %3,\n"
                    "        \"YNOTBIT_API_PORT\": %4\n"
                    "      }\n"
                    "    }\n"
                    "  }\n"
                    "}")
                .arg(quoted(program), args.join(", "), quoted(token), quoted(port)));
    auto buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    column->addWidget(buttons);
    dialog.resize(720, dialog.sizeHint().height());
    dialog.exec();
}

// --- The question to the user ---------------------------------------------------------------------

Approver dialogApprover(QWidget *parent, std::function<QString(const QString &)> nameOf) {
    const QPointer<QWidget> owner(parent);
    return [owner, nameOf](Approval *approval) {
        const auto &request = approval->request();
        const auto shown = [&](const QString &address) {
            if (address.isEmpty())
                return ApiPage::tr("your default identity");
            const auto name = nameOf ? nameOf(address) : QString();
            return name.isEmpty() ? address : name + " (" + address + ")";
        };
        auto dialog = new QDialog(owner);
        dialog->setObjectName("apiApprovalDialog");
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->setWindowFlag(Qt::WindowStaysOnTopHint);
        dialog->setWindowTitle(ApiPage::tr("Allow the assistant?"));
        auto column = new QVBoxLayout(dialog);
        const auto &kind = request.kind;
        auto headline = heading(kind == "chat"       ? ApiPage::tr("An AI assistant asks to send a chat message")
                                : kind == "post"     ? ApiPage::tr("An AI assistant asks to publish a post to your subscribers")
                                : kind == "nickname" ? ApiPage::tr("An AI assistant asks to register a nickname")
                                                     : ApiPage::tr("An AI assistant asks to send a letter"));
        headline->setWordWrap(true);
        column->addWidget(headline);
        // The name is the assistant's own, which it may choose as it likes.
        auto client = plain(ApiPage::tr("It calls itself “%1”.").arg(request.client.left(100)));
        client->setStyleSheet("color:palette(mid);");
        column->addWidget(client);
        auto form = new QFormLayout;
        if (kind == "nickname") {
            form->addRow(ApiPage::tr("Identity"), plain(shown(request.from)));
            form->addRow(ApiPage::tr("Nickname"), plain(request.subject));
        } else {
            form->addRow(ApiPage::tr("From"), plain(shown(request.from)));
            if (!request.to.isEmpty())
                form->addRow(ApiPage::tr("To"), plain(shown(request.to)));
            if (!request.subject.isEmpty())
                form->addRow(ApiPage::tr("Subject"), plain(request.subject));
            if (!request.files.isEmpty())
                form->addRow(ApiPage::tr("Files"),
                             plain(QLocale().createSeparatedList(request.files)));
        }
        column->addLayout(form);
        if (!request.body.isEmpty()) {
            auto body = new QPlainTextEdit(request.body);
            body->setReadOnly(true);
            body->setMinimumHeight(90);
            body->setMaximumHeight(220);
            column->addWidget(body);
        }
        column->addWidget(note(ApiPage::tr("With no answer in %1 minutes, nothing is sent.")
                                   .arg(McpServer::kApprovalMs / 60000)));
        auto buttons = new QDialogButtonBox;
        auto allow = buttons->addButton(ApiPage::tr("Allow"), QDialogButtonBox::AcceptRole);
        allow->setObjectName("apiAllowButton");
        allow->setAutoDefault(false);
        auto deny = buttons->addButton(ApiPage::tr("Deny"), QDialogButtonBox::RejectRole);
        deny->setObjectName("apiDenyButton");
        deny->setDefault(true); // a stray Enter allows nothing
        QObject::connect(buttons, &QDialogButtonBox::accepted, dialog, &QDialog::accept);
        QObject::connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
        column->addWidget(buttons);
        const QPointer<Approval> asked(approval);
        // Closing it, Escape and Deny all deny; once withdrawn, the answer counts for nothing.
        QObject::connect(dialog, &QDialog::finished, dialog, [asked](int result) {
            if (asked)
                asked->answer(result == QDialog::Accepted);
        });
        QObject::connect(approval, &Approval::withdrawn, dialog, &QDialog::reject);
        QObject::connect(approval, &QObject::destroyed, dialog, &QDialog::reject);
        dialog->resize(520, dialog->sizeHint().height());
        dialog->show();
        dialog->raise();
        dialog->activateWindow();
        QApplication::alert(dialog);
    };
}
} // namespace bm
