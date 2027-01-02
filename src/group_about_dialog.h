#pragma once
// Group Details / About, Members, Waiting, Undo (with planNext preview), and Limits dialogs.
#include <QDialog>
#include <QString>
#include <QVariantMap>
class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPlainTextEdit;
class QPushButton;
class QRadioButton;
class QSpinBox;
class QTabWidget;
class QVBoxLayout;
namespace bm {
class Session;

class GroupLimitsDialog : public QDialog {
    Q_OBJECT
  public:
    GroupLimitsDialog(Session &session, const QString &group, bool editable,
                      QWidget *parent = nullptr);

  private:
    void loadFrom(const QVariantMap &limits);
    bool hasChanges() const;
    void updateSaveEnabled();
    void resetDefaults();
    void save();
    Session &session_;
    QString group_;
    bool editable_ = false;
    QVariantMap initial_;
    QSpinBox *chatHour_ = nullptr, *chatDay_ = nullptr, *chatFirst_ = nullptr, *chatKb_ = nullptr;
    QSpinBox *postHour_ = nullptr, *postDay_ = nullptr, *postFirst_ = nullptr, *postKb_ = nullptr;
    QSpinBox *adminAdd_ = nullptr, *removePct_ = nullptr, *removeMin_ = nullptr,
             *keyChanges_ = nullptr;
    QPushButton *saveButton_ = nullptr;
};

class GroupUndoDialog : public QDialog {
    Q_OBJECT
  public:
    GroupUndoDialog(Session &session, const QString &group, const QString &admin,
                    const QString &adminName, QWidget *parent = nullptr);

  private:
    void rebuildItems();
    void updatePreview();
    void applyUndo();
    Session &session_;
    QString group_, admin_;
    QVariantList statements_;
    QComboBox *sinceCombo_ = nullptr;
    QListWidget *items_ = nullptr;
    QCheckBox *alsoDismiss_ = nullptr;
    QLabel *preview_ = nullptr;
    QPushButton *applyButton_ = nullptr;
};

class GroupAboutDialog : public QDialog {
    Q_OBJECT
  public:
    GroupAboutDialog(Session &session, const QString &group, bool dark, int initialTab = 0,
                     QWidget *parent = nullptr);
    bool groupWasRemoved() const {
        return removed_;
    }

  private:
    void refresh();
    void rebuildDetails(const QVariantMap &info);
    void rebuildMembers(const QVariantMap &info);
    void rebuildWaiting(const QVariantMap &info);
    void rebuildSettings(const QVariantMap &info);
    void openInviteDialog();
    Session &session_;
    QString group_;
    bool dark_ = false;
    bool removed_ = false;
    QTabWidget *tabs_ = nullptr;
    QVBoxLayout *detailsLayout_ = nullptr;
    QVBoxLayout *membersLayout_ = nullptr;
    QVBoxLayout *waitingLayout_ = nullptr;
    QVBoxLayout *settingsLayout_ = nullptr;
};

class SwitchKindDialog : public QDialog {
    Q_OBJECT
  public:
    SwitchKindDialog(Session &session, const QString &group, bool toPublic,
                     QWidget *parent = nullptr);

  private:
    void updateState();
    void apply();
    Session &session_;
    QString group_;
    bool toPublic_ = false;
    QListWidget *membersList_ = nullptr;
    QLabel *countLabel_ = nullptr;
    QPushButton *confirmButton_ = nullptr;
};

class CoordinatorDialog : public QDialog {
    Q_OBJECT
  public:
    CoordinatorDialog(Session &session, const QString &group, QWidget *parent = nullptr);
    bool saveFileTo(const QString &path);

  private:
    void updateButtons();
    void saveFile();
    void runHere();
    Session &session_;
    QString group_;
    QString title_;
    bool serverRun_ = false;
    QRadioButton *inAppRadio_ = nullptr;
    QRadioButton *onServerRadio_ = nullptr;
    QPushButton *saveButton_ = nullptr;
    QPushButton *runHereButton_ = nullptr;
    QLabel *errorLabel_ = nullptr;
};

class GroupDoorDialog : public QDialog {
    Q_OBJECT
  public:
    GroupDoorDialog(Session &session, const QString &group, bool editable,
                    QWidget *parent = nullptr);

  private:
    struct QuestionRow {
        QWidget *container = nullptr;
        QComboBox *typeCombo = nullptr;
        QLineEdit *labelEdit = nullptr;
        QLineEdit *optionsEdit = nullptr;
        QPushButton *removeBtn = nullptr;
    };

    void addQuestionRow(const QString &type = "field", const QString &label = {},
                        const QString &options = {});
    void removeQuestionRow(QWidget *container);
    QString buildDoorCardJson() const;
    QVariantMap sampleValues() const;
    void updateCounts();
    void testChecker();
    void clearDoor();
    void save();

    Session &session_;
    QString group_;
    bool editable_ = false;
    bool isPublic_ = false;
    QString initialCard_;
    QString initialChecker_;
    QPlainTextEdit *rulesEdit_ = nullptr;
    QVBoxLayout *questionsLayout_ = nullptr;
    QPushButton *addQuestionButton_ = nullptr;
    QList<QuestionRow> questions_;
    QPlainTextEdit *checkerEdit_ = nullptr;
    QLabel *cardSizeLabel_ = nullptr;
    QLabel *checkerSizeLabel_ = nullptr;
    QLabel *testResultLabel_ = nullptr;
    QLabel *errorLabel_ = nullptr;
    QPushButton *testCheckerButton_ = nullptr;
    QPushButton *clearButton_ = nullptr;
    QPushButton *saveButton_ = nullptr;
};
} // namespace bm
