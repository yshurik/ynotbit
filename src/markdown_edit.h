#pragma once
// The Markdown editor of the composer, and the paragraph tools that go with it: a QTextEdit that
// formats as the reader types ("# " makes a heading, "- " a list, "> " a quote), keeps quoted
// paragraphs quoted, turns pasted Markdown into formatted text, hands pictures to its owner, and
// has MarkText's paragraph keys. The gutter beside it shows each paragraph's type and opens the
// paragraph menu; the free functions are what a toolbar over a selection calls.
#include <QKeySequence>
#include <QString>
#include <QTextBlock>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QTextEdit>
#include <QWidget>
#include <functional>
class QHBoxLayout;
class QMenu;
namespace bm {
// Paragraph types, as MarkText's "Turn into" menu offers them.
enum class ParagraphType { Paragraph, H1, H2, H3, H4, H5, H6, BulletList, NumberedList, Code };
ParagraphType paragraphType(const QTextBlock &block);
// The gutter mark for a type: ¶ for a paragraph, like MarkText.
QString paragraphSymbol(ParagraphType type);
QString paragraphTypeName(ParagraphType type);
// MarkText's keys (Linux/Windows): Ctrl+Shift+0..6, Ctrl+H, Ctrl+G, Ctrl+Shift+K.
QKeySequence paragraphShortcut(ParagraphType type);
QTextCharFormat headingCharFormat(int level);
// Turns the cursor's paragraph into another type. Its quote level stays: a quoted paragraph can
// become a heading or a list item, but stays quoted.
void setParagraphType(QTextCursor cursor, ParagraphType type);

// Character formats, for the selection or for the text typed next.
void toggleBold(QTextEdit *edit);
void toggleItalic(QTextEdit *edit);
void toggleStrikeOut(QTextEdit *edit);
void toggleInlineCode(QTextEdit *edit);
// Asks for an https:// address in a box over `parent`, and links the selection to it (or inserts
// the address as text when nothing is selected). Anything else is dropped.
void insertLink(QTextEdit *edit, QWidget *parent);
void clearFormatting(QTextEdit *edit);

enum class PictureResult { Inserted, Unreadable, NoRoom };
// A picture from a file, into the text at the cursor as the data: URL a letter carries (see
// imageDataUrl): redrawn and shrunk to fit `room` bytes, and to kMaxLetterPicture. The caller says
// what went wrong in its own words.
PictureResult insertPictureFile(QTextEdit *edit, const QString &path, int room);
// Asks for a picture to insert, in a dialog that starts in the user's Pictures folder (home when
// there is none). Empty when the user cancels.
QString choosePicture(QWidget *parent);

class MarkdownEdit : public QTextEdit {
  public:
    explicit MarkdownEdit(QWidget *parent = nullptr);
    void turnInto(ParagraphType type);
    void duplicateParagraph();
    // A new, unquoted paragraph below this one: the way to answer inline, between quoted
    // paragraphs.
    void newParagraph();
    void deleteParagraph();

    // What the owner does with a picture (its path) or with the request for one (an empty path):
    // from the context menu, the paragraph menu, or a file dropped or pasted on the editor.
    std::function<void(const QString &)> onInsertImageRequested;

  protected:
    void contextMenuEvent(QContextMenuEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void insertFromMimeData(const QMimeData *source) override;

  private:
    void shortcut(const QKeySequence &keys, std::function<void()> fn);
    bool keepQuotes(QKeyEvent *event);
    void insertMarkdown(const QString &text);
    bool tryAutoFormat();
};

// The paragraph gutter, after MarkText: the paragraph under the mouse (or holding the cursor)
// shows its type -- ¶, H1..H6, a list or code mark -- and clicking it opens "Turn into" and the
// paragraph actions. Headings always show their level.
class HeadingGutter : public QWidget {
  public:
    explicit HeadingGutter(MarkdownEdit *editor);
    // The menu for a paragraph, as the gutter shows it.
    QMenu *menuFor(QTextBlock block);
    QRect markRect(const QTextBlock &block) const;

  protected:
    void paintEvent(QPaintEvent *) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void leaveEvent(QEvent *) override;
    void mousePressEvent(QMouseEvent *event) override;

  private:
    QTextBlock blockAt(qreal y) const;
    MarkdownEdit *editor_;
    QTextBlock hovered_;
};

// The composer's editor, whole: the Markdown editor with its document (SafeDocument, addresses
// marked), the paragraph gutter on its left, the formatting actions with their keys, and the
// toolbar that floats over a selection. The composer writes letters in it and the Feed's post box
// writes posts; the owner names the editor and fills it.
class MarkdownPane : public QWidget {
  public:
    explicit MarkdownPane(bool dark, QWidget *parent = nullptr);
    MarkdownEdit *edit() const {
        return edit_;
    }
    HeadingGutter *gutter() const {
        return gutter_;
    }
    // The toolbar that shows over a selection: a window of its own, so that it floats over the
    // rest.
    QWidget *toolbar() const {
        return toolbar_;
    }
    // The room between the gutter and the text (4 px unless the owner says otherwise).
    void setGutterSpacing(int spacing);
    // Draws the icons of the formatting actions in this theme's colour.
    void setDark(bool dark);
    // Room between paragraphs, as the reader shows them: 8 px under a paragraph, 2 px under a list
    // item. For the text there now: a new paragraph takes it from the one it is made from, so the
    // owner calls this again after it replaced the text (loaded it, cleared it).
    void spaceParagraphs();
    // Puts the toolbar away: what it floats over moved (its place is stale), or it is not wanted.
    void hideToolbar();

  protected:
    void hideEvent(QHideEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

  private:
    // Over the start of the selection, a little above its line.
    void showToolbar();
    MarkdownEdit *edit_;
    HeadingGutter *gutter_;
    QWidget *toolbar_;
    QHBoxLayout *row_;
};
} // namespace bm
