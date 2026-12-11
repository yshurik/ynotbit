#include "feed_view.h"
#include "chats_pane.h"
#include "letter_render.h"
#include "nick_client.h"
#include "session.h"
#include <QAbstractTextDocumentLayout>
#include <QDesktopServices>
#include <QtWidgets>
#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>

namespace bm {
namespace {
// A post's body: the reader's rendering, as tall as its text, never scrolling
// on its own -- the wheel goes to the feed.
class FeedBody : public LetterView {
  public:
    explicit FeedBody(QWidget *parent = nullptr) : LetterView(parent) {
        setDocument(new SafeDocument(this));
        document()->setDocumentMargin(0); // lines up with the title above
        new AddressHighlighter(document());
        setOpenLinks(false);
        setFrameShape(QFrame::NoFrame);
        setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded); // hex dumps don't wrap
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        // Text on the card itself, not in a box of its own.
        setStyleSheet("QTextBrowser{background:transparent;}");
        viewport()->setAutoFillBackground(false);
        connect(document()->documentLayout(),
                &QAbstractTextDocumentLayout::documentSizeChanged, this, [this] { fit(); });
    }
    // Called after every fit, so the card can arrange its buttons beside the text.
    std::function<void()> fitted;
    void fit() {
        const auto bar = horizontalScrollBar();
        const int h = int(std::ceil(document()->size().height())) + 2 * frameWidth() +
                      (bar->maximum() > 0 ? bar->sizeHint().height() : 0);
        if (h != height())
            setFixedHeight(h);
        if (fitted)
            fitted();
    }

  protected:
    void resizeEvent(QResizeEvent *event) override {
        LetterView::resizeEvent(event);
        fit();
    }
    void wheelEvent(QWheelEvent *event) override {
        event->ignore();
    }
};
} // namespace

QToolButton *actionButton(const QString &name, const QString &icon, const QString &tip,
                          bool dark) {
    auto b = new QToolButton;
    b->setObjectName(name);
    b->setIcon(materialIcon(icon, iconColor(dark)));
    b->setIconSize(QSize(18, 18));
    b->setToolTip(tip);
    b->setAutoRaise(true);
    b->setCursor(Qt::PointingHandCursor);
    return b;
}
void styleActionGroup(QWidget *group, bool dark) {
    const QString border = dark ? "#4d4d4d" : "#e5e5e5", hover = dark ? "#555555" : "#dddddd";
    // Dividers and rounded corners follow each button's place in the grid (see
    // placeInActionGroup), so the buttons read as one control in any shape.
    group->setStyleSheet(
        QString(
            "%3{border:1px solid %1;border-radius:7px;background:transparent;} "
            "%3 QToolButton{border:0;border-radius:0;background:transparent;padding:4px;margin:0;} "
            "%3 QToolButton:hover{background:%2;} "
            "%3 QToolButton[lastRow=\"false\"]{border-bottom:1px solid %1;} "
            "%3 QToolButton[lastColumn=\"false\"]{border-right:1px solid %1;} "
            "%3 QToolButton[roundTL=\"true\"]{border-top-left-radius:6px;} "
            "%3 QToolButton[roundTR=\"true\"]{border-top-right-radius:6px;} "
            "%3 QToolButton[roundBL=\"true\"]{border-bottom-left-radius:6px;} "
            "%3 QToolButton[roundBR=\"true\"]{border-bottom-right-radius:6px;} ")
            .arg(border, hover, "QWidget#" + group->objectName()));
}
void placeInActionGroup(QToolButton *b, int row, int column, int rows, int columns) {
    b->setProperty("lastRow", row == rows - 1);
    b->setProperty("lastColumn", column == columns - 1);
    b->setProperty("roundTL", row == 0 && column == 0);
    b->setProperty("roundTR", row == 0 && column == columns - 1);
    b->setProperty("roundBL", row == rows - 1 && column == 0);
    b->setProperty("roundBR", row == rows - 1 && column == columns - 1);
    b->style()->unpolish(b);
    b->style()->polish(b);
}

QString relativeTime(const QDateTime &when, const QDateTime &now) {
    const auto secs = when.secsTo(now);
    if (secs < 60)
        return FeedView::tr("just now");
    if (secs < 3600)
        return FeedView::tr("%1 min").arg(secs / 60);
    if (secs < 86400)
        return FeedView::tr("%1 h").arg(secs / 3600);
    if (when.date() == now.date().addDays(-1))
        return FeedView::tr("Yesterday");
    return QLocale().toString(when.date(), QLocale::ShortFormat);
}

FeedView::FeedView(Session &session, QWidget *parent) : QWidget(parent), session_(session) {
    setObjectName("feedView");
    auto outer = new QVBoxLayout(this);
    outer->setContentsMargins(4, 4, 4, 0);
    outer->setSpacing(8);
    // Whose feed this is.
    auto header = new QHBoxLayout;
    header->setSpacing(10);
    headerIcon_ = new QLabel;
    headerIcon_->setFixedSize(28, 28);
    header->addWidget(headerIcon_);
    auto names = new QVBoxLayout;
    names->setSpacing(0);
    headerName_ = new QLabel;
    headerName_->setObjectName("feedHeaderName");
    headerName_->setTextFormat(Qt::PlainText);
    headerName_->setStyleSheet("font-size:18px;font-weight:600;");
    names->addWidget(headerName_);
    headerAddress_ = new QLabel;
    headerAddress_->setObjectName("feedHeaderAddress");
    headerAddress_->setFont(addressFont());
    headerAddress_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    headerAddress_->setStyleSheet("color:palette(mid);font-size:11px;");
    names->addWidget(headerAddress_);
    header->addLayout(names);
    headerCopy_ = actionButton("feedHeaderCopy", "copy", tr("Copy address"), dark_);
    headerCopy_->setProperty("addressAction", true); // drawn as the window's address buttons
    headerCopy_->setFixedSize(22, 22);
    headerCopy_->setIconSize(QSize(14, 14));
    connect(headerCopy_, &QToolButton::clicked, this, [this] { session_.copyAddress(address_); });
    header->addWidget(headerCopy_, 0, Qt::AlignTop);
    // For a sender with no nickname: the default nickbot is asked, and the answer, which takes
    // minutes, is kept with the sender (as the "?" beside an address in a letter does).
    headerAsk_ = actionButton("feedHeaderAsk", "question", ChatsPane::askNicknameTip(false), dark_);
    headerAsk_->setProperty("addressAction", true);
    headerAsk_->setFixedSize(22, 22);
    headerAsk_->setIconSize(QSize(14, 14));
    headerAsk_->setAccessibleName(headerAsk_->toolTip());
    headerAsk_->hide();
    connect(headerAsk_, &QToolButton::clicked, this, [this] {
        if (canAsk(address_) && !session_.nicks().asking(address_))
            session_.askNickname(address_);
        updateAsk();
    });
    header->addWidget(headerAsk_, 0, Qt::AlignTop);
    header->addStretch();
    outer->addLayout(header);

    scroll_ = new QScrollArea;
    scroll_->setObjectName("feedScroll");
    scroll_->setWidgetResizable(true);
    scroll_->setFrameShape(QFrame::NoFrame);
    scroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    cardsHolder_ = new QWidget;
    cards_ = new QVBoxLayout(cardsHolder_);
    cards_->setContentsMargins(0, 0, 8, 16);
    cards_->setSpacing(12);
    empty_ = new QLabel;
    empty_->setObjectName("feedEmpty");
    empty_->setWordWrap(true);
    empty_->setAlignment(Qt::AlignCenter);
    empty_->setStyleSheet("color:palette(mid);padding:40px;");
    empty_->hide();
    cards_->addWidget(empty_);
    cards_->addStretch();
    scroll_->setWidget(cardsHolder_);
    outer->addWidget(scroll_, 1);
    // Infinite scroll: the next page comes in before the end is reached.
    connect(scroll_->verticalScrollBar(), &QScrollBar::valueChanged, this, [this](int value) {
        if (hasMore_ && value >= scroll_->verticalScrollBar()->maximum() - 600)
            loadMore();
    });
    readTimer_ = new QTimer(this);
    readTimer_->setInterval(250);
    connect(readTimer_, &QTimer::timeout, this, &FeedView::trackReading);
    readTimer_->start();
    updateHeader();
}
void FeedView::setDark(bool dark) {
    if (dark == dark_)
        return;
    dark_ = dark;
    headerCopy_->setIcon(materialIcon("copy", iconColor(dark_)));
    headerAsk_->setIcon(materialIcon("question", iconColor(dark_)));
    setSource(address_, label_); // the cards' icons follow the theme
}
void FeedView::updateHeader() {
    const bool any = !address_.isEmpty();
    headerIcon_->setVisible(any);
    headerName_->setVisible(any);
    headerAddress_->setVisible(any);
    headerCopy_->setVisible(any);
    updateAsk();
    if (!any)
        return;
    headerIcon_->setPixmap(identiconPixmap(address_, 28));
    headerName_->setText(label_.isEmpty() ? address_ : label_);
    headerAddress_->setText(address_);
    headerAddress_->setVisible(headerName_->text() != address_);
}
bool FeedView::canAsk(const QString &address) const {
    auto &nicks = session_.nicks();
    // A nickbot's answer is kept for the senders this page lists: a subscription, or a post kept.
    return !address.isEmpty() && nicks.registrationProblem().isEmpty() &&
           nicks.nicknameOf(address).text.isEmpty() && session_.isBroadcastSource(address);
}
void FeedView::updateAsk() {
    const bool askable = canAsk(address_);
    const bool asking = askable && session_.nicks().asking(address_);
    headerAsk_->setVisible(askable);
    headerAsk_->setEnabled(!asking);
    const auto tip = ChatsPane::askNicknameTip(asking);
    if (headerAsk_->toolTip() != tip) { // this runs on the reading timer: touch nothing needlessly
        headerAsk_->setToolTip(tip);
        headerAsk_->setAccessibleName(tip);
    }
}
void FeedView::clearCards() {
    for (int i = cards_->count() - 1; i >= 0; --i) {
        auto w = cards_->itemAt(i)->widget();
        if (w && w->objectName() == "feedCard") {
            cards_->takeAt(i);
            delete w;
        }
    }
    seenSince_.clear();
}
QWidget *FeedView::cardFor(const QString &hash) const {
    for (int i = 0; i < cards_->count(); ++i)
        if (auto w = cards_->itemAt(i)->widget(); w && w->property("hash").toString() == hash)
            return w;
    return nullptr;
}
void FeedView::setSource(const QString &address, const QString &label) {
    address_ = address;
    label_ = label;
    clearCards();
    hasMore_ = !address_.isEmpty();
    updateHeader();
    empty_->setText(tr("No posts from %1 yet. Broadcasts stay on the network for up to 28 days.")
                        .arg(label_.isEmpty() ? address_ : label_));
    empty_->hide();
    if (hasMore_)
        loadMore(); // shows the empty note when there is nothing
    scroll_->verticalScrollBar()->setValue(0);
}
void FeedView::loadMore() {
    if (address_.isEmpty() || !hasMore_)
        return;
    int loaded = 0;
    for (int i = 0; i < cards_->count(); ++i)
        if (auto w = cards_->itemAt(i)->widget(); w && w->objectName() == "feedCard")
            ++loaded;
    const auto rows = session_.messagePage("Broadcasts", {}, loaded, kPageSize, address_);
    hasMore_ = rows.size() == kPageSize;
    for (const auto &row : rows) {
        const auto hash = row.toMap()["hash"].toString();
        if (cardFor(hash))
            continue;
        cards_->insertWidget(cards_->count() - 1, makeCard(session_.message(hash)));
    }
    empty_->setVisible(loaded == 0 && rows.isEmpty());
    QTimer::singleShot(0, this, &FeedView::fillViewport);
}
void FeedView::fillViewport() {
    // Too few posts to scroll: nothing would ever ask for the next page.
    if (hasMore_ && scroll_->verticalScrollBar()->maximum() <= 0)
        loadMore();
}
void FeedView::refresh() {
    if (address_.isEmpty())
        return;
    updateAsk(); // a nickname came, or a question went unanswered
    QStringList shown;
    for (int i = 0; i < cards_->count(); ++i)
        if (auto w = cards_->itemAt(i)->widget(); w && w->objectName() == "feedCard")
            shown << w->property("hash").toString();
    const auto rows = session_.messagePage("Broadcasts", {}, 0,
                                           qMax(int(shown.size()), kPageSize), address_);
    QStringList current;
    QHash<QString, bool> unread;
    for (const auto &row : rows) {
        const auto m = row.toMap();
        current << m["hash"].toString();
        unread[m["hash"].toString()] = m["unread"].toBool();
    }
    // Archived, deleted or otherwise gone.
    for (const auto &hash : shown)
        if (!current.contains(hash))
            if (auto card = cardFor(hash)) {
                cards_->removeWidget(card);
                seenSince_.remove(hash);
                card->deleteLater();
            }
    // New posts: everything above the newest card already shown.
    const auto top = shown.isEmpty() ? QString() : shown.first();
    QStringList fresh;
    for (const auto &hash : current) {
        if (hash == top || shown.contains(hash))
            break;
        fresh << hash;
    }
    if (!fresh.isEmpty()) {
        // Keep the post being read where it is on screen.
        const auto bar = scroll_->verticalScrollBar();
        QWidget *anchor = nullptr;
        int anchorOffset = 0;
        if (bar->value() > 0)
            for (int i = 0; i < cards_->count(); ++i)
                if (auto w = cards_->itemAt(i)->widget();
                    w && w->objectName() == "feedCard" && w->geometry().bottom() > bar->value()) {
                    anchor = w;
                    anchorOffset = w->y() - bar->value();
                    break;
                }
        int at = cards_->indexOf(empty_) + 1;
        for (const auto &hash : fresh)
            cards_->insertWidget(at++, makeCard(session_.message(hash)));
        empty_->hide();
        if (anchor) {
            cards_->activate();
            cardsHolder_->adjustSize();
            bar->setValue(anchor->y() - anchorOffset);
        }
    }
    const auto now = QDateTime::currentDateTime();
    for (int i = 0; i < cards_->count(); ++i) {
        auto w = cards_->itemAt(i)->widget();
        if (!w || w->objectName() != "feedCard")
            continue;
        const auto hash = w->property("hash").toString();
        if (unread.contains(hash))
            setUnread(w, unread[hash]);
        if (auto time = w->findChild<QLabel *>("feedTime"))
            time->setText(relativeTime(w->property("storedAt").toDateTime(), now));
    }
}
void FeedView::setUnread(QWidget *card, bool unread) {
    card->setProperty("unread", unread);
    // Unread: a dot beside the time, as feeds mark new posts.
    if (auto dot = card->findChild<QLabel *>("feedUnreadDot"))
        dot->setVisible(unread);
}
void FeedView::trackReading() {
    if (!isVisible())
        return;
    updateAsk(); // a question that went unanswered for an hour is over: the button is back
    const auto viewport = scroll_->viewport();
    const QRect seen(QPoint(0, 0), viewport->size());
    const auto now = QDateTime::currentDateTime();
    for (int i = 0; i < cards_->count(); ++i) {
        auto card = cards_->itemAt(i)->widget();
        if (!card || card->objectName() != "feedCard" || !card->property("unread").toBool())
            continue;
        const auto hash = card->property("hash").toString();
        const QRect area(card->mapTo(viewport, QPoint(0, 0)), card->size());
        const int visible = area.intersected(seen).height();
        // Half the card, or half the screen for a post taller than the screen.
        if (visible < qMin(area.height(), seen.height()) / 2) {
            seenSince_.remove(hash);
            continue;
        }
        if (!seenSince_.contains(hash)) {
            seenSince_[hash] = now;
            continue;
        }
        if (seenSince_[hash].msecsTo(now) >= kReadAfterMs) {
            seenSince_.remove(hash);
            setUnread(card, false);
            session_.readLetter(hash);
        }
    }
}
QWidget *FeedView::makeCard(const QVariantMap &letter) {
    const auto hash = letter["hash"].toString();
    const auto subject = letter["subject"].toString();
    const auto text = letter["body"].toString();
    const auto storedAt = QDateTime::fromSecsSinceEpoch(letter["storedAt"].toLongLong());
    auto card = new QFrame;
    card->setObjectName("feedCard");
    card->setProperty("hash", hash);
    card->setProperty("storedAt", storedAt);
    card->setStyleSheet("QFrame#feedCard{border:1px solid palette(midlight);border-radius:10px;}");
    auto column = new QVBoxLayout(card);
    column->setContentsMargins(16, 12, 16, 8);
    column->setSpacing(8);

    auto head = new QHBoxLayout;
    head->setSpacing(8);
    if (!subject.trimmed().isEmpty()) {
        auto title = new QLabel(subject);
        title->setObjectName("feedSubject");
        title->setTextFormat(Qt::PlainText);
        title->setWordWrap(true);
        title->setTextInteractionFlags(Qt::TextSelectableByMouse);
        title->setStyleSheet("font-size:15px;font-weight:600;");
        head->addWidget(title, 1);
    } else {
        head->addStretch();
    }
    auto dot = new QLabel;
    dot->setObjectName("feedUnreadDot");
    dot->setFixedSize(8, 8);
    dot->setToolTip(tr("Unread"));
    dot->setStyleSheet("background:palette(highlight);border-radius:4px;");
    head->addWidget(dot);
    auto time = new QLabel(relativeTime(storedAt, QDateTime::currentDateTime()));
    time->setObjectName("feedTime");
    time->setToolTip(letter["received"].toString());
    time->setStyleSheet("color:palette(mid);font-size:12px;");
    head->addWidget(time);
    // Ensure time and dot are top-aligned if the subject spans multiple lines
    head->setAlignment(dot, Qt::AlignTop);
    head->setAlignment(time, Qt::AlignTop);
    column->addLayout(head);
    setUnread(card, letter["unread"].toBool());
    auto body = new FeedBody;
    body->setObjectName("feedBody");
    // A feed reads in proportional type: plain posts as the reader's Text view
    // (same lines, quotes as bars); Markdown and hex as detected.
    auto mode = detectBodyView(subject, text);
    renderBody(body, text, mode == BodyView::Plain ? BodyView::Text : mode);
    connect(body, &QTextBrowser::anchorClicked, this, [this](const QUrl &url) {
        if (url.scheme() == "https" &&
            QMessageBox::question(this, tr("Open link"),
                                  tr("Open this link in your browser?\n%1")
                                      .arg(url.toDisplayString())) == QMessageBox::Yes)
            QDesktopServices::openUrl(url);
    });
    auto bodyRow = new QHBoxLayout;
    bodyRow->setSpacing(8);
    // Top: the body's height is its text's, and a short post would otherwise
    // be centred in the height the action buttons give the row.
    bodyRow->addWidget(body, 1, Qt::AlignTop);

    auto actionsWidget = new QWidget;
    actionsWidget->setObjectName("feedActions");
    styleActionGroup(actionsWidget, dark_);
    auto actions = new QGridLayout(actionsWidget);
    actions->setContentsMargins(0, 0, 0, 0);
    actions->setSpacing(0);
    auto reply = actionButton("feedReply", "reply", tr("Reply privately"), dark_);
    connect(reply, &QToolButton::clicked, this, [this, letter] { emit replyRequested(letter); });
    auto forwardBtn = actionButton("feedForward", "forward", tr("Forward"), dark_);
    connect(forwardBtn, &QToolButton::clicked, this, [this, letter] { emit forwardRequested(letter); });
    auto copy = actionButton("feedCopy", "copy", tr("Copy text"), dark_);
    connect(copy, &QToolButton::clicked, this, [subject, text] {
        QApplication::clipboard()->setText(subject.trimmed().isEmpty() ? text
                                                                       : subject + "\n\n" + text);
    });
    auto open = actionButton("feedOpen", "openWindow", tr("Open in new window"), dark_);
    connect(open, &QToolButton::clicked, this, [this, letter] { emit openRequested(letter); });
    auto archive = actionButton("feedArchive", "archive", tr("Archive"), dark_);
    auto trash = actionButton("feedTrash", "delete", tr("Trash"), dark_);
    for (auto [button, folder] : {std::pair{archive, QString("Archive")}, {trash, QString("Trash")}})
        connect(button, &QToolButton::clicked, this, [this, card, hash, folder] {
            session_.moveLetter(hash, folder);
            if (!session_.error().isEmpty())
                return;
            cards_->removeWidget(card);
            seenSince_.remove(hash);
            card->hide();
            card->deleteLater(); // its own button is mid-click
        });
    // The buttons fill columns top to bottom, as many rows as fit beside the
    // text, so a short post's card is no taller than its text.
    const QList<QToolButton *> buttons{reply, forwardBtn, copy, open, archive, trash};
    const auto arrange = [actions, buttons](int columns) {
        const int rows = int(buttons.size()) / columns;
        for (int i = 0; i < buttons.size(); ++i) {
            auto b = buttons[i];
            const int row = i % rows, column = i / rows;
            actions->removeWidget(b);
            actions->addWidget(b, row, column);
            placeInActionGroup(b, row, column, rows, columns);
        }
    };
    arrange(1);
    struct Fit {
        int columns = 1, cardWidth = -1, bodyWidth = -1;
    };
    auto fit = std::make_shared<Fit>();
    body->fitted = [card, body, buttons, arrange, fit] {
        // The text narrowing because the buttons took another column is the
        // grid's own doing: acting on it again could flip back and forth.
        if (card->width() == fit->cardWidth && body->width() != fit->bodyWidth) {
            fit->bodyWidth = body->width();
            return;
        }
        fit->cardWidth = card->width();
        fit->bodyWidth = body->width();
        const int rowHeight = std::max(1, buttons.first()->sizeHint().height());
        const int rows = std::clamp(body->height() / rowHeight, 1, int(buttons.size()));
        const int columns = (int(buttons.size()) + rows - 1) / rows; // 1, 2, 3 or 6: full grids
        if (columns != fit->columns) {
            fit->columns = columns;
            arrange(columns);
        }
    };
    // At the top, as tall as its buttons. A stretch under them would make the whole card stretch
    // (a layout with a spacer wants all the room there is, and its widget wants it too): a feed
    // with room to spare, one short post in a tall window, gave the card half of it as empty space.
    bodyRow->addWidget(actionsWidget, 0, Qt::AlignTop);
    column->addLayout(bodyRow);
    return card;
}
} // namespace bm
