// Pictures in a letter view: sized before layout, decoded once whichever view
// shows them, kept at the screen's resolution, and bounded in memory. Runs at
// a device pixel ratio of 2 (QT_SCALE_FACTOR=2), as on a Retina screen.
#include "letter_render.h"
#include <QAbstractTextDocumentLayout>
#include <QApplication>
#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMimeData>
#include <QPainter>
#include <QSet>
#include <QTemporaryDir>
#include <QTextBlock>
#include <QTextLayout>
#include <iostream>
#include <memory>
#include <stdexcept>
#ifdef Q_OS_MACOS
#include <sys/xattr.h>
#endif
#ifdef Q_OS_WIN
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

static void require(bool ok, const char *message) {
    if (!ok)
        throw std::runtime_error(message);
}
static QString dataUrl(const QImage &image, const char *format, const char *type) {
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, format);
    return QString("data:%1;base64,").arg(type) + QString::fromLatin1(bytes.toBase64());
}
// The pictures' formats in a document, one per picture.
static QList<QTextImageFormat> pictures(const QTextDocument *doc) {
    QList<QTextImageFormat> formats;
    for (auto block = doc->begin(); block.isValid(); block = block.next())
        for (auto it = block.begin(); !it.atEnd(); ++it)
            if (it.fragment().charFormat().isImageFormat())
                formats << it.fragment().charFormat().toImageFormat();
    return formats;
}
static QPixmap shown(const QTextDocument *doc, const QTextImageFormat &picture) {
    return doc->resource(QTextDocument::ImageResource, QUrl(picture.name())).value<QPixmap>();
}
// A read-only letter view, as the reader, the feed and the letter window use.
struct View {
    bm::LetterView view;
    explicit View(int width) {
        view.setDocument(new bm::SafeDocument(&view));
        view.resize(width, 600);
        view.show();
    }
    void show(const QString &letter) {
        bm::renderBody(&view, letter, bm::BodyView::Markdown);
        view.document()->size(); // laid out
    }
    void paint() {
        view.grab();
    }
};
static bool hasColor(const QImage &image, QColor color) {
    for (int y = 0; y < image.height(); ++y)
        for (int x = 0; x < image.width(); ++x)
            if (image.pixelColor(x, y) == color)
                return true;
    return false;
}
static QString letterWith(const QString &url) {
    return "From the hill:\n\n![harbour][img1]\n\nMore next week.\n\n[img1]: " + url;
}

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    try {
        require(qGuiApp->devicePixelRatio() == 2, "test sanity: a Retina-sized screen");
        QImage photo(1200, 900, QImage::Format_RGB32);
        {
            QPainter p(&photo);
            QLinearGradient sky(0, 0, 1200, 900);
            sky.setColorAt(0, Qt::darkBlue);
            sky.setColorAt(1, QColor(250, 180, 90));
            p.fillRect(photo.rect(), sky);
        }
        const auto photoUrl = dataUrl(photo, "JPG", "image/jpeg");

        View reader(900);
        int decodes = bm::pictureDecodes();
        reader.show(letterWith(photoUrl));
        auto formats = pictures(reader.view.document());
        require(formats.size() == 1 && formats[0].width() == 640 && formats[0].height() == 480,
                "a picture is sized before layout: no wider than a comfortable column");
        require(!formats[0].name().startsWith("data:") && formats[0].name().size() < 100,
                "a shown picture goes by a short name, not its data: URL");
        require(bm::pictureDecodes() == decodes,
                "laying out a letter decodes none of its pictures");

        reader.paint();
        require(bm::pictureDecodes() == decodes + 1, "painting a picture decodes it");
        reader.paint();
        reader.paint();
        require(bm::pictureDecodes() == decodes + 1, "painting it again decodes nothing");
        View feed(900);
        feed.show(letterWith(photoUrl));
        feed.paint();
        require(bm::pictureDecodes() == decodes + 1,
                "another view showing the same picture decodes nothing");

        const auto pixmap = shown(reader.view.document(), formats[0]);
        require(pixmap.size() == QSize(1280, 960) && pixmap.devicePixelRatio() == 2,
                "a picture is kept at the screen's resolution: 640x480 points, 1280x960 pixels");

        reader.view.resize(420, 600);
        const auto document = reader.view.document();
        const int room = int(document->textWidth() - 2 * document->documentMargin());
        formats = pictures(document);
        require(room < 640 && formats[0].width() == room &&
                    qAbs(formats[0].height() - room * 3 / 4) <= 1,
                "a narrow column shrinks a picture, keeping its shape");
        require(shown(document, formats[0]).width() == 2 * room, "...at the screen's resolution");
        reader.view.resize(900, 600);
        require(pictures(document)[0].width() == 640, "a wide column gives it back its size");
        const auto shortName = pictures(document)[0].name();
        reader.show("The next letter, no pictures.");
        const auto stand = [document](const QString &name) {
            return document->resource(QTextDocument::ImageResource, QUrl(name))
                .value<QPixmap>()
                .toImage();
        };
        require(stand(shortName) == stand("https://example.com/a.png"),
                "the next letter forgets the last one's pictures: a placeholder stands in");

        // The composer keeps the letter's data: URLs, as it writes them out.
        bm::SafeDocument composer;
        decodes = bm::pictureDecodes();
        const auto first = composer.resource(QTextDocument::ImageResource, QUrl(photoUrl));
        const auto again = composer.resource(QTextDocument::ImageResource, QUrl(photoUrl));
        require(!first.value<QPixmap>().isNull() && bm::pictureDecodes() <= decodes + 1 &&
                    again.value<QPixmap>().cacheKey() == first.value<QPixmap>().cacheKey(),
                "a picture by its data: URL is decoded once too");

        // A picture by a local path or file: URL is never loaded, in the
        // reader or the composer: a placeholder stands in, as for a remote one.
        QTemporaryDir dir;
        QImage red(60, 60, QImage::Format_RGB32);
        red.fill(Qt::red);
        const auto file = dir.filePath("red.png");
        require(red.save(file), "test sanity: a local picture");
        View local(400);
        local.show("By path: ![a](" + file + ")\n\nBy URL: ![b](" +
                   QUrl::fromLocalFile(file).toString() + ")");
        require(!hasColor(local.view.grab().toImage(), Qt::red),
                "a letter never shows a local file, by path or file: URL");
        require(
            composer.resource(QTextDocument::ImageResource, QUrl::fromLocalFile(file))
                    .value<QPixmap>()
                    .toImage() ==
                composer.resource(QTextDocument::ImageResource, QUrl("https://example.com/a.png"))
                    .value<QPixmap>()
                    .toImage(),
            "...refused just like a remote picture");
        // Many pictures: the least recently shown make way, so memory stays
        // bounded. 61 photos at 1280x960 pixels would take 300 MB.
        View many(900);
        const auto colored = [](int i) {
            QImage image(640, 480, QImage::Format_RGB32);
            image.fill(QColor::fromHsv(i * 6 % 360, 200, 200 - i % 50));
            return dataUrl(image, "PNG", "image/png");
        };
        many.show(letterWith(colored(0)));
        many.paint();
        decodes = bm::pictureDecodes();
        for (int i = 1; i <= 60; ++i) {
            many.show(letterWith(colored(i)));
            many.paint();
        }
        many.show(letterWith(colored(0)));
        many.paint();
        require(bm::pictureDecodes() == decodes + 61,
                "a picture shown long ago is decoded again: they are not all kept");
        {
            // Files: one character of the letter, drawn as a chip that links to the file.
            const QByteArray pdf("%PDF-1.4 a small report\n");
            const auto pdfUrl = bm::fileDataUrl("Q3 report.pdf", "application/pdf", pdf);
            const QString withFile = "The report:\n\n[Q3 report.pdf][file1]\n\n[file1]: " + pdfUrl;
            require(bm::detectBodyView("Report", withFile) == bm::BodyView::Markdown &&
                        bm::detectBodyView("x", "a\n\n[file1]: " + pdfUrl) == bm::BodyView::Markdown,
                    "a letter with a file opens as Markdown");
            View files(600);
            files.show(withFile);
            const auto doc = files.view.document();
            QTextCharFormat chip;
            QTextBlock chipBlock;
            for (auto block = doc->begin(); block.isValid(); block = block.next())
                for (auto it = block.begin(); !it.atEnd(); ++it)
                    if (bm::isFileFormat(it.fragment().charFormat())) {
                        chip = it.fragment().charFormat();
                        chipBlock = block;
                    }
            require(chipBlock.isValid() && chip.isAnchor() &&
                        bm::isFileLink(QUrl(chip.anchorHref())) &&
                        chip.toolTip().contains("Q3 report.pdf"),
                    "the reader shows a file as a link to it, its name in the tip");
            require(!files.view.toPlainText().contains("data:") &&
                        !files.view.toPlainText().contains("[file1]"),
                    "...not its base64, nor the reference");
            const auto box = doc->documentLayout()->blockBoundingRect(chipBlock);
            const auto line = chipBlock.layout()->lineAt(0);
            require(line.height() >= 24 && line.height() <= 60 && line.naturalTextWidth() > 100 &&
                        line.naturalTextWidth() < 600,
                    qPrintable(QString("the file is a chip a line tall, as wide as its name "
                                       "(%1 x %2)")
                                   .arg(line.naturalTextWidth())
                                   .arg(line.height())));
            const auto drawn = files.view.grab().toImage();
            QSet<QRgb> colours;
            const QRect chipArea =
                QRectF(box.left() + line.x(), box.top() + line.y(), line.naturalTextWidth(),
                       line.height())
                    .toRect()
                    .translated(files.view.viewport()->pos());
            for (int y = chipArea.top() * 2; y < chipArea.bottom() * 2; ++y)
                for (int x = chipArea.left() * 2; x < chipArea.right() * 2; ++x)
                    if (drawn.valid(x, y))
                        colours.insert(drawn.pixel(x, y));
            require(colours.size() > 3, "...and something is drawn there");

            bm::LetterFile linked;
            require(bm::linkedFile(doc, QUrl(chip.anchorHref()), &linked) && linked.bytes == pdf &&
                        linked.name == "Q3 report.pdf" && linked.type == "application/pdf",
                    "the link gives the file, whole, under its name");
            require(!bm::linkedFile(doc, QUrl("ynotbit-file:7"), &linked) &&
                        !bm::linkedFile(doc, QUrl("https://example.com/a.pdf"), &linked),
                    "...and nothing for a link to no file");

            const auto named = [](const QString &name, const QString &label, const QString &type) {
                bm::LetterFile file;
                file.name = name;
                file.type = type;
                return bm::savedFileName(file, label);
            };
            require(named("../../etc/passwd", "", "") == "passwd" &&
                        named("a/b\\c.txt", "", "text/plain") == "c.txt" &&
                        named(".profile.txt", "", "text/plain") == "profile.txt" &&
                        named("CON", "", "") == "_CON" &&
                        named("nul.tar", "", "application/x-tar") == "_nul.tar" &&
                        named(QString::fromLatin1("a:b*c?\x01.txt"), "", "text/plain") == "a_b_c_.txt",
                    "a saved file's name: no folders, no hidden or reserved names");
            require(named(QString("invoice") + QChar(0x202E) + "fdp.exe", "", "") ==
                            "invoicefdp.exe" &&
                        named(QString("a") + QChar(0x200B) + "b.txt", "", "") == "ab.txt",
                    "...nor the marks that turn text round, which would hide its real extension");
            require(named(QString("x") + QChar(0x200D) + "y.txt", "", "") ==
                            QString("x") + QChar(0x200D) + "y.txt" &&
                        named(QString("a") + QChar(0x200C) + "b.txt", "", "") ==
                            QString("a") + QChar(0x200C) + "b.txt",
                    "...but the joiners that emoji and some scripts (Persian, Hindi) need stay");
            {
                // A letter may label a file as one thing and name it another: it shows as what a
                // click saves.
                View lying(600);
                lying.show("[holiday.jpg][file1]\n\n[file1]: " +
                           bm::fileDataUrl("holiday.exe", "application/octet-stream", pdf));
                QTextCharFormat shown;
                for (auto it = lying.view.document()->begin().begin(); !it.atEnd(); ++it)
                    if (bm::isFileFormat(it.fragment().charFormat()))
                        shown = it.fragment().charFormat();
                require(bm::fileShownName(shown) == "holiday.exe" &&
                            shown.toolTip().contains("holiday.exe") &&
                            !shown.toolTip().contains("holiday.jpg"),
                        qPrintable("a file shows under the name it is saved under: " +
                                   shown.toolTip()));
            }
            require(named("", "the notes", "application/pdf") == "the notes.pdf" &&
                        named("", "", "application/zip") == "file.zip" &&
                        named("archive.tar.gz", "x", "application/gzip") == "archive.tar.gz",
                    "...never empty, the label when the letter names none, an extension from the "
                    "type when it has none");

            {
                bm::LetterFile none;
                none.name = "empty.txt";
                none.type = "text/plain";
                std::unique_ptr<QMimeData> out(bm::fileDragData(none));
                require(out && out->urls().size() == 1 &&
                            QFileInfo(out->urls()[0].toLocalFile()).fileName() == "empty.txt" &&
                            QFileInfo(out->urls()[0].toLocalFile()).isFile() &&
                            QFileInfo(out->urls()[0].toLocalFile()).size() == 0,
                        "an empty file drags out as an empty file");
            }
            std::unique_ptr<QMimeData> drag(bm::fileDragData(linked));
            require(drag && drag->urls().size() == 1 && drag->urls()[0].isLocalFile() &&
                        QFileInfo(drag->urls()[0].toLocalFile()).fileName() == "Q3 report.pdf",
                    "dragging a file out gives the one file, under its name");
            const auto dragged = drag->urls()[0].toLocalFile();
            QFile copy(dragged);
            require(copy.open(QIODevice::ReadOnly) && copy.readAll() == pdf, "...with its bytes");
#ifdef Q_OS_MACOS
            require(getxattr(QFile::encodeName(dragged).constData(), "com.apple.quarantine", nullptr,
                             0, 0, 0) > 0,
                    "...marked as from the Internet");
#endif
#ifdef Q_OS_WIN
            const auto stream = QDir::toNativeSeparators(dragged) + ":Zone.Identifier";
            const HANDLE mark = CreateFileW(reinterpret_cast<const wchar_t *>(stream.utf16()),
                                            GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                            FILE_ATTRIBUTE_NORMAL, nullptr);
            require(mark != INVALID_HANDLE_VALUE, "...marked as from the Internet");
            CloseHandle(mark);
#endif
        }
        std::cout << "PASS: pictures are sized up front, decoded once, kept at screen resolution\n";
        return 0;
    } catch (const std::exception &e) {
        std::cerr << "FAIL: " << e.what() << "\n";
        return 1;
    }
}
