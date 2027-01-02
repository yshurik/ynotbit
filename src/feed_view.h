#pragma once
// The Subscriptions page's feed: one sender's broadcasts, or every sender's (the Feed, kAll), or
// the posts the reader kept with a star (Starred, kStarred), as a column of cards, newest on top,
// read a page at a time as it scrolls. In the Feed and in Starred each card has a top line that
// says who posted. The Feed starts with a box to write a post (PostBox), the head of its list.
//
// The feed is a virtual list. It keeps a row for every post it has read from the mailbox, however
// many, and a few cards (FeedCard) for the rows that are on or near the screen: a card is bound to
// the post of a row when the row comes near, and goes back to a pool when it leaves. What the
// scroll bar knows of the rest is the row index (FeedHeights): a row that has not been laid out
// counts as the mean of those that have, and the view keeps the post being read where it is on
// screen as the rows around it are measured.
#include "feed_heights.h"
#include <QDateTime>
#include <QHash>
#include <QSet>
#include <QStringList>
#include <QVariantMap>
#include <QWidget>
class QLabel;
class QScrollArea;
class QTimer;
class QToolButton;
namespace bm {
class FeedCard;
class PostBox;
class Session;
// "just now", "5 min", "3 h", "Yesterday", then a date: how long ago a post
// arrived, as a feed shows it.
QString relativeTime(const QDateTime &when, const QDateTime &now);
// A button for a group of actions, as on a feed card: an 18 px icon.
QToolButton *actionButton(const QString &name, const QString &icon, const QString &tip, bool dark);
// Draws a group's buttons as one control, as on a feed card: one border round
// them all, a divider between neighbours, the group's corners rounded. The
// group is styled by its object name.
void styleActionGroup(QWidget *group, bool dark);
// A button's place in its group's grid, which its dividers and corners follow.
void placeInActionGroup(QToolButton *button, int row, int column, int rows, int columns);
class FeedView : public QWidget {
    Q_OBJECT
  public:
    explicit FeedView(Session &session, QWidget *parent = nullptr);
    // Shows this sender's posts from the top, everyone's for kAll, or the starred ones for
    // kStarred; an empty address clears the feed.
    void setSource(const QString &address, const QString &label);
    QString source() const {
        return address_;
    }
    QString label() const {
        return label_;
    }
    void setDark(bool dark);
    void setDeveloperMode(bool on);
    // Rows read from the mailbox at a time.
    static constexpr int kPageSize = 50;
    // A card on screen this long (at least half of it) counts as read.
    static constexpr int kReadAfterMs = 1000;
    // The source whose posts are every sender's, the Feed.
    inline static const QString kAll = QStringLiteral("*");
    // The source whose posts are the ones the reader kept with a star.
    inline static const QString kStarred = QStringLiteral("*starred");
    // Whether a source is a set of posts of many senders, as the Feed and Starred are, and not one
    // sender's: it has no address, and its cards say who posted.
    static bool isCollection(const QString &source) {
        return source == kAll || source == kStarred;
    }
    // The posts that have cards now, top to bottom.
    QStringList shownHashes() const;
    // The card of this post, or null: only the posts near the screen have one.
    FeedCard *card(const QString &hash) const;
    // How many posts (rows) have been read so far.
    int loadedCount() const {
        return int(hashes_.size());
    }
    // How many cards exist, in use or spare.
    int cardCount() const;

  public slots:
    // Mail changed: new posts go on top (the view stays on what is being
    // read), archived or deleted ones leave, read marks catch up.
    void refresh();

  signals:
    // A letter to this sender: the message button beside an address, on the top line of a post in
    // the Feed or in the header of one sender's view.
    void messageRequested(const QString &address);
    void openRequested(const QVariantMap &letter);
    // The box at the top of the Feed hands its text over: a draft (as Session::message gives it)
    // to continue in the composer.
    void composerRequested(const QVariantMap &draft);
    void addContactRequested(const QString &address);
    void publishBuiltinMiniAppRequested(const QString &from, const QString &builtinId);
    void publishMiniAppFileRequested(const QString &from);
    void openMiniAppFolderRequested();
    void openMiniAppRequested(const QString &instanceId);
    void miniAppEventRequested(const QString &instanceId, const QVariantMap &event);
    void freeFeedMiniAppSpaceRequested(const QString &instanceId);
    void setFeedMiniAppRepublishRequested(const QString &instanceId, bool enabled);
    void removeFeedMiniAppRequested(const QString &instanceId);

  protected:
    void showEvent(QShowEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

  private:
    // Where the reader is in the list: the row at the top of the screen, and how far into it.
    struct Anchor {
        int row = -1;
        int offset = 0;
    };
    // Whether the cards say who posted: in the Feed and in Starred.
    bool showsSenders() const {
        return isCollection(address_);
    }
    // Whether the list starts with the box to write a post: the Feed has one, a sender's view and
    // Starred do not.
    bool boxed() const {
        return address_ == kAll;
    }
    // Whether a post, as a letter or a list row gives it, is in this view: the Broadcasts folder's
    // for the Feed and for a sender; the starred ones that are not in the trash for Starred, where
    // an archived post stays.
    bool belongs(const QVariantMap &post) const;
    // A page of rows of this view, the newest first.
    QVariantList page(int offset, int limit) const;
    QVariantMap letterOf(const QString &hash) const;
    void loadMore();
    // Brings the cards in step with the screen: releases those that left, binds and measures those
    // that came near, places them all, and reads the next page when the end is close.
    void placeCards();
    bool realizeWindow();
    void placeShown();
    void updateHolder();
    // The box on top takes the height it needs for the width of a card, and the rows start under
    // it. Rows move when that changes, and the reader's place holds. True when the head changed.
    bool fitHead();
    // The box changed height by itself (it opened, closed or its text grew).
    void headResized();
    bool syncWidth();
    void refitShown();
    Anchor anchorNow() const;
    void restoreAnchor(const Anchor &anchor);
    FeedCard *takeCard();
    void releaseCard(FeedCard *card);
    // Whether a nickname can be asked for an address, and whether a question about it is out.
    struct Ask {
        bool askable = false, asking = false;
    };
    // Per address, once in a pass that looks at many posts of the same few senders: the answer
    // takes a query.
    Ask askOf(const QString &address, QHash<QString, Ask> &seen) const;
    // `row` is the post as the letter list shows it, which names its sender: only the Feed uses it.
    void bindCard(FeedCard *card, const QVariantMap &letter, const QVariantMap &row,
                  QHash<QString, Ask> &seen);
    // A card's query button: ask the nickbot who this sender is, once.
    void askAbout(const QString &address);
    // The query buttons of the cards in the Feed (those of one sender, or all) follow the
    // questions: one asked, one that ended by itself, nickbots turned off.
    void updateAskStates(const QString &only = {});
    void removeRow(int row, Anchor *anchor);
    // A post leaves the view by the reader's hand: its row goes and the rest holds its place.
    void dropRow(const QString &hash);
    void moveOut(const QString &hash, const QString &folder);
    // The star on a card: the post is kept in the mailbox (or let go), and the card shows which.
    void star(const QString &hash, bool starred);
    // The reader opened a long post (or closed it again): all of it, or its first lines.
    void setExpanded(const QString &hash, bool expanded);
    void cardResized(FeedCard *card);
    int rowOf(const FeedCard *card) const;
    void trackReading();
    void updateHeader();
    // The query button beside the address: shown while a nickname can be asked for and has not
    // come, and waiting while the question is out.
    void updateAsk();
    bool canAsk(const QString &address) const;

    Session &session_;
    QString address_, label_;
    bool dark_ = false, hasMore_ = false, placing_ = false, widthDirty_ = false, headDirty_ = false;
    QWidget *headerBar_; // whose feed this is: not shown for the Feed, which is everyone's
    QLabel *headerIcon_, *headerName_, *headerAddress_, *empty_;
    QToolButton *headerCopy_, *headerMessage_, *headerAsk_;
    QScrollArea *scroll_;
    QWidget *cardsHolder_;
    PostBox *postBox_;
    QTimer *readTimer_;
    QStringList hashes_;                  // the rows, newest first
    QSet<QString> known_;                 // the same, to tell a row already read at once
    QSet<QString> expanded_;              // the long posts the reader opened, kept as cards move on
    FeedHeights heights_;                 // how tall each row is, and where it starts
    QHash<int, FeedCard *> shown_;        // row to the card that shows it
    QList<FeedCard *> spare_;             // cards for no row, hidden, ready to be bound
    int width_ = 0;                       // the width of a card: the viewport's, less its margin
    Anchor pendingAnchor_;                // where the reader was when the width changed
    QHash<QString, QDateTime> seenSince_; // unread cards on screen, since when
    // Typed form values kept per Feed mini-app instance while ynotbit runs, across card pooling.
    QHash<QString, QVariantMap> savedMiniAppValues_;
};
} // namespace bm
