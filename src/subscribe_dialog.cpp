#include "subscribe_dialog.h"
#include "appearance.h"
#include "desktop_window.h"
#include "find_people_dialog.h"
#include "nick_client.h"
#include "session.h"
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QVBoxLayout>
#include <bmc/nickbot.h>
#include <bmc/wire.h>
namespace bm {
namespace {
namespace nb = bmc::nickbot;
std::string st(const QString &s) {
    return s.toStdString();
}
const char *const kMuted = "color:palette(mid);font-size:12px;";
const char *const kFound = "color:palette(text);font-size:12px;";
const char *const kProblem = "color:#d93025;font-size:12px;";
QLabel *note(const QString &text, const QString &name) {
    auto label = new QLabel(text);
    label->setObjectName(name);
    label->setWordWrap(true);
    // Wrapped to the width the fields make, never widening the dialog.
    auto policy = label->sizePolicy();
    policy.setHorizontalPolicy(QSizePolicy::Ignored);
    label->setSizePolicy(policy);
    label->setStyleSheet(kMuted);
    return label;
}
} // namespace
SubscribeDialog::SubscribeDialog(Session &session, QWidget *parent)
    : QDialog(parent), session_(session) {
    setObjectName("subscribeDialog");
    setWindowTitle(DesktopWindow::tr("Subscribe to broadcasts"));
    auto form = new QFormLayout(this);
    form->setSizeConstraint(QLayout::SetFixedSize);
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    form->addRow(note(tr("Follow an address to read what it broadcasts: news, a person's posts, "
                         "announcements. They arrive on the Subscriptions page."),
                      "subscribeIntro"));

    target_ = new QLineEdit;
    target_->setObjectName("subscribeTarget");
    target_->setFont(addressFont());
    target_->setPlaceholderText(tr("BM-address or @nickname"));
    target_->setClearButtonEnabled(true);
    // As wide as an address, with room for the clear button and the style sheet's padding.
    target_->setMinimumWidth(QFontMetrics(addressFont()).horizontalAdvance(QString(46, '0')) + 48);
    lookUp_ = new QPushButton(tr("Look up"));
    lookUp_->setObjectName("subscribeLookUpButton");
    auto targetRow = new QHBoxLayout;
    targetRow->addWidget(target_, 1);
    targetRow->addWidget(lookUp_);
    status_ = note({}, "subscribeStatus");
    status_->setTextFormat(Qt::PlainText); // a nickbot's words are shown as they are
    auto targetColumn = new QVBoxLayout;
    targetColumn->addLayout(targetRow);
    targetColumn->addWidget(note(tr("Paste an address, or type a nickname that starts with @. A "
                                    "nickbot looks a nickname up, and its answer takes a few "
                                    "minutes."),
                                 "subscribeTargetNote"));
    targetColumn->addWidget(status_);
    form->addRow(tr("Publisher"), targetColumn);

    label_ = new QLineEdit;
    label_->setObjectName("subscribeLabel");
    label_->setPlaceholderText(tr("Optional"));
    auto labelColumn = new QVBoxLayout;
    labelColumn->addWidget(label_);
    labelColumn->addWidget(note(tr("How the Subscriptions page lists it. Left empty, it shows the "
                                   "nickname, or else the address."),
                                "subscribeLabelNote"));
    form->addRow(tr("Name"), labelColumn);

    auto cancel = new QPushButton(DesktopWindow::tr("Cancel"));
    cancel->setObjectName("subscribeCancelButton");
    accept_ = new QPushButton(tr("Subscribe"));
    accept_->setObjectName("subscribeAcceptButton");
    makeDefault(accept_);
    auto buttons = new QHBoxLayout;
    buttons->addStretch();
    buttons->addWidget(cancel);
    buttons->addWidget(accept_);
    form->addRow(buttons);

    connect(target_, &QLineEdit::textChanged, this, &SubscribeDialog::typed);
    // Enter in the field asks for the address of a nickname; for an address it subscribes (the
    // default button).
    connect(target_, &QLineEdit::returnPressed, this, [this] {
        if (lookUp_->isEnabled())
            lookUp_->click();
    });
    connect(lookUp_, &QPushButton::clicked, this, &SubscribeDialog::lookUp);
    connect(&session_.nicks(), &NickClient::lookupFinished, this, &SubscribeDialog::answered);
    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    connect(accept_, &QPushButton::clicked, this, &SubscribeDialog::subscribe);
    target_->setFocus();
    typed();
}

QString SubscribeDialog::address() const {
    return address_;
}
QString SubscribeDialog::label() const {
    const auto typed = label_->text().trimmed();
    QString kept;
    if (typed.isEmpty() && !address_.isEmpty())
        followed(address_, &kept);
    return typed.isEmpty() ? kept : typed;
}
QString SubscribeDialog::nickname() const {
    return nickname_;
}
QString SubscribeDialog::nickbot() const {
    return nickbot_;
}

bool SubscribeDialog::followed(const QString &address, QString *name) const {
    for (const auto &v : session_.subscriptions())
        if (v.toMap()["address"].toString() == address) {
            if (name)
                *name = v.toMap()["label"].toString().trimmed();
            return true;
        }
    return false;
}

QString SubscribeDialog::botName(const QString &address) const {
    for (const auto &bot : session_.nicks().bots())
        if (bot.address == address)
            return bot.label.isEmpty() ? bot.address : bot.label;
    return address;
}

QString SubscribeDialog::knownAs(const QString &text) const {
    const auto asked = nb::parseNick(st(text));
    if (!asked || asked->sigil != nb::Sigil::Person)
        return {};
    QString found;
    const auto all = session_.nicks().nicknames();
    for (auto it = all.begin(); it != all.end(); ++it) {
        const auto have = nb::parseNick(st(it->text));
        if (!have || have->sigil != nb::Sigil::Person || have->key() != asked->key())
            continue;
        if (!found.isEmpty())
            return {}; // two addresses go by it: a nickbot is the one to ask
        found = it.key();
    }
    return found;
}

// What is typed is a new question: nothing earlier answers it.
void SubscribeDialog::typed() {
    address_.clear();
    nickname_.clear();
    nickbot_.clear();
    key_.clear();
    said_ = {};
    const auto text = target_->text().trimmed();
    if (bmc::Wire::validAddress(st(text))) {
        address_ = text;
    } else if (const auto known = knownAs(text); !known.isEmpty()) {
        address_ = known;
        said_ = {tr("%1 is %2").arg(session_.nicks().nicknameOf(known).text, known), Tone::Found};
    }
    update();
}

void SubscribeDialog::lookUp() {
    const auto text = target_->text().trimmed();
    const auto nick = nb::parseNick(st(text));
    if (!nick || !address_.isEmpty())
        return;
    const auto problem = session_.nicks().lookupAddress(text);
    said_ = {};
    key_.clear();
    if (!problem.isEmpty())
        said_ = {problem, Tone::Problem};
    else
        key_ = QString::fromStdString(nb::keyOfAddressRequest(*nick));
    update();
}

// The dialog subscribes, as Find people adds its contacts. What goes wrong is the session's to say.
void SubscribeDialog::subscribe() {
    session_.subscribe(address_, label(), nickname_, nickbot_);
    accept();
}

void SubscribeDialog::answered(const QString &kind, const QString &key, const QString &bot,
                               const QVariantMap &result) {
    if (key_.isEmpty() || key != key_ || kind != "address")
        return;
    key_.clear();
    if (result.contains("error")) {
        said_ = {NickClient::errorText(result["error"].toString()), Tone::Problem};
    } else if (!result["found"].toBool()) {
        said_ = {FindPeopleDialog::tr("%1 knows no one by that.").arg(botName(bot)), Tone::Problem};
    } else {
        address_ = result["address"].toString();
        nickname_ = result["nick"].toString();
        nickbot_ = bot;
        said_ = {tr("%1 says %2 is %3").arg(botName(bot), nickname_, address_), Tone::Found};
    }
    update();
}

void SubscribeDialog::update() {
    const auto text = target_->text().trimmed();
    Say say = said_;
    bool canAsk = false; // a nickname that a nickbot can be asked about, and no question is out
    if (!session_.mailboxOpen()) {
        say = {Session::tr("Open a mailbox first"), Tone::Problem};
    } else if (!address_.isEmpty()) {
        if (followed(address_)) {
            say.text += (say.text.isEmpty() ? QString() : QString(" ")) +
                        tr("You already follow this address.");
            say.tone = Tone::Found;
        }
    } else if (!text.isEmpty()) {
        if (text.startsWith('/') || text.startsWith('#')) {
            say = {tr("Only a nickname that starts with @ can be subscribed to"), Tone::Problem};
        } else if (!text.startsWith('@')) {
            say = {tr("Enter a BM- address, or a nickname that starts with @"), Tone::Problem};
        } else if (const auto nick = nb::parseNick(st(text)); !nick) {
            say = {tr("A nickname is @ followed by 3 to 32 characters: a letter, then letters, "
                      "digits, _ or -"),
                   Tone::Problem};
        } else {
            if (const auto why = session_.nicks().registrationProblem(); !why.isEmpty()) {
                say = {why, Tone::Problem};
            } else if (!key_.isEmpty()) {
                say = {FindPeopleDialog::tr("Asked %1. The answer takes a few minutes.")
                           .arg(botName(session_.nicks().bots().first().address)),
                       Tone::Hint};
            } else {
                canAsk = true;
                if (say.text.isEmpty())
                    say = {tr("Press Look up to find its address"), Tone::Hint};
            }
        }
    }
    // Always there, so that the dialog does not change its width with what is typed.
    lookUp_->setEnabled(canAsk);
    status_->setText(say.text);
    status_->setStyleSheet(say.tone == Tone::Problem ? kProblem
                           : say.tone == Tone::Found ? kFound
                                                     : kMuted);
    status_->setVisible(!say.text.isEmpty());
    accept_->setEnabled(session_.mailboxOpen() && !address_.isEmpty());
}
} // namespace bm
