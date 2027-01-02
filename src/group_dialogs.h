#pragma once
// Dialogs for creating, opening, and restoring private groups.
#include <QDialog>
#include <QString>
class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QRadioButton;
class QScrollArea;
namespace bm {
class CardView;
class Session;

class NewGroupDialog : public QDialog {
    Q_OBJECT
  public:
    NewGroupDialog(Session &session, bool dark, QWidget *parent = nullptr);
    QString createdAddress() const {
        return created_;
    }
    bool restoreRequested() const {
        return restoreRequested_;
    }

  private:
    void validate();
    void create();
    Session &session_;
    QLineEdit *title_ = nullptr;
    QLineEdit *name_ = nullptr;
    QLineEdit *about_ = nullptr;
    QComboBox *owner_ = nullptr;
    QRadioButton *privateRadio_ = nullptr;
    QRadioButton *publicRadio_ = nullptr;
    QCheckBox *requests_ = nullptr;
    QCheckBox *history_ = nullptr;
    QLabel *problem_ = nullptr;
    QPushButton *createButton_ = nullptr;
    QString created_;
    bool restoreRequested_ = false;
};

class OpenGroupDialog : public QDialog {
    Q_OBJECT
  public:
    OpenGroupDialog(Session &session, bool dark, QWidget *parent = nullptr);
    QString openedAddress() const {
        return opened_;
    }

  private:
    void lookupOrInspect();
    void refreshPreview();
    void askToJoin();
    void askWithDoorValues(const QVariantMap &values);
    Session &session_;
    bool dark_ = false;
    QLineEdit *target_ = nullptr;
    QPushButton *lookupButton_ = nullptr;
    QLabel *status_ = nullptr;
    QLabel *preview_ = nullptr;
    QComboBox *identity_ = nullptr;
    QLabel *wordsLabel_ = nullptr;
    QPlainTextEdit *words_ = nullptr;
    QScrollArea *doorScroll_ = nullptr;
    CardView *doorCardView_ = nullptr;
    QString renderedDoorJson_;
    bool doorHasButton_ = false;
    QLabel *privacy_ = nullptr;
    QPushButton *askButton_ = nullptr;
    QPushButton *openButton_ = nullptr;
    QString resolvedAddress_;
    QString pendingNickKey_;
    QString opened_;
};

class RestoreGroupDialog : public QDialog {
    Q_OBJECT
  public:
    RestoreGroupDialog(Session &session, bool dark, QWidget *parent = nullptr);
    QString restoredAddress() const {
        return restored_;
    }

  private:
    void updateCoordinator();
    void refreshState();
    void startRestore();
    void showMembers();
    void goOn();
    Session &session_;
    QLineEdit *title_ = nullptr;
    QComboBox *owner_ = nullptr;
    QLabel *coordinatorLabel_ = nullptr;
    QLabel *newestLabel_ = nullptr;
    QLabel *problem_ = nullptr;
    QPushButton *showButton_ = nullptr;
    QPushButton *goOnButton_ = nullptr;
    QPushButton *restoreButton_ = nullptr;
    QString restored_;
};
} // namespace bm
