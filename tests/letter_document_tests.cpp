// A letter body -> rich document -> body round trip is exact, and quoting,
// headings, lists and line breaks survive at every quote level.
#include "letter_document.h"
#include "quoting.h"
#include <QBuffer>
#include <QGuiApplication>
#include <QPainter>
#include <QUrl>
#include <QTextBlock>
#include <QTextDocument>
#include <QTextList>
#include <iostream>
#include <stdexcept>

static void require(bool ok, const char *message) {
    if (!ok)
        throw std::runtime_error(message);
}
static QString roundTrip(const QString &body) {
    QTextDocument doc;
    bm::loadLetter(&doc, body, true);
    return bm::letterMarkdown(&doc);
}
static void same(const QString &body, const char *message) {
    const auto back = roundTrip(body);
    if (back != body) {
        std::cerr << "expected:\n" << body.toStdString() << "\n--- got:\n" << back.toStdString() << "\n";
        require(false, message);
    }
}
static QTextBlock blockWith(const QTextDocument &doc, const QString &text) {
    for (auto block = doc.begin(); block.isValid(); block = block.next())
        if (block.text().contains(text))
            return block;
    return {};
}
// The pictures in a document, by their URLs (one entry per picture).
static QStringList pictures(const QTextDocument &doc) {
    QStringList urls;
    for (auto block = doc.begin(); block.isValid(); block = block.next())
        for (auto it = block.begin(); !it.atEnd(); ++it)
            if (it.fragment().charFormat().isImageFormat())
                for (int i = 0; i < it.fragment().length(); ++i)
                    urls << it.fragment().charFormat().toImageFormat().name();
    return urls;
}
// The files in a document, as "label|url" (one entry per file).
static QStringList files(const QTextDocument &doc) {
    QStringList found;
    for (auto block = doc.begin(); block.isValid(); block = block.next())
        for (auto it = block.begin(); !it.atEnd(); ++it) {
            const auto format = it.fragment().charFormat();
            if (bm::isFileFormat(format))
                for (int i = 0; i < it.fragment().length(); ++i)
                    found << bm::fileLabel(format) + '|' + bm::fileUrl(format);
        }
    return found;
}
static QString pngUrl(const QImage &image) {
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, "PNG");
    return "data:image/png;base64," + QString::fromLatin1(bytes.toBase64());
}
int main(int argc, char **argv) {
    QGuiApplication app(argc, argv);
    try {
        same("Hi Bob,\nthe second line stays a line.\n\nA new paragraph.\n\n-- \nsent by ynotbit",
             "a plain letter keeps its lines, paragraphs and signature");
        const QString markdownReply =
            "Thanks, noted.\n\n-- \nsent by ynotbit\n\nOn 29 Sep 2026, Alice wrote:\n"
            "> # Release notes\n>\n> ## What changed\n>\n> The **address book** is here.\n>\n"
            "> - contacts page\n> - one-click add\n>\n> Thanks!";
        same(markdownReply, "a reply quoting Markdown comes back exactly");
        {
            QTextDocument doc;
            bm::loadLetter(&doc, markdownReply, true);
            const auto h1 = blockWith(doc, "Release notes");
            const auto item = blockWith(doc, "contacts page");
            require(h1.blockFormat().headingLevel() == 1 && bm::blockQuoteLevel(h1) == 1,
                    "a quoted heading is a heading inside the quote");
            require(item.textList() && bm::blockQuoteLevel(item) == 1, "a quoted list is a list");
            require(!blockWith(doc, "Thanks!").textList(), "the paragraph after the list is not in it");
            require(bm::blockQuoteLevel(blockWith(doc, "Thanks, noted.")) == 0, "own words are unquoted");
        }
        same("Agreed.\n\nOn X, Bob wrote:\n> go offline\n>> What happened?\n>> They were fine.\n"
             ">>> We have zero working bootstrap addresses.",
             "nested plain quoting keeps its levels and lines");
        {
            const auto quote = bm::quoteForReply(
                "go offline\n\n" + QString(54, '-') + "\nWhat happened?\n\n" + QString(54, '-') +
                    "\nWe have zero bootstrap addresses.\nNew people are always offline.",
                "On X, Bob wrote:");
            same("Hi\n\n" + quote, "a quoted PyBitmessage thread survives the round trip");
        }
        same("1. first\n2. second\n\n- bullet\n    - nested\n\nSee [the site](https://example.com) "
             "and `code`, *italic*, ~~gone~~.",
             "numbered and nested lists, links and inline formats");
        same("Before\n\n```\nint x = 1;\nint y = 2;\n```\n\nAfter", "a code block is kept verbatim");
        same("> quoted code:\n>\n> ```\n> x = 1\n> ```", "a quoted code block keeps its quote");
        {
            QTextDocument doc;
            bm::loadLetter(&doc, "#hashtag is not a heading\n\n1) neither is this", false);
            require(bm::letterMarkdown(&doc) == "#hashtag is not a heading\n\n\\1) neither is this",
                    "plain text that looks like list syntax is escaped, and only then");
        }
        require(!roundTrip("x\n\n\\-- sent by ynotbit").contains("\\--"),
                "an older draft's escaped \"\\--\" signature is not sent escaped again");
        {
            // Pictures: made for a letter, read back, and nothing else loads.
            QImage photo(900, 600, QImage::Format_RGB32);
            {
                QPainter p(&photo);
                QLinearGradient sky(0, 0, 900, 600);
                sky.setColorAt(0, Qt::darkBlue);
                sky.setColorAt(1, QColor(250, 180, 90));
                p.fillRect(photo.rect(), sky);
                for (int i = 0; i < 300; ++i)
                    p.fillRect((i * 37) % 900, (i * 53) % 600, 9, 9, QColor::fromHsv(i % 360, 200, 200));
            }
            photo.setText("GPSPosition", "52.37N 4.89E secret");
            const auto url = bm::imageDataUrl(photo, 40000);
            require(url.startsWith("data:image/") && url.size() <= 40000,
                    "a picture is shrunk to fit its budget");
            require(!QByteArray::fromBase64(url.section(',', 1).toLatin1()).contains("secret"),
                    "the picture's metadata is left behind");
            const auto back = bm::letterImage(QUrl(url));
            require(!back.isNull() && qAbs(back.width() * 2 - back.height() * 3) <= 6,
                    "it decodes again, the same shape");
            require(bm::imageDataUrl(photo, 100).isEmpty(), "no room, no picture");
            QImage icon(32, 32, QImage::Format_ARGB32);
            icon.fill(Qt::transparent);
            QPainter(&icon).fillRect(8, 8, 16, 16, Qt::red);
            require(bm::imageDataUrl(icon, 40000).startsWith("data:image/png;"),
                    "a small transparent picture stays PNG");
            require(bm::letterImage(QUrl("https://example.com/a.png")).isNull(),
                    "a remote picture is never loaded");
            const QByteArray svg = "<svg xmlns='http://www.w3.org/2000/svg' width='9' height='9'/>";
            require(bm::letterImage(QUrl("data:image/svg+xml;base64," + svg.toBase64())).isNull() &&
                        bm::letterImage(QUrl("data:image/png;base64," + svg.toBase64())).isNull(),
                    "SVG is refused, whatever the label says");
            require(bm::letterImage(QUrl(pngUrl(QImage(5000, 8, QImage::Format_RGB32)))).isNull(),
                    "an oversized picture is refused before it is decoded");
            require(bm::letterImage(QUrl("data:image/png;base64,@@not base64@@")).isNull(),
                    "broken base64 is refused");
            require(bm::letterImageSize(QUrl(pngUrl(icon))) == QSize(32, 32),
                    "a picture's size is read from its header");
            const QUrl oversized(pngUrl(QImage(5000, 8, QImage::Format_RGB32)));
            require(!bm::letterImageSize(oversized).isValid() &&
                        !bm::letterImageSize(QUrl("https://example.com/a.png")).isValid(),
                    "...only for pictures a letter shows");
            {
                // A phone photo: stored sideways, with an EXIF orientation
                // (6: turn 90 degrees clockwise) right after the JPEG's start.
                QImage wide(40, 20, QImage::Format_RGB32);
                wide.fill(Qt::gray);
                QByteArray bytes;
                QBuffer buffer(&bytes);
                buffer.open(QIODevice::WriteOnly);
                wide.save(&buffer, "JPG");
                const QByteArray exif("\xff\xe1\x00\x22"
                                      "Exif\x00\x00MM\x00\x2a\x00\x00\x00\x08"
                                      "\x00\x01\x01\x12\x00\x03\x00\x00\x00\x01\x00\x06\x00\x00"
                                      "\x00\x00\x00\x00",
                                      36);
                bytes.insert(2, exif);
                const QUrl turned("data:image/jpeg;base64," +
                                  QString::fromLatin1(bytes.toBase64()));
                require(bm::letterImageSize(turned) == QSize(20, 40) &&
                            bm::letterImage(turned).size() == QSize(20, 40),
                        "a turned photo's size is its upright size, as it is shown");
            }

            // In a letter: by reference, the definitions at the end.
            const auto dot = pngUrl(icon);
            const QString letter = "Look:\n\n![sky][img1]\n\n-- \nsent by ynotbit\n\n[img1]: " + dot;
            same(letter, "a letter with a picture round trips, the definition at the end");
            QTextDocument doc;
            bm::loadLetter(&doc, letter, true);
            require(pictures(doc) == QStringList{dot}, "the reference becomes the picture");
            bm::loadLetter(&doc, "> On Monday, Bob wrote:\n> ![x][A]\n> [a]: " + dot, true);
            require(pictures(doc) == QStringList{dot} &&
                        bm::blockQuoteLevel(blockWith(doc, QString(QChar::ObjectReplacementCharacter))) == 1,
                    "a quoted picture resolves its definition, labels case-insensitive");
            bm::loadLetter(&doc, "Inline ![a](" + dot + ") and again ![b](" + dot + ")", true);
            require(bm::letterMarkdown(&doc) ==
                        "Inline ![a][img1] and again ![b][img1]\n\n[img1]: " + dot,
                    "inline pictures are written by reference, one definition per picture");
            bm::loadLetter(&doc, "Sun:\n\n<img src=\"" + dot + "\"/>", true);
            require(pictures(doc) == QStringList{dot}, "PyBitmessage's <img src=data:> shows too");
            bm::loadLetter(&doc, "![x](https://example.com/a.png)", true);
            require(bm::letterImage(QUrl(pictures(doc).value(0))).isNull(),
                    "a remote picture in Markdown stays unloaded");
        }
        {
            // Files: any kind, carried as data: URLs that name them, linked where they are.
            const QByteArray pdf("%PDF-1.4\n\x00\x01\x02 binary \xff\xfe tail", 28);
            const QString awkward = QString::fromUtf8("report v2;final,ok é.pdf");
            const auto url = bm::fileDataUrl(awkward, "application/pdf", pdf);
            require(url.startsWith("data:application/pdf;name=report%20v2%3Bfinal%2Cok%20%C3%A9.pdf;"
                                   "base64,"),
                    "a file's data: URL names its type and its name, the name percent-encoded");
            require(bm::fileDataUrlLength(awkward, "application/pdf", pdf.size()) == url.size(),
                    "the length of a file's URL is known before it is made");
            bm::LetterFile file;
            require(bm::parseFileDataUrl(url, &file) && file.name == awkward &&
                        file.type == "application/pdf" && file.bytes == pdf &&
                        file.size == pdf.size(),
                    "the URL gives back the name, the type and the bytes");
            require(bm::parseFileDataUrl(url, &file, false) && file.bytes.isEmpty() &&
                        file.size == pdf.size() && file.name == awkward,
                    "...and the size and name without decoding the bytes");
            require(!bm::parseFileDataUrl("https://example.com/a.pdf", &file) &&
                        !bm::parseFileDataUrl("data:text/plain,hello", &file) &&
                        !bm::parseFileDataUrl("data:application/pdf;base64,@@@", &file),
                    "only base64 data: URLs are files");
            require(bm::parseFileDataUrl(bm::fileDataUrl("empty.txt", "text/plain", {}), &file) &&
                        file.bytes.isEmpty() && file.size == 0 && file.name == "empty.txt",
                    "an empty file is a file");

            const auto zip = bm::fileDataUrl("notes.zip", "application/zip", "PK\x03\x04 zip");
            const QString letter = "Here is the report:\n\n[report.pdf][file1]\n\n-- \nsent by ynotbit"
                                   "\n\n[file1]: " + url;
            same(letter, "a letter with a file round trips, the definition at the end");
            QTextDocument doc;
            bm::loadLetter(&doc, letter, true);
            require(files(doc) == QStringList{"report.pdf|" + url} &&
                        !doc.toPlainText().contains("data:") && !doc.toPlainText().contains("[file1]"),
                    "the link becomes the file, one character, the definition gone from the text");

            QImage icon(8, 8, QImage::Format_ARGB32);
            icon.fill(Qt::red);
            const auto dot = pngUrl(icon);
            same("Look:\n\n![sky][img1]\n\n[report.pdf][file1] and [notes.zip][file2]\n\n[img1]: " + dot +
                     "\n[file1]: " + url + "\n[file2]: " + zip,
                 "pictures and files together: each numbered on its own, pictures first");

            bm::loadLetter(&doc, "Twice: [a](" + zip + ") and [b](" + zip + ")", true);
            require(files(doc) == QStringList{"a|" + zip, "b|" + zip},
                    "inline links to data: URLs are files too");
            require(bm::letterMarkdown(&doc) == "Twice: [a][file1] and [b][file1]\n\n[file1]: " + zip,
                    "one definition for a file linked twice");

            bm::loadLetter(&doc, "Hi\n\n> On Monday, Bob wrote:\n> [the notes][FILE1]\n\n[file1]: " + zip,
                           true);
            require(files(doc) == QStringList{"the notes|" + zip} &&
                        bm::blockQuoteLevel(blockWith(doc, QString(QChar::ObjectReplacementCharacter))) == 1,
                    "a quoted file resolves its definition at the end, labels case-insensitive");
            bm::loadLetter(&doc, "[not a file][nothing] and [plain brackets]", true);
            require(files(doc).isEmpty() && doc.toPlainText() == "[not a file][nothing] and [plain brackets]",
                    "brackets that link to no file stay text");

            // A name made of Markdown's own characters comes back exactly.
            const QString marks = QString::fromUtf8("a [b] *c* _d_ `e` \\f ~g~ <h> & i!.txt");
            QTextDocument made;
            QTextCursor cursor(&made);
            cursor.insertText("File: ");
            cursor.insertText(QString(QChar::ObjectReplacementCharacter),
                              bm::fileFormat(zip, marks));
            // Typed after the file: plain text, not a link, not the file again.
            cursor.insertText(" after");
            const auto written = bm::letterMarkdown(&made);
            require(written.startsWith("File: [") && written.contains("][file1] after\n\n[file1]: " + zip) &&
                        written.count("data:") == 1,
                    qPrintable("a file is written by reference, and the text after it is text: " +
                               written.left(120)));
            bm::loadLetter(&doc, written, true);
            require(files(doc) == QStringList{marks + '|' + zip},
                    qPrintable("a label with Markdown characters round trips: " + files(doc).join(", ")));

            // A name with a line break in it (a file may have one) stays one file, on one line.
            const auto broken = bm::fileDataUrl("two\nlines.txt", "text/plain", "hi");
            QTextDocument lines;
            QTextCursor(&lines).insertText(QString(QChar::ObjectReplacementCharacter),
                                           bm::fileFormat(broken, "two\nlines.txt"));
            bm::loadLetter(&doc, bm::letterMarkdown(&lines), true);
            require(files(doc) == QStringList{"two lines.txt|" + broken},
                    qPrintable("a label with a line break comes back on one line: " +
                               bm::letterMarkdown(&lines).left(80)));
            lines.clear();
            QTextCursor(&lines).insertText(QString(QChar::ObjectReplacementCharacter),
                                           bm::fileFormat(broken, QString()));
            bm::loadLetter(&doc, bm::letterMarkdown(&lines), true);
            require(files(doc).size() == 1 && !doc.toPlainText().contains("[file1]"),
                    qPrintable("...and so does a file with no label, named by its URL: " +
                               bm::letterMarkdown(&lines).left(80)));

            // An empty file is a file too.
            bm::LetterFile empty;
            require(bm::parseFileDataUrl(bm::fileDataUrl("empty.txt", "text/plain", {}), &empty) &&
                        empty.bytes.isEmpty() && empty.size == 0 && empty.name == "empty.txt",
                    "an empty file is carried, and read back empty");
            bm::loadLetter(&doc, "[empty.txt][file1]\n\n[file1]: " +
                                     bm::fileDataUrl("empty.txt", "text/plain", {}), true);
            require(files(doc).size() == 1, "...and shows as a file");

            // A reply names the files and leaves their bytes out; pictures stay.
            const auto reply = bm::withoutFiles("See [report.pdf][file1], [x](" + zip + ") and ![sky][img1]"
                                                "\n\n> [old.pdf][file2]\n\n[img1]: " + dot +
                                                "\n[file1]: " + url + "\n> [file2]: " + zip);
            require(!reply.contains("base64") || reply.count("base64") == 1,
                    "test sanity: only the picture's data is left");
            require(reply.contains(QString::fromUtf8("See 📎 report.pdf, 📎 x and ![sky][img1]")) &&
                        reply.contains(QString::fromUtf8("> 📎 old.pdf")) &&
                        reply.contains("[img1]: " + dot) && !reply.contains("[file1]") &&
                        !reply.contains("[file2]") && !reply.contains("application/"),
                    qPrintable("a reply names the files, without them: " + reply.left(200)));

            // The line under a subject in a list: the start of the letter, its definitions maybe
            // cut off. A reference to a file, as ynotbit writes one, is named all the same.
            require(bm::filesAsNames("See [report v2.pdf][file1] and [a\\_b \\[1\\].txt][FILE12], "
                                     "[the site][1], ![sky][img1], \\[x][file3]") ==
                        QString::fromUtf8("See 📎 report v2.pdf and 📎 a_b [1].txt, [the site][1], "
                                          "![sky][img1], \\[x][file3]"),
                    qPrintable("a preview names the files: " +
                               bm::filesAsNames("See [report v2.pdf][file1] and [a\\_b \\[1\\].txt]"
                                                "[FILE12], [the site][1], ![sky][img1], "
                                                "\\[x][file3]")));
        }
        std::cout << "PASS: letter document round trips (plain, quoted Markdown, nesting, lists, code)\n";
        return 0;
    } catch (const std::exception &e) {
        std::cerr << "FAIL: " << e.what() << "\n";
        return 1;
    }
}
