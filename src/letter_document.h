#pragma once
#include <QByteArray>
#include <QColor>
#include <QImage>
#include <QString>
#include <QStringList>
#include <QTextFormat>

class QTextBlock;
class QTextDocument;
class QUrl;

// A letter body as a rich text document and back, for the reader and the
// composer. Qt's own Markdown import and export lose quoting (quoted headings
// come back unquoted, the line after a list joins the list), so ynotbit reads
// each quote level on its own and writes its Markdown itself.
//
// The dialect is email-flavoured Markdown: a newline inside a paragraph is a
// line break (a plain-text letter keeps its lines), blank lines separate
// paragraphs, and ">" marks quoting, one per level.
namespace bm {
// Quote styling: an indent per level, a coloured bar (painted by the view)
// and a faint tint in the level's colour.
constexpr int kQuoteIndent = 14;
QColor quoteColor(int level);
void setQuoteLevel(QTextBlock block, int level);
int blockQuoteLevel(const QTextBlock &block);

// Fills the document from a body. With markdown false every paragraph is
// plain text; either way quoting becomes block quote levels.
void loadLetter(QTextDocument *doc, const QString &body, bool markdown);
// The document back as a body. loadLetter(markdown = true) of the result
// gives back the same document.
QString letterMarkdown(const QTextDocument *doc);

// Pictures travel inside the letter as data: URLs (RFC 2397), the standard
// Markdown way: "![alt][img1]" in the text and "[img1]: data:image/png;base64,..."
// at the end. Only PNG, JPEG, GIF and WebP load, within size limits; nothing
// is ever fetched.
constexpr int kMaxLetterImageSide = 4096;
// The most one inserted picture takes of a letter (about 160 KB of its
// ~255 KB): room left for words, and a shorter proof of work.
constexpr int kMaxLetterPicture = 160 * 1024;
QImage letterImage(const QUrl &url);
// Its size as shown (upright), read from the header without decoding it;
// invalid wherever letterImage would refuse the picture.
QSize letterImageSize(const QUrl &url);
// A picture ready for a letter: redrawn (its metadata dropped) and shrunk
// until its data: URL fits in budget characters; empty if it cannot.
QString imageDataUrl(const QImage &image, int budget);
// Reference-style data: images made inline, their definitions taken out.
// Each quote level is parsed on its own, so a definition at the end of the
// letter would otherwise not reach a picture in a quote. PyBitmessage's
// <img src="data:..."> becomes a Markdown picture too.
// Given `files`, links to files (see below) become "[label](ynotbit-file:N)",
// N indexing the data: URLs appended to `files`, and their definitions go too.
QString inlineImageReferences(const QString &markdown, QStringList *files = nullptr);

// Files of any kind travel the same way: "[report.pdf][file1]" where the file
// is, and "[file1]: data:application/pdf;name=report.pdf;base64,..." at the
// end. The link's text is what a reader sees; the URL's name parameter (RFC
// 2397, percent-encoded) is the name to save the file as. Inline links to
// data: URLs count too. In a document a file is one character, an object of
// type kFileObject (see fileFormat) that the views draw as a chip.
struct LetterFile {
    QString name; // as the URL names it; empty when it names none
    QString type; // MIME type, lower case
    QByteArray bytes;
    qint64 size = 0;
};
constexpr int kFileObject = QTextFormat::UserObject + 1;
constexpr int kFileUrlProperty = QTextFormat::UserProperty + 1;
constexpr int kFileLabelProperty = QTextFormat::UserProperty + 2;
constexpr int kFileSizeProperty = QTextFormat::UserProperty + 3; // its bytes, for drawing
constexpr int kFileNameProperty = QTextFormat::UserProperty + 4; // the name= of its URL
constexpr int kFileTypeProperty = QTextFormat::UserProperty + 5; // the MIME type of its URL
QString fileDataUrl(const QString &name, const QString &type, const QByteArray &bytes);
// How long fileDataUrl's URL is for a file of `size` bytes, without making it.
qsizetype fileDataUrlLength(const QString &name, const QString &type, qint64 size);
// The file a base64 data: URL carries (its bytes only when `decode`); false for
// anything else, or broken base64.
bool parseFileDataUrl(const QString &url, LetterFile *file, bool decode = true);
// A file in a document: its data: URL and the label it shows.
QTextCharFormat fileFormat(const QString &url, const QString &label);
bool isFileFormat(const QTextFormat &format);
QString fileUrl(const QTextFormat &format);
QString fileLabel(const QTextFormat &format);
// The letter as a reply quotes it: each file is named, "📎 report.pdf", and
// left out (a reply carries no attachments, as in mail). Pictures stay.
QString withoutFiles(const QString &markdown);
// The start of a letter as a list shows it under the subject: each reference to
// a file, as ynotbit writes one ("[report.pdf][file1]"), named as the reader sees
// it, "📎 report.pdf". The definitions may be cut off there; the reference's
// name says it is a file.
QString filesAsNames(const QString &text);
// A letter with files added, as the composer writes them: a reference "[name][fileN]" to each
// after the text (on one line, after a blank one), numbered after the files the letter has, and
// its definition "[fileN]: data:..." at the end, after the letter's own.
QString withFiles(const QString &markdown, const QList<LetterFile> &files);
// A post's subject (the Feed's post box, the local API): the first line of its text that says
// anything, with the marks of Markdown that start a line (a heading, a list item, a quote) and those
// round words taken off, its spaces folded to one, cut on a word at kPostSubjectChars characters
// with "…" when it is longer. Empty when the text says nothing.
constexpr int kPostSubjectChars = 80;
QString postSubject(const QString &body);
// What postSubject starts from: the first line of the text that says anything, as plain words (the
// Markdown marks off, the spaces folded), not cut.
QString postFirstLine(const QString &body);
// A letter for a program (the local API): its text without data: URLs, and what they carried.
// Each definition "[label]: data:..." of a file or a picture is taken out; a data: URL inline in
// the text ("[x](data:...)", "![x](data:...)", PyBitmessage's <img src="data:...">) becomes a
// reference to a label of its own, "data1", "data2"... The files and pictures in `data`, the
// defined ones in the order of their definitions, then the inline ones.
struct LetterData {
    QString label; // as the text refers to it
    QString url;   // its data: URL
    bool picture = false; // shown as a picture ("![...]"), not as a file
};
QString withoutData(const QString &markdown, QList<LetterData> *data);
} // namespace bm
