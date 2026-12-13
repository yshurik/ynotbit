#pragma once
#include <QDialog>
#include <QVariantMap>
class QLabel;
class QLineEdit;
class QPushButton;
namespace bm {
class Session;
// Subscribes to a publisher's broadcasts (Session::subscribe, when the user says Subscribe). The
// publisher is an address, or a nickname that starts with @: a nickbot says which address it is
// (slowly, so the dialog waits for the answer, and the user may cancel), unless the mailbox knows
// the nickname already. The name is optional.
class SubscribeDialog : public QDialog {
    Q_OBJECT
  public:
    explicit SubscribeDialog(Session &session, QWidget *parent = nullptr);
    // The address is what was typed, or what the nickname stands for; empty while it is not known.
    QString address() const;
    // What the Subscriptions page is to call it: what was typed, or, when nothing was and the
    // address is followed already, the name it has (so that subscribing again keeps it).
    QString label() const;
    // The nickname a nickbot said the address goes by, and that nickbot; empty when an address was
    // typed or the mailbox knew the nickname already.
    QString nickname() const;
    QString nickbot() const;

  private:
    // What the line under the field says: a hint, what was found, or why the field cannot be used.
    enum class Tone { Hint, Found, Problem };
    struct Say {
        QString text;
        Tone tone = Tone::Hint;
    };
    void typed();
    void lookUp();
    void subscribe();
    void answered(const QString &kind, const QString &key, const QString &bot,
                  const QVariantMap &result);
    void update();
    // The address that the mailbox knows the nickname for, or empty (also when two have it).
    QString knownAs(const QString &nickname) const;
    // Whether the address is followed, and under which name.
    bool followed(const QString &address, QString *name = nullptr) const;
    QString botName(const QString &address) const;
    Session &session_;
    QLineEdit *target_, *label_;
    QPushButton *lookUp_, *accept_;
    QLabel *status_;
    QString address_;            // what the text stands for, once that is known
    QString nickname_, nickbot_; // what a nickbot said, for the address
    QString key_;                // the question a nickbot is asked, until it answers
    Say said_;                   // what the text, or the answer to it, says
};
} // namespace bm
