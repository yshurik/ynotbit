#include "feed_card.h"
#include "chats_pane.h"
#include "ellipsis_label.h"
#include "feed_view.h"
#include "post_box.h"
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
constexpr int kBeforeMore = 4;     // between a cut post and its "Show more"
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
    // A cut post does not scroll in its box, as a key or a drag that selects would make it: the
    // rest of the post is behind the card's button.
    connect(verticalScrollBar(), &QScrollBar::valueChanged, this, [this](int value) {
        if (value != 0)
            verticalScrollBar()->setValue(0);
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
    under_ = 2 * frameWidth() + (bar ? horizontalScrollBar()->sizeHint().height() : 0);
    return int(std::ceil(size.height())) + under_;
}

FeedBody::Cut FeedBody::cutAt(int least, int count) const {
    const auto doc = document();
    const auto layout = doc->documentLayout();
    Cut cut;
    bool found = false;
    for (auto block = doc->begin(); block.isValid() && cut.hidden < count; block = block.next()) {
        // The block's own box: where it is in the document, whatever frame or table cell holds it.
        const auto box = layout->blockBoundingRect(block);
        if (!found && box.bottom() < least)
            continue;
        const auto lines = block.layout();
        for (int i = 0; i < lines->lineCount() && cut.hidden < count; ++i) {
            const auto line = lines->lineAt(i);
            const double end = box.top() + line.y() + line.height();
            if (found)
                ++cut.hidden;
            else if (end >= least) {
                found = true;
                cut.height = int(std::ceil(end)) + under_;
            }
        }
    }
    if (!found)
        cut.height = int(std::ceil(doc->size().height())) + under_;
    return cut;
}

FeedCard::FeedCard(QWidget *parent) : QFrame(parent) {
    setObjectName("feedCard");
    setStyleSheet("QFrame#feedCard{border:1px solid palette(midlight);border-radius:10px;}");

    // The top line of the Feed: who posted, and the buttons that act on the address: copy it, write
    // to it, ask a nickbot who it is.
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
    topMessage_ = actionButton("feedTopMessage", "compose", FeedView::tr("Write a letter"), dark_);
    topAsk_ = actionButton("feedTopAsk", "question", ChatsPane::askNicknameTip(false), dark_);
    for (auto b : {topCopy_, topMessage_, topAsk_}) {
        b->setParent(this);
        b->setProperty("addressAction", true); // drawn as the window's address buttons
        b->setFixedSize(kSmallButton, kSmallButton);
        b->setIconSize(QSize(14, 14));
    }
    topMessage_->setAccessibleName(topMessage_->toolTip());
    topAsk_->setAccessibleName(topAsk_->toolTip());
    for (auto w : {static_cast<QWidget *>(icon_), static_cast<QWidget *>(name_),
                   static_cast<QWidget *>(address_), static_cast<QWidget *>(topCopy_),
                   static_cast<QWidget *>(topMessage_), static_cast<QWidget *>(topAsk_)})
        w->hide();
    connect(topCopy_, &QToolButton::clicked, this,
            [this] { emit copyAddressRequested(sender_.address); });
    connect(topMessage_, &QToolButton::clicked, this,
            [this] { emit messageRequested(sender_.address); });
    connect(topAsk_, &QToolButton::clicked, this, [this] { emit askRequested(sender_.address); });

    // The star ends the first row, whoever posted: it keeps the post. The card only asks (the feed
    // keeps the stars, and tells the card what its post is).
    star_ = actionButton("feedStar", "star", FeedView::tr("Star"), dark_);
    star_->setParent(this);
    star_->setProperty("addressAction", true); // drawn as the buttons beside the address
    star_->setFixedSize(kSmallButton, kSmallButton);
    star_->setIconSize(QSize(14, 14));
    star_->setAccessibleName(star_->toolTip());
    connect(star_, &QToolButton::clicked, this, [this] { emit starRequested(hash_, !starred_); });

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

    // A long post is cut after its first lines: this asks for the rest, or for the cut again.
    more_ = new QToolButton(this);
    more_->setObjectName("feedMore");
    more_->setToolButtonStyle(Qt::ToolButtonTextOnly);
    more_->setCursor(Qt::PointingHandCursor);
    more_->setStyleSheet(
        "QToolButton{border:0;padding:0;background:transparent;color:palette(link);"
        "font-size:13px;font-weight:600;}"
        "QToolButton:hover{text-decoration:underline;}");
    more_->hide();
    connect(more_, &QToolButton::clicked, this,
            [this] { emit expandRequested(hash_, !expanded_); });

    actions_ = new QWidget(this);
    actions_->setObjectName("feedActions");
    styleActionGroup(actions_, dark_);
    grid_ = new QGridLayout(actions_);
    grid_->setContentsMargins(0, 0, 0, 0);
    grid_->setSpacing(0);
    // What is done to the post itself; writing to its sender is up on the top line.
    auto copy = actionButton("feedCopy", "copy", FeedView::tr("Copy text"), dark_);
    connect(copy, &QToolButton::clicked, this, [this] {
        const auto subject = letter_["subject"].toString(), text = letter_["body"].toString();
        QApplication::clipboard()->setText(subject.trimmed().isEmpty() ? text
                                                                       : subject + "\n\n" + text);
    });
    auto open = actionButton("feedOpen", "openWindow", FeedView::tr("Open in new window"), dark_);
    connect(open, &QToolButton::clicked, this, [this] { emit openRequested(letter_); });
    auto archive = actionButton("feedArchive", "archive", FeedView::tr("Archive"), dark_);
    archive_ = archive;
    auto trash = actionButton("feedTrash", "delete", FeedView::tr("Trash"), dark_);
    for (auto [button, folder] : {std::pair{archive, QString("Archive")}, {trash, QString("Trash")}})
        connect(button, &QToolButton::clicked, this,
                [this, folder] { emit moveRequested(hash_, folder); });
    buttons_ = {copy, open, archive, trash};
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
    const char *icons[] = {"copy", "openWindow", "archive", "delete"};
    for (int i = 0; i < buttons_.size(); ++i)
        buttons_[i]->setIcon(materialIcon(icons[i], color));
    topCopy_->setIcon(materialIcon("copy", color));
    topMessage_->setIcon(materialIcon("compose", color));
    topAsk_->setIcon(materialIcon("question", color));
    applyStar();
    styleActionGroup(actions_, dark_);
}

// The star's icon, tip and name for what the post is now: the outline to keep it, the filled star
// in the window's accent when it is kept.
void FeedCard::applyStar() {
    star_->setIcon(starred_ ? materialIcon("starFilled", accentColor(dark_))
                            : materialIcon("star", iconColor(dark_)));
    const auto tip = starred_ ? FeedView::tr("Unstar") : FeedView::tr("Star");
    star_->setToolTip(tip);
    star_->setAccessibleName(tip);
}

void FeedCard::setStarred(bool starred) {
    starred_ = starred;
    applyStar();
}

// A post in the Archive cannot be archived again: its button is off, and its tip says why.
void FeedCard::setArchived(bool archived) {
    archived_ = archived;
    archive_->setEnabled(!archived);
    const auto tip = archived ? FeedView::tr("Already archived") : FeedView::tr("Archive");
    archive_->setToolTip(tip);
    archive_->setAccessibleName(tip);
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

void FeedCard::setExpanded(bool expanded) {
    if (expanded == expanded_)
        return;
    expanded_ = expanded;
    if (width_ > 0 && !fitting_)
        relayout(); // the card is a different height: the feed hears of it
}

bool FeedCard::titleRepeatsText(const QString &subject, const QString &body) {
    auto title = subject.simplified();
    bool cut = false; // a subject cut off ends in an ellipsis: the text goes on from there
    if (title.endsWith(QChar(0x2026))) {
        title.chop(1);
        cut = true;
    } else if (title.endsWith("...")) {
        title.chop(3);
        cut = true;
    }
    title = title.trimmed();
    if (title.isEmpty())
        return false;
    const auto line = PostBox::firstLine(body);
    if (!line.startsWith(title))
        return false;
    // Only the start of a word is not the title ("Re" is not "Report").
    return cut || line.size() == title.size() || !line.at(title.size()).isLetterOrNumber();
}

void FeedCard::bind(const QVariantMap &letter, const Sender *top, bool dark, bool expanded) {
    fitting_ = true; // what changes here is not news to the card
    expanded_ = expanded;
    letter_ = letter;
    hash_ = letter["hash"].toString();
    storedAt_ = QDateTime::fromSecsSinceEpoch(letter["storedAt"].toLongLong());
    setProperty("hash", hash_);
    setProperty("storedAt", storedAt_);
    setDark(dark);
    const auto subject = letter["subject"].toString(), text = letter["body"].toString();
    title_->setText(titleRepeatsText(subject, text) ? QString() : subject);
    time_->setText(relativeTime(storedAt_, QDateTime::currentDateTime()));
    time_->setToolTip(letter["received"].toString());
    setUnread(letter["unread"].toBool());
    setStarred(letter["starred"].toBool());
    setArchived(letter["folder"].toString() == "Archive");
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
    const int buttons =
        2 * kSmallButton + kBetweenButtons + (ask ? kBetweenButtons + kSmallButton : 0);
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
    topMessage_->move(x, centred(kSmallButton));
    topMessage_->show();
    x += kSmallButton + kBetweenButtons;
    // The query last: it comes and goes, and what is always there stays where it is.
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
    // The first row ends with the star, the time is before it and the dot before the time.
    const auto timeSize = time_->sizeHint();
    const int starX = right - kSmallButton;
    const int timeX = starX - kBetweenButtons - timeSize.width(), dotX = timeX - kSpacing - kDot;
    int y = frame + kMarginTop;

    if (hasTop_) {
        bylineY_ = y;
        time_->setGeometry(timeX, y + (kBylineHeight - timeSize.height()) / 2, timeSize.width(),
                           timeSize.height());
        dot_->move(dotX, y + (kBylineHeight - kDot) / 2);
        star_->move(starX, y + (kBylineHeight - kSmallButton) / 2);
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
                       static_cast<QWidget *>(topMessage_), static_cast<QWidget *>(topAsk_)})
            w->hide();
        // [subject][dot][time][star], the dot's room kept whether it shows or not: a post turning
        // read must not let the subject wrap another way.
        int rowHeight = std::max({timeSize.height(), kDot, kSmallButton});
        if (hasSubject) {
            const int subjectWidth = std::max(1, dotX - kSpacing - innerLeft_);
            const int h = title_->heightForWidth(subjectWidth);
            title_->setGeometry(innerLeft_, y, subjectWidth, h);
            rowHeight = std::max(rowHeight, h);
        }
        // Level with the subject's first line; with no subject, in the middle of the star's row.
        const int timeY = hasSubject ? y : y + (rowHeight - timeSize.height()) / 2,
                  dotY = hasSubject ? y : y + (rowHeight - kDot) / 2;
        time_->setGeometry(timeX, timeY, timeSize.width(), timeSize.height());
        dot_->move(dotX, dotY);
        star_->move(starX, y);
        y += rowHeight + kSpacing;
    }
    title_->setVisible(hasSubject);
    star_->show();

    // The text, and the buttons beside it in as many columns as the text is tall enough for: the
    // columns are decided at the width one column of buttons leaves, so the same post at the same
    // width always comes out the same.
    if (!oneColumnWidth_) {
        if (columns_ != 1)
            arrange(1);
        oneColumnWidth_ = actions_->sizeHint().width();
        oneColumnHeight_ = actions_->sizeHint().height();
    }
    const int rowHeight = std::max(1, buttons_.first()->sizeHint().height());
    const int oneColumnBody = std::max(1, innerWidth_ - oneColumnWidth_ - kSpacing);
    const int wholeHeight = body_->heightFor(oneColumnBody);
    // A long post shows its first lines, as many as one column of the buttons is tall, and a
    // button for the rest. Not a post that would lose only a line or two: that button would cost
    // more than it saves. The buttons are in one column beside a cut post, as beside a tall one.
    const auto cut = body_->cutAt(oneColumnHeight_, kHiddenLines);
    collapsible_ = cut.hidden >= kHiddenLines;
    const int oneColumnText = collapsible_ && !expanded_ ? cut.height : wholeHeight;
    const int rows = collapsible_ ? int(buttons_.size())
                                  : std::clamp(oneColumnText / rowHeight, 1, int(buttons_.size()));
    const int columns = (int(buttons_.size()) + rows - 1) / rows; // 1, 2 or 4: full grids
    if (columns != columns_)
        arrange(columns);
    const auto group = actions_->sizeHint();
    const int bodyWidth = std::max(1, innerWidth_ - group.width() - kSpacing);
    const int bodyHeight = columns == 1 ? oneColumnText : body_->heightFor(bodyWidth);
    // Both at the top: the text's height is its own, and a short post would otherwise be centred
    // in the height the buttons give the row.
    body_->setGeometry(innerLeft_, y, bodyWidth, bodyHeight);
    actions_->setGeometry(innerLeft_ + bodyWidth + kSpacing, y, group.width(), group.height());
    grid_->setGeometry(QRect(QPoint(0, 0), group));
    y += std::max(bodyHeight, group.height());
    if (collapsible_) {
        more_->setText(expanded_ ? FeedView::tr("Show less") : FeedView::tr("Show more"));
        const auto size = more_->sizeHint();
        y += kBeforeMore;
        more_->setGeometry(innerLeft_, y, size.width(), size.height());
        y += size.height();
    }
    more_->setVisible(collapsible_);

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
