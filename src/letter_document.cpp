#include "letter_document.h"
#include "quoting.h"
#include <QBuffer>
#include <QImageReader>
#include <QPainter>
#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextDocumentFragment>
#include <QTextList>
#include <QUrl>
#include <functional>

namespace bm {
namespace {
constexpr QChar kLineBreak(0x2028); // a line break inside one paragraph
const auto kFeatures = QTextDocument::MarkdownFeatures(QTextDocument::MarkdownDialectGitHub |
                                                        QTextDocument::MarkdownNoHTML);

bool isFence(const QString &line) {
    const auto t = line.trimmed();
    return t.startsWith("```") || t.startsWith("~~~");
}
// Lines that start something of their own rather than continue a paragraph.
bool startsBlock(const QString &line) {
    // List markers at any indent (nested items); the rest at up to 3 spaces.
    static const QRegularExpression block(
        "^(\\s*([-*+]\\s|\\d+[.)]\\s)| {0,3}(#{1,6}(\\s|$)|>|```|~~~|\\||[-=_*]{3,}\\s*$))");
    return line.trimmed().isEmpty() || block.match(line).hasMatch();
}
bool isHeading(const QString &line) {
    static const QRegularExpression heading("^ {0,3}#{1,6}(\\s|$)");
    return heading.match(line).hasMatch();
}
// Email-style line breaks: every newline inside a paragraph (or list item)
// becomes a U+2028 line break, which Qt's Markdown import keeps.
QString withLineBreaks(const QString &markdown) {
    const auto lines = markdown.split('\n');
    QStringList out;
    bool fenced = false;
    for (int i = 0; i < lines.size(); ++i) {
        const auto &line = lines[i];
        if (isFence(line))
            fenced = !fenced;
        const bool joinNext = !fenced && !isFence(line) && !line.trimmed().isEmpty() &&
                              !isHeading(line) && i + 1 < lines.size() &&
                              !startsBlock(lines[i + 1]);
        if (!out.isEmpty() && out.last().endsWith(kLineBreak))
            out.last() += line;
        else
            out << line;
        if (joinNext)
            out.last() += kLineBreak;
    }
    return out.join('\n');
}
// One run of lines at a single quote level, markers already removed.
void insertRun(QTextDocument *doc, QTextCursor &cursor, bool &first, int level,
               const QString &text, bool markdown) {
    if (text.trimmed().isEmpty())
        return;
    if (!first) {
        cursor.movePosition(QTextCursor::End);
        cursor.insertBlock(QTextBlockFormat(), QTextCharFormat());
    }
    first = false;
    const int start = cursor.block().blockNumber();
    if (markdown) {
        QTextDocument part;
        part.setMarkdown(withLineBreaks(text), kFeatures);
        const auto head = part.begin();
        const auto headFormat = head.blockFormat();
        const bool headInList = head.textList() != nullptr;
        const auto headList = headInList ? head.textList()->format() : QTextListFormat();
        const bool listContinues = head.textList() && head.next().isValid() &&
                                   head.next().textList() == head.textList();
        cursor.insertFragment(QTextDocumentFragment(&part));
        // The first parsed block merges into the (empty) block at the cursor
        // and takes its format; give it back its own, list included.
        auto startBlock = doc->findBlockByNumber(start);
        QTextCursor(startBlock).setBlockFormat(headFormat);
        if (headInList) {
            if (listContinues && startBlock.next().textList())
                startBlock.next().textList()->add(startBlock);
            else
                QTextCursor(startBlock).createList(headList);
        }
    } else {
        // Plain text: paragraphs at blank lines, lines kept as line breaks.
        QStringList paragraph;
        bool firstParagraph = true;
        auto flush = [&] {
            if (paragraph.isEmpty())
                return;
            if (!firstParagraph)
                cursor.insertBlock(QTextBlockFormat(), QTextCharFormat());
            cursor.insertText(paragraph.join(kLineBreak));
            paragraph.clear();
            firstParagraph = false;
        };
        for (const auto &line : text.split('\n')) {
            if (line.trimmed().isEmpty())
                flush();
            else
                paragraph << line;
        }
        flush();
    }
    for (auto block = doc->findBlockByNumber(start); block.isValid(); block = block.next())
        setQuoteLevel(block, level);
}
bool isCodeBlock(const QTextBlock &block) {
    const auto format = block.blockFormat();
    return format.hasProperty(QTextFormat::BlockCodeFence) ||
           format.hasProperty(QTextFormat::BlockCodeLanguage);
}
bool isRule(const QTextBlock &block) {
    return block.blockFormat().hasProperty(QTextFormat::BlockTrailingHorizontalRulerWidth);
}
// "--" alone, or "--" then a line break: the "-- " signature delimiter.
bool isSignatureDelimiter(const QTextBlock &block) {
    const auto text = block.text();
    return blockQuoteLevel(block) == 0 &&
           (text.trimmed() == "--" || text.startsWith("--" + QString(kLineBreak)) ||
            text.startsWith("-- " + QString(kLineBreak)));
}
const QString kFileScheme = QStringLiteral("ynotbit-file:");
// Text as the text of a Markdown link: one line, Markdown's own characters
// escaped, so that the reader gets back exactly this text.
QString linkText(QString text) {
    text.replace(kLineBreak, ' ').replace('\n', ' ');
    QString out;
    out.reserve(text.size() + 8);
    for (const QChar c : std::as_const(text)) {
        if (QStringView(u"\\`*_[]<>&~!").contains(c))
            out += '\\';
        out += c;
    }
    return out;
}
// Inline formatting as Markdown. Spaces at a fragment's edges stay outside
// the markers ("** bold **" would not parse).
// Pictures become references ("![alt][img2]") and files too ("[name][file1]");
// images and files collect their data: URLs, written as definitions at the end
// of the letter.
QString inlineMarkdown(const QTextBlock &block, const QString &continuation,
                       QStringList &images, QStringList &files) {
    const bool heading = block.blockFormat().headingLevel() > 0;
    QString out;
    for (auto it = block.begin(); !it.atEnd(); ++it) {
        const auto fragment = it.fragment();
        if (!fragment.isValid())
            continue;
        auto text = fragment.text();
        const auto format = fragment.charFormat();
        if (isFileFormat(format)) {
            const auto url = fileUrl(format);
            if (!url.startsWith("data:", Qt::CaseInsensitive))
                continue;
            auto label = fileLabel(format).simplified();
            if (label.isEmpty()) {
                LetterFile file;
                parseFileDataUrl(url, &file, false);
                label = file.name.isEmpty() ? QStringLiteral("file") : file.name;
            }
            if (!files.contains(url))
                files << url;
            const auto reference =
                '[' + linkText(label) + "][file" + QString::number(files.indexOf(url) + 1) + ']';
            // Identical files side by side share one fragment.
            for (int i = 0; i < text.size(); ++i)
                out += reference;
            continue;
        }
        if (format.isImageFormat()) {
            const auto image = format.toImageFormat();
            const auto url = image.name();
            if (!url.startsWith("data:", Qt::CaseInsensitive))
                continue;
            auto alt = image.property(QTextFormat::ImageAltText).toString();
            static const QRegularExpression unsafe("[\\[\\]\\n\\x{2028}]");
            alt.remove(unsafe);
            if (!images.contains(url))
                images << url;
            const auto reference =
                "![" + alt + "][img" + QString::number(images.indexOf(url) + 1) + ']';
            // Identical pictures side by side share one fragment.
            for (int i = 0; i < text.size(); ++i)
                out += reference;
            continue;
        }
        int lead = 0, trail = 0;
        while (lead < text.size() && text[lead].isSpace())
            ++lead;
        while (trail < text.size() - lead && text[text.size() - 1 - trail].isSpace())
            ++trail;
        auto core = text.mid(lead, text.size() - lead - trail);
        if (!core.isEmpty()) {
            if (format.fontFixedPitch() || format.fontFamilies().toStringList().contains("monospace"))
                core = '`' + core + '`';
            if (format.fontStrikeOut())
                core = "~~" + core + "~~";
            if (format.fontItalic())
                core = '*' + core + '*';
            if (!heading && format.fontWeight() >= QFont::Bold)
                core = "**" + core + "**";
            // A reader's link to a file it shows is not the letter's.
            if (format.isAnchor() && !format.anchorHref().isEmpty() &&
                !format.anchorHref().startsWith(kFileScheme))
                core = '[' + core + "](" + format.anchorHref() + ')';
        }
        out += text.left(lead) + core + text.right(trail);
    }
    return out.replace(kLineBreak, '\n' + continuation);
}
// The links inlineImageReferences made for files ("ynotbit-file:N"), each
// turned into the one character of its file.
void makeFileObjects(QTextDocument *doc, const QStringList &urls) {
    struct Link {
        int start, end;
        QString href, label;
    };
    QList<Link> links;
    for (auto block = doc->begin(); block.isValid(); block = block.next())
        for (auto it = block.begin(); !it.atEnd(); ++it) {
            const auto fragment = it.fragment();
            const auto format = fragment.charFormat();
            const auto href = format.anchorHref();
            if (!fragment.isValid() || !format.isAnchor() || !href.startsWith(kFileScheme))
                continue;
            // A label in several formats is several fragments of one link.
            if (!links.isEmpty() && links.last().href == href &&
                links.last().end == fragment.position()) {
                links.last().end += fragment.length();
                links.last().label += fragment.text();
            } else {
                links << Link{fragment.position(), fragment.position() + fragment.length(), href,
                              fragment.text()};
            }
        }
    QTextCursor cursor(doc);
    for (auto link = links.crbegin(); link != links.crend(); ++link) {
        bool ok = false;
        const int index = link->href.mid(kFileScheme.size()).toInt(&ok);
        if (!ok || index < 0 || index >= urls.size())
            continue;
        auto label = QString(link->label).replace(kLineBreak, ' ').simplified();
        if (label.isEmpty()) {
            LetterFile file;
            parseFileDataUrl(urls[index], &file, false);
            label = file.name.isEmpty() ? QStringLiteral("file") : file.name;
        }
        cursor.setPosition(link->start);
        cursor.setPosition(link->end, QTextCursor::KeepAnchor);
        cursor.insertText(QString(QChar::ObjectReplacementCharacter), fileFormat(urls[index], label));
    }
}
} // namespace

QColor quoteColor(int level) {
    static const QColor colors[] = {"#4a8fd6", "#3fa46a", "#c98a1e", "#9a63c9"};
    return colors[(qMax(level, 1) - 1) % 4];
}
int blockQuoteLevel(const QTextBlock &block) {
    return block.blockFormat().intProperty(QTextFormat::BlockQuoteLevel);
}
void setQuoteLevel(QTextBlock block, int level) {
    auto format = block.blockFormat();
    format.setProperty(QTextFormat::BlockQuoteLevel, level);
    format.setLeftMargin(level * kQuoteIndent + (level ? 6 : 0));
    if (level) {
        auto tint = quoteColor(level);
        tint.setAlpha(22);
        format.setBackground(tint);
    } else {
        format.clearBackground();
    }
    QTextCursor(block).setBlockFormat(format);
}
void loadLetter(QTextDocument *doc, const QString &body, bool markdown) {
    doc->clear();
    QTextCursor cursor(doc);
    bool first = true;
    QStringList run;
    int runLevel = -1;
    auto flush = [&] {
        if (runLevel >= 0)
            insertRun(doc, cursor, first, runLevel, run.join('\n'), markdown);
        run.clear();
    };
    QStringList files;
    const auto source = markdown ? inlineImageReferences(normalizeQuotes(body), &files)
                                 : normalizeQuotes(body);
    for (const auto &line : source.split('\n')) {
        int length = 0;
        const int level = quoteLevel(line, &length);
        // A blank line between two quoted runs belongs to neither.
        if (level == 0 && line.trimmed().isEmpty() && runLevel > 0) {
            run << QString();
            continue;
        }
        if (level != runLevel) {
            flush();
            runLevel = level;
        }
        run << line.mid(length);
    }
    flush();
    if (!files.isEmpty())
        makeFileObjects(doc, files);
    doc->clearUndoRedoStacks();
}
QString letterMarkdown(const QTextDocument *doc) {
    QStringList out, images, files;
    QTextBlock previous;
    bool fenced = false;
    for (auto block = doc->begin(); block.isValid(); block = block.next()) {
        const int level = blockQuoteLevel(block);
        const QString quote = level ? QString(level, '>') + ' ' : QString();
        const bool code = isCodeBlock(block);
        if (fenced && !code) {
            out << QString(blockQuoteLevel(previous), '>') + (blockQuoteLevel(previous) ? " " : "") +
                       "```";
            fenced = false;
        }
        if (previous.isValid() && !(code && fenced)) {
            // List items follow each other tightly, nested levels included
            // (each nesting level is its own Qt list).
            const auto list = block.textList(), previousList = previous.textList();
            const bool sameList = list && previousList &&
                                  (list == previousList ||
                                   list->format().indent() != previousList->format().indent());
            // A bare "--" block (older drafts) runs straight into its signature
            // text; stepping into a deeper quote needs no gap ("text\n> quote"),
            // but stepping back out does, or the text would join the quote.
            const bool bareDelimiter = previous.text().trimmed() == "--" &&
                                       blockQuoteLevel(previous) == 0;
            if (!sameList && !bareDelimiter && level <= blockQuoteLevel(previous)) {
                const int shared = qMin(level, blockQuoteLevel(previous));
                out << QString(shared, '>');
            }
        }
        if (code) {
            if (!fenced) {
                out << quote + "```" + block.blockFormat().stringProperty(QTextFormat::BlockCodeLanguage);
                fenced = true;
            }
            for (const auto &line : block.text().split(kLineBreak))
                out << quote + line;
        } else if (isRule(block)) {
            out << quote + "---";
        } else if (isSignatureDelimiter(block)) {
            auto text = block.text();
            text.replace(QRegularExpression("^-- ?"), "-- ");
            if (text.trimmed() == "--")
                text = "-- ";
            out << text.replace(kLineBreak, '\n');
        } else {
            QString prefix = quote;
            QString continuation = quote;
            if (const int heading = block.blockFormat().headingLevel()) {
                prefix += QString(heading, '#') + ' ';
            } else if (auto list = block.textList()) {
                const auto indent = QString((qMax(list->format().indent(), 1) - 1) * 4, ' ');
                const auto marker =
                    list->format().style() == QTextListFormat::ListDecimal
                        ? QString::number(list->itemNumber(block) + 1) + ". "
                        : QString("- ");
                prefix += indent + marker;
                continuation += indent + QString(marker.size(), ' ');
            }
            auto text = inlineMarkdown(block, continuation, images, files);
            // A paragraph that happens to start like Markdown syntax.
            static const QRegularExpression looksLikeSyntax("^(#{1,6}\\s|>|[-*+]\\s|\\d+[.)]\\s)");
            if (prefix == quote && looksLikeSyntax.match(text).hasMatch())
                text.prepend('\\');
            out << prefix + text;
        }
        previous = block;
    }
    if (fenced)
        out << QString(blockQuoteLevel(previous), '>') + (blockQuoteLevel(previous) ? " " : "") + "```";
    while (!out.isEmpty() && out.last().trimmed().isEmpty())
        out.removeLast();
    if (!images.isEmpty() || !files.isEmpty()) {
        out << QString();
        for (int i = 0; i < images.size(); ++i)
            out << "[img" + QString::number(i + 1) + "]: " + images[i];
        for (int i = 0; i < files.size(); ++i)
            out << "[file" + QString::number(i + 1) + "]: " + files[i];
    }
    return out.join('\n');
}
namespace {
const QStringList kImageTypes{"image/png", "image/jpeg", "image/jpg", "image/gif", "image/webp"};
const QList<QByteArray> kImageFormats{"png", "jpeg", "gif", "webp"};
// Comfortably more than one Bitmessage object carries.
constexpr qsizetype kMaxImageUrl = 400 * 1024;
QString referenceLabel(const QString &label) {
    return label.simplified().toCaseFolded();
}
} // namespace
namespace {
// Sets reader up on a picture's bytes if the URL carries one a letter may
// show; only the header is read.
bool openLetterImage(const QUrl &url, QByteArray &bytes, QBuffer &buffer, QImageReader &reader) {
    if (url.scheme().compare("data", Qt::CaseInsensitive) != 0)
        return false;
    const auto spec = url.path(QUrl::FullyDecoded);
    const auto comma = spec.indexOf(',');
    if (comma < 0 || spec.size() > kMaxImageUrl)
        return false;
    const auto header = spec.left(comma).toLower().split(';');
    if (!kImageTypes.contains(header.first().trimmed()) || !header.contains("base64"))
        return false;
    auto decoded = QByteArray::fromBase64Encoding(spec.mid(comma + 1).toLatin1(),
                                                  QByteArray::AbortOnBase64DecodingErrors);
    if (!decoded)
        return false;
    bytes = std::move(*decoded);
    buffer.setBuffer(&bytes);
    reader.setDevice(&buffer);
    reader.setDecideFormatFromContent(true);
    // The declared type is only a label: what decodes is decided by the bytes,
    // and only the raster formats above (never SVG) are accepted.
    if (!reader.canRead() || !kImageFormats.contains(reader.format()))
        return false;
    const auto size = reader.size();
    if (!size.isValid() || size.width() > kMaxLetterImageSide ||
        size.height() > kMaxLetterImageSide)
        return false;
    reader.setAutoTransform(true);
    return true;
}
} // namespace
QImage letterImage(const QUrl &url) {
    QByteArray bytes;
    QBuffer buffer;
    QImageReader reader;
    return openLetterImage(url, bytes, buffer, reader) ? reader.read() : QImage();
}
QSize letterImageSize(const QUrl &url) {
    QByteArray bytes;
    QBuffer buffer;
    QImageReader reader;
    if (!openLetterImage(url, bytes, buffer, reader))
        return {};
    auto size = reader.size();
    if (reader.transformation() & QImageIOHandler::TransformationRotate90)
        size.transpose();
    return size;
}
QString imageDataUrl(const QImage &source, int budget) {
    if (source.isNull() || budget <= 0)
        return {};
    // No larger than a reading pane shows anyway.
    QSize size = source.size().scaled(1600, 1600, Qt::KeepAspectRatio).boundedTo(source.size());
    bool transparent = source.hasAlphaChannel();
    const auto fits = [budget](const QByteArray &bytes, const char *type) {
        return qsizetype(strlen(type)) + 13 + (bytes.size() + 2) / 3 * 4 <= budget;
    };
    const auto url = [](const QByteArray &bytes, const char *type) {
        return QString("data:%1;base64,%2").arg(type, QString::fromLatin1(bytes.toBase64()));
    };
    while (size.width() >= 16 && size.height() >= 16) {
        // Redrawn onto a fresh image: nothing of the original file (EXIF,
        // location, comments) comes along.
        QImage image(size, transparent ? QImage::Format_ARGB32 : QImage::Format_RGB32);
        image.fill(transparent ? Qt::transparent : Qt::white);
        {
            QPainter painter(&image);
            painter.setRenderHint(QPainter::SmoothPixmapTransform);
            painter.drawImage(QRect(QPoint(), size), source);
        }
        const auto encode = [&image](const char *format, int quality) {
            QByteArray bytes;
            QBuffer buffer(&bytes);
            buffer.open(QIODevice::WriteOnly);
            image.save(&buffer, format, quality);
            return bytes;
        };
        // Lossless when it fits (drawings, screenshots); else a photo's JPEG.
        if (const auto png = encode("PNG", -1); fits(png, "image/png"))
            return url(png, "image/png");
        if (transparent) {
            transparent = false; // a white background, then try again as a photo
            continue;
        }
        for (int quality : {85, 75, 60, 45})
            if (const auto jpeg = encode("JPEG", quality); fits(jpeg, "image/jpeg"))
                return url(jpeg, "image/jpeg");
        size = size * 3 / 4;
    }
    return {};
}
namespace {
// "[label]: data:..." on a line of its own, at any quote level.
const QRegularExpression &dataDefinition() {
    static const QRegularExpression definition(
        "^ {0,3}\\[([^\\]\\n]+)\\]:[ \\t]*<?(data:[^\\s>]+)>?[ \\t]*$");
    return definition;
}
// A link to a file by reference: "[text][label]", "[text][]" or "[text]" (its
// text the label), the text Markdown-escaped. Not a picture's "![", nor an
// escaped "\[", nor the label part of a reference ("![alt][label]"), nor an
// inline link's "[text](", nor a definition's "[label]:".
const QRegularExpression &fileReference() {
    static const QRegularExpression reference(
        "(?<![!\\\\\\]])\\[((?:\\\\.|[^\\\\\\[\\]\\n])*)\\](?:\\[([^\\]\\n]*)\\])?(?![(:])");
    return reference;
}
// An inline link to a data: URL: "[text](data:...)".
const QRegularExpression &inlineFileLink() {
    static const QRegularExpression link(
        "(?<![!\\\\])\\[((?:\\\\.|[^\\\\\\[\\]\\n])*)\\]\\((data:[^)\\s]+)\\)");
    return link;
}
// The labels pictures are referenced by: "![alt][label]", "![alt][]", "![alt]".
QSet<QString> pictureLabels(const QString &text) {
    static const QRegularExpression reference("!\\[([^\\]\\n]*)\\](?:\\[([^\\]\\n]*)\\])?(?!\\()");
    QSet<QString> labels;
    for (auto it = reference.globalMatch(text); it.hasNext();) {
        const auto match = it.next();
        labels.insert(referenceLabel(match.captured(2).isEmpty() ? match.captured(1)
                                                                 : match.captured(2)));
    }
    return labels;
}
bool isFileUrl(const QString &url) {
    LetterFile file;
    return parseFileDataUrl(url, &file, false);
}
// Each link to a file, replaced by what `replace` makes of its text and URL.
QString replaceFileLinks(const QString &text, const QHash<QString, QString> &definitions,
                         const std::function<QString(const QString &, const QString &)> &replace) {
    const auto pass = [&](const QString &in, const QRegularExpression &pattern, bool inlined) {
        QString out;
        qsizetype done = 0;
        for (auto it = pattern.globalMatch(in); it.hasNext();) {
            const auto match = it.next();
            QString url;
            if (inlined) {
                url = match.captured(2);
                if (!isFileUrl(url))
                    continue;
            } else {
                const auto label = match.captured(2).isEmpty() ? match.captured(1) : match.captured(2);
                url = definitions.value(referenceLabel(label));
                if (url.isEmpty())
                    continue;
            }
            out += in.mid(done, match.capturedStart() - done);
            out += replace(match.captured(1), url);
            done = match.capturedEnd();
        }
        return out + in.mid(done);
    };
    auto out = text.contains("](data:", Qt::CaseInsensitive) ? pass(text, inlineFileLink(), true) : text;
    return definitions.isEmpty() ? out : pass(out, fileReference(), false);
}
} // namespace
QString inlineImageReferences(const QString &markdown, QStringList *files) {
    static const QRegularExpression definition(
        "^ {0,3}\\[([^\\]\\n]+)\\]:[ \\t]*<?(data:image/[A-Za-z0-9.+-]+;base64,[A-Za-z0-9+/=]+)>?"
        "[ \\t]*$");
    QHash<QString, QString> urls, fileUrls;
    QStringList kept;
    for (const auto &line : markdown.split('\n')) {
        int length = 0;
        quoteLevel(line, &length);
        const auto rest = line.mid(length);
        if (const auto match = definition.match(rest); match.hasMatch()) {
            urls.insert(referenceLabel(match.captured(1)), match.captured(2));
            continue;
        }
        if (files) {
            if (const auto match = dataDefinition().match(rest);
                match.hasMatch() && isFileUrl(match.captured(2))) {
                fileUrls.insert(referenceLabel(match.captured(1)), match.captured(2));
                continue;
            }
        }
        kept << line;
    }
    // PyBitmessage's HTML pictures: <img src="data:...">, shown only for data:
    // URLs there too (its safe HTML parser).
    static const QRegularExpression html(
        "<img\\b[^>]*?\\bsrc\\s*=\\s*[\"'](data:image/[A-Za-z0-9.+-]+;base64,[A-Za-z0-9+/=\\s]+)"
        "[\"'][^>]*>",
        QRegularExpression::CaseInsensitiveOption);
    auto text = kept.join('\n');
    for (auto match = html.match(text); match.hasMatch(); match = html.match(text, match.capturedStart() + 1)) {
        auto url = match.captured(1);
        url.remove(QRegularExpression("\\s"));
        text.replace(match.capturedStart(), match.capturedLength(), "![image](" + url + ')');
    }
    // Qt's Markdown import drops a picture with no alt text.
    static const QRegularExpression noAlt("!\\[\\]\\(");
    text.replace(noAlt, "![image](");
    if (files)
        text = replaceFileLinks(text, fileUrls, [files](const QString &label, const QString &url) {
            *files << url;
            return '[' + label + "](" + kFileScheme + QString::number(files->size() - 1) + ')';
        });
    if (urls.isEmpty())
        return text;
    // ![alt][label], ![alt][] and ![alt]; not ![alt](inline).
    static const QRegularExpression reference("!\\[([^\\]\\n]*)\\](?:\\[([^\\]\\n]*)\\])?(?!\\()");
    QString out;
    qsizetype done = 0;
    for (auto it = reference.globalMatch(text); it.hasNext();) {
        const auto match = it.next();
        const auto label = match.captured(2).isEmpty() ? match.captured(1) : match.captured(2);
        const auto url = urls.value(referenceLabel(label));
        if (url.isEmpty())
            continue;
        out += text.mid(done, match.capturedStart() - done);
        const auto alt = match.captured(1).isEmpty() ? QStringLiteral("image") : match.captured(1);
        out += "![" + alt + "](" + url + ')';
        done = match.capturedEnd();
    }
    return out + text.mid(done);
}
namespace {
// A MIME type as a data: URL may carry it, or the type of any bytes.
QString cleanType(const QString &type) {
    static const QRegularExpression token("^[a-z0-9][a-z0-9.+-]*/[a-z0-9][a-z0-9.+-]*$");
    const auto lower = type.trimmed().toLower();
    return token.match(lower).hasMatch() ? lower : QStringLiteral("application/octet-stream");
}
QString fileUrlHead(const QString &name, const QString &type) {
    auto head = "data:" + cleanType(type);
    if (!name.isEmpty())
        head += ";name=" + QString::fromLatin1(QUrl::toPercentEncoding(name));
    return head + ";base64,";
}
} // namespace
QString fileDataUrl(const QString &name, const QString &type, const QByteArray &bytes) {
    return fileUrlHead(name, type) + QString::fromLatin1(bytes.toBase64());
}
qsizetype fileDataUrlLength(const QString &name, const QString &type, qint64 size) {
    return fileUrlHead(name, type).size() + qsizetype((size + 2) / 3 * 4);
}
bool parseFileDataUrl(const QString &url, LetterFile *file, bool decode) {
    if (!url.startsWith("data:", Qt::CaseInsensitive))
        return false;
    const auto comma = url.indexOf(',');
    if (comma < 0)
        return false;
    const auto params = url.mid(5, comma - 5).split(';');
    if (params.size() < 2 || params.last().trimmed().compare("base64", Qt::CaseInsensitive) != 0)
        return false;
    LetterFile found;
    found.type = params.first().trimmed().toLower();
    if (found.type.isEmpty())
        found.type = QStringLiteral("text/plain"); // RFC 2397's default
    for (qsizetype i = 1; i + 1 < params.size(); ++i) {
        const auto param = params[i].trimmed();
        if (param.startsWith("name=", Qt::CaseInsensitive))
            found.name = QUrl::fromPercentEncoding(param.mid(5).toUtf8());
    }
    const auto data = QStringView(url).mid(comma + 1);
    qsizetype padding = 0;
    for (qsizetype i = 0; i < data.size(); ++i) {
        const auto c = data[i].unicode();
        const bool letter = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                            (c >= '0' && c <= '9') || c == '+' || c == '/';
        if (c == '=' && i >= data.size() - 2)
            ++padding;
        else if (!letter || padding)
            return false;
    }
    if (decode) {
        auto bytes = QByteArray::fromBase64Encoding(data.toLatin1(),
                                                    QByteArray::AbortOnBase64DecodingErrors);
        if (!bytes)
            return false;
        found.bytes = std::move(*bytes);
        found.size = found.bytes.size();
    } else {
        found.size = data.size() % 4 == 0 ? data.size() / 4 * 3 - padding : data.size() * 3 / 4;
    }
    *file = std::move(found);
    return true;
}
QTextCharFormat fileFormat(const QString &url, const QString &label) {
    QTextCharFormat format;
    format.setObjectType(kFileObject);
    format.setProperty(kFileUrlProperty, url);
    format.setProperty(kFileLabelProperty, label);
    LetterFile file;
    parseFileDataUrl(url, &file, false);
    format.setProperty(kFileSizeProperty, file.size);
    format.setProperty(kFileNameProperty, file.name);
    format.setProperty(kFileTypeProperty, file.type);
    // Centred on the line, among words.
    format.setVerticalAlignment(QTextCharFormat::AlignMiddle);
    return format;
}
bool isFileFormat(const QTextFormat &format) {
    return format.objectType() == kFileObject;
}
QString fileUrl(const QTextFormat &format) {
    return format.stringProperty(kFileUrlProperty);
}
QString fileLabel(const QTextFormat &format) {
    return format.stringProperty(kFileLabelProperty);
}
QString withoutFiles(const QString &markdown) {
    auto lines = markdown.split('\n');
    QHash<QString, QString> definitions;
    QList<QPair<qsizetype, QString>> definitionLines; // where each file's definition is, its label
    for (qsizetype i = 0; i < lines.size(); ++i) {
        int length = 0;
        quoteLevel(lines[i], &length);
        if (const auto match = dataDefinition().match(lines[i].mid(length));
            match.hasMatch() && isFileUrl(match.captured(2))) {
            const auto label = referenceLabel(match.captured(1));
            definitions.insert(label, match.captured(2));
            definitionLines << qMakePair(i, label);
        }
    }
    if (definitions.isEmpty() && !markdown.contains("](data:", Qt::CaseInsensitive))
        return markdown;
    const auto pictures = pictureLabels(markdown);
    // A definition only a picture uses stays: the picture still shows in the quote.
    for (auto it = definitionLines.crbegin(); it != definitionLines.crend(); ++it)
        if (!pictures.contains(it->second))
            lines.removeAt(it->first);
    return replaceFileLinks(lines.join('\n'), definitions,
                            [](const QString &label, const QString &) {
                                return QString::fromUtf8("📎 ") + label;
                            });
}
namespace {
constexpr int kLookChars = 2000; // of a line, as much as says what a post is about
// What a line of Markdown says, without the Markdown: the marks that start a line (a quote, a
// heading, a list item, a task box) are taken off, links and pictures are their text, and the
// marks round words go, but those inside a word (snake_case) or a sum (2*3) stay.
QString plainLine(QString line) {
    static const QRegularExpression block(
        R"(^(?:>\s*|#{1,6}\s+|[-*+]\s+|\d{1,9}[.)]\s+|\[[ xX]\]\s+))");
    for (;;) { // a quote can hold a list item, which can hold a task box
        const auto match = block.match(line);
        if (!match.hasMatch())
            break;
        line.remove(0, match.capturedLength());
    }
    static const QRegularExpression picture(R"(!\[([^\]]*)\](?:\([^)]*\)|\[[^\]]*\]))");
    static const QRegularExpression link(R"(\[([^\]]+)\](?:\([^)]*\)|\[[^\]]*\]))");
    static const QRegularExpression code("`([^`]+)`");
    static const QRegularExpression strong(R"((\*\*|__)(\S(?:.*?\S)?)\1)");
    static const QRegularExpression slant(R"((?<![\w*_])([*_])(\S(?:.*?\S)?)\1(?![\w*_]))");
    static const QRegularExpression strike("~~(.+?)~~");
    line.replace(picture, "\\1");
    line.replace(link, "\\1");
    line.replace(code, "\\1");
    line.replace(strong, "\\2");
    line.replace(slant, "\\2");
    line.replace(strike, "\\1");
    return line;
}
} // namespace
QString postFirstLine(const QString &body) {
    static const QRegularExpression onlyMarks(R"(^[\s\-*_=~`#>|]*$)");
    static const QRegularExpression definition(R"(^\s*\[[^\]]+\]:\s*\S)");
    for (qsizetype from = 0; from <= body.size();) {
        auto end = body.indexOf('\n', from);
        if (end < 0)
            end = body.size();
        // Only the start of a line says what the post is about, and a line may be all of a long
        // post.
        const auto trimmed = body.mid(from, std::min<qsizetype>(end - from, kLookChars)).trimmed();
        from = end + 1;
        // Nothing here says anything: a fence, a rule, the definition of a link or of a picture.
        if (trimmed.startsWith("```") || trimmed.startsWith("~~~") ||
            definition.match(trimmed).hasMatch() || onlyMarks.match(trimmed).hasMatch())
            continue;
        const auto line = plainLine(trimmed).simplified();
        if (line.isEmpty() || onlyMarks.match(line).hasMatch())
            continue;
        return line;
    }
    return {};
}

QString postSubject(const QString &body) {
    const auto line = postFirstLine(body);
    if (line.size() <= kPostSubjectChars)
        return line;
    // On a word, unless the first word is most of the room: then where the room ends.
    int cut = int(line.lastIndexOf(' ', kPostSubjectChars));
    if (cut < kPostSubjectChars / 2) {
        cut = kPostSubjectChars;
        if (line.at(cut - 1).isHighSurrogate()) // not between the two halves of a character
            --cut;
    }
    return line.left(cut).trimmed() + QChar(0x2026);
}
QString withFiles(const QString &markdown, const QList<LetterFile> &files) {
    if (files.isEmpty())
        return markdown;
    QStringList text, definitions;
    int last = 0; // the highest "fileN" the letter defines
    static const QRegularExpression number("^file(\\d+)$", QRegularExpression::CaseInsensitiveOption);
    for (const auto &line : markdown.split('\n')) {
        if (const auto match = dataDefinition().match(line); match.hasMatch()) {
            definitions << line;
            if (const auto n = number.match(match.captured(1).trimmed()); n.hasMatch())
                last = qMax(last, n.captured(1).toInt());
            continue;
        }
        text << line;
    }
    while (!text.isEmpty() && text.last().trimmed().isEmpty())
        text.removeLast();
    QStringList references;
    for (const auto &file : files) {
        const auto label = "file" + QString::number(++last);
        const auto name = file.name.simplified();
        references << '[' + linkText(name.isEmpty() ? QStringLiteral("file") : name) + "][" + label +
                          ']';
        definitions << '[' + label + "]: " + fileDataUrl(file.name, file.type, file.bytes);
    }
    if (!text.isEmpty())
        text << QString();
    text << references.join(' ') << QString() << definitions;
    return text.join('\n');
}
QString withoutData(const QString &markdown, QList<LetterData> *data) {
    QList<LetterData> found;
    QSet<QString> used; // the labels there are, as references match them
    QStringList kept;
    for (const auto &line : markdown.split('\n')) {
        int length = 0;
        quoteLevel(line, &length);
        if (const auto match = dataDefinition().match(line.mid(length));
            match.hasMatch() && isFileUrl(match.captured(2))) {
            found << LetterData{match.captured(1), match.captured(2), false};
            used.insert(referenceLabel(match.captured(1)));
            continue;
        }
        kept << line;
    }
    // The definitions end a letter: the blank lines before them go with them.
    while (kept.size() < markdown.count('\n') + 1 && !kept.isEmpty() &&
           kept.last().trimmed().isEmpty())
        kept.removeLast();
    auto text = kept.join('\n');
    int next = 0;
    const auto newLabel = [&] {
        QString label;
        do
            label = "data" + QString::number(++next);
        while (used.contains(label));
        used.insert(label);
        return label;
    };
    const auto replaceAll = [&](const QRegularExpression &pattern,
                                const std::function<QString(const QRegularExpressionMatch &)> &make) {
        QString out;
        qsizetype done = 0;
        for (auto it = pattern.globalMatch(text); it.hasNext();) {
            const auto match = it.next();
            const auto replacement = make(match);
            if (replacement.isNull())
                continue;
            out += text.mid(done, match.capturedStart() - done) + replacement;
            done = match.capturedEnd();
        }
        text = out + text.mid(done);
    };
    // "[text](data:...)" and "![alt](data:...)".
    static const QRegularExpression inlined(
        "(?<!\\\\)(!?)\\[((?:\\\\.|[^\\\\\\[\\]\\n])*)\\]\\((data:[^)\\s]+)\\)");
    replaceAll(inlined, [&](const QRegularExpressionMatch &match) {
        if (!isFileUrl(match.captured(3)))
            return QString();
        const auto label = newLabel();
        found << LetterData{label, match.captured(3), !match.captured(1).isEmpty()};
        return match.captured(1) + '[' + match.captured(2) + "][" + label + ']';
    });
    static const QRegularExpression html(
        "<img\\b[^>]*?\\bsrc\\s*=\\s*[\"'](data:[^\"']+)[\"'][^>]*>",
        QRegularExpression::CaseInsensitiveOption);
    replaceAll(html, [&](const QRegularExpressionMatch &match) {
        auto url = match.captured(1);
        url.remove(QRegularExpression("\\s"));
        if (!isFileUrl(url))
            return QString();
        const auto label = newLabel();
        found << LetterData{label, url, true};
        return "![image][" + label + ']';
    });
    const auto pictures = pictureLabels(text);
    for (auto &d : found)
        d.picture = d.picture || pictures.contains(referenceLabel(d.label));
    if (data)
        *data = std::move(found);
    return text;
}
QString filesAsNames(const QString &text) {
    static const QRegularExpression file(R"((?<![!\\])\[((?:\\.|[^\\\[\]\n])*)\]\[file\d+\])",
                                         QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression escaped(R"(\\([\\`*_\[\]<>&~!]))");
    QString out;
    qsizetype done = 0;
    for (auto it = file.globalMatch(text); it.hasNext();) {
        const auto match = it.next();
        out += text.mid(done, match.capturedStart() - done);
        out += QString::fromUtf8("📎 ") + match.captured(1).replace(escaped, "\\1");
        done = match.capturedEnd();
    }
    return out + text.mid(done);
}
} // namespace bm
