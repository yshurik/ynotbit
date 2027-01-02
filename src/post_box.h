#pragma once
#include "letter_document.h"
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
#include <QRect>
#include <QString>
#include <QTimer>
#include <QVariantMap>
#include <QVector>
class QLabel;
class QMenu;
class QProgressBar;
class QPushButton;
class QToolButton;
namespace bm {
class MarkdownEdit;
class MarkdownPane;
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
    // What subjectOf starts from: the first line of the text that says anything, as plain words
    // (the Markdown marks off, the spaces folded), not cut. A post's card compares its title to it.
    static QString firstLine(const QString &body);
    // The most characters of the first line a subject keeps, the "…" not counted.
    static constexpr int kSubjectChars = kPostSubjectChars;
    // The box takes this width and the height that goes with it, which it returns.
    int fitTo(int width);
    bool expanded() const {
        return expanded_;
    }
    // Opens the box (and focuses the editor) or closes it; the text stays.
    void setExpanded(bool expanded);
    void setDark(bool dark);
    void setDeveloperMode(bool on);
    // The identities may have changed: the ones to post from, and which one is chosen.
    void refresh();
    // The line that says what a post is doing, from the state of its letter (and the error the
    // letter carries when it failed): the proof of work, the sending, sent, or why not. Empty for a
    // state that says nothing.
    static QString progressLine(const QString &state, const QString &error);
    // The height of the Feed's view: the open box grows with its text up to it, all of it in sight.
    void setRoom(int height);
    // Puts away the toolbar over a selection: the Feed scrolled, and its place is stale.
    void hideToolbar();
    // Shows what a post of this box is doing, in a line under it. `letter` is the post as
    // Session::message gives it; the box follows its own post as the session changes.
    void showProgress(const QVariantMap &letter);

  signals:
    // The box is taller or shorter than it was: it opened or closed, or its text grew.
    void heightChanged();
    // The reader opened the box (a click on the line that invites): the Feed shows all of it.
    void opened();
    // Where the caret is, in the box, after a key of the reader's: the Feed keeps it in sight.
    void caretMoved(QRect caret);
    // A post was saved and sent; this is the id of its letter.
    void posted(QString hash);
    // Open in composer: the text was saved as a draft (a broadcast, as Session::message gives it),
    // the box is empty again, and the window opens the composer for the draft.
    void composerRequested(QVariantMap draft);
    // Mini app… menu in the Feed post box.
    void publishBuiltinMiniAppRequested(const QString &from, const QString &builtinId);
    void publishMiniAppFileRequested(const QString &from);
    void openMiniAppFolderRequested();

  protected:
    bool event(QEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    // Files dropped on the box, open or closed: it opens, and they go into the post.
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dragMoveEvent(QDragMoveEvent *event) override;
    void dropEvent(QDropEvent *event) override;

  private:
    // An identity to post from: not a chan, whose posts are anonymous and stay in the composer.
    struct Choice {
        QString address, label;
        bool operator==(const Choice &other) const {
            return address == other.address && label == other.label;
        }
    };
    // Opens or closes the box; `focus`: the editor takes the keys (not for a draft that comes back
    // by itself, which must not take them from whatever the reader is doing).
    void open(bool expanded, bool focus);
    int heightFor(int width) const;
    // Emits heightChanged when what is in the box needs another height than it has.
    void contentChanged();
    void choose(const QString &address);
    void showChoice();
    void updateState();
    void measure();
    // The meter of how much of a letter the text takes, for this many bytes: there from half full.
    void showSize(qint64 size);
    QString bodyText() const;
    bool emptyText() const;
    bool hasChoice(const QString &address) const;
    void growEditor();
    int minEditor() const;
    int chrome(int width) const;
    void showCaret();
    // Whether the address is a subscription of the reader's, and the first post from an identity
    // makes it one (once).
    bool subscribed(const QString &address) const;
    void follow(const QString &address);
    void post();
    // The text of the box is a draft of the mailbox, a broadcast from the identity chosen: kept a
    // moment after it stops changing (scheduleSave, saveDraft), put away in Trash when the box is
    // emptied (discardDraft), and found again by the next box over the mailbox (restoreDraft). The
    // setting post:draft names it. Text belongs to the mailbox it was written over: when another
    // is opened the box starts over (startOver), and has what that one kept.
    QVariantMap letterOf(const QString &id) const; // as Session::message; empty when it is gone
    bool isDraft(const QString &id) const;
    void scheduleSave();
    // Keeps what was typed as a draft at once, if the moment for it has not come yet: the page is
    // being left, the mailbox closed, or the app quit.
    void flush();
    // Keeps the text as the draft. False when it could not be: `tell`, the box says why. True when
    // it is kept, or there is nothing to keep.
    bool saveDraft(bool tell);
    void discardDraft();
    void restoreDraft();
    void startOver();
    // The box is empty again (no undo back into the text that went).
    void clearText();
    void openInComposer();
    // The line under the box follows the letter of the post that went last.
    void trackProgress();
    void insertPicture(const QString &path);
    // Files of any kind, attached at the cursor while the post has room; the box says why one was
    // not.
    void attach(const QStringList &paths);
    void say(const QString &text);
    void applyStyle();

    Session &session_;
    bool dark_ = false, expanded_ = false;
    QVector<Choice> choices_;
    QString from_;    // the address a post goes from
    QString draftId_; // the draft the text is kept in, from the first moment it was kept
    QLabel *avatar_, *status_, *progress_, *sizeLabel_;
    QProgressBar *sizeBar_;
    QWidget *meter_;
    QToolButton *composerButton_;
    QToolButton *miniAppButton_ = nullptr;
    QMenu *miniAppMenu_ = nullptr;
    QAction *openFolderAction_ = nullptr;
    QPushButton *prompt_, *postButton_;
    QToolButton *identity_;
    QMenu *menu_ = nullptr;
    MarkdownPane *pane_;
    MarkdownEdit *editor_; // the pane's
    QWidget *tools_, *top_;
    QTimer measure_, autosave_, done_;
    QString draftKey_;   // what the draft was last saved from: the identity and the text
    QString owner_;      // the mailbox (its path) the text belongs to
    QString postTip_;    // what Post says of itself when it can be used
    QString tracked_;    // the letter of the post whose progress shows
    QString meterColor_; // the colour the size meter has now
    bool canPost_ = false;
    int room_ = 0; // the Feed's view, or none
};
} // namespace bm
