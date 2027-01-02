#pragma once
// One post of the Subscriptions feed as a card. The feed keeps a few of these and binds them to
// the posts that are on screen, so a card is made to be reused: bind() gives it a post, fitTo()
// sizes it to a width and says how tall it came out.
//
// A card lays out its own children, by hand, instead of leaving it to layouts: its height is known
// the moment it is asked for, with no event loop in between, which is what a list that places
// thousands of rows by their heights needs (a layout that settles later would make every height
// a guess until then). The rules are the old card's: margins 16/12/16/8, eight pixels between
// rows, the buttons in as many columns as fit beside the text.
#include "card_view.h"
#include "letter_render.h"
#include "nick_client.h"
#include <QDateTime>
#include <QFrame>
#include <QList>
#include <QVariantMap>

class QGridLayout;
class QLabel;
class QMenu;
class QToolButton;
class QVBoxLayout;
namespace bm {
class EllipsisLabel;

// A post's text: the reader's rendering, as tall as its text, never scrolling on its own (the wheel
// goes to the feed).
class FeedBody : public LetterView {
    Q_OBJECT
  public:
    explicit FeedBody(QWidget *parent = nullptr);
    // How tall the widget is for its text at this width: the text laid out at it, plus the bar
    // under the text when a line is wider than the room (hex dumps do not wrap). The text stays
    // laid out at that width.
    int heightFor(int width);
    // Where a long text is cut: just after the first of its lines that reaches `least` pixels down,
    // so that no line is cut through (a picture's line is as tall as the picture, and is not cut
    // either). `height` is the widget's height for that, the bar under the text included; `hidden`
    // counts the lines after the cut, no further than `count`. A text that ends before `least`
    // is not cut: its whole height, and nothing hidden. Call after heightFor() at the same width.
    struct Cut {
        int height = 0, hidden = 0;
    };
    Cut cutAt(int least, int count) const;

  signals:
    // The text changed size other than through heightFor(): it was replaced, or a picture arrived.
    void contentResized();

  protected:
    void wheelEvent(QWheelEvent *event) override {
        event->ignore();
    }

  private:
    bool measuring_ = false;
    int under_ = 0; // what the widget holds besides the text: its frame, and the bar under the text
};

class FeedCard : public QFrame {
    Q_OBJECT
  public:
    // The card's inner margins, inside its own one-pixel border.
    static constexpr int kMarginLeft = 16, kMarginTop = 12, kMarginRight = 16, kMarginBottom = 8;
    // The top line of a card in the Feed: who posted.
    struct Sender {
        QString address;
        ShownName name; // the user's name for it and its nickname; empty: show the address only
        bool askable = false; // a nickname can be asked for: the query button is there
        bool asking = false;  // ...and a question is out: it waits
    };

    explicit FeedCard(QWidget *parent = nullptr);
    // A long post shows its first lines, with a button for the rest. Cutting hides at least this
    // many lines: a button that saves less than it costs is not worth the click.
    static constexpr int kHiddenLines = 3;
    // Whether a title only says again how the text starts (a post made in the Feed's box has its
    // first line for a subject): the card then leaves the title out. The same letters up to the end
    // of the title, which may be cut off with an ellipsis, and then the end of a word.
    static bool titleRepeatsText(const QString &subject, const QString &body);

    // Shows this post. `top` is the sender for the top line of the Feed, or null for a card in one
    // sender's own view, which has none. `expanded`: the reader asked for all of a long post. Call
    // fitTo() next: the size of a card is not kept.
    void bind(const QVariantMap &letter, const Sender *top, bool dark, bool expanded = false);
    // Binds a Feed mini-app instance to this card (replacing the fallback body text). Call after
    // bind() and before fitTo().
    void bindMiniApp(const QVariantMap &miniApp, CardView::AssetLoader assetLoader = {},
                     const QVariantMap &savedValues = {});
    bool hasMiniApp() const {
        return hasMiniApp_;
    }
    QString miniAppInstanceId() const {
        return miniAppInstanceId_;
    }
    QString miniAppFingerprint() const {
        return miniAppFingerprint_;
    }
    QVariantMap miniAppValues() const;
    static QString makeMiniAppFingerprint(const QVariantMap &miniApp);
    // The reader's choice for a long post: all of it, or its first lines. A card does not choose
    // for itself (its button only asks, see expandRequested): the feed keeps what was chosen,
    // since the card goes on to show other posts.
    void setExpanded(bool expanded);
    bool expanded() const {
        return expanded_;
    }
    // Whether the post is long enough to be cut at this width: the button is there, "Show more" or
    // "Show less". As of the last fitTo().
    bool collapsible() const {
        return collapsible_;
    }
    // The sender's name or nickname arrived, or the question went out or came back.
    void setSender(const Sender &top);
    // The top line as it is now (empty for a card with none).
    Sender sender() const {
        return sender_;
    }
    void setDark(bool dark);
    // Starred: the star at the end of the first row is filled. A card does not star for itself
    // (see starRequested): the feed keeps the star, and tells the card what it is.
    void setStarred(bool starred);
    bool starred() const {
        return starred_;
    }
    // Archived: the post is in the Archive folder already, so its Archive button is off.
    void setArchived(bool archived);
    bool archived() const {
        return archived_;
    }
    // Unread: the dot by the time (it takes no room, so a post turning read moves nothing).
    void setUnread(bool unread);
    bool unread() const {
        return unread_;
    }
    // "5 min", "3 h": the age of the post, as of `now`.
    void updateTime(const QDateTime &now);
    QString hash() const {
        return hash_;
    }
    QVariantMap letter() const {
        return letter_;
    }
    // Sizes the card to this width, places everything in it, and returns its height. Deterministic:
    // the same post at the same width is the same height, in any state of the event loop.
    int fitTo(int width);

  signals:
    void openRequested(const QVariantMap &letter);
    void moveRequested(const QString &hash, const QString &folder); // "Archive" or "Trash"
    void copyAddressRequested(const QString &address);
    // A letter to the sender of the post: the message button beside the address.
    void messageRequested(const QString &address);
    void askRequested(const QString &address);
    // The star was pressed: `starred` is what the reader wants the post to be now.
    void starRequested(const QString &hash, bool starred);
    // The button for the rest of a long post was pressed: `expanded` is what the reader wants now.
    void expandRequested(const QString &hash, bool expanded);
    // The card's height changed after fitTo(): its text was replaced, or its time got longer.
    void heightChanged(int height);
    // Feed mini-app interactions.
    void openMiniAppRequested(const QString &instanceId);
    void miniAppEventRequested(const QString &instanceId, const QVariantMap &event);
    void freeMiniAppSpaceRequested(const QString &instanceId);
    void setMiniAppRepublishRequested(const QString &instanceId, bool enabled);
    void removeMiniAppRequested(const QString &instanceId);

  private:
    void arrange(int columns);
    void applySender(const Sender &top);
    void applyStar();
    void placeByline();
    void relayout();
    void clearMiniApp();
    int miniAppHeightFor(int width);

    QVariantMap letter_;
    QString hash_;
    QDateTime storedAt_;
    Sender sender_;
    bool hasTop_ = false, unread_ = false, starred_ = false, archived_ = false, dark_ = false,
         fitting_ = false, expanded_ = false, collapsible_ = false, hasMiniApp_ = false;
    int width_ = 0, columns_ = 1, oneColumnWidth_ = 0, oneColumnHeight_ = 0, bylineY_ = 0,
        innerLeft_ = 0, innerWidth_ = 0;
    QLabel *icon_, *name_, *title_, *dot_, *time_;
    EllipsisLabel *address_;
    QToolButton *topCopy_, *topMessage_, *topAsk_, *more_, *star_, *archive_;
    FeedBody *body_;
    QWidget *miniAppBox_ = nullptr;   // clipping container for a Feed mini app
    QWidget *miniAppInner_ = nullptr; // full-height mini-app content inside miniAppBox_
    QVBoxLayout *miniAppLayout_ = nullptr;
    CardView *miniAppCardView_ = nullptr;
    QString miniAppInstanceId_;
    QString miniAppFingerprint_;
    QWidget *actions_;
    QGridLayout *grid_;
    QList<QToolButton *> buttons_; // copy, open, archive, trash: what is done to the post itself
};
} // namespace bm
