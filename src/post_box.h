#pragma once
// The box at the top of the Feed to write a post, as a social feed has one: collapsed it is one
// line that invites ("What's on your mind?"); a click opens it in place, with the identity to post
// from, ynotbit's own Markdown editor, a few formatting buttons and Post. A post is a Bitmessage
// broadcast from one of the user's own identities, saved and sent as a letter is; its subject is
// the first line of the text.
//
// The box is not in a layout: the Feed's list puts it at the top of its holder, asks it how tall it
// is for a width (fitTo) and starts the rows under it, and hears of a change of height
// (heightChanged) to move the rows.
#include <QFrame>
#include <QString>
#include <QTimer>
#include <QVector>
class QLabel;
class QMenu;
class QPushButton;
class QToolButton;
namespace bm {
class MarkdownEdit;
class Session;
class PostBox : public QFrame {
    Q_OBJECT
  public:
    explicit PostBox(Session &session, QWidget *parent = nullptr);
    // The subject a post is sent with: the first line of its text that says anything, with the
    // marks of Markdown that start a line (a heading, a list item, a quote) and those round words
    // taken off, its spaces folded to one, cut on a word at kSubjectChars characters with "…" when
    // it is longer. Empty when the text says nothing.
    static QString subjectOf(const QString &body);
    // The most characters of the first line a subject keeps, the "…" not counted.
    static constexpr int kSubjectChars = 80;
    // The box takes this width and the height that goes with it, which it returns.
    int fitTo(int width);
    bool expanded() const {
        return expanded_;
    }
    // Opens the box (and focuses the editor) or closes it; the text stays.
    void setExpanded(bool expanded);
    void setDark(bool dark);
    // The identities may have changed: the ones to post from, and which one is chosen.
    void refresh();

  signals:
    // The box is taller or shorter than it was: it opened or closed, or its text grew.
    void heightChanged();
    // A post was saved and sent; this is the id of its letter.
    void posted(QString hash);

  protected:
    bool event(QEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

  private:
    // An identity to post from: not a chan, whose posts are anonymous and stay in the composer.
    struct Choice {
        QString address, label;
        bool operator==(const Choice &other) const {
            return address == other.address && label == other.label;
        }
    };
    int heightFor(int width) const;
    // Emits heightChanged when what is in the box needs another height than it has.
    void contentChanged();
    void choose(const QString &address);
    void showChoice();
    void updateState();
    void measure();
    QString bodyText() const;
    bool emptyText() const;
    void growEditor();
    // Whether the address is a subscription of the reader's, and the first post from an identity
    // makes it one (once).
    bool subscribed(const QString &address) const;
    void follow(const QString &address);
    void post();
    void insertPicture(const QString &path);
    void say(const QString &text);
    void applyStyle();

    Session &session_;
    bool dark_ = false, expanded_ = false;
    QVector<Choice> choices_;
    QString from_;    // the address a post goes from
    QString draftId_; // the letter of a post that was saved but could not be sent
    QLabel *avatar_, *status_;
    QPushButton *prompt_, *postButton_;
    QToolButton *identity_;
    QMenu *menu_ = nullptr;
    MarkdownEdit *editor_;
    QWidget *tools_, *top_;
    QTimer measure_;
    bool canPost_ = false;
};
} // namespace bm
