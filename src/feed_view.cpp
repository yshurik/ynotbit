#include "feed_view.h"
#include "chats_pane.h"
#include "feed_card.h"
#include "letter_render.h"
#include "nick_client.h"
#include "post_box.h"
#include "session.h"
#include <QtWidgets>
#include <algorithm>

namespace bm {
namespace {
constexpr int kGap = 12;        // between two cards
constexpr int kBottom = 16;     // under the last card
constexpr int kRight = 8;       // between the cards and the scroll bar
constexpr int kSpareLimit = 24; // cards kept for later; more are deleted
constexpr int kLoadAhead = 15;  // the next page is read when the cards come this close to the end
constexpr int kOverlap =
    8; // rows of what is read that the next page reads again, to find the rows that left
constexpr int kPasses = 4; // times a call lays rows out again, as long as that moves anything
constexpr int kRounds = 8;

// The top line of a post in the Feed. `row` is the post as the letter list shows it, which names
// the sender by what the user calls it and what it calls itself.
FeedCard::Sender senderOf(const QString &address, const QVariantMap &row, bool askable,
                          bool asking) {
    return {address,
            ShownName{row.value("fromName").toString(),
                      row.value("fromNick").toString(),
                      row.value("fromNickColor", -1).toInt(),
                      {}},
            askable, asking};
}
} // namespace

QToolButton *actionButton(const QString &name, const QString &icon, const QString &tip, bool dark) {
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
    // The window's own border and hover colours (DesktopWindow::updateTheme), those of the buttons
    // on the left, so that a group looks like them and not like a control of its own.
    const QString border = dark ? "#354553" : "#dbe3e8", hover = dark ? "#1b2530" : "#ffffff";
    // Qt restyles a widget whose style sheet changes only once the widget is polished: before that
    // it goes on with the sheet it parsed for the old one, which the group's buttons have asked
    // for already (placeInActionGroup polishes them). A card is styled when it is made and told
    // its theme with its first post, before it is drawn once, and would stay in the wrong one.
    group->ensurePolished();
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
    headerBar_ = new QWidget;
    headerBar_->setObjectName("feedHeaderBar");
    auto header = new QHBoxLayout(headerBar_);
    header->setContentsMargins(0, 0, 0, 0);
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
    // A letter to the sender: the posts of one sender have no top line of their own, and this is
    // where the one on a post in the Feed has its message button.
    headerMessage_ = actionButton("feedHeaderMessage", "compose", tr("Write a letter"), dark_);
    headerMessage_->setProperty("addressAction", true);
    headerMessage_->setFixedSize(22, 22);
    headerMessage_->setIconSize(QSize(14, 14));
    headerMessage_->setAccessibleName(headerMessage_->toolTip());
    connect(headerMessage_, &QToolButton::clicked, this,
            [this] { emit messageRequested(address_); });
    header->addWidget(headerMessage_, 0, Qt::AlignTop);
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
    outer->addWidget(headerBar_);

    scroll_ = new QScrollArea;
    scroll_->setObjectName("feedScroll");
    scroll_->setFrameShape(QFrame::NoFrame);
    scroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    // Not resizable: the holder is as wide as the viewport and as tall as all the rows put
    // together, and the view sets both, so the scroll bar is right for rows that have no card.
    scroll_->setWidgetResizable(false);
    cardsHolder_ = new QWidget;
    empty_ = new QLabel(cardsHolder_);
    empty_->setObjectName("feedEmpty");
    empty_->setWordWrap(true);
    empty_->setAlignment(Qt::AlignCenter);
    empty_->setStyleSheet("color:palette(mid);padding:40px;");
    empty_->hide();
    // The head of the Feed's list: the box to write a post. It is shown for the Feed only.
    postBox_ = new PostBox(session_, cardsHolder_);
    postBox_->hide();
    connect(postBox_, &PostBox::heightChanged, this, &FeedView::headResized);
    connect(postBox_, &PostBox::composerRequested, this, &FeedView::composerRequested);
    connect(postBox_, &PostBox::publishBuiltinMiniAppRequested, this,
            &FeedView::publishBuiltinMiniAppRequested);
    connect(postBox_, &PostBox::publishMiniAppFileRequested, this,
            &FeedView::publishMiniAppFileRequested);
    connect(postBox_, &PostBox::openMiniAppFolderRequested, this,
            &FeedView::openMiniAppFolderRequested);
    // The reader opened the box: all of it in sight, from its top.
    connect(postBox_, &PostBox::opened, this,
            [this] { scroll_->verticalScrollBar()->setValue(0); });
    // The reader writes: the caret in sight (the box is at the holder's top left).
    connect(postBox_, &PostBox::caretMoved, this, [this](QRect caret) {
        scroll_->ensureVisible(caret.center().x(), caret.center().y(), 0, caret.height() / 2 + 8);
    });
    scroll_->setWidget(cardsHolder_);
    outer->addWidget(scroll_, 1);
    scroll_->viewport()->installEventFilter(this);
    // The cards follow the scroll bar, whatever moves it (wheel, keys, thumb): the rows that come
    // near are given cards, and the cards of the rows that left go back to the pool.
    connect(scroll_->verticalScrollBar(), &QScrollBar::valueChanged, this, [this] {
        postBox_->hideToolbar(); // where it floats is not over the selection any more
        placeCards();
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
    headerMessage_->setIcon(materialIcon("compose", iconColor(dark_)));
    headerAsk_->setIcon(materialIcon("question", iconColor(dark_)));
    postBox_->setDark(dark_);
    for (auto card : std::as_const(shown_)) // the cards' icons follow the theme
        card->setDark(dark_);
    for (auto card : std::as_const(spare_))
        card->setDark(dark_);
}
void FeedView::setDeveloperMode(bool on) {
    postBox_->setDeveloperMode(on);
}
void FeedView::updateHeader() {
    const bool any = !address_.isEmpty();
    headerBar_->setVisible(any && !showsSenders()); // the Feed and Starred are no one's: no header
    headerIcon_->setVisible(any);
    headerName_->setVisible(any);
    headerAddress_->setVisible(any);
    headerCopy_->setVisible(any);
    headerMessage_->setVisible(any);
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
FeedView::Ask FeedView::askOf(const QString &address, QHash<QString, Ask> &seen) const {
    const auto found = seen.constFind(address);
    if (found != seen.cend())
        return *found;
    Ask ask;
    ask.askable = canAsk(address);
    ask.asking = ask.askable && session_.nicks().asking(address);
    seen.insert(address, ask);
    return ask;
}
void FeedView::askAbout(const QString &address) {
    if (canAsk(address) && !session_.nicks().asking(address))
        session_.askNickname(address);
    updateAskStates(address);
}
void FeedView::updateAskStates(const QString &only) {
    if (!showsSenders())
        return;
    QHash<QString, Ask> seen;
    const auto cards = shown_.values(); // a copy: setting a top line could in time move the others
    for (auto card : cards) {
        auto top = card->sender();
        if (!only.isEmpty() && top.address != only)
            continue;
        const auto ask = askOf(top.address, seen);
        if (ask.askable == top.askable && ask.asking == top.asking)
            continue; // this runs on the reading timer: touch nothing needlessly
        top.askable = ask.askable;
        top.asking = ask.asking;
        card->setSender(top);
    }
}

bool FeedView::belongs(const QVariantMap &post) const {
    if (address_ == kStarred)
        return post.value("starred").toBool() && post.value("folder").toString() != "Trash";
    return post.value("folder").toString() == "Broadcasts";
}
QVariantList FeedView::page(int offset, int limit) const {
    if (address_ == kStarred)
        return session_.starredPage(offset, limit);
    // One sender's posts, or everyone's for the Feed.
    return session_.messagePage("Broadcasts", {}, offset, limit,
                                showsSenders() ? QString() : address_);
}
// The post as a card shows it, or nothing: it left the mailbox since its row was read.
QVariantMap FeedView::letterOf(const QString &hash) const {
    try {
        return session_.message(hash);
    } catch (const std::exception &) {
        return {};
    }
}
QStringList FeedView::shownHashes() const {
    QList<int> rows = shown_.keys();
    std::sort(rows.begin(), rows.end());
    QStringList hashes;
    for (int row : rows)
        hashes << hashes_[row];
    return hashes;
}
FeedCard *FeedView::card(const QString &hash) const {
    for (auto card : std::as_const(shown_))
        if (card->hash() == hash)
            return card;
    return nullptr;
}
int FeedView::cardCount() const {
    return int(shown_.size() + spare_.size());
}
int FeedView::rowOf(const FeedCard *card) const {
    for (auto it = shown_.cbegin(); it != shown_.cend(); ++it)
        if (it.value() == card)
            return it.key();
    return -1;
}

void FeedView::setSource(const QString &address, const QString &label) {
    address_ = address;
    label_ = label;
    // Start over: the cards go back to the pool, and the rows are forgotten.
    for (auto card : std::as_const(shown_))
        releaseCard(card);
    shown_.clear();
    hashes_.clear();
    known_.clear();
    heights_.clear();
    seenSince_.clear();
    widthDirty_ = false;
    pendingAnchor_ = {};
    hasMore_ = !address_.isEmpty();
    updateHeader();
    postBox_->setVisible(boxed());
    if (boxed())
        postBox_->refresh(); // the identities may have changed while another source was open
    if (address_ == kAll)
        empty_->setText(tr("No posts yet. Broadcasts stay on the network for up to 28 days."));
    else if (address_ == kStarred)
        empty_->setText(tr("Nothing starred yet. Star a post to keep it here."));
    else
        empty_->setText(
            tr("No posts from %1 yet. Broadcasts stay on the network for up to 28 days.")
                .arg(label_.isEmpty() ? address_ : label_));
    updateHolder();
    scroll_->verticalScrollBar()->setValue(0);
    loadMore();
    updateHolder(); // shows the empty note when there is nothing
    placeCards();
}
void FeedView::loadMore() {
    if (address_.isEmpty() || !hasMore_)
        return;
    // The page starts a few rows early: posts that left since (archived elsewhere) would shift
    // the rows after them up, and a page that began where the list ends would miss that many.
    const auto rows = page(std::max(0, int(hashes_.size()) - kOverlap), kPageSize);
    hasMore_ = rows.size() == kPageSize;
    QStringList added;
    for (const auto &row : rows) {
        const auto hash = row.toMap()["hash"].toString();
        if (known_.contains(hash))
            continue;
        known_.insert(hash);
        added << hash;
    }
    hashes_ += added;
    heights_.append(int(added.size()));
}

// Where the reader is: the row at the top of the screen, and how far into it the screen starts; no
// row when the screen starts at the top of the list or in the box above the first row.
FeedView::Anchor FeedView::anchorNow() const {
    if (heights_.empty())
        return {};
    const int value = scroll_->verticalScrollBar()->value();
    // At the top, or with the top of the screen in the box on top of the list: the screen is
    // where it is whatever the rows below do, and no row is the one being read.
    if (value <= 0 || value < heights_.head())
        return {};
    const int row = heights_.indexAt(value);
    return {row, value - heights_.top(row)};
}
// Scrolls so the row that was at the top of the screen is again, as far into it as it was.
void FeedView::restoreAnchor(const Anchor &anchor) {
    updateHolder();
    if (anchor.row < 0 || heights_.empty())
        return;
    const int row = std::min(anchor.row, heights_.count() - 1);
    scroll_->verticalScrollBar()->setValue(heights_.top(row) + anchor.offset);
}
// The holder is as wide as the viewport and as tall as the rows are, estimates included.
void FeedView::updateHolder() {
    const auto viewport = scroll_->viewport();
    const int wide = std::max(1, viewport->width());
    // The box above the first row is part of the list, rows or none.
    const int rows = heights_.empty() ? heights_.head() : heights_.total() - kGap + kBottom;
    const QSize size(wide, std::max(viewport->height(), rows));
    if (cardsHolder_->size() != size)
        cardsHolder_->resize(size);
    const bool note = heights_.empty() && !address_.isEmpty() && !hasMore_;
    empty_->setVisible(note);
    if (note) {
        const int room = std::max(1, wide - kRight);
        empty_->setGeometry(0, heights_.head(), room, empty_->heightForWidth(room));
    }
}
// The box on top of the list, if this source has one, is as wide as a card and as tall as it needs
// for that, and the rows start under it. A change of its height moves every row: the reader whose
// screen starts below the box stays on the post being read, and one whose screen starts in the box
// stays where the screen is (anchorNow).
bool FeedView::fitHead() {
    int want = 0;
    if (boxed()) {
        if (width_ <= 0)
            return false; // not laid out yet: the first pass fits it
        postBox_->setRoom(scroll_->viewport()->height() - kGap);
        want = postBox_->fitTo(width_) + kGap;
    }
    if (want == heights_.head())
        return false;
    const auto anchor = anchorNow();
    heights_.setHead(want);
    restoreAnchor(anchor);
    return true;
}
void FeedView::headResized() {
    if (placing_) {
        headDirty_ = true; // the pass that is running fits it again
        return;
    }
    if (fitHead())
        placeCards();
}
// The cards are as wide as the viewport, less a margin. A change makes every height out of date.
bool FeedView::syncWidth() {
    const int width = std::max(1, scroll_->viewport()->width() - kRight);
    if (width == width_)
        return false;
    if (!widthDirty_ && !heights_.empty())
        pendingAnchor_ = anchorNow(); // by the heights the reader saw
    width_ = width;
    heights_.forgetMeasured();
    widthDirty_ = !shown_.isEmpty();
    return true;
}
void FeedView::refitShown() {
    widthDirty_ = false;
    for (auto it = shown_.cbegin(); it != shown_.cend(); ++it)
        heights_.setHeight(it.key(), it.value()->fitTo(width_) + kGap);
    placeShown();
    restoreAnchor(pendingAnchor_);
    pendingAnchor_ = {};
}

FeedCard *FeedView::takeCard() {
    if (!spare_.isEmpty())
        return spare_.takeLast();
    auto card = new FeedCard(cardsHolder_);
    card->hide();
    connect(card, &FeedCard::messageRequested, this, &FeedView::messageRequested);
    connect(card, &FeedCard::openRequested, this, &FeedView::openRequested);
    // By value: the card may be bound to another post before this returns.
    connect(card, &FeedCard::moveRequested, this,
            [this](QString hash, QString folder) { moveOut(hash, folder); });
    connect(card, &FeedCard::heightChanged, this, [this, card] { cardResized(card); });
    connect(card, &FeedCard::copyAddressRequested, this,
            [this](QString address) { session_.copyAddress(address); });
    connect(card, &FeedCard::askRequested, this, [this](QString address) { askAbout(address); });
    connect(card, &FeedCard::starRequested, this,
            [this](QString hash, bool starred) { star(hash, starred); });
    connect(card, &FeedCard::expandRequested, this,
            [this](QString hash, bool expanded) { setExpanded(hash, expanded); });
    connect(card, &FeedCard::openMiniAppRequested, this, &FeedView::openMiniAppRequested);
    connect(card, &FeedCard::miniAppEventRequested, this,
            [this](const QString &instId, const QVariantMap &event) {
                if (event.contains("values"))
                    savedMiniAppValues_[instId] = event.value("values").toMap();
                emit miniAppEventRequested(instId, event);
            });
    connect(card, &FeedCard::freeMiniAppSpaceRequested, this,
            &FeedView::freeFeedMiniAppSpaceRequested);
    connect(card, &FeedCard::setMiniAppRepublishRequested, this,
            &FeedView::setFeedMiniAppRepublishRequested);
    connect(card, &FeedCard::removeMiniAppRequested, this, &FeedView::removeFeedMiniAppRequested);
    return card;
}
void FeedView::releaseCard(FeedCard *card) {
    if (card->hasMiniApp() && !card->miniAppInstanceId().isEmpty())
        savedMiniAppValues_[card->miniAppInstanceId()] = card->miniAppValues();
    seenSince_.remove(card->hash());
    card->hide();
    spare_ << card;
    while (spare_.size() > kSpareLimit)
        spare_.takeFirst()->deleteLater();
}
void FeedView::bindCard(FeedCard *card, const QVariantMap &letter, const QVariantMap &row,
                        QHash<QString, Ask> &seen) {
    const QString hash = letter["hash"].toString();
    const bool open = expanded_.contains(hash);
    if (!showsSenders()) { // one sender's view: the header says whose the posts are
        card->bind(letter, nullptr, dark_, open);
    } else {
        const auto from = letter["from"].toString();
        const auto ask = askOf(from, seen);
        const auto top = senderOf(from, row, ask.askable, ask.asking);
        card->bind(letter, &top, dark_, open);
    }
    const auto miniApp = session_.miniAppBubbleData(hash);
    if (!miniApp.isEmpty()) {
        const QString instId = miniApp.value("instanceId").toString();
        card->bindMiniApp(
            miniApp,
            [this, instId](const QString &assetPath) {
                return session_.miniAppAsset(instId, assetPath);
            },
            savedMiniAppValues_.value(instId));
    }
}

// One pass over the rows near the screen (a screen above it and two below): the cards of the rows
// that left go back to the pool, the rows that came get a card, bound, laid out and measured. The
// measures replace the estimates, so rows below move: what was at the top of the screen stays
// there. A row whose post is gone is dropped. True when anything moved, so the window may be
// somewhere else now.
bool FeedView::realizeWindow() {
    if (heights_.empty())
        return false;
    const auto bar = scroll_->verticalScrollBar();
    const int viewH = scroll_->viewport()->height();
    const int value = bar->value();
    Anchor anchor = anchorNow();
    const int first = heights_.indexAt(std::max(0, value - viewH));
    int last = heights_.indexAt(value + 2 * viewH);
    for (auto it = shown_.begin(); it != shown_.end();) {
        if (it.key() < first || it.key() > last) {
            releaseCard(it.value());
            it = shown_.erase(it);
        } else {
            ++it;
        }
    }
    const int estimate = heights_.estimate();
    bool moved = false;
    // The top lines of the Feed and of Starred name their senders: the rows that come are asked
    // about at once.
    QHash<QString, QVariantMap> rowsOf;
    QHash<QString, Ask> seen;
    if (showsSenders()) {
        QStringList coming;
        for (int row = first; row <= last; ++row)
            if (!shown_.contains(row))
                coming << hashes_[row];
        rowsOf = session_.messageRows(coming);
    }
    for (int row = first; row <= last; ++row) {
        if (shown_.contains(row))
            continue;
        const auto letter = letterOf(hashes_[row]);
        if (letter.isEmpty() || !belongs(letter)) {
            removeRow(row, &anchor); // moved, deleted or let go since it was listed
            moved = true;
            --row;
            --last;
            continue;
        }
        auto card = takeCard();
        bindCard(card, letter, rowsOf.value(hashes_[row]), seen);
        shown_.insert(row, card);
        const int slot = card->fitTo(width_) + kGap;
        if (heights_.height(row) != slot)
            moved = true;
        heights_.setHeight(row, slot);
    }
    if (heights_.estimate() != estimate)
        moved = true; // every row not measured has a new height
    if (moved)
        restoreAnchor(anchor);
    return moved;
}
void FeedView::placeShown() {
    if (boxed())
        postBox_->setGeometry(0, 0, width_, postBox_->height());
    for (auto it = shown_.cbegin(); it != shown_.cend(); ++it) {
        auto card = it.value();
        card->move(0, heights_.top(it.key()));
        if (card->isHidden())
            card->show();
    }
    updateHolder();
}
void FeedView::placeCards() {
    if (placing_ || !isVisible())
        return;
    placing_ = true;
    const auto bar = scroll_->verticalScrollBar();
    bool settled = false;
    for (int round = 0; round < kRounds && !settled; ++round) {
        headDirty_ = false;
        syncWidth();
        if (widthDirty_)
            refitShown();
        fitHead(); // the box first: the rows are placed under it
        bool moved = true;
        for (int pass = 0; pass < kPasses && moved; ++pass)
            moved = realizeWindow();
        placeShown();
        settled = !moved && !headDirty_;
        // The next page is read before the end is reached.
        if (hasMore_ && !heights_.empty()) {
            const int last = heights_.indexAt(bar->value() + 2 * scroll_->viewport()->height());
            if (last >= int(hashes_.size()) - kLoadAhead) {
                const auto before = hashes_.size();
                loadMore();
                if (hashes_.size() > before)
                    settled = false;
            }
        }
        // The viewport changed meanwhile (a scroll bar came or went): fit again.
        if (std::max(1, scroll_->viewport()->width() - kRight) != width_)
            settled = false;
    }
    placing_ = false;
    if (!settled)
        QTimer::singleShot(0, this, &FeedView::placeCards);
}
void FeedView::showEvent(QShowEvent *event) {
    QWidget::showEvent(event);
    placeCards();
}
bool FeedView::eventFilter(QObject *watched, QEvent *event) {
    if (watched == scroll_->viewport() && event->type() == QEvent::Resize)
        placeCards();
    return QWidget::eventFilter(watched, event);
}

// The row is gone: its card goes back to the pool, the rows after it move up one. `anchor` is the
// reader's place, which moves up with the rows if the row was above it.
void FeedView::removeRow(int row, Anchor *anchor) {
    if (row < 0 || row >= hashes_.size())
        return;
    const auto hash = hashes_[row];
    if (auto card = shown_.take(row))
        releaseCard(card);
    QHash<int, FeedCard *> moved;
    for (auto it = shown_.cbegin(); it != shown_.cend(); ++it)
        moved.insert(it.key() > row ? it.key() - 1 : it.key(), it.value());
    shown_ = moved;
    hashes_.removeAt(row);
    known_.remove(hash);
    heights_.removeAt(row);
    seenSince_.remove(hash);
    if (anchor && anchor->row > row)
        --anchor->row;
}
// A post leaves the view by the reader's hand (filed away, or let go): its row goes, and the rest
// holds its place. The window's refresh may have taken the row already.
void FeedView::dropRow(const QString &hash) {
    const int row = hashes_.indexOf(hash);
    if (row < 0)
        return;
    Anchor anchor = anchorNow();
    removeRow(row, &anchor);
    restoreAnchor(anchor);
    placeCards();
}
// Archive or Trash on a card: the post is filed away and its row goes, the rest holds its place. A
// post that still belongs to the view (an archived one in Starred) stays, and its card learns that
// it is in the Archive now.
void FeedView::moveOut(const QString &hash, const QString &folder) {
    session_.moveLetter(hash, folder);
    if (!session_.error().isEmpty())
        return;
    const auto now = letterOf(hash);
    if (belongs(now)) {
        if (auto shown = card(hash))
            shown->setArchived(now["folder"].toString() == "Archive");
        return;
    }
    dropRow(hash);
}
// The star on a card: the post is kept (or let go), and the card shows which. Starred is what is
// kept, so a post let go there leaves it.
void FeedView::star(const QString &hash, bool starred) {
    session_.setStarred(hash, starred);
    if (!session_.error().isEmpty())
        return;
    // The window's refresh may have shown it already.
    if (auto shown = card(hash))
        shown->setStarred(starred);
    if (address_ == kStarred && !starred)
        dropRow(hash);
}
// Show more or Show less on a long post. The card gets taller or shorter and the rows below it
// move, as when a card changes height by itself, and the reader's place holds: but a post closed
// from deep inside it is shown from its top, since the place the reader was in is gone with the
// text.
void FeedView::setExpanded(const QString &hash, bool expanded) {
    if (expanded)
        expanded_.insert(hash);
    else
        expanded_.remove(hash);
    const auto card = this->card(hash);
    const int row = card ? rowOf(card) : -1;
    if (row < 0)
        return;
    auto anchor = anchorNow();
    if (!expanded && anchor.row == row)
        anchor.offset = 0;
    {
        QSignalBlocker quiet(card); // its new height is dealt with here, with that anchor
        card->setExpanded(expanded);
    }
    heights_.setHeight(row, card->height() + kGap);
    restoreAnchor(anchor);
    placeCards();
}
// The card changed height by itself (its text changed, or its age got longer): the rows below it
// move, and the reader's place holds.
void FeedView::cardResized(FeedCard *card) {
    const int row = rowOf(card);
    if (row < 0 || placing_)
        return;
    const auto anchor = anchorNow();
    heights_.setHeight(row, card->height() + kGap);
    restoreAnchor(anchor);
    placeCards();
}

void FeedView::refresh() {
    if (address_.isEmpty())
        return;
    if (boxed())
        postBox_->refresh(); // an identity came or went
    updateAsk();             // a nickname came, or a question went unanswered
    QStringList newest;
    for (const auto &row : page(0, kPageSize))
        newest << row.toMap()["hash"].toString();
    // The first of the newest posts that the list has already read is where the two join: the
    // posts before it are new, and the rows before it in the list are gone.
    int join = -1;
    for (int i = 0; i < newest.size() && join < 0; ++i)
        if (known_.contains(newest[i]))
            join = i;
    bool reordered = false;
    if (join >= 0) {
        const int at = int(hashes_.indexOf(newest[join]));
        for (int row = 0; row < at; ++row) {
            if (newest.contains(hashes_[row])) {
                reordered = true;
                break;
            }
        }
    }
    if (join < 0 || reordered) {
        // Nothing in common, or a Feed mini app moved to the top on a new update: read again.
        if (!hashes_.isEmpty() || !newest.isEmpty())
            setSource(address_, label_);
        return;
    }
    // At the top the new posts show; below it the post being read stays where it is on screen.
    Anchor anchor = anchorNow();
    bool changed = false;
    for (int row = int(hashes_.indexOf(newest[join])) - 1; row >= 0; --row) {
        removeRow(row, &anchor); // archived, deleted or otherwise gone
        changed = true;
    }
    if (join > 0) {
        const auto added = newest.mid(0, join);
        hashes_ = added + hashes_;
        for (const auto &hash : added)
            known_.insert(hash);
        heights_.prepend(int(added.size()));
        QHash<int, FeedCard *> moved;
        for (auto it = shown_.cbegin(); it != shown_.cend(); ++it)
            moved.insert(it.key() + int(added.size()), it.value());
        shown_ = moved;
        if (anchor.row >= 0)
            anchor.row += int(added.size());
        changed = true;
    }
    if (changed) {
        restoreAnchor(anchor);
        placeCards();
    }
    // The cards on screen: gone from the folder, read marks, ages.
    const auto rows = session_.messageRows(shownHashes());
    QList<int> gone;
    for (auto it = shown_.cbegin(); it != shown_.cend(); ++it) {
        const auto found = rows.constFind(it.value()->hash());
        if (found == rows.cend() || !belongs(*found))
            gone << it.key();
    }
    if (!gone.isEmpty()) {
        std::sort(gone.begin(), gone.end(), std::greater<int>());
        anchor = anchorNow();
        for (int row : gone)
            removeRow(row, &anchor);
        restoreAnchor(anchor);
        placeCards();
    }
    const auto now = QDateTime::currentDateTime();
    QList<QPair<FeedCard *, QString>> cards; // updating one may move the others
    for (auto card : std::as_const(shown_))
        cards << qMakePair(card, card->hash());
    QHash<QString, Ask> seen;
    for (const auto &[card, hash] : std::as_const(cards)) {
        const auto found = rows.constFind(hash);
        if (found == rows.cend() || card->hash() != hash)
            continue;
        card->setUnread(found->value("unread").toBool());
        card->setStarred(found->value("starred").toBool());
        card->setArchived(found->value("folder").toString() == "Archive");
        if (showsSenders()) { // a nickname came, or the user renamed a contact
            const auto from = found->value("from").toString();
            const auto ask = askOf(from, seen);
            card->setSender(senderOf(from, *found, ask.askable, ask.asking));
        }
        const auto miniApp = session_.miniAppBubbleData(hash);
        const QString nextFp = FeedCard::makeMiniAppFingerprint(miniApp);
        if (nextFp != card->miniAppFingerprint()) {
            const QString instId = miniApp.value("instanceId").toString();
            if (card->hasMiniApp() && !card->miniAppInstanceId().isEmpty())
                savedMiniAppValues_[card->miniAppInstanceId()] = card->miniAppValues();
            if (miniApp.isEmpty()) {
                card->bindMiniApp({});
            } else {
                card->bindMiniApp(
                    miniApp,
                    [this, instId](const QString &assetPath) {
                        return session_.miniAppAsset(instId, assetPath);
                    },
                    savedMiniAppValues_.value(instId));
            }
            if (width_ > 0) {
                const int before = card->height();
                const int after = card->fitTo(width_);
                if (after != before)
                    cardResized(card);
            }
        }
        card->updateTime(now); // last: a longer time may move the cards, and this one with them
    }
}
void FeedView::trackReading() {
    if (!isVisible())
        return;
    updateAsk();       // a question that went unanswered for an hour is over: the button is back
    updateAskStates(); // ...on the posts of the Feed too
    const auto viewport = scroll_->viewport();
    const QRect seen(QPoint(0, 0), viewport->size());
    const auto now = QDateTime::currentDateTime();
    QStringList read;
    for (auto card : std::as_const(shown_)) {
        if (!card->unread())
            continue;
        const auto hash = card->hash();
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
            card->setUnread(false);
            read << hash;
        }
    }
    // After the walk: marking a letter read refreshes the feed, which may move the cards.
    for (const auto &hash : read)
        session_.readLetter(hash);
}
} // namespace bm
