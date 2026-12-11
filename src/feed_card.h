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
#include "letter_render.h"
#include "nick_client.h"
#include <QDateTime>
#include <QFrame>
#include <QList>
#include <QVariantMap>

class QGridLayout;
class QLabel;
class QToolButton;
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

  signals:
    // The text changed size other than through heightFor(): it was replaced, or a picture arrived.
    void contentResized();

  protected:
    void wheelEvent(QWheelEvent *event) override {
        event->ignore();
    }

  private:
    bool measuring_ = false;
};

class FeedCard : public QFrame {
    Q_OBJECT
  public:
    // The card's inner margins, inside its own one-pixel border.
    static constexpr int kMarginLeft = 16, kMarginTop = 12, kMarginRight = 16, kMarginBottom = 8;
    // The top line of a card in the Feed: who posted.
    struct Sender {
        QString address;
        ShownName name;        // the user's name for it and its nickname; empty: show the address only
        bool askable = false;  // a nickname can be asked for: the query button is there
        bool asking = false;   // ...and a question is out: it waits
    };

    explicit FeedCard(QWidget *parent = nullptr);
    // Shows this post. `top` is the sender for the top line of the Feed, or null for a card in one
    // sender's own view, which has none. Call fitTo() next: the size of a card is not kept.
    void bind(const QVariantMap &letter, const Sender *top, bool dark);
    // The sender's name or nickname arrived, or the question went out or came back.
    void setSender(const Sender &top);
    // The top line as it is now (empty for a card with none).
    Sender sender() const {
        return sender_;
    }
    void setDark(bool dark);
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
    void replyRequested(const QVariantMap &letter);
    void forwardRequested(const QVariantMap &letter);
    void openRequested(const QVariantMap &letter);
    void moveRequested(const QString &hash, const QString &folder); // "Archive" or "Trash"
    void copyAddressRequested(const QString &address);
    void askRequested(const QString &address);
    // The card's height changed after fitTo(): its text was replaced, or its time got longer.
    void heightChanged(int height);

  private:
    void arrange(int columns);
    void applySender(const Sender &top);
    void placeByline();
    void relayout();

    QVariantMap letter_;
    QString hash_;
    QDateTime storedAt_;
    Sender sender_;
    bool hasTop_ = false, unread_ = false, dark_ = false, fitting_ = false;
    int width_ = 0, columns_ = 1, oneColumnWidth_ = 0, bylineY_ = 0, innerLeft_ = 0, innerWidth_ = 0;
    QLabel *icon_, *name_, *title_, *dot_, *time_;
    EllipsisLabel *address_;
    QToolButton *topCopy_, *topAsk_;
    FeedBody *body_;
    QWidget *actions_;
    QGridLayout *grid_;
    QList<QToolButton *> buttons_; // reply, forward, copy, open, archive, trash
};
} // namespace bm
