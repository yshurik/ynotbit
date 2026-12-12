#include "post_box.h"
#include "desktop_window.h"
#include "feed_view.h"
#include "letter_document.h"
#include "letter_render.h"
#include "markdown_edit.h"
#include "session.h"
#include <QAbstractTextDocumentLayout>
#include <QApplication>
#include <QFileDialog>
#include <QFocusEvent>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMenu>
#include <QPushButton>
#include <QRegularExpression>
#include <QShortcut>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>
#include <functional>

namespace bm {
namespace {
constexpr int kMargin = 12;     // inside the frame
constexpr int kAvatar = 36;     // the identity's picture, and the height of the closed box's line
constexpr int kSpacing = 10;    // between the picture and the rest
constexpr int kRows = 8;        // between the rows of an open box
constexpr int kMinEditor = 64;  // an empty editor is this high: room for a few lines
constexpr int kMaxEditor = 320; // the editor grows with its text up to this, then it scrolls
constexpr int kToolButton = 28;
constexpr int kMeasureMs =
    120; // after the last change of the text, how long the box waits to look at it
constexpr auto kIdentitySetting = "post:identity";
// "post:followed:<address>" = "1" once the box has made the identity a subscription of its own.
constexpr auto kFollowedSetting = "post:followed:";
const QChar kEllipsis(0x2026);

// What a line of Markdown says, without the Markdown: the marks that start a line (a quote, a
// heading, a list item, a task box) are taken off, links and pictures are their text, and the
// marks round words go, but those inside a word (snake_case) or a sum (2*3) stay.
QString plainLine(QString line) {
    static const QRegularExpression block(
        R"(^(?:>\s*|#{1,6}\s+|[-*+]\s+|\d{1,9}[.)]\s+|\[[ xX]\]\s+))");
    for (;;) { // a quote can hold a list item, which can hold a task box
        const auto match = block.match(line);
        if (!match.hasMatch())
            break;
        line.remove(0, match.capturedLength());
    }
    static const QRegularExpression picture(R"(!\[([^\]]*)\](?:\([^)]*\)|\[[^\]]*\]))");
    static const QRegularExpression link(R"(\[([^\]]+)\](?:\([^)]*\)|\[[^\]]*\]))");
    static const QRegularExpression code("`([^`]+)`");
    static const QRegularExpression strong(R"((\*\*|__)(\S(?:.*?\S)?)\1)");
    static const QRegularExpression slant(R"((?<![\w*_])([*_])(\S(?:.*?\S)?)\1(?![\w*_]))");
    static const QRegularExpression strike("~~(.+?)~~");
    line.replace(picture, "\\1");
    line.replace(link, "\\1");
    line.replace(code, "\\1");
    line.replace(strong, "\\2");
    line.replace(slant, "\\2");
    line.replace(strike, "\\1");
    return line;
}
} // namespace

QString PostBox::subjectOf(const QString &body) {
    static const QRegularExpression onlyMarks(R"(^[\s\-*_=~`#>|]*$)");
    static const QRegularExpression definition(R"(^\s*\[[^\]]+\]:\s*\S)");
    for (const auto &raw : body.split('\n')) {
        const auto trimmed = raw.trimmed();
        // Nothing here says anything: a fence, a rule, the definition of a link or of a picture.
        if (trimmed.startsWith("```") || trimmed.startsWith("~~~") ||
            definition.match(trimmed).hasMatch() || onlyMarks.match(trimmed).hasMatch())
            continue;
        const auto line = plainLine(trimmed).simplified();
        if (line.isEmpty() || onlyMarks.match(line).hasMatch())
            continue;
        if (line.size() <= kSubjectChars)
            return line;
        // On a word, unless the first word is most of the room: then where the room ends.
        int cut = int(line.lastIndexOf(' ', kSubjectChars));
        if (cut < kSubjectChars / 2) {
            cut = kSubjectChars;
            if (line.at(cut - 1).isHighSurrogate()) // not between the two halves of a character
                --cut;
        }
        return line.left(cut).trimmed() + kEllipsis;
    }
    return {};
}

PostBox::PostBox(Session &session, QWidget *parent) : QFrame(parent), session_(session) {
    setObjectName("postBox");
    auto outer = new QHBoxLayout(this);
    outer->setContentsMargins(kMargin, kMargin, kMargin, kMargin);
    outer->setSpacing(kSpacing);
    avatar_ = new QLabel;
    avatar_->setObjectName("postAvatar");
    avatar_->setFixedSize(kAvatar, kAvatar);
    outer->addWidget(avatar_, 0, Qt::AlignTop);
    auto column = new QVBoxLayout;
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(kRows);
    outer->addLayout(column, 1);

    // Closed: one line that invites.
    prompt_ = new QPushButton;
    prompt_->setObjectName("postPrompt");
    prompt_->setFixedHeight(kAvatar);
    prompt_->setCursor(Qt::PointingHandCursor);
    prompt_->setFlat(true);
    connect(prompt_, &QPushButton::clicked, this, [this] { setExpanded(true); });
    column->addWidget(prompt_);

    // Open: who posts, the text, the buttons, and what became of the post.
    top_ = new QWidget;
    auto topRow = new QHBoxLayout(top_);
    topRow->setContentsMargins(0, 0, 0, 0);
    identity_ = new QToolButton;
    identity_->setObjectName("postIdentity");
    identity_->setToolButtonStyle(Qt::ToolButtonTextOnly);
    identity_->setToolTip(tr("The identity this post goes from"));
    identity_->setFocusPolicy(Qt::NoFocus);
    topRow->addWidget(identity_);
    topRow->addStretch();
    column->addWidget(top_);

    editor_ = new MarkdownEdit;
    editor_->setObjectName("postEditor");
    editor_->setAcceptRichText(false);
    editor_->setFrameShape(QFrame::NoFrame);
    editor_->viewport()->setAutoFillBackground(false);
    editor_->setPlaceholderText(tr("What's on your mind?"));
    auto doc = new SafeDocument(editor_);
    editor_->setDocument(doc);
    new AddressHighlighter(doc);
    editor_->setFixedHeight(kMinEditor);
    editor_->installEventFilter(this);
    editor_->onInsertImageRequested = [this](const QString &path) {
        if (!path.isEmpty()) {
            insertPicture(path);
            return;
        }
        QFileDialog::Options options;
        if (qApp->testAttribute(Qt::AA_DontUseNativeDialogs))
            options |= QFileDialog::DontUseNativeDialog;
        const auto chosen = QFileDialog::getOpenFileName(
            this, DesktopWindow::tr("Insert picture"), {},
            DesktopWindow::tr("Pictures (*.png *.jpg *.jpeg *.gif *.webp *.bmp)"), nullptr,
            options);
        if (!chosen.isEmpty())
            insertPicture(chosen);
    };
    connect(doc->documentLayout(), &QAbstractTextDocumentLayout::documentSizeChanged, this,
            [this] { growEditor(); });
    connect(editor_, &QTextEdit::textChanged, this, [this] { measure_.start(); });
    column->addWidget(editor_);
    // Cmd+Return on a Mac, Ctrl+Return or Ctrl+Enter elsewhere.
    for (const auto &keys :
         {QKeySequence(Qt::CTRL | Qt::Key_Return), QKeySequence(Qt::CTRL | Qt::Key_Enter)}) {
        auto shortcut = new QShortcut(keys, editor_);
        shortcut->setContext(Qt::WidgetShortcut);
        connect(shortcut, &QShortcut::activated, this, [this] { post(); });
    }

    tools_ = new QWidget;
    auto toolRow = new QHBoxLayout(tools_);
    toolRow->setContentsMargins(0, 0, 0, 0);
    toolRow->setSpacing(2);
    const struct {
        const char *name, *icon;
        QString tip;
        std::function<void()> act;
    } formats[] = {
        {"postBold", "bold", DesktopWindow::tr("Bold"), [this] { toggleBold(editor_); }},
        {"postItalic", "italic", DesktopWindow::tr("Italic"), [this] { toggleItalic(editor_); }},
        {"postCode", "code", DesktopWindow::tr("Inline code"),
         [this] { toggleInlineCode(editor_); }},
        {"postLink", "link", DesktopWindow::tr("Link"), [this] { insertLink(editor_, this); }},
        {"postPicture", "image", DesktopWindow::tr("Insert image..."),
         [this] { editor_->onInsertImageRequested(QString()); }},
    };
    for (const auto &format : formats) {
        auto button = actionButton(format.name, format.icon, format.tip, dark_);
        button->setProperty("postFormat", true);
        button->setProperty("iconName", format.icon); // to draw it again in the other theme
        button->setFixedSize(kToolButton, kToolButton);
        button->setFocusPolicy(Qt::NoFocus); // the editor keeps its selection and its keys
        button->setAccessibleName(format.tip);
        connect(button, &QToolButton::clicked, this, [this, act = format.act] {
            act();
            editor_->setFocus();
        });
        toolRow->addWidget(button);
    }
    toolRow->addStretch();
    postButton_ = new QPushButton(tr("Post"));
    postButton_->setObjectName("postButton");
    postButton_->setFixedHeight(kToolButton + 2);
    postButton_->setCursor(Qt::PointingHandCursor);
    postButton_->setToolTip(
        tr("Post (%1)")
            .arg(QKeySequence(Qt::CTRL | Qt::Key_Return).toString(QKeySequence::NativeText)));
    postButton_->setEnabled(false);
    connect(postButton_, &QPushButton::clicked, this, [this] { post(); });
    toolRow->addWidget(postButton_);
    column->addWidget(tools_);

    status_ = new QLabel;
    status_->setObjectName("postStatus");
    status_->setWordWrap(true);
    status_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    column->addWidget(status_);

    // The text is looked at a moment after it stops changing: a long post takes a while to write
    // out as Markdown.
    measure_.setSingleShot(true);
    measure_.setInterval(kMeasureMs);
    connect(&measure_, &QTimer::timeout, this, [this] { measure(); });

    // The closed box shows its line; everything of the open one is put away, now, so that the
    // layout knows what is in it before the box is first drawn.
    for (auto w : {static_cast<QWidget *>(top_), static_cast<QWidget *>(editor_),
                   static_cast<QWidget *>(tools_), static_cast<QWidget *>(status_)})
        w->hide();
    applyStyle();
    updateState(); // with no identity yet: off, and says so
    refresh();
}

// What the layout says for this width. The status line wraps, so the height depends on the width
// while it shows; without it nothing does.
int PostBox::heightFor(int width) const {
    const auto rows = layout();
    return rows->hasHeightForWidth() ? rows->totalHeightForWidth(width)
                                     : rows->totalSizeHint().height();
}

int PostBox::fitTo(int width) {
    // Wrapping the text to the width can change the editor's height, which changes the box's: a
    // pass for each.
    for (int pass = 0; pass < 3; ++pass) {
        const int wanted = heightFor(width);
        if (size() == QSize(width, wanted))
            break;
        resize(width, wanted);
    }
    return height();
}

void PostBox::contentChanged() {
    if (heightFor(width()) != height())
        emit heightChanged();
}

bool PostBox::event(QEvent *event) {
    const bool handled = QFrame::event(event);
    // Something inside changed its size or its place in the layout: the text grew, a line of
    // status came.
    if (event->type() == QEvent::LayoutRequest)
        contentChanged();
    return handled;
}

bool PostBox::eventFilter(QObject *watched, QEvent *event) {
    if (watched != editor_)
        return QFrame::eventFilter(watched, event);
    if (event->type() == QEvent::KeyPress) {
        const auto key = static_cast<QKeyEvent *>(event);
        if (key->key() == Qt::Key_Escape && key->modifiers() == Qt::NoModifier) {
            // An empty box closes; one with a post being written is left as it is.
            if (emptyText())
                setExpanded(false);
            return true;
        }
    } else if (event->type() == QEvent::FocusOut) {
        // The reader went elsewhere. A menu opening (the identities) or another window coming to
        // the front is not that.
        const auto reason = static_cast<QFocusEvent *>(event)->reason();
        if (reason != Qt::PopupFocusReason && reason != Qt::ActiveWindowFocusReason)
            QTimer::singleShot(0, this, [this] {
                if (expanded_ && emptyText() && !isAncestorOf(QApplication::focusWidget()))
                    setExpanded(false);
            });
    }
    return QFrame::eventFilter(watched, event);
}

void PostBox::setExpanded(bool expanded) {
    if (expanded && choices_.isEmpty())
        return; // nothing to post from
    if (expanded == expanded_)
        return;
    expanded_ = expanded;
    prompt_->setVisible(!expanded_);
    top_->setVisible(expanded_);
    editor_->setVisible(expanded_);
    tools_->setVisible(expanded_);
    status_->setVisible(expanded_ && !status_->text().isEmpty());
    if (expanded_)
        editor_->setFocus();
    contentChanged();
}

void PostBox::setDark(bool dark) {
    if (dark == dark_)
        return;
    dark_ = dark;
    for (auto button : findChildren<QToolButton *>())
        if (button->property("postFormat").toBool())
            button->setIcon(
                materialIcon(button->property("iconName").toString(), iconColor(dark_)));
    applyStyle();
}

void PostBox::applyStyle() {
    // Qt takes a new style sheet into use at once only on a widget it has polished, and it keeps
    // what a polished child worked out from the old one otherwise (the cards had that trap).
    ensurePolished();
    // The window's own border and hover colours (DesktopWindow::updateTheme), so that the box
    // looks like the buttons round it.
    const QString border = dark_ ? "#354553" : "#dbe3e8", hover = dark_ ? "#1b2530" : "#ffffff";
    const QString accent = accentColor(dark_).name(), onAccent = dark_ ? "#0f1a1f" : "#ffffff";
    setStyleSheet(
        QString("QFrame#postBox{border:1px solid palette(midlight);border-radius:10px;} "
                "QTextEdit#postEditor{background:transparent;} "
                "QPushButton#postPrompt{border:1px solid %1;border-radius:18px;padding:0 16px;"
                "text-align:left;background:transparent;color:palette(mid);} "
                "QPushButton#postPrompt:hover{background:%2;} "
                "QPushButton#postButton{border:0;border-radius:15px;padding:0 20px;"
                "background:%3;color:%4;font-weight:600;} "
                "QPushButton#postButton:disabled{background:%1;color:palette(mid);} "
                "QToolButton#postIdentity{border:1px solid %1;border-radius:6px;padding:3px 8px;"
                "background:transparent;font-weight:600;} "
                "QToolButton#postIdentity:hover{background:%2;} "
                "QToolButton[postFormat=\"true\"]{border:0;border-radius:6px;padding:0;"
                "background:transparent;} "
                "QToolButton[postFormat=\"true\"]:hover{background:%2;} "
                "QLabel#postStatus{color:palette(mid);}")
            .arg(border, hover, accent, onAccent));
}

void PostBox::refresh() {
    QVector<Choice> now;
    for (const auto &value : session_.identities()) {
        const auto identity = value.toMap();
        if (identity["chan"].toBool())
            continue; // a chan's posts are anonymous: they are written in the composer
        const Choice choice{identity["address"].toString(), identity["label"].toString()};
        if (identity["default"].toBool())
            now.prepend(choice);
        else
            now.append(choice);
    }
    const bool changed = now != choices_;
    choices_ = now;
    // Who posts: the one chosen, if that one is still there; else the one the last post went from;
    // else the first, the default.
    const auto has = [this](const QString &address) {
        return std::any_of(choices_.cbegin(), choices_.cend(), [&](const Choice &c) {
            return !address.isEmpty() && c.address == address;
        });
    };
    auto who = has(from_) ? from_ : QString();
    if (who.isEmpty() && has(session_.mailboxSetting(kIdentitySetting)))
        who = session_.mailboxSetting(kIdentitySetting);
    if (who.isEmpty() && !choices_.isEmpty())
        who = choices_.first().address;
    // This is asked for at every change of the mailbox: when no identity came or went, there is
    // nothing to do, and the text, which may be long, is not read again.
    if (!changed && who == from_)
        return;
    if (changed) {
        delete menu_;
        menu_ = new QMenu(this);
        menu_->setObjectName("postIdentityMenu");
        for (const auto &choice : std::as_const(choices_)) {
            auto action = menu_->addAction(QIcon(identiconPixmap(choice.address, 20)),
                                           QString(choice.label).replace("&", "&&"));
            action->setCheckable(true);
            action->setData(choice.address);
            connect(action, &QAction::triggered, this,
                    [this, address = choice.address] { choose(address); });
        }
    }
    from_ = who;
    showChoice();
    updateState();
}

void PostBox::choose(const QString &address) {
    from_ = address;
    showChoice();
    measure();
    if (expanded_)
        editor_->setFocus();
}

// The picture and the name of the identity the post goes from, and a mark beside it in the menu.
void PostBox::showChoice() {
    const auto found = std::find_if(choices_.cbegin(), choices_.cend(),
                                    [this](const Choice &c) { return c.address == from_; });
    if (found == choices_.cend()) {
        avatar_->clear();
        identity_->setText({});
    } else {
        avatar_->setPixmap(identiconPixmap(found->address, kAvatar));
        identity_->setText(QString(found->label).replace("&", "&&"));
    }
    if (menu_)
        for (auto action : menu_->actions())
            action->setChecked(action->data().toString() == from_);
}

// Whether the box can be used at all, and whether there is anything to choose between.
void PostBox::updateState() {
    const bool any = !choices_.isEmpty();
    prompt_->setEnabled(any);
    prompt_->setText(any ? tr("What's on your mind?")
                         : tr("No identity to post from. Add one on the Identities page."));
    identity_->setMenu(choices_.size() > 1 ? menu_ : nullptr);
    identity_->setPopupMode(choices_.size() > 1 ? QToolButton::InstantPopup
                                                : QToolButton::DelayedPopup);
    identity_->setCursor(choices_.size() > 1 ? Qt::PointingHandCursor : Qt::ArrowCursor);
    if (!any && expanded_)
        setExpanded(false);
    measure();
}

QString PostBox::bodyText() const {
    // ynotbit's own Markdown writer, as the composer uses.
    return letterMarkdown(editor_->document());
}

bool PostBox::emptyText() const {
    return editor_->toPlainText().trimmed().isEmpty();
}

void PostBox::growEditor() {
    const int wanted =
        std::clamp(int(std::ceil(editor_->document()->size().height())) + 2 * editor_->frameWidth(),
                   kMinEditor, kMaxEditor);
    if (editor_->maximumHeight() != wanted)
        editor_->setFixedHeight(wanted);
}

// Whether there is a post to send: some text, which fits in a letter, and an identity to send from.
void PostBox::measure() {
    measure_.stop();
    const auto body = bodyText();
    const bool fits = letterTextBytes(subjectOf(body), body) <= kMaxLetterText;
    canPost_ = !from_.isEmpty() && !body.trimmed().isEmpty() && fits;
    postButton_->setEnabled(canPost_);
}

void PostBox::say(const QString &text) {
    status_->setText(text);
    status_->setVisible(expanded_ && !text.isEmpty());
}

void PostBox::insertPicture(const QString &path) {
    // Room for the reference and its definition line besides the URL.
    const auto body = bodyText();
    const int room = kMaxLetterText - letterTextBytes(subjectOf(body), body) - 64;
    switch (insertPictureFile(editor_, path, room)) {
    case PictureResult::Unreadable:
        say(DesktopWindow::tr("That file is not a picture ynotbit can read."));
        return;
    case PictureResult::NoRoom:
        say(tr("No room left in this post for that picture."));
        return;
    case PictureResult::Inserted:
        break;
    }
    say({});
    editor_->setFocus();
    measure();
}

// Saves the text as a broadcast from the identity and sends it, as a letter is.
bool PostBox::subscribed(const QString &address) const {
    for (const auto &entry : session_.subscriptions())
        if (entry.toMap()["address"].toString() == address)
            return true;
    return false;
}
// The first post from an identity follows it: the post goes out on the network and comes back from
// it into the Feed as anyone's does, which it does for a subscription only. Once, so that a reader
// who takes themselves off the list is not put on it again; an identity the reader follows already
// is left as it is, with the name it was given.
void PostBox::follow(const QString &address) {
    const QString noted = kFollowedSetting + address;
    if (!session_.mailboxSetting(noted).isEmpty())
        return;
    if (!subscribed(address))
        session_.subscribe(address, {});
    if (subscribed(address))
        session_.setMailboxSetting(noted, "1");
}
void PostBox::post() {
    measure(); // the key may come before the box has looked at what was typed last
    if (!canPost_)
        return;
    const auto body = bodyText();
    const auto id = session_.saveLetter(draftId_, from_, {}, subjectOf(body), body, "broadcast");
    if (id.isEmpty()) {
        say(session_.error());
        return;
    }
    draftId_ = id;
    if (!session_.sendLetter(
            id)) { // it stays as a draft, and the text stays here: Post tries again
        say(session_.error());
        return;
    }
    draftId_.clear();
    session_.setMailboxSetting(kIdentitySetting, from_);
    follow(from_);
    editor_->clear();
    measure();
    say({});
    setExpanded(false);
    emit posted(id);
}
} // namespace bm
