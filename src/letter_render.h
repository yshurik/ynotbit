#pragma once
// How a letter is shown: body modes (plain / text / Markdown / hex), the
// subject line, identicons and the toolbar icons. Shared by the reader, the
// letter window and the subscriptions feed.
#include "appearance.h"
#include "letter_document.h"
#include "quoting.h"
#include <QIcon>
#include <QPixmap>
#include <QSyntaxHighlighter>
#include <QTextBrowser>
#include <QTextDocument>
class QBoxLayout;
class QMimeData;
class QTextEdit;
namespace bm {
bool looksCryptic(const QString &text);
bool looksCryptic(const QString &subject, const QString &body);
QString crypticLabel(const QString &hash);
// Offset / 16 byte pairs / printable text, as the hex view shows a body.
QString hexDump(const QByteArray &bytes);
QString singleLine(QString text);
QColor identiconColor(double hue);
QPixmap identiconPixmap(const QString &address, int size);
void paintQuoteBars(QTextEdit *edit);
class AddressHighlighter : public QSyntaxHighlighter {
  public:
    explicit AddressHighlighter(QTextDocument *document) : QSyntaxHighlighter(document) {}
    void highlightBlock(const QString &text) override;
};
// A letter's document: it shows the pictures the letter carries (data: URLs,
// see letterImage) and never fetches anything, and draws its files as chips.
class SafeDocument : public QTextDocument {
  public:
    explicit SafeDocument(QObject *parent = nullptr);
    QVariant loadResource(int type, const QUrl &name) override;
    // The next letter: the last one's pictures are forgotten.
    void clear() override {
        pictures_.clear();
        keys_.clear();
        QTextDocument::clear();
    }
    // Read-only letters: gives each picture a short name and its size for the
    // text width, so laying out and painting never decode a picture or parse
    // its data: URL. Again whenever the width changes. (The composer keeps the
    // data: URLs, which it writes out.)
    void fitPictures();

  private:
    struct Picture {
        QString url;
        QSize size; // upright, from its header
    };
    // The picture a name stands for: a short name from fitPictures, or a
    // data: URL, met here first. Null for anything not shown.
    const Picture *picture(const QString &name, QString *key);
    int pictureRoom() const;
    QHash<QString, Picture> pictures_; // by key, a digest of the URL
    QHash<QString, QString> keys_;     // data: URL -> key, empty if refused
};
// How many pictures have been decoded for showing so far.
int pictureDecodes();

// The files a letter carries (see LetterFile), as a letter view shows them: a
// chip that links to its file ("ynotbit-file:N", the N-th file of the letter).
bool isFileLink(const QUrl &url);
// The file a chip's link stands for in a view's document, its bytes decoded and
// its name the one to save it as (savedFileName). False when it names none.
bool linkedFile(const QTextDocument *doc, const QUrl &url, LetterFile *file);
// The name to save a file under: the name the letter gives it, else its label;
// no folders, nothing a file system refuses, not hidden, never empty; an
// extension from its type when it has none.
QString savedFileName(const LetterFile &file, const QString &label);
// The name a file in a document shows under: the one it is saved under, so that what a click
// saves is what the reader saw (a letter may label a file as one thing and name it another).
QString fileShownName(const QTextFormat &format);
// Asks where to save the file (in the folder used last, else Downloads, its
// name proposed), saves it and marks it as downloaded. False when the reader
// cancelled, or it could not be saved (a box says why).
bool saveLetterFile(QWidget *parent, const LetterFile &file);
// The system's mark of a file that came from the Internet (macOS quarantine,
// Windows Zone.Identifier): the system asks before it runs a program in it.
void markDownloaded(const QString &path);
// A file dragged out of a letter: written into a private temporary folder that
// goes when the app quits, and marked as downloaded. Null when it cannot be.
QMimeData *fileDragData(const LetterFile &file);

// A letter view: a text browser that draws quote bars and offers the files a
// letter carries: a click saves one, the context menu too, and one can be
// dragged out to a folder.
class LetterView : public QTextBrowser {
  public:
    explicit LetterView(QWidget *parent = nullptr);

  protected:
    void paintEvent(QPaintEvent *event) override {
        QTextBrowser::paintEvent(event);
        paintQuoteBars(this);
    }
    void resizeEvent(QResizeEvent *event) override {
        QTextBrowser::resizeEvent(event);
        if (auto doc = dynamic_cast<SafeDocument *>(document()))
            doc->fitPictures();
    }
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void contextMenuEvent(QContextMenuEvent *event) override;

  private:
    QString pressedFile_; // the link of the file a press started on: it may be dragged out
    QPoint pressedAt_;
};
// How a letter's body is shown. Detected per message, overridable per message
// from the reader's view switch.
enum class BodyView { Plain, Text, Markdown, Hex };
void renderMarkdown(QTextBrowser *body, const QString &text);
bool looksLikeMarkdown(const QString &source);
BodyView detectBodyView(const QString &subject, const QString &text);
void renderBody(QTextBrowser *body, const QString &text, BodyView mode);
QTextEdit *subjectArea(QBoxLayout *layout, const QString &name);
void setSubject(QTextEdit *subject, const QString &text, BodyView mode = BodyView::Text);
QColor iconColor(bool dark);
// The window's accent: what a link, a selected rail item and a starred post are drawn in.
QColor accentColor(bool dark);
QIcon materialIcon(const QString &name, QColor color);
// A dot in a colour, 16 px: what stands for a nickbot's colour in a list or a menu.
QIcon dotIcon(const QColor &color);
} // namespace bm
