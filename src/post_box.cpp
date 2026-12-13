#include "post_box.h"
#include "desktop_window.h"
#include "feed_view.h"
#include "letter_document.h"
#include "letter_render.h"
#include "markdown_edit.h"
#include "session.h"
#include <QAbstractTextDocumentLayout>
#include <QApplication>
#include <QDropEvent>
#include <QFocusEvent>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLocale>
#include <QMenu>
#include <QMimeData>
#include <QProgressBar>
#include <QPushButton>
#include <QRegularExpression>
#include <QSet>
#include <QShortcut>
#include <QStyle>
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
constexpr int kMinLines = 5;    // an open editor is this many lines high at least
constexpr int kMaxEditor = 320; // no room given (a box not in a Feed): the editor grows to this
constexpr int kToolButton = 36; // the buttons of the bottom row, and the height of Post
constexpr int kToolIcon = 24;   // their icons: the size of the rail's on the left
constexpr int kMeasureMs =
    120; // after the last change of the text, how long the box waits to look at it
constexpr auto kIdentitySetting = "post:identity";
// "post:followed:<address>" = "1" once the box has made the identity a subscription of its own.
constexpr auto kFollowedSetting = "post:followed:";
constexpr auto kDraftSetting = "post:draft"; // the id of the draft the box keeps its text in
constexpr int kAutosaveMs = 1200; // after the last change of the text, how long before it is kept
constexpr int kDoneMs = 8000;     // how long "sent" stays under the box
constexpr int kLookChars = 2000;  // of a line, as much as says what a post is about
const QChar kEllipsis(0x2026);

// How much of a letter, as the composer says it: "3 KB".
QString amount(qint64 bytes) {
    return QLocale().formattedDataSize(bytes, 0, QLocale::DataSizeTraditionalFormat);
}
// The states of a letter in the Outbox (the delivery states of the core), by what a post's reader
// wants to know of them.
const QSet<QString> &workingStates() {
    static const QSet<QString> states{"queued", "key_available", "calculating_ack",
                                      "calculating_message", "mining"};
    return states;
}
const QSet<QString> &sendingStates() {
    static const QSet<QString> states{"prepared", "ready", "publishing"};
    return states;
}
const QSet<QString> &sentStates() {
    static const QSet<QString> states{"offered", "published", "sent", "awaiting_ack",
                                      "acknowledged"};
    return states;
}
const QSet<QString> &failedStates() {
    static const QSet<QString> states{"failed", "rejected", "expired", "cancelled"};
    return states;
}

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

QString PostBox::firstLine(const QString &body) {
    static const QRegularExpression onlyMarks(R"(^[\s\-*_=~`#>|]*$)");
    static const QRegularExpression definition(R"(^\s*\[[^\]]+\]:\s*\S)");
    for (qsizetype from = 0; from <= body.size();) {
        auto end = body.indexOf('\n', from);
        if (end < 0)
            end = body.size();
        // Only the start of a line says what the post is about, and a line may be all of a long
        // post.
        const auto trimmed = body.mid(from, std::min<qsizetype>(end - from, kLookChars)).trimmed();
        from = end + 1;
        // Nothing here says anything: a fence, a rule, the definition of a link or of a picture.
        if (trimmed.startsWith("```") || trimmed.startsWith("~~~") ||
            definition.match(trimmed).hasMatch() || onlyMarks.match(trimmed).hasMatch())
            continue;
        const auto line = plainLine(trimmed).simplified();
        if (line.isEmpty() || onlyMarks.match(line).hasMatch())
            continue;
        return line;
    }
    return {};
}

QString PostBox::subjectOf(const QString &body) {
    const auto line = firstLine(body);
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

PostBox::PostBox(Session &session, QWidget *parent) : QFrame(parent), session_(session) {
    setObjectName("postBox");
    // Rows: the avatar beside the line that invites (closed) or the identity (open); the editor,
    // its paragraph gutter in the avatar's column; then, in the column of the text, the buttons and
    // the lines that say what became of a post.
    auto rows = new QVBoxLayout(this);
    rows->setContentsMargins(kMargin, kMargin, kMargin, kMargin);
    rows->setSpacing(kRows);
    auto head = new QHBoxLayout;
    head->setContentsMargins(0, 0, 0, 0);
    head->setSpacing(kSpacing);
    rows->addLayout(head);
    avatar_ = new QLabel;
    avatar_->setObjectName("postAvatar");
    avatar_->setFixedSize(kAvatar, kAvatar);
    head->addWidget(avatar_, 0, Qt::AlignTop);
    auto column = new QVBoxLayout;
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(0);
    head->addLayout(column, 1);
    constexpr int kTextColumn = kAvatar + kSpacing; // where the text and the buttons start

    // Closed: one line that invites.
    prompt_ = new QPushButton;
    prompt_->setObjectName("postPrompt");
    prompt_->setFixedHeight(kAvatar);
    prompt_->setCursor(Qt::PointingHandCursor);
    prompt_->setFlat(true);
    connect(prompt_, &QPushButton::clicked, this, [this] {
        setExpanded(true);
        if (expanded_)
            emit opened();
    });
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

    // The composer's editor, whole (MarkdownPane): its paragraph gutter, its keys, the toolbar over
    // a selection. The gutter sits in the avatar's column, so that the text starts where the
    // identity's chip does.
    pane_ = new MarkdownPane(dark_);
    pane_->setObjectName("postPane");
    pane_->setGutterSpacing(kTextColumn - pane_->gutter()->minimumWidth());
    editor_ = pane_->edit();
    editor_->setObjectName("postEditor");
    editor_->setFrameShape(QFrame::NoFrame);
    editor_->viewport()->setAutoFillBackground(false);
    editor_->setPlaceholderText(tr("What's on your mind?"));
    const auto doc = editor_->document();
    pane_->spaceParagraphs(); // the first paragraph's room, which the next ones take from it
    doc->clearUndoRedoStacks();
    editor_->setFixedHeight(minEditor());
    editor_->installEventFilter(this);
    // A click on a part of the box that takes no keys (the identity chip, the avatar, a margin, the
    // gutter) leaves them in the editor. Qt gives a click's keys to the first parent that takes
    // them, and stops at one whose focus proxy has them already: without that, they went to the
    // Feed's scroll area, outside the box, and an empty box closed as if the reader had gone
    // elsewhere.
    setFocusProxy(editor_);
    editor_->onInsertImageRequested = [this](const QString &path) {
        const auto chosen = path.isEmpty() ? choosePicture(this) : path;
        if (!chosen.isEmpty())
            insertPicture(chosen);
    };
    editor_->onAttachFilesRequested = [this](const QStringList &paths) {
        const auto chosen = paths.isEmpty() ? chooseAttachments(this) : paths;
        if (!chosen.isEmpty())
            attach(chosen);
    };
    setAcceptDrops(true);
    connect(doc->documentLayout(), &QAbstractTextDocumentLayout::documentSizeChanged, this,
            [this] { growEditor(); });
    connect(editor_, &QTextEdit::textChanged, this, [this] {
        measure_.start();
        scheduleSave();
    });
    rows->addWidget(pane_);
    // Cmd+Return on a Mac, Ctrl+Return or Ctrl+Enter elsewhere.
    for (const auto &keys :
         {QKeySequence(Qt::CTRL | Qt::Key_Return), QKeySequence(Qt::CTRL | Qt::Key_Enter)}) {
        auto shortcut = new QShortcut(keys, editor_);
        shortcut->setContext(Qt::WidgetShortcut);
        connect(shortcut, &QShortcut::activated, this, [this] { post(); });
    }

    tools_ = new QWidget;
    auto toolRow = new QHBoxLayout(tools_);
    toolRow->setContentsMargins(kTextColumn, 0, 0, 0);
    toolRow->setSpacing(2);
    // Formatting is the editor's (the toolbar over a selection, the keys, the gutter's menu); the
    // row has the picture, as a feed's box has its media button.
    auto picture =
        actionButton("postPicture", "image", DesktopWindow::tr("Insert image..."), dark_);
    picture->setProperty("postFormat", true);
    picture->setProperty("iconName", "image"); // to draw it again in the other theme
    picture->setFixedSize(kToolButton, kToolButton);
    picture->setIconSize(QSize(kToolIcon, kToolIcon));
    picture->setFocusPolicy(Qt::NoFocus); // the editor keeps its selection and its keys
    picture->setAccessibleName(DesktopWindow::tr("Insert image..."));
    connect(picture, &QToolButton::clicked, this, [this] {
        editor_->onInsertImageRequested(QString());
        editor_->setFocus();
    });
    toolRow->addWidget(picture);
    // Beside it, a paperclip: files of any kind.
    auto paperclip =
        actionButton("postAttach", "attach", DesktopWindow::tr("Attach files..."), dark_);
    paperclip->setProperty("postFormat", true);
    paperclip->setProperty("iconName", "attach");
    paperclip->setFixedSize(kToolButton, kToolButton);
    paperclip->setIconSize(QSize(kToolIcon, kToolIcon));
    paperclip->setFocusPolicy(Qt::NoFocus);
    paperclip->setAccessibleName(DesktopWindow::tr("Attach files..."));
    connect(paperclip, &QToolButton::clicked, this, [this] {
        editor_->onAttachFilesRequested({});
        editor_->setFocus();
    });
    toolRow->addWidget(paperclip);
    toolRow->addStretch();
    // How much of a letter the text takes, from half full on, as the composer shows it.
    meter_ = new QWidget;
    meter_->setObjectName("postMeter");
    meter_->setToolTip(tr("The post's size, out of the most one Bitmessage object carries. Larger "
                          "posts also take longer to prepare (proof of work)."));
    auto meterRows = new QVBoxLayout(meter_);
    meterRows->setContentsMargins(0, 0, 8, 0);
    meterRows->setSpacing(3);
    sizeLabel_ = new QLabel;
    sizeLabel_->setObjectName("postSizeLabel");
    {
        auto font = sizeLabel_->font();
        font.setPointSizeF(font.pointSizeF() * 0.85);
        sizeLabel_->setFont(font);
    }
    sizeLabel_->setAlignment(Qt::AlignRight);
    sizeBar_ = new QProgressBar;
    sizeBar_->setObjectName("postSizeBar");
    sizeBar_->setRange(0, 1000);
    sizeBar_->setTextVisible(false);
    sizeBar_->setFixedSize(110, 4);
    meterRows->addWidget(sizeLabel_, 0, Qt::AlignRight);
    meterRows->addWidget(sizeBar_, 0, Qt::AlignRight);
    toolRow->addWidget(meter_, 0, Qt::AlignVCenter);
    composerButton_ = actionButton("postComposer", "openWindow", tr("Open in the composer"), dark_);
    composerButton_->setProperty("postFormat", true);
    composerButton_->setProperty("iconName", "openWindow");
    composerButton_->setFixedSize(kToolButton, kToolButton);
    composerButton_->setIconSize(QSize(kToolIcon, kToolIcon));
    composerButton_->setFocusPolicy(Qt::NoFocus);
    composerButton_->setAccessibleName(tr("Open in the composer"));
    composerButton_->setEnabled(false);
    connect(composerButton_, &QToolButton::clicked, this, [this] { openInComposer(); });
    toolRow->addWidget(composerButton_);
    postButton_ = new QPushButton(tr("Post"));
    postButton_->setObjectName("postButton");
    postButton_->setFixedHeight(kToolButton);
    postButton_->setCursor(Qt::PointingHandCursor);
    postTip_ = tr("Post (%1)")
                   .arg(QKeySequence(Qt::CTRL | Qt::Key_Return).toString(QKeySequence::NativeText));
    postButton_->setToolTip(postTip_);
    postButton_->setEnabled(false);
    connect(postButton_, &QPushButton::clicked, this, [this] { post(); });
    toolRow->addWidget(postButton_);
    rows->addWidget(tools_);

    status_ = new QLabel;
    status_->setObjectName("postStatus");
    status_->setWordWrap(true);
    status_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    status_->setContentsMargins(kTextColumn, 0, 0, 0);
    rows->addWidget(status_);

    // What the last post is doing, under the box, open or closed.
    progress_ = new QLabel;
    progress_->setObjectName("postProgress");
    progress_->setWordWrap(true);
    progress_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    progress_->setContentsMargins(kTextColumn, 0, 0, 0);
    rows->addWidget(progress_);

    // The text is looked at a moment after it stops changing: a long post takes a while to write
    // out as Markdown.
    measure_.setSingleShot(true);
    measure_.setInterval(kMeasureMs);
    connect(&measure_, &QTimer::timeout, this, [this] { measure(); });
    // The text is kept as a draft a moment after it stops changing.
    autosave_.setSingleShot(true);
    autosave_.setInterval(kAutosaveMs);
    connect(&autosave_, &QTimer::timeout, this, [this] { saveDraft(false); });
    // "Sent" stays under the box for a while, and goes.
    done_.setSingleShot(true);
    done_.setInterval(kDoneMs);
    connect(&done_, &QTimer::timeout, this, [this] {
        progress_->hide();
        contentChanged();
    });
    connect(&session_, &Session::changed, this, [this] { trackProgress(); });
    // What is typed is not lost when the mailbox closes (or is left for another) or the app quits.
    connect(&session_, &Session::aboutToCloseMailbox, this, [this] { flush(); });
    connect(qApp, &QCoreApplication::aboutToQuit, this, [this] { flush(); });

    // The closed box shows its line; everything of the open one is put away, now, so that the
    // layout knows what is in it before the box is first drawn.
    for (auto w : {static_cast<QWidget *>(top_), static_cast<QWidget *>(pane_),
                   static_cast<QWidget *>(tools_), static_cast<QWidget *>(status_),
                   static_cast<QWidget *>(progress_), static_cast<QWidget *>(meter_)})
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
    // status came. A line that comes or goes changes the room left for the text, first.
    if (event->type() == QEvent::LayoutRequest) {
        growEditor();
        contentChanged();
    }
    return handled;
}

bool PostBox::eventFilter(QObject *watched, QEvent *event) {
    if (watched != editor_)
        return QFrame::eventFilter(watched, event);
    if (event->type() == QEvent::KeyPress) {
        // Once the editor has done with the key, if it moved the caret or changed the text: where
        // the caret went, for the Feed to show it. A key that did neither (Shift, Cmd on its way to
        // Cmd+Tab, a copy) leaves the Feed where the reader put it.
        const int at = editor_->textCursor().position();
        const int revision = editor_->document()->revision();
        QTimer::singleShot(0, this, [this, at, revision] {
            if (editor_->textCursor().position() != at ||
                editor_->document()->revision() != revision)
                showCaret();
        });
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

void PostBox::hideEvent(QHideEvent *event) {
    QFrame::hideEvent(event);
    // The page is being left, or another source shown. Not at this moment: a draft is saved with a
    // call of the session, whose changed() the window answers by laying its pages out, and the
    // window is doing that now.
    QTimer::singleShot(0, this, [this] { flush(); });
}

void PostBox::setExpanded(bool expanded) {
    open(expanded, true);
}

void PostBox::open(bool expanded, bool focus) {
    if (expanded && choices_.isEmpty())
        return; // nothing to post from
    if (expanded == expanded_)
        return;
    expanded_ = expanded;
    // Hidden with the keys, the pane would hand them on to the next widget through the Feed's
    // scroll area, which scrolls to show where they went: the reader's place would be lost.
    if (!expanded_ && pane_->isAncestorOf(QApplication::focusWidget()))
        editor_->clearFocus();
    prompt_->setVisible(!expanded_);
    top_->setVisible(expanded_);
    pane_->setVisible(expanded_);
    tools_->setVisible(expanded_);
    status_->setVisible(expanded_ && !status_->text().isEmpty());
    if (expanded_)
        growEditor(); // after the rows show: the room left for the text counts them all
    if (expanded_ && focus)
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
    pane_->setDark(dark_);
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
                "QPushButton#postButton{border:0;border-radius:18px;padding:0 20px;"
                "background:%3;color:%4;font-weight:600;} "
                "QPushButton#postButton:disabled{background:%1;color:palette(mid);} "
                "QToolButton#postIdentity{border:1px solid %1;border-radius:6px;padding:3px 8px;"
                "background:transparent;font-weight:600;} "
                "QToolButton#postIdentity:hover{background:%2;} "
                // With a menu the arrow has room of its own, to the right of the name and at the
                // middle of the chip's height (by default it is drawn over the end of the name,
                // down at the bottom edge).
                "QToolButton#postIdentity[several=\"true\"]{padding-right:26px;} "
                "QToolButton#postIdentity::menu-indicator{subcontrol-origin:padding;"
                "subcontrol-position:center right;right:8px;width:10px;height:10px;} "
                "QToolButton[postFormat=\"true\"]{border:0;border-radius:6px;padding:0;"
                "background:transparent;} "
                "QToolButton[postFormat=\"true\"]:hover{background:%2;} "
                "QLabel#postStatus{color:palette(mid);} "
                "QLabel#postProgress{color:palette(mid);}")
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
    // The text belongs to the mailbox it was written over, as the draft it is kept in does: over
    // another it has no place. The other mailbox may have the very same identities, so this is
    // looked at apart from them.
    bool another = false;
    if (session_.mailboxOpen() && session_.mailPath() != owner_) {
        if (!owner_.isEmpty())
            startOver();
        owner_ = session_.mailPath();
        another = true;
    }
    // Who posts: the one chosen, if that one is still there; else the one the last post went from;
    // else the first, the default.
    auto who = hasChoice(from_) ? from_ : QString();
    if (who.isEmpty() && hasChoice(session_.mailboxSetting(kIdentitySetting)))
        who = session_.mailboxSetting(kIdentitySetting);
    if (who.isEmpty() && !choices_.isEmpty())
        who = choices_.first().address;
    // This is asked for at every change of the mailbox: when no identity came or went, there is
    // nothing to do, and the text, which may be long, is not read again.
    if (!changed && !another && who == from_)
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
    restoreDraft();
}

void PostBox::choose(const QString &address) {
    from_ = address;
    showChoice();
    measure();
    scheduleSave(); // the draft is from the identity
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
    const bool several = choices_.size() > 1;
    identity_->setMenu(several ? menu_ : nullptr);
    identity_->setPopupMode(several ? QToolButton::InstantPopup : QToolButton::DelayedPopup);
    identity_->setCursor(several ? Qt::PointingHandCursor : Qt::ArrowCursor);
    // The style sheet leaves room for the arrow when there is one; a property it reads is not read
    // again until the widget is polished again.
    if (identity_->property("several").toBool() != several) {
        identity_->setProperty("several", several);
        identity_->style()->unpolish(identity_);
        identity_->style()->polish(identity_);
    }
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

bool PostBox::hasChoice(const QString &address) const {
    return !address.isEmpty() && std::any_of(choices_.cbegin(), choices_.cend(),
                                             [&](const Choice &c) { return c.address == address; });
}

// What the open box has round its editor, for a width: its margins, the identity's row, the buttons
// and the lines under them, and the room between those that show. (The layout's own total would
// do, but while the text grows it still counts the editor's last height.)
int PostBox::chrome(int width) const {
    const auto rows = static_cast<QBoxLayout *>(layout());
    const auto frame = contentsMargins(), margins = rows->contentsMargins();
    const int inner = width - frame.left() - frame.right() - margins.left() - margins.right();
    int height = frame.top() + frame.bottom() + margins.top() + margins.bottom(), shown = 0;
    for (int i = 0; i < rows->count(); ++i) {
        const auto item = rows->itemAt(i);
        if (item->isEmpty())
            continue;
        ++shown;
        if (item->widget() != pane_)
            height +=
                item->hasHeightForWidth() ? item->heightForWidth(inner) : item->sizeHint().height();
    }
    return height + rows->spacing() * std::max(0, shown - 1);
}

int PostBox::minEditor() const {
    return kMinLines * editor_->fontMetrics().lineSpacing() +
           2 * int(std::ceil(editor_->document()->documentMargin())) + 2 * editor_->frameWidth();
}

void PostBox::setRoom(int height) {
    if (height == room_)
        return;
    room_ = height;
    growEditor();
}

void PostBox::hideToolbar() {
    pane_->hideToolbar();
}

void PostBox::showCaret() {
    if (!expanded_ || !editor_->hasFocus())
        return;
    const auto caret = editor_->cursorRect();
    emit caretMoved(QRect(editor_->viewport()->mapTo(this, caret.topLeft()), caret.size()));
}

// The editor is as tall as its text, from five lines up to what the rest of the open box leaves of
// the Feed's view; past that the text scrolls inside it.
void PostBox::growEditor() {
    const int least = minEditor();
    const int most = room_ > 0 && expanded_ ? room_ - chrome(width()) : kMaxEditor;
    const int wanted =
        std::clamp(int(std::ceil(editor_->document()->size().height())) + 2 * editor_->frameWidth(),
                   least, std::max(least, most));
    if (editor_->maximumHeight() != wanted)
        editor_->setFixedHeight(wanted);
}

// Whether there is a post to send: some text, which fits in a letter, and an identity to send from.
// And what the text takes of a letter.
void PostBox::measure() {
    measure_.stop();
    const auto body = bodyText();
    const qint64 size = letterTextBytes(subjectOf(body), body);
    const bool any = !body.trimmed().isEmpty(), fits = size <= kMaxLetterText;
    canPost_ = !from_.isEmpty() && any && fits;
    postButton_->setEnabled(canPost_);
    postButton_->setToolTip(
        fits ? postTip_
             : tr("Too large to send: Bitmessage carries at most %1 per post. Shorten it.")
                   .arg(amount(kMaxLetterText)));
    composerButton_->setEnabled(any && !from_.isEmpty());
    showSize(size);
}

// As the composer shows it: from half full on, the share of a letter the text takes, amber near the
// end of the room and red over it.
void PostBox::showSize(qint64 size) {
    const qint64 most = kMaxLetterText;
    const bool shown = size > most / 2;
    meter_->setVisible(shown);
    if (!shown)
        return;
    const bool over = size > most, near = size > most * 9 / 10;
    const QString color = over ? "#d64545" : near ? "#c98a1e" : "#7c8b96";
    sizeLabel_->setText(DesktopWindow::tr("%1 of %2").arg(amount(size), amount(most)));
    sizeLabel_->setStyleSheet(over || near ? QString("color:%1;").arg(color) : QString());
    sizeBar_->setValue(int(std::min(size, most) * 1000 / most));
    if (color != meterColor_) {
        meterColor_ = color;
        sizeBar_->setStyleSheet(
            QString("QProgressBar{border:0;border-radius:2px;background:rgba(124,139,150,0.25);}"
                    "QProgressBar::chunk{border-radius:2px;background:%1;}")
                .arg(color));
    }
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

void PostBox::attach(const QStringList &paths) {
    const auto failures = attachFiles(editor_, paths, [this] {
        const auto body = bodyText();
        return int(kMaxLetterText - letterTextBytes(subjectOf(body), body) - 64);
    });
    say(failures.join('\n'));
    editor_->setFocus();
    measure();
}

void PostBox::dragEnterEvent(QDragEnterEvent *event) {
    if (hasLocalFiles(event->mimeData()) && !choices_.isEmpty())
        event->acceptProposedAction();
}

void PostBox::dragMoveEvent(QDragMoveEvent *event) {
    if (hasLocalFiles(event->mimeData()) && !choices_.isEmpty())
        event->acceptProposedAction();
}

void PostBox::dropEvent(QDropEvent *event) {
    if (!hasLocalFiles(event->mimeData()))
        return;
    const auto urls = event->mimeData()->urls();
    event->acceptProposedAction();
    open(true, true);
    if (expanded_)
        editor_->dropFiles(urls);
}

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

// The letter as the session has it; empty when there is none (deleted, or no mailbox open).
QVariantMap PostBox::letterOf(const QString &id) const {
    if (id.isEmpty())
        return {};
    try {
        return session_.message(id);
    } catch (const std::exception &) { // "Letter no longer exists"
        return {};
    }
}

bool PostBox::isDraft(const QString &id) const {
    return letterOf(id)["folder"] == "Drafts";
}

// What was typed is kept a moment after the typing stops.
void PostBox::scheduleSave() {
    autosave_.start();
}

// Keeps the text as a broadcast draft from the identity: the same letter every time, a new one when
// that was sent from the composer, deleted or put away since.
bool PostBox::saveDraft(bool tell) {
    autosave_.stop();
    const auto body = bodyText();
    if (body.trimmed().isEmpty()) {
        discardDraft();
        return true;
    }
    if (from_.isEmpty())
        return false;
    const QString key = from_ + QChar('\n') + body;
    if (!draftId_.isEmpty() && !isDraft(draftId_))
        draftId_.clear();
    else if (!draftId_.isEmpty() && key == draftKey_)
        return true; // as it was kept
    const auto id = session_.saveLetter(draftId_, from_, {}, subjectOf(body), body, "broadcast");
    if (id.isEmpty()) {
        if (tell)
            say(session_.error());
        return false;
    }
    draftId_ = id;
    draftKey_ = key;
    if (session_.mailboxSetting(kDraftSetting) != id)
        session_.setMailboxSetting(kDraftSetting, id);
    return true;
}

void PostBox::flush() {
    if (autosave_.isActive())
        saveDraft(false);
}

// An emptied box has no draft: it is put away in Trash, from where the reader can get it back.
void PostBox::discardDraft() {
    autosave_.stop();
    if (isDraft(draftId_))
        session_.moveLetter(draftId_, "Trash");
    draftId_.clear();
    draftKey_.clear();
    if (!session_.mailboxSetting(kDraftSetting).isEmpty())
        session_.setMailboxSetting(kDraftSetting, {});
}

// The box is empty again: the text goes, and what undo kept of it; the first paragraph has the room
// that the next ones take from it.
void PostBox::clearText() {
    editor_->clear();
    pane_->spaceParagraphs();
    editor_->document()->clearUndoRedoStacks();
}

// The text of the draft this mailbox kept comes back into the box, with the identity it was from,
// open, but without the keys: the reader may be typing elsewhere.
void PostBox::restoreDraft() {
    if (!draftId_.isEmpty() || !emptyText() || choices_.isEmpty())
        return; // the box has a text of its own
    const auto id = session_.mailboxSetting(kDraftSetting);
    const auto letter = letterOf(id);
    // Sent, put away or deleted since: that is no draft of the box's any more.
    if (letter["folder"] != "Drafts" || letter["kind"] != "broadcast")
        return;
    const auto body = letter["body"].toString();
    if (body.trimmed().isEmpty())
        return;
    loadLetter(editor_->document(), body, true);
    pane_->spaceParagraphs();
    editor_->document()->clearUndoRedoStacks();
    autosave_.stop(); // loading is not typing
    if (hasChoice(letter["from"].toString())) {
        from_ = letter["from"].toString();
        showChoice();
    }
    draftId_ = id;
    draftKey_ = from_ + QChar('\n') + bodyText();
    measure();
    open(true, false);
}

// Another mailbox than the one the text was written over is open: the text, and the post that
// went last, are of that other one.
void PostBox::startOver() {
    clearText();
    autosave_.stop();
    draftId_.clear();
    draftKey_.clear();
    tracked_.clear();
    done_.stop();
    progress_->hide();
    say({});
    open(false, false);
    measure();
}

// The text goes on in the composer: kept as the draft, which the window opens there; the box is
// empty again.
void PostBox::openInComposer() {
    const auto draft = saveDraft(true) ? letterOf(draftId_) : QVariantMap();
    if (draft.isEmpty())
        return; // the box said why
    draftId_.clear();
    draftKey_.clear();
    session_.setMailboxSetting(kDraftSetting, {});
    clearText();
    autosave_.stop();
    measure();
    say({});
    setExpanded(false);
    emit composerRequested(draft);
}

QString PostBox::progressLine(const QString &state, const QString &error) {
    if (workingStates().contains(state))
        return tr("Preparing your post (proof of work)…");
    if (sendingStates().contains(state))
        return tr("Sending your post…");
    if (sentStates().contains(state))
        return tr("Sent. It shows in the Feed when it comes back from the network.");
    if (failedStates().contains(state))
        return error.isEmpty() ? tr("The post could not be sent.")
                               : tr("The post could not be sent: %1").arg(error);
    return {};
}

void PostBox::showProgress(const QVariantMap &letter) {
    const auto state = letter["state"].toString();
    const auto line = progressLine(state, letter["deliveryError"].toString());
    done_.stop();
    progress_->setText(line);
    progress_->setVisible(!line.isEmpty());
    if (sentStates().contains(state)) {
        tracked_.clear(); // out: what comes now is up to the network
        done_.start();    // the line says it for a while
    } else if (failedStates().contains(state)) {
        tracked_.clear(); // and the line stays, until the next post
    }
    contentChanged();
}

// The session changed: the post that went last may have moved on.
void PostBox::trackProgress() {
    if (!tracked_.isEmpty())
        showProgress(letterOf(tracked_)); // a letter that is gone has no state: no line
}

// Saves the text as a broadcast from the identity and sends it, as a letter is.
void PostBox::post() {
    measure(); // the key may come before the box has looked at what was typed last
    if (!canPost_)
        return;
    if (!saveDraft(true)) // the draft the text has been kept in, or a new one; the box says why not
        return;
    const auto id = draftId_;
    if (!session_.sendLetter(id)) { // it stays a draft, and the text stays here: Post tries again
        say(session_.error());
        return;
    }
    // Out of the box's hands: no longer its draft.
    draftId_.clear();
    draftKey_.clear();
    session_.setMailboxSetting(kDraftSetting, {});
    session_.setMailboxSetting(kIdentitySetting, from_);
    follow(from_);
    clearText();
    autosave_.stop();
    measure();
    say({});
    setExpanded(false);
    tracked_ = id;
    showProgress(letterOf(id));
    emit posted(id);
}
} // namespace bm
