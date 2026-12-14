#pragma once
// Settings > API & AI (docs/local-api.md): the port, the REST API and its keys, the MCP server for
// AI assistants with what they may do, and the recent requests; and the dialog that asks the user
// before an assistant sends.
#include "mcp_server.h"
#include <QHash>
#include <QStringList>
#include <QWidget>
#include <functional>

class QCheckBox;
class QComboBox;
class QLabel;
class QListWidget;
class QPushButton;
class QSpinBox;
class QTableWidget;

namespace bm {
class LocalApi;

// What a key or the assistants may do: a preset (Read only, Full access, Custom) and one box per
// scope. The preset follows the boxes; choosing one sets them.
class ScopeEditor : public QWidget {
    Q_OBJECT
  public:
    explicit ScopeEditor(QWidget *parent = nullptr);
    void setScopes(const QStringList &scopes); // does not emit changed()
    QStringList scopes() const;                // in api::kScopes order
    // What a scope lets do, for the user (translated).
    static QString title(const QString &scope);
    static QString description(const QString &scope);
    // "Read only", "Full access" or the scopes' titles (translated).
    static QString summary(const QStringList &scopes);

  signals:
    void changed(); // the user changed it

  private:
    QComboBox *preset_ = nullptr;
    QHash<QString, QCheckBox *> boxes_;
    void showPreset();
};

class ApiPage : public QWidget {
    Q_OBJECT
  public:
    explicit ApiPage(LocalApi &api, QWidget *parent = nullptr);

  protected:
    void showEvent(QShowEvent *event) override;

  private:
    LocalApi &api_;
    QSpinBox *port_ = nullptr;
    QLabel *status_ = nullptr;
    QCheckBox *rest_ = nullptr, *mcp_ = nullptr, *confirm_ = nullptr;
    QTableWidget *keys_ = nullptr;
    QPushButton *newKey_ = nullptr, *editKey_ = nullptr, *revoke_ = nullptr, *connect_ = nullptr;
    QPushButton *explorer_ = nullptr; // opens the API explorer (/docs/) in the browser
    ScopeEditor *mcpScopes_ = nullptr;
    QListWidget *activity_ = nullptr;
    bool activityStale_ = false; // requests came while the page was hidden
    void refresh();
    void refreshActivity();
    QString selectedKey() const;
    void newKey();
    void editKey();
    void revokeKey();
    void connectAssistant();
    // Asks for a key's name and access; false when cancelled.
    bool askKey(const QString &title, QString &name, QStringList &scopes);
};

// Shows each question of the MCP server in a dialog of its own: Allow, Deny (the default; closing
// the dialog denies too). It closes when the server withdraws the question. `nameOf` gives an
// address's name in the address book, or nothing.
Approver dialogApprover(QWidget *parent,
                        std::function<QString(const QString &address)> nameOf = {});
} // namespace bm
