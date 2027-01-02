#pragma once
#include <QDialog>
#include <QString>
#include <bmc/miniapp.h>
#include <optional>

class QLabel;
class QPlainTextEdit;
class QPushButton;

namespace bm {
class CardView;
class Session;

// Developer-mode sandbox dialog: loads a mini app from a local folder, runs it in --appbox without
// sending anything over the network, and displays live console.log output.
class MiniAppDevDialog : public QDialog {
    Q_OBJECT
  public:
    MiniAppDevDialog(Session &session, const QString &folderPath, bool dark,
                     QWidget *parent = nullptr);
    ~MiniAppDevDialog() override;

    QString logsText() const;
    CardView *cardView() const {
        return cardView_;
    }

  private:
    void reloadFolder();
    void handleEvent(const QVariantMap &event);
    void appendLogs(const QJsonObject &replyBody);
    void appendLine(const QString &line);

    Session &session_;
    QString folderPath_;
    QString instanceId_;
    bool dark_ = false;
    std::optional<bmc::AppPackage> pkg_;
    QLabel *status_ = nullptr;
    CardView *cardView_ = nullptr;
    QPlainTextEdit *logs_ = nullptr;
    QPushButton *reload_ = nullptr;
};
} // namespace bm
