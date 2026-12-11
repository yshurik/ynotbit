#include "feed_card.h"
#include "chats_pane.h"
#include "ellipsis_label.h"
#include "feed_view.h"
#include <QAbstractTextDocumentLayout>
#include <QApplication>
#include <QClipboard>
#include <QDesktopServices>
#include <QGridLayout>
#include <QLabel>
#include <QMessageBox>
#include <QScrollBar>
#include <QToolButton>
#include <algorithm>
#include <cmath>

namespace bm {
namespace {
constexpr int kSpacing = 8;       // between the rows, and between the text and the buttons
constexpr int kBylineHeight = 22; // the top line of a card in the Feed
constexpr int kIdenticon = 20;
constexpr int kSmallButton = 22;
constexpr int kDot = 8;
constexpr int kAfterAddress = 6; // between the address and the buttons beside it
constexpr int kBetweenButtons = 4;
constexpr int kLeastAddress = 120; // the width the address keeps before the name gives way
} // namespace

FeedBody::FeedBody(QWidget *parent) : LetterView(parent) {
    setDocument(new SafeDocument(this));
    document()->setDocumentMargin(0); // lines up with the title above
    new AddressHighlighter(document());
    setOpenLinks(false);
    setFrameShape(QFrame::NoFrame);
    setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded); // hex dumps don't wrap
    // Text on the card itself, not in a box of its own.
    setStyleSheet("QTextBrowser{background:transparent;}");
    viewport()->setAutoFillBackground(false);
    connect(document()->documentLayout(), &QAbstractTextDocumentLayout::documentSizeChanged, this,
            [this] {
                if (!measuring_)
                    emit contentResized();
            });
}

int FeedBody::heightFor(int width) {
    auto doc = static_cast<SafeDocument *>(document());
    const int room = std::max(1, width - 2 * frameWidth());
    measuring_ = true; // the card asked: the size it gets back is its answer, not news
    if (std::abs(doc->textWidth() - room) > 0.5)
        doc->setTextWidth(room);
    doc->fitPictures(); // the pictures are sized for the text width
    const auto size = doc->size();
    measuring_ = false;
    // A line wider than the room leaves a bar under the text, which the widget has to hold.
    const bool bar = int(std::lround(size.width())) > room;
    return int(std::ceil(size.height())) + 2 * frameWidth() +
           (bar ? horizontalScrollBar()->sizeHint().height() : 0);
}

FeedCard::FeedCard(QWidget *parent) : QFrame(parent) {
    setObjectName("feedCard");
    setStyleSheet("QFrame#feedCard{border:1px solid palette(midlight);border-radius:10px;}");

    // The top line of the Feed: who posted, and the buttons that act on the address.
    icon_ = new QLabel(this);
    icon_->setObjectName("feedTopIcon");
    icon_->setFixedSize(kIdenticon, kIdenticon);
    name_ = new QLabel(this);
    name_->setObjectName("feedTopName");
    name_->setTextFormat(Qt::RichText);
    address_ = new EllipsisLabel(this);
    address_->setObjectName("feedTopAddress");
    address_->setFont(addressFont());
    address_->setStyleSheet("color:palette(mid);font-size:11px;");
    topCopy_ = actionButton("feedTopCopy", "copy", FeedView::tr("Copy address"), dark_);
    topAsk_ = actionButton("feedTopAsk", "question", ChatsPane::askNicknameTip(false), dark_);
    for (auto b : {topCopy_, topAsk_}) {
        b->setParent(this);
        b->setProperty("addressAction", true); // drawn as the window's address buttons
        b->setFixedSize(kSmallButton, kSmallButton);
        b->setIconSize(QSize(14, 14));
    }
    topAsk_->setAccessibleName(topAsk_->toolTip());
    for (auto w : {static_cast<QWidget *>(icon_), static_cast<QWidget *>(name_),
                   static_cast<QWidget *>(address_), static_cast<QWidget *>(topCopy_),
                   static_cast<QWidget *>(topAsk_)})
        w->hide();
    connect(topCopy_, &QToolButton::clicked, this,
            [this] { emit copyAddressRequested(sender_.address); });
    connect(topAsk_, &QToolButton::clicked, this, [this] { emit askRequested(sender_.address); });

    title_ = new QLabel(this);
    title_->setObjectName("feedSubject");
    title_->setTextFormat(Qt::PlainText);
    title_->setWordWrap(true);
    title_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    title_->setStyleSheet("font-size:15px;font-weight:600;");
    // Unread: a dot beside the time, as feeds mark new posts.
    dot_ = new QLabel(this);
    dot_->setObjectName("feedUnreadDot");
    dot_->setFixedSize(kDot, kDot);
    dot_->setToolTip(FeedView::tr("Unread"));
    dot_->setStyleSheet("background:palette(highlight);border-radius:4px;");
    time_ = new QLabel(this);
    time_->setObjectName("feedTime");
    time_->setStyleSheet("color:palette(mid);font-size:12px;");

    body_ = new FeedBody(this);
    body_->setObjectName("feedBody");
    connect(body_, &QTextBrowser::anchorClicked, this, [this](const QUrl &url) {
        if (url.scheme() == "https" &&
            QMessageBox::question(this, FeedView::tr("Open link"),
                                  FeedView::tr("Open this link in your browser?\n%1")
                                      .arg(url.toDisplayString())) == QMessageBox::Yes)
            QDesktopServices::openUrl(url);
    });
    // The text changed by itself: the card is as tall as the new text needs.
    connect(body_, &FeedBody::contentResized, this, [this] {
        if (!fitting_ && width_ > 0)
            relayout();
    });

    actions_ = new QWidget(this);
    actions_->setObjectName("feedActions");
    styleActionGroup(actions_, dark_);
    grid_ = new QGridLayout(actions_);
    grid_->setContentsMargins(0, 0, 0, 0);
    grid_->setSpacing(0);
    auto reply = actionButton("feedReply", "reply", FeedView::tr("Reply privately"), dark_);
    connect(reply, &QToolButton::clicked, this, [this] { emit replyRequested(letter_); });
    auto forward = actionButton("feedForward", "forward", FeedView::tr("Forward"), dark_);
    connect(forward, &QToolButton::clicked, this, [this] { emit forwardRequested(letter_); });
    auto copy = actionButton("feedCopy", "copy", FeedView::tr("Copy text"), dark_);
    connect(copy, &QToolButton::clicked, this, [this] {
        const auto subject = letter_["subject"].toString(), text = letter_["body"].toString();
        QApplication::clipboard()->setText(subject.trimmed().isEmpty() ? text
                                                                       : subject + "\n\n" + text);
    });
    auto open = actionButton("feedOpen", "openWindow", FeedView::tr("Open in new window"), dark_);
    connect(open, &QToolButton::clicked, this, [this] { emit openRequested(letter_); });
    auto archive = actionButton("feedArchive", "archive", FeedView::tr("Archive"), dark_);
    auto trash = actionButton("feedTrash", "delete", FeedView::tr("Trash"), dark_);
    for (auto [button, folder] : {std::pair{archive, QString("Archive")}, {trash, QString("Trash")}})
        connect(button, &QToolButton::clicked, this,
                [this, folder] { emit moveRequested(hash_, folder); });
    buttons_ = {reply, forward, copy, open, archive, trash};
    for (auto b : buttons_)
        b->setParent(actions_);
    arrange(1);
}

void FeedCard::arrange(int columns) {
    // The buttons fill columns top to bottom, as many rows as fit beside the text, so a short
    // post's card is no taller than its text.
    const int rows = int(buttons_.size()) / columns;
    for (int i = 0; i < buttons_.size(); ++i) {
        auto b = buttons_[i];
        const int row = i % rows, column = i / rows;
        grid_->removeWidget(b);
        grid_->addWidget(b, row, column);
        placeInActionGroup(b, row, column, rows, columns);
    }
    columns_ = columns;
}

void FeedCard::setDark(bool dark) {
    if (dark == dark_)
        return;
    dark_ = dark;
    const auto color = iconColor(dark_);
    const char *icons[] = {"reply", "forward", "copy", "openWindow", "archive", "delete"};
    for (int i = 0; i < buttons_.size(); ++i)
        buttons_[i]->setIcon(materialIcon(icons[i], color));
    topCopy_->setIcon(materialIcon("copy", color));
    topAsk_->setIcon(materialIcon("question", color));
    styleActionGroup(actions_, dark_);
}

void FeedCard::setUnread(bool unread) {
    unread_ = unread;
    setProperty("unread", unread);
    dot_->setVisible(unread);
}

void FeedCard::updateTime(const QDateTime &now) {
    const int before = time_->sizeHint().width();
    time_->setText(relativeTime(storedAt_, now));
    // A time that got longer takes room from the subject, which may wrap one line more.
    if (width_ > 0 && time_->sizeHint().width() != before)
        relayout();
}

void FeedCard::applySender(const Sender &top) {
    const bool newAddress = top.address != sender_.address;
    sender_ = top;
    name_->setText(top.name.html());
    name_->setToolTip(top.name.bot);
    address_->setText(top.address);
    address_->setToolTip(top.address);
    if (newAddress || icon_->pixmap().isNull())
        icon_->setPixmap(identiconPixmap(top.address, kIdenticon));
    topAsk_->setEnabled(!top.asking);
    const auto tip = ChatsPane::askNicknameTip(top.asking);
    topAsk_->setToolTip(tip);
    topAsk_->setAccessibleName(tip);
}

void FeedCard::setSender(const Sender &top) {
    const bool had = hasTop_;
    hasTop_ = true;
    applySender(top);
    if (width_ <= 0)
        return;
    if (!had)
        relayout(); // the card had no top line: it is a row taller
    else
        placeByline();
}

void FeedCard::bind(const QVariantMap &letter, const Sender *top, bool dark) {
    fitting_ = true; // what changes here is not news to the card
    letter_ = letter;
    hash_ = letter["hash"].toString();
    storedAt_ = QDateTime::fromSecsSinceEpoch(letter["storedAt"].toLongLong());
    setProperty("hash", hash_);
    setProperty("storedAt", storedAt_);
    setDark(dark);
    const auto subject = letter["subject"].toString(), text = letter["body"].toString();
    title_->setText(subject);
    time_->setText(relativeTime(storedAt_, QDateTime::currentDateTime()));
    time_->setToolTip(letter["received"].toString());
    setUnread(letter["unread"].toBool());
    // A feed reads in proportional type: plain posts as the reader's Text view (same lines, quotes
    // as bars); Markdown and hex as detected.
    const auto mode = detectBodyView(subject, text);
    renderBody(body_, text, mode == BodyView::Plain ? BodyView::Text : mode);
    hasTop_ = top != nullptr;
    if (top)
        applySender(*top);
    fitting_ = false;
}

// The top line: the identicon, the name, the address and the buttons that act on it. The time and
// the dot are placed by fitTo(), at the right end of this line; what is left between is shared.
void FeedCard::placeByline() {
    const int y = bylineY_;
    const bool named = !sender_.name.empty() && !name_->text().isEmpty();
    const bool ask = sender_.askable;
    const int limit = dot_->x() - kSpacing; // the room ends before the dot
    int x = innerLeft_ + kIdenticon + kSpacing;
    const int buttons = kSmallButton + (ask ? kBetweenButtons + kSmallButton : 0);
    const int room = std::max(0, limit - x - (buttons + kAfterAddress));
    const int gap = named ? kSpacing : 0;
    const int nameNatural = named ? name_->sizeHint().width() : 0;
    const int addressNatural = address_->sizeHint().width();
    int nameWidth = std::min(nameNatural, room);
    int addressWidth = std::min(addressNatural, std::max(0, room - nameWidth - gap));
    // The address is what the line is for: the name gives way to it, down to what it needs.
    const int least = std::min(addressNatural, kLeastAddress);
    if (addressWidth < least) {
        addressWidth = std::min(least, room);
        nameWidth = std::max(0, room - gap - addressWidth);
    }
    const auto centred = [&](int height) { return y + (kBylineHeight - height) / 2; };
    icon_->move(innerLeft_, centred(kIdenticon));
    icon_->show();
    name_->setVisible(named && nameWidth > 0);
    if (named && nameWidth > 0) {
        const int h = name_->sizeHint().height();
        name_->setGeometry(x, centred(h), nameWidth, h);
        x += nameWidth + gap;
    }
    const int h = address_->sizeHint().height();
    address_->setGeometry(x, centred(h), addressWidth, h);
    address_->show();
    x += addressWidth + kAfterAddress;
    topCopy_->move(x, centred(kSmallButton));
    topCopy_->show();
    x += kSmallButton + kBetweenButtons;
    topAsk_->move(x, centred(kSmallButton));
    topAsk_->setVisible(ask);
}

int FeedCard::fitTo(int width) {
    ensurePolished();
    fitting_ = true;
    width_ = width;
    const int frame = frameWidth();
    innerLeft_ = frame + kMarginLeft;
    innerWidth_ = std::max(1, width - 2 * frame - kMarginLeft - kMarginRight);
    const int right = innerLeft_ + innerWidth_;
    const bool hasSubject = !title_->text().trimmed().isEmpty();
    // The time is the one thing that sits at the right of the first row, and the dot before it.
    const auto timeSize = time_->sizeHint();
    const int timeX = right - timeSize.width(), dotX = timeX - kSpacing - kDot;
    int y = frame + kMarginTop;

    if (hasTop_) {
        bylineY_ = y;
        time_->setGeometry(timeX, y + (kBylineHeight - timeSize.height()) / 2, timeSize.width(),
                           timeSize.height());
        dot_->move(dotX, y + (kBylineHeight - kDot) / 2);
        placeByline();
        y += kBylineHeight + kSpacing;
        if (hasSubject) {
            const int h = title_->heightForWidth(innerWidth_);
            title_->setGeometry(innerLeft_, y, innerWidth_, h);
            y += h + kSpacing;
        }
    } else {
        for (auto w : {static_cast<QWidget *>(icon_), static_cast<QWidget *>(name_),
                       static_cast<QWidget *>(address_), static_cast<QWidget *>(topCopy_),
                       static_cast<QWidget *>(topAsk_)})
            w->hide();
        // [subject][dot][time], the dot's room kept whether it shows or not: a post turning read
        // must not let the subject wrap another way.
        int rowHeight = std::max(timeSize.height(), kDot);
        if (hasSubject) {
            const int subjectWidth = std::max(1, dotX - kSpacing - innerLeft_);
            const int h = title_->heightForWidth(subjectWidth);
            title_->setGeometry(innerLeft_, y, subjectWidth, h);
            rowHeight = std::max(rowHeight, h);
        }
        time_->setGeometry(timeX, y, timeSize.width(), timeSize.height());
        dot_->move(dotX, y);
        y += rowHeight + kSpacing;
    }
    title_->setVisible(hasSubject);

    // The text, and the buttons beside it in as many columns as the text is tall enough for: the
    // columns are decided at the width one column of buttons leaves, so the same post at the same
    // width always comes out the same.
    if (!oneColumnWidth_) {
        if (columns_ != 1)
            arrange(1);
        oneColumnWidth_ = actions_->sizeHint().width();
    }
    const int rowHeight = std::max(1, buttons_.first()->sizeHint().height());
    const int oneColumnBody = std::max(1, innerWidth_ - oneColumnWidth_ - kSpacing);
    const int oneColumnHeight = body_->heightFor(oneColumnBody);
    const int rows = std::clamp(oneColumnHeight / rowHeight, 1, int(buttons_.size()));
    const int columns = (int(buttons_.size()) + rows - 1) / rows; // 1, 2, 3 or 6: full grids
    if (columns != columns_)
        arrange(columns);
    const auto group = actions_->sizeHint();
    const int bodyWidth = std::max(1, innerWidth_ - group.width() - kSpacing);
    const int bodyHeight = columns == 1 ? oneColumnHeight : body_->heightFor(bodyWidth);
    // Both at the top: the text's height is its own, and a short post would otherwise be centred
    // in the height the buttons give the row.
    body_->setGeometry(innerLeft_, y, bodyWidth, bodyHeight);
    actions_->setGeometry(innerLeft_ + bodyWidth + kSpacing, y, group.width(), group.height());
    grid_->setGeometry(QRect(QPoint(0, 0), group));
    y += std::max(bodyHeight, group.height());

    const int height = y + kMarginBottom + frame;
    resize(width, height);
    fitting_ = false;
    return height;
}

void FeedCard::relayout() {
    const int before = height();
    fitTo(width_);
    if (height() != before)
        emit heightChanged(height());
}
} // namespace bm
