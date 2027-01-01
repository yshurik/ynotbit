#include "letter_render.h"
#include "quoting.h"
#include "letter_document.h"
#include <QCryptographicHash>
#include <QtWidgets>
#include <cmath>
#ifdef Q_OS_MACOS
#include <sys/xattr.h>
#endif
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace bm {
namespace {
const QString kFileLinkScheme = QStringLiteral("ynotbit-file");
QString fileSize(qint64 bytes) {
    return QLocale().formattedDataSize(bytes, 0, QLocale::DataSizeTraditionalFormat);
}
QIcon cachedIcon(const QString &name, const QColor &color) {
    static QHash<QString, QIcon> icons;
    const auto key = name + color.name(QColor::HexArgb);
    auto it = icons.constFind(key);
    if (it == icons.cend())
        it = icons.insert(key, materialIcon(name, color));
    return *it;
}
// A file in a letter's document, as it is drawn: a file icon, its name (cut in
// the middle, so that its extension stays), its size in grey, on a rounded
// tint; in a letter view, where it is a link, an arrow that says a click saves
// it. As wide as that, never wider than the text.
struct Chip {
    static constexpr qreal kPadX = 9, kPadY = 5, kIcon = 18, kGap = 7, kArrow = 14, kRadius = 7,
                           kLongestName = 300;
    QFont nameFont, sizeFont;
    QString name, size;
    qreal nameWidth = 0, sizeWidth = 0;
    bool link = false;
    QSizeF box;
    Chip(const QTextDocument *doc, const QTextFormat &format)
        : nameFont(doc->defaultFont()), sizeFont(doc->defaultFont()),
          size(fileSize(format.property(kFileSizeProperty).toLongLong())),
          link(format.toCharFormat().isAnchor()) {
        nameFont.setWeight(QFont::DemiBold);
        if (sizeFont.pixelSize() > 0)
            sizeFont.setPixelSize(qMax(9, qRound(sizeFont.pixelSize() * 0.9)));
        else if (sizeFont.pointSizeF() > 0)
            sizeFont.setPointSizeF(sizeFont.pointSizeF() * 0.9);
        const QFontMetricsF names(nameFont), sizes(sizeFont);
        sizeWidth = sizes.horizontalAdvance(size);
        const qreal fixed = 2 * kPadX + kIcon + 2 * kGap + sizeWidth + (link ? kGap + kArrow : 0);
        qreal room = kLongestName;
        if (doc->textWidth() > 0)
            room = qBound<qreal>(24, doc->textWidth() - 2 * doc->documentMargin() - fixed - 2,
                                 kLongestName);
        name = names.elidedText(fileShownName(format), Qt::ElideMiddle, room);
        nameWidth = names.horizontalAdvance(name);
        box = QSizeF(std::ceil(fixed + nameWidth), std::ceil(qMax(kIcon, names.height()) + 2 * kPadY));
    }
    void draw(QPainter *p, const QRectF &rect) const {
        const auto palette = QGuiApplication::palette();
        const auto accent = palette.color(QPalette::Link);
        p->save();
        p->setRenderHint(QPainter::Antialiasing);
        auto border = palette.color(QPalette::Text);
        border.setAlphaF(0.2);
        auto tint = accent;
        tint.setAlphaF(0.08);
        p->setPen(QPen(border, 1));
        p->setBrush(tint);
        p->drawRoundedRect(QRectF(rect.topLeft(), box).adjusted(0.5, 0.5, -0.5, -0.5), kRadius, kRadius);
        const qreal middle = rect.top() + box.height() / 2;
        qreal x = rect.left() + kPadX;
        cachedIcon("file", accent).paint(p, QRectF(x, middle - kIcon / 2, kIcon, kIcon).toRect());
        x += kIcon + kGap;
        p->setFont(nameFont);
        p->setPen(palette.color(QPalette::Text));
        p->drawText(QRectF(x, rect.top(), nameWidth + 1, box.height()), Qt::AlignLeft | Qt::AlignVCenter,
                    name);
        x += nameWidth + kGap;
        p->setFont(sizeFont);
        p->setPen(palette.color(QPalette::PlaceholderText));
        p->drawText(QRectF(x, rect.top(), sizeWidth + 1, box.height()), Qt::AlignLeft | Qt::AlignVCenter,
                    size);
        if (link)
            cachedIcon("download", accent)
                .paint(p, QRectF(x + sizeWidth + kGap, middle - kArrow / 2, kArrow, kArrow).toRect());
        p->restore();
    }
};
} // namespace
// The handler every letter document has for its files (see Chip).
class FileObject : public QObject, public QTextObjectInterface {
    Q_OBJECT
    Q_INTERFACES(QTextObjectInterface)
  public:
    QSizeF intrinsicSize(QTextDocument *doc, int, const QTextFormat &format) override {
        return Chip(doc, format).box;
    }
    void drawObject(QPainter *painter, const QRectF &rect, QTextDocument *doc, int,
                    const QTextFormat &format) override {
        Chip(doc, format).draw(painter, rect);
    }
};
SafeDocument::SafeDocument(QObject *parent) : QTextDocument(parent) {
    static FileObject files;
    documentLayout()->registerHandler(kFileObject, &files);
}
bool isFileLink(const QUrl &url) {
    return url.scheme() == kFileLinkScheme;
}
bool linkedFile(const QTextDocument *doc, const QUrl &url, LetterFile *file) {
    if (!doc || !isFileLink(url))
        return false;
    const auto href = url.toString();
    for (auto block = doc->begin(); block.isValid(); block = block.next())
        for (auto it = block.begin(); !it.atEnd(); ++it) {
            const auto format = it.fragment().charFormat();
            if (!isFileFormat(format) || format.anchorHref() != href)
                continue;
            LetterFile found;
            if (!parseFileDataUrl(fileUrl(format), &found))
                return false;
            found.name = savedFileName(found, fileLabel(format));
            *file = std::move(found);
            return true;
        }
    return false;
}
QString savedFileName(const LetterFile &file, const QString &label) {
    auto name = file.name.trimmed().isEmpty() ? label : file.name;
    name.replace('\\', '/');
    name = name.split('/', Qt::SkipEmptyParts).value(name.split('/', Qt::SkipEmptyParts).size() - 1);
    QString clean;
    for (const QChar c : std::as_const(name)) {
        // Control characters, line breaks, and the invisible marks that turn text round (a name
        // that ends in "fdp.exe" turned round reads ".pdf") or hide in it; not the joiners that
        // emoji and some scripts are written with, which move nothing.
        const bool joiner = c.unicode() == 0x200C || c.unicode() == 0x200D;
        if (c.unicode() < 0x20 || c.unicode() == 0x7f || c.category() == QChar::Separator_Line ||
            c.category() == QChar::Separator_Paragraph ||
            (c.category() == QChar::Other_Format && !joiner))
            continue;
        clean += QStringView(u"<>:\"|?*").contains(c) ? QChar('_') : c;
    }
    // Not hidden, and nothing Windows refuses at either end.
    while (!clean.isEmpty() && (clean.front() == '.' || clean.front().isSpace()))
        clean.remove(0, 1);
    while (!clean.isEmpty() && (clean.back() == '.' || clean.back().isSpace()))
        clean.chop(1);
    if (clean.isEmpty())
        clean = QStringLiteral("file");
    static const QRegularExpression reserved("^(con|prn|aux|nul|com[0-9]|lpt[0-9])$",
                                             QRegularExpression::CaseInsensitiveOption);
    if (reserved.match(clean.section('.', 0, 0)).hasMatch())
        clean.prepend('_');
    if (!clean.contains('.') && !file.type.isEmpty() && file.type != "application/octet-stream") {
        const auto suffix = QMimeDatabase().mimeTypeForName(file.type).preferredSuffix();
        if (!suffix.isEmpty())
            clean += '.' + suffix;
    }
    // A long name keeps its end, where the extension is.
    if (clean.size() > 200) {
        const auto dot = clean.lastIndexOf('.');
        const auto extension = dot > 0 && clean.size() - dot <= 16 ? clean.mid(dot) : QString();
        clean = clean.left(200 - extension.size()) + extension;
    }
    return clean;
}
QString fileShownName(const QTextFormat &format) {
    LetterFile file;
    file.name = format.property(kFileNameProperty).toString();
    file.type = format.property(kFileTypeProperty).toString();
    return savedFileName(file, fileLabel(format));
}
void markDownloaded(const QString &path) {
#ifdef Q_OS_MACOS
    const auto value = QString("0081;%1;ynotbit;")
                           .arg(QDateTime::currentSecsSinceEpoch(), 8, 16, QChar('0'))
                           .toLatin1();
    setxattr(QFile::encodeName(path).constData(), "com.apple.quarantine", value.constData(),
             size_t(value.size()), 0, 0);
#elif defined(Q_OS_WIN)
    const auto stream = QDir::toNativeSeparators(path) + ":Zone.Identifier";
    const HANDLE handle = CreateFileW(reinterpret_cast<const wchar_t *>(stream.utf16()), GENERIC_WRITE,
                                      0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle != INVALID_HANDLE_VALUE) {
        static const char zone[] = "[ZoneTransfer]\r\nZoneId=3\r\n";
        DWORD written = 0;
        WriteFile(handle, zone, DWORD(sizeof(zone) - 1), &written, nullptr);
        CloseHandle(handle);
    }
#else
    Q_UNUSED(path);
#endif
}
bool saveLetterFile(QWidget *parent, const LetterFile &file) {
    static QString lastFolder; // where the reader saved the last one, this session
    auto folder = lastFolder;
    if (folder.isEmpty() || !QFileInfo(folder).isDir())
        folder = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
    if (folder.isEmpty() || !QFileInfo(folder).isDir())
        folder = QDir::homePath();
    QFileDialog::Options options;
    if (qApp->testAttribute(Qt::AA_DontUseNativeDialogs))
        options |= QFileDialog::DontUseNativeDialog;
    const auto title = QCoreApplication::translate("bm::DesktopWindow", "Save attachment");
    const auto path = QFileDialog::getSaveFileName(parent, title, QDir(folder).filePath(file.name),
                                                   QString(), nullptr, options);
    if (path.isEmpty())
        return false;
    lastFolder = QFileInfo(path).absolutePath();
    QSaveFile out(path);
    if (!out.open(QIODevice::WriteOnly) || out.write(file.bytes) != file.bytes.size() ||
        !out.commit()) {
        QMessageBox::warning(parent, title,
                             QCoreApplication::translate("bm::DesktopWindow",
                                                         "“%1” could not be saved: %2")
                                 .arg(QDir::toNativeSeparators(path), out.errorString()));
        return false;
    }
    markDownloaded(path);
    return true;
}
QMimeData *fileDragData(const LetterFile &file) {
    static QTemporaryDir folder(QDir::tempPath() + "/ynotbit-files-XXXXXX");
    static int drags = 0;
    if (!folder.isValid())
        return nullptr;
    // A folder for each, so that every file keeps its own name.
    const QDir dir(folder.filePath(QString::number(++drags)));
    if (!dir.mkpath("."))
        return nullptr;
    const auto path = dir.filePath(file.name.isEmpty() ? QStringLiteral("file") : file.name);
    QSaveFile out(path);
    if (!out.open(QIODevice::WriteOnly) || out.write(file.bytes) != file.bytes.size() ||
        !out.commit())
        return nullptr;
    markDownloaded(path);
    auto mime = new QMimeData;
    mime->setUrls({QUrl::fromLocalFile(path)});
    return mime;
}
LetterView::LetterView(QWidget *parent) : QTextBrowser(parent) {
    // A letter view never goes anywhere: its owner says what a link does, and a
    // file's chip saves the file.
    setOpenLinks(false);
    connect(this, &QTextBrowser::anchorClicked, this, [this](const QUrl &url) {
        LetterFile file;
        if (linkedFile(document(), url, &file))
            saveLetterFile(this, file);
    });
}
void LetterView::mousePressEvent(QMouseEvent *event) {
    const auto href = anchorAt(event->position().toPoint());
    pressedFile_ = event->button() == Qt::LeftButton && isFileLink(QUrl(href)) ? href : QString();
    pressedAt_ = event->position().toPoint();
    QTextBrowser::mousePressEvent(event);
}
void LetterView::mouseMoveEvent(QMouseEvent *event) {
    if (!pressedFile_.isEmpty() && (event->buttons() & Qt::LeftButton) &&
        (event->position().toPoint() - pressedAt_).manhattanLength() >=
            QApplication::startDragDistance()) {
        const auto href = std::exchange(pressedFile_, QString());
        LetterFile file;
        if (!linkedFile(document(), QUrl(href), &file))
            return;
        auto mime = fileDragData(file);
        if (!mime)
            return;
        auto drag = new QDrag(this);
        drag->setMimeData(mime);
        drag->setPixmap(cachedIcon("file", palette().color(QPalette::Link)).pixmap(QSize(32, 32)));
        drag->exec(Qt::CopyAction);
        return;
    }
    QTextBrowser::mouseMoveEvent(event);
}
void LetterView::mouseReleaseEvent(QMouseEvent *event) {
    pressedFile_.clear();
    QTextBrowser::mouseReleaseEvent(event);
}
void LetterView::contextMenuEvent(QContextMenuEvent *event) {
    LetterFile file;
    if (!linkedFile(document(), QUrl(anchorAt(event->pos())), &file)) {
        QTextBrowser::contextMenuEvent(event);
        return;
    }
    QMenu menu(this);
    menu.setObjectName("fileMenu");
    auto save = menu.addAction(
        QCoreApplication::translate("bm::DesktopWindow", "Save “%1”...").arg(file.name));
    save->setObjectName("saveFileAction");
    if (menu.exec(event->globalPos()) == save)
        saveLetterFile(this, file);
}
void AddressHighlighter::highlightBlock(const QString &text) {
    // Raw ">" quoting (the Plain view) in its level's colour.
    if (const int level = quoteLevel(text)) {
        QTextCharFormat quoted;
        quoted.setForeground(quoteColor(level));
        setFormat(0, text.size(), quoted);
    }
    static const QRegularExpression address("\\bBM-[1-9A-HJ-NP-Za-km-z]{20,50}\\b");
    QTextCharFormat format;
    format.setFontFamilies(addressFont().families());
    auto matches = address.globalMatch(text);
    while (matches.hasNext()) {
        auto match = matches.next();
        setFormat(match.capturedStart(), match.capturedLength(), format);
    }
}
// Some objects that decrypt for us are not text. In the wild (the public
// Bitmessage chan, measured over 424 posts) the garbage is mostly uniformly
// random *printable* ASCII with the odd control byte -- only ~2% control
// characters, so counting unprintables alone misses it. What gives it away
// is structure: random ASCII has almost no whitespace (under 5% there,
// against 9% and up for every real letter) and dense punctuation (~30%).
// Symbols alone are not enough: real letters with "-----" signature lines
// reach 55% -- so a symbol that merely repeats the one before it (a rule
// line, "!!!") doesn't count; random bytes almost never repeat. Truly binary
// bodies still trip the first test.
bool looksCryptic(const QString &text) {
    int unprintable = 0, space = 0, symbol = 0;
    QChar previous;
    for (const QChar c : text) {
        if (c == ' ' || c == '\n' || c == '\t' || c == '\r')
            ++space;
        else if (c == QChar::ReplacementCharacter || c.category() == QChar::Other_Control)
            ++unprintable;
        else if (!c.isLetterOrNumber() && c != previous)
            ++symbol;
        previous = c;
    }
    const auto n = text.size();
    if (n == 0)
        return false;
    if (unprintable * 20 > n)
        return true;
    return n >= 24 && space * 100 < n * 8 && symbol * 100 > n * 25;
}
bool looksCryptic(const QString &subject, const QString &body) {
    return looksCryptic(subject) || looksCryptic(body);
}
QString crypticLabel(const QString &hash) {
    return "<cryptic-" + hash.left(6) + ">";
}
// Written character by character into a string sized up front: a big letter's
// dump runs to a million characters, and building it with QString::arg took
// a hundred times longer.
QString hexDump(const QByteArray &bytes) {
    static constexpr char digits[] = "0123456789abcdef";
    QString out((bytes.size() + 15) / 16 * 79, Qt::Uninitialized);
    auto o = out.data();
    for (qsizetype offset = 0; offset < bytes.size(); offset += 16) {
        for (int shift = 28; shift >= 0; shift -= 4)
            *o++ = QLatin1Char(digits[(offset >> shift) & 0xf]);
        *o++ = u' ';
        *o++ = u' ';
        const auto count = qMin<qsizetype>(16, bytes.size() - offset);
        for (int i = 0; i < 16; ++i) {
            if (i < count) {
                const auto c = quint8(bytes[offset + i]);
                *o++ = QLatin1Char(digits[c >> 4]);
                *o++ = QLatin1Char(digits[c & 0xf]);
            } else {
                *o++ = u' ';
                *o++ = u' ';
            }
            *o++ = u' ';
            if (i == 7)
                *o++ = u' ';
        }
        *o++ = u' ';
        *o++ = u'|';
        for (qsizetype i = 0; i < count; ++i) {
            const auto c = quint8(bytes[offset + i]);
            *o++ = c >= 0x20 && c < 0x7f ? QChar(c) : QChar(u'.');
        }
        *o++ = u'|';
        *o++ = u'\n';
    }
    out.truncate(o - out.data());
    return out;
}
QString singleLine(QString text) {
    return text.replace('\n', ' ').replace('\r', ' ');
}
// Perceived lightness runs very differently across the hue wheel -- a raw
// 52% yellow glares while the same blue reads muddy -- so the fixed lightness
// is nudged per hue the way jdenticon does it.
QColor identiconColor(double hue) {
    static const double correctors[] = {0.55, 0.5, 0.5, 0.46, 0.6, 0.55, 0.55};
    const double corrector = correctors[int(hue * 6 + 0.5)];
    const double lightness = corrector + (0.52 - 0.5) * (1 - corrector) * 2;
    return QColor::fromHslF(hue, 0.55, qBound(0.0, lightness, 1.0));
}
// A GitHub-style identicon: a 5x5 grid mirrored left to right, one colour per
// address, on a transparent ground.
//
// Seeded from the address alone -- deliberately no per-install salt. The point
// of showing a mark beside a letter is that you can recognise the sender's
// address across clients and machines, which a salt (PyBitmessage's
// "identiconsuffix", say) destroys by making every install draw the same
// address differently.
//
// Cell edges are computed by integer division of the full size so neighbouring
// cells always share a boundary exactly: no seams, no overlap, any size.
QPixmap identiconPixmap(const QString &address, int size) {
    const auto digest = QCryptographicHash::hash(address.toUtf8(), QCryptographicHash::Md5);
    QPixmap pixmap(size, size);
    pixmap.fill(Qt::transparent);
    QPainter p(&pixmap);
    p.setPen(Qt::NoPen);
    p.setBrush(identiconColor(((quint8(digest[0]) << 8) | quint8(digest[1])) / 65536.0));
    const auto edge = [size](int i) { return i * size / 5; };
    for (int x = 0; x < 3; ++x)
        for (int y = 0; y < 5; ++y) {
            if (quint8(digest[x * 5 + y]) % 2)
                continue;
            const QRect cell(edge(x), edge(y), edge(x + 1) - edge(x), edge(y + 1) - edge(y));
            p.drawRect(cell);
            if (x < 2)
                p.drawRect(cell.translated(edge(4 - x) - edge(x), 0));
        }
    p.end();
    return pixmap;
}
// The bars, painted over the viewport of a text view after its text.
void paintQuoteBars(QTextEdit *edit) {
    QPainter p(edit->viewport());
    const auto doc = edit->document();
    const auto layout = doc->documentLayout();
    const QPointF offset(-edit->horizontalScrollBar()->value(),
                         -edit->verticalScrollBar()->value());
    const auto visible = QRectF(edit->viewport()->rect());
    for (auto block = doc->begin(); block.isValid(); block = block.next()) {
        const int level = block.blockFormat().intProperty(QTextFormat::BlockQuoteLevel);
        if (!level)
            continue;
        const auto rect = layout->blockBoundingRect(block).translated(offset);
        const auto next = block.next();
        const int nextLevel =
            next.isValid() ? next.blockFormat().intProperty(QTextFormat::BlockQuoteLevel) : 0;
        const qreal nextTop =
            next.isValid() ? layout->blockBoundingRect(next).translated(offset).top() : rect.bottom();
        if (!QRectF(rect.topLeft(), QPointF(rect.right(), nextTop)).intersects(visible))
            continue;
        // A bar runs on through the gap to the next block while the quote at
        // its level continues there, so a quote reads as one strip.
        for (int i = 1; i <= level; ++i)
            p.fillRect(QRectF(doc->documentMargin() + offset.x() + (i - 1) * kQuoteIndent + 2,
                              rect.top(), 3,
                              (nextLevel >= i ? qMax(nextTop, rect.bottom()) : rect.bottom()) -
                                  rect.top()),
                       quoteColor(i));
    }
}
namespace {
constexpr int kWidestPicture = 640, kNarrowestPicture = 160;
const QString kPictureScheme = QStringLiteral("ynotbit-picture:");
// Pictures as shown, shared by every letter view: once they would take more
// than this (KiB), the least recently shown go first.
constexpr int kShownPicturesKiB = 64 * 1024;
QCache<QString, QPixmap> &shownPictures() {
    static QCache<QString, QPixmap> cache(kShownPicturesKiB);
    return cache;
}
int decodes = 0;
// What a letter shows for a picture it does not load (remote, local, or one
// that will not decode). Never nothing: given no picture, Qt goes and loads
// the name as a local file.
QPixmap placeholder() {
    const qreal ratio = qGuiApp->devicePixelRatio();
    const auto key = QString("placeholder@%1").arg(ratio);
    if (const auto cached = shownPictures().object(key))
        return *cached;
    const auto pixmap = materialIcon("image", QColor("#8a96a0")).pixmap(QSize(16, 16), ratio);
    shownPictures().insert(key, new QPixmap(pixmap), 1);
    return pixmap;
}
// As large as the picture, but no wider than room.
QSize shownSize(QSize size, int room) {
    if (size.width() <= room)
        return size;
    return {room, qMax(1, qRound(size.height() * qreal(room) / size.width()))};
}
} // namespace
int pictureDecodes() {
    return decodes;
}
int SafeDocument::pictureRoom() const {
    // As wide as the text at most, and never wider than a comfortable column.
    const int room = textWidth() > 0 ? int(textWidth() - 2 * documentMargin()) : kWidestPicture;
    return qBound(kNarrowestPicture, room, kWidestPicture);
}
const SafeDocument::Picture *SafeDocument::picture(const QString &name, QString *key) {
    if (name.startsWith(kPictureScheme)) {
        *key = name.mid(kPictureScheme.size()).section('/', 0, 0);
    } else if (name.startsWith("data:", Qt::CaseInsensitive)) {
        auto known = keys_.constFind(name);
        if (known == keys_.cend()) {
            QString found;
            if (const auto size = letterImageSize(QUrl(name)); size.isValid()) {
                found = QString::fromLatin1(
                    QCryptographicHash::hash(name.toUtf8(), QCryptographicHash::Sha256).toHex());
                pictures_.insert(found, {name, size});
            }
            known = keys_.insert(name, found);
        }
        *key = *known;
    } else {
        return nullptr;
    }
    const auto it = pictures_.constFind(*key);
    return it == pictures_.cend() ? nullptr : &*it;
}
void SafeDocument::fitPictures() {
    const int room = pictureRoom();
    struct Change {
        int position, length;
        QTextImageFormat format;
    };
    QList<Change> changes;
    for (auto block = begin(); block.isValid(); block = block.next())
        for (auto it = block.begin(); !it.atEnd(); ++it) {
            const auto fragment = it.fragment();
            if (!fragment.isValid() || !fragment.charFormat().isImageFormat())
                continue;
            auto format = fragment.charFormat().toImageFormat();
            QString key;
            const auto shown = picture(format.name(), &key);
            if (!shown)
                continue;
            const auto size = shownSize(shown->size, room);
            const auto name = kPictureScheme + key + '/' + QString::number(size.width());
            if (format.name() == name && qRound(format.width()) == size.width() &&
                qRound(format.height()) == size.height())
                continue;
            format.setName(name);
            format.setWidth(size.width());
            format.setHeight(size.height());
            changes << Change{fragment.position(), fragment.length(), format};
        }
    if (changes.isEmpty())
        return;
    // A read-only letter: nothing to undo.
    const bool undo = isUndoRedoEnabled();
    setUndoRedoEnabled(false);
    QTextCursor cursor(this);
    cursor.beginEditBlock();
    for (const auto &change : changes) {
        cursor.setPosition(change.position);
        cursor.setPosition(change.position + change.length, QTextCursor::KeepAnchor);
        cursor.setCharFormat(change.format);
    }
    cursor.endEditBlock();
    setUndoRedoEnabled(undo);
}
QVariant SafeDocument::loadResource(int type, const QUrl &name) {
    QString key;
    const auto text = name.toString();
    const auto shown = type == QTextDocument::ImageResource ? picture(text, &key) : nullptr;
    if (!shown)
        return QVariant::fromValue(type == QTextDocument::ImageResource ? placeholder()
                                                                        : QPixmap());
    // The size a short name gives; for a data: URL, what the text width allows.
    const int width =
        text.startsWith(kPictureScheme) ? text.section('/', 1).toInt() : pictureRoom();
    const auto size = shownSize(shown->size, width);
    // Drawn pixel for pixel: as many pixels as the screen has for its points.
    const qreal ratio = qGuiApp->devicePixelRatio();
    const auto cacheKey =
        QString("%1/%2x%3@%4").arg(key).arg(size.width()).arg(size.height()).arg(ratio);
    if (const auto cached = shownPictures().object(cacheKey))
        return QVariant::fromValue(cached->isNull() ? placeholder() : *cached);
    ++decodes;
    auto image = letterImage(QUrl(shown->url));
    const QSize pixels = (QSizeF(size) * ratio).toSize();
    if (!image.isNull() && image.size() != pixels)
        image = image.scaled(pixels, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    auto pixmap = QPixmap::fromImage(std::move(image));
    pixmap.setDevicePixelRatio(ratio);
    // Kept even when it would not decode, so it is not tried at every paint.
    shownPictures().insert(cacheKey, new QPixmap(pixmap),
                           qMax(1, int(qint64(pixmap.width()) * pixmap.height() * 4 / 1024)));
    return QVariant::fromValue(pixmap.isNull() ? placeholder() : pixmap);
}
// Markdown with quoting, through loadLetter: each quote level is read on its
// own, so quoted headings, lists and emphasis keep their quote.
void renderMarkdown(QTextBrowser *body, const QString &text) {
    auto doc = body->document();
    doc->setLayoutEnabled(false);
    loadLetter(doc, text, true);
    for (auto block = doc->begin(); block.isValid(); block = block.next()) {
        QTextCursor blockCursor(block);
        auto format = block.blockFormat();
        // Airy lines for text; a picture's line is as tall as the picture.
        if (!block.text().contains(QChar::ObjectReplacementCharacter))
            format.setLineHeight(130, QTextBlockFormat::ProportionalHeight);
        format.setBottomMargin(block.textList() ? 3 : 10);
        blockCursor.setBlockFormat(format);
    }
    // Each file a link to itself, which the view saves (see LetterView).
    struct File {
        int position;
        QTextCharFormat format;
    };
    QList<File> files;
    for (auto block = doc->begin(); block.isValid(); block = block.next())
        for (auto it = block.begin(); !it.atEnd(); ++it)
            if (const auto format = it.fragment().charFormat(); isFileFormat(format))
                for (int i = 0; i < it.fragment().length(); ++i)
                    files << File{it.fragment().position() + i, format};
    QTextCursor files_(doc);
    for (int i = 0; i < files.size(); ++i) {
        auto format = files[i].format;
        format.setAnchor(true);
        format.setAnchorHref(kFileLinkScheme + ':' + QString::number(i));
        format.setToolTip(QCoreApplication::translate("bm::DesktopWindow", "Save “%1” (%2)")
                              .arg(fileShownName(format),
                                   fileSize(format.property(kFileSizeProperty).toLongLong())));
        files_.setPosition(files[i].position);
        files_.setPosition(files[i].position + 1, QTextCursor::KeepAnchor);
        files_.setCharFormat(format);
    }
    if (auto safe = dynamic_cast<SafeDocument *>(doc))
        safe->fitPictures();
    doc->setLayoutEnabled(true);
    body->moveCursor(QTextCursor::Start);
    body->verticalScrollBar()->setValue(0);
}
// Headings, paired **bold**/__bold__, `code`, and [text](url) links are
// specific enough that even one match is enough, and so is ynotbit's own
// signature line: those letters come from its Markdown composer. Dash and
// numbered lists are not counted at all: plain-text letters use them all the time.
bool looksLikeMarkdown(const QString &source) {
    // Quoted Markdown counts too: a plain answer to a Markdown letter.
    const auto text = withoutQuoteMarkers(source);
    static const QRegularExpression heading("^#{1,6}[ \\t]+\\S.*$",
                                            QRegularExpression::MultilineOption);
    static const QRegularExpression bold("\\*\\*[^*\\n]+\\*\\*|__[^_\\n]+__");
    static const QRegularExpression code("`[^`\\n]+`");
    static const QRegularExpression link("\\[[^\\]\\n]+\\]\\([^)\\n]+\\)");
    // A picture by reference, ![alt][img1], or PyBitmessage's <img src="data:...">.
    static const QRegularExpression image("!\\[[^\\]\\n]*\\]\\[[^\\]\\n]+\\]|<img\\b[^>]*\\bsrc\\s*=\\s*[\"']data:image/",
                                          QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression signature("^" + QRegularExpression::escape(kSignature) + "$",
                                              QRegularExpression::MultilineOption);
    // What a letter carries, defined at its end: "[file1]: data:...".
    static const QRegularExpression carried(
        "^ {0,3}\\[[^\\]\\n]+\\]:[ \\t]*<?data:",
        QRegularExpression::MultilineOption | QRegularExpression::CaseInsensitiveOption);
    return heading.match(text).hasMatch() || bold.match(text).hasMatch() ||
           code.match(text).hasMatch() || link.match(text).hasMatch() ||
           image.match(text).hasMatch() || signature.match(text).hasMatch() ||
           carried.match(text).hasMatch();
}
BodyView detectBodyView(const QString &subject, const QString &text) {
    if (looksCryptic(subject, text))
        return BodyView::Hex;
    if (looksLikeMarkdown(text))
        return BodyView::Markdown;
    // Quoted replies read best with their quote bars.
    if (hasQuoting(text))
        return BodyView::Text;
    return BodyView::Plain;
}
void renderBody(QTextBrowser *body, const QString &text, BodyView mode) {
    // Out with the old text first: the font and wrapping below would lay it all
    // out again, and the reader's body is as tall as its text.
    body->setPlainText({});
    auto font = mode == BodyView::Text || mode == BodyView::Markdown ? QApplication::font()
                                                                     : addressFont();
    // Hex digits and dots need no shaping, and going without halves the layout
    // of a big dump.
    if (mode == BodyView::Hex)
        font.setStyleStrategy(QFont::PreferNoShaping);
    body->setFont(font);
    // A hex dump's columns only line up if the lines are left alone; everything
    // else wraps to the pane.
    body->setLineWrapMode(mode == BodyView::Hex ? QTextEdit::NoWrap : QTextEdit::WidgetWidth);
    if (mode == BodyView::Markdown) {
        renderMarkdown(body, text);
        return;
    }
    // Text shows quoting as bars (PyBitmessage's dash-separated history too);
    // Plain keeps the raw ">" lines, coloured by level, and Hex the bytes.
    if (mode == BodyView::Text)
        loadLetter(body->document(), text, false);
    else
        body->setPlainText(mode == BodyView::Hex ? hexDump(text.toUtf8()) : text);
    body->moveCursor(QTextCursor::Start);
    body->verticalScrollBar()->setValue(0);
}
// The subject is a read-only text area like the body, so any part of it can be
// selected and copied. Four lines tall; longer subjects scroll.
QTextEdit *subjectArea(QBoxLayout *layout, const QString &name) {
    auto subject = new QTextEdit;
    subject->setObjectName(name);
    subject->setReadOnly(true);
    subject->setAcceptRichText(false);
    subject->setFrameShape(QFrame::NoFrame);
    subject->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    subject->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    layout->addWidget(subject);
    return subject;
}
// Bold headline type normally; in hex mode, exactly the body's dump (same
// font, same offset / bytes / text columns) and not bold.
void setSubject(QTextEdit *subject, const QString &text, BodyView mode) {
    QFont font;
    int pixels = 13; // the window-wide QSS size, which the body gets too
    if (mode == BodyView::Hex) {
        font = addressFont();
    } else {
        font = mode == BodyView::Plain || text.contains("BM-") ? addressFont()
                                                                : QApplication::font();
        font.setWeight(QFont::DemiBold);
        pixels = 15;
    }
    // The window's "QWidget{font-size}" rule beats setFont(), so the size has
    // to be set as a style rule of the subject's own as well.
    const auto rule = QString("QTextEdit{font-size:%1px;}").arg(pixels);
    if (subject->styleSheet() != rule)
        subject->setStyleSheet(rule);
    font.setPixelSize(pixels);
    subject->setFont(font);
    subject->setLineWrapMode(mode == BodyView::Hex ? QTextEdit::NoWrap : QTextEdit::WidgetWidth);
    subject->setPlainText(mode == BodyView::Hex ? hexDump(text.toUtf8()) : text);
    subject->moveCursor(QTextCursor::Start);
    subject->setFixedHeight(QFontMetrics(font).lineSpacing() * 4 +
                            int(2 * subject->document()->documentMargin()) +
                            2 * subject->frameWidth());
}
QColor iconColor(bool dark) {
    return dark ? QColor("#c1cdd7") : QColor("#435867");
}
QColor accentColor(bool dark) {
    return dark ? QColor("#73d8c7") : QColor("#126d65");
}
QIcon materialIcon(const QString &name, QColor color) {
    const int size = 80;
    QPixmap pixmap(size, size);
    pixmap.fill(Qt::transparent);
    QPainter p(&pixmap);
    p.scale(2.0, 2.0); // drawing coordinates below are authored for a 40x40 canvas
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(color, 2.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.setBrush(Qt::NoBrush);
    // A pencil outlined from its tip to its end, with the band at the end.
    const auto pencil = [&p](QPointF tip, QPointF end, double halfWidth) {
        const QPointF along = (end - tip) / QLineF(tip, end).length();
        const QPointF across(-along.y() * halfWidth, along.x() * halfWidth);
        const QPointF body = tip + along * (halfWidth * 1.8);
        QPainterPath outline;
        outline.moveTo(tip);
        outline.lineTo(body + across);
        outline.lineTo(end + across);
        outline.lineTo(end - across);
        outline.lineTo(body - across);
        outline.closeSubpath();
        p.drawPath(outline);
        const QPointF band = end - along * (halfWidth * 1.5);
        p.drawLine(band + across, band - across);
    };
    if (name == "reply") {
        QPainterPath path;
        path.moveTo(28, 13);
        path.cubicTo(28, 23, 19, 26, 12, 26);
        p.drawPath(path);
        QPainterPath arrow;
        arrow.moveTo(18, 19);
        arrow.lineTo(11, 26);
        arrow.lineTo(18, 33);
        p.drawPath(arrow);
    } else if (name == "forward") {
        QPainterPath path;
        path.moveTo(12, 13);
        path.cubicTo(12, 23, 21, 26, 28, 26);
        p.drawPath(path);
        QPainterPath arrow;
        arrow.moveTo(22, 19);
        arrow.lineTo(29, 26);
        arrow.lineTo(22, 33);
        p.drawPath(arrow);
    } else if (name == "archive") {
        p.drawRoundedRect(8, 9, 24, 7, 2, 2);
        p.drawRect(10, 16, 20, 15);
        p.drawLine(16, 23, 24, 23);
    } else if (name == "delete") {
        p.drawLine(10, 12, 30, 12);
        p.drawRect(16, 8, 8, 4);
        p.drawRect(12, 12, 16, 20);
        p.drawLine(18, 16, 18, 28);
        p.drawLine(22, 16, 22, 28);
    } else if (name == "edit") {
        pencil(QPointF(9, 30), QPointF(30, 9), 3.6);
    } else if (name == "rename") {
        // The pencil writing on a line of text.
        pencil(QPointF(10, 29), QPointF(28, 11), 3.2);
        p.drawLine(QPointF(14, 33.5), QPointF(32, 33.5));
    } else if (name == "compose") {
        // Envelope with a "+" badge on its bottom-right corner; the corner is
        // cleared first so the badge doesn't collide with the envelope outline.
        p.drawRoundedRect(QRectF(5, 9, 25, 18), 2.5, 2.5);
        QPainterPath flap;
        flap.moveTo(6, 10.5);
        flap.lineTo(17.5, 19);
        flap.lineTo(29, 10.5);
        p.drawPath(flap);
        p.setCompositionMode(QPainter::CompositionMode_Clear);
        p.setPen(Qt::NoPen);
        p.setBrush(Qt::black);
        p.drawEllipse(QPointF(30, 27), 9.5, 9.5);
        p.setCompositionMode(QPainter::CompositionMode_SourceOver);
        p.setPen(QPen(color, 2.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.setBrush(Qt::NoBrush);
        p.drawLine(QPointF(30, 21), QPointF(30, 33));
        p.drawLine(QPointF(24, 27), QPointF(36, 27));
    } else if (name == "openWindow") {
        // A box with an arrow leaving through its top-right corner.
        QPainterPath box;
        box.moveTo(18, 10);
        box.lineTo(10, 10);
        box.lineTo(10, 30);
        box.lineTo(30, 30);
        box.lineTo(30, 22);
        p.drawPath(box);
        p.drawLine(19, 21, 30, 10);
        QPainterPath head;
        head.moveTo(22, 10);
        head.lineTo(30, 10);
        head.lineTo(30, 18);
        p.drawPath(head);
    } else if (name == "restore") {
        // An undo arrow: back out of the Trash.
        QPainterPath path;
        path.moveTo(14, 16);
        path.lineTo(25, 16);
        path.cubicTo(33, 16, 33, 30, 25, 30);
        path.lineTo(15, 30);
        p.drawPath(path);
        QPainterPath head;
        head.moveTo(19, 11);
        head.lineTo(14, 16);
        head.lineTo(19, 21);
        p.drawPath(head);
    } else if (name == "deleteForever") {
        // The trash can, crossed out.
        p.drawLine(10, 12, 30, 12);
        p.drawRect(16, 8, 8, 4);
        p.drawRect(12, 12, 16, 20);
        p.drawLine(17, 18, 23, 26);
        p.drawLine(23, 18, 17, 26);
    } else if (name == "retry") {
        // A circular arrow, open at the top right.
        p.drawArc(QRectF(10, 10, 20, 20), 60 * 16, 300 * 16);
        QPainterPath head;
        head.moveTo(24.4, 6.2); // a chevron on the arc's clockwise tangent at 60 degrees
        head.lineTo(26, 12);
        head.lineTo(20.2, 13.6);
        p.drawPath(head);
    } else if (name == "cancel") {
        p.drawEllipse(QRectF(10, 10, 20, 20));
        p.drawLine(QPointF(13, 13), QPointF(27, 27));
    } else if (name == "bold") {
        p.setFont(QFont(QApplication::font().family(), 17, QFont::Bold));
        p.setPen(color);
        p.drawText(QRectF(0, 0, 40, 40), Qt::AlignCenter, "B");
    } else if (name == "italic") {
        QFont f(QApplication::font().family(), 17);
        f.setItalic(true);
        p.setFont(f);
        p.setPen(color);
        p.drawText(QRectF(0, 0, 40, 40), Qt::AlignCenter, "I");
    } else if (name == "strike") {
        QFont f(QApplication::font().family(), 17);
        f.setStrikeOut(true);
        p.setFont(f);
        p.setPen(color);
        p.drawText(QRectF(0, 0, 40, 40), Qt::AlignCenter, "S");
    } else if (name == "code") {
        auto f = addressFont();
        f.setPointSize(13);
        f.setBold(true);
        p.setFont(f);
        p.setPen(color);
        p.drawText(QRectF(0, 0, 40, 40), Qt::AlignCenter, "</>");
    } else if (name == "link") {
        for (double angle : {-45.0, 135.0}) {
            p.save();
            p.translate(20, 20);
            p.rotate(angle);
            p.drawRoundedRect(QRectF(-11, -5, 13, 10), 5, 5);
            p.restore();
        }
    } else if (name == "image") {
        p.drawRoundedRect(8, 10, 24, 18, 2, 2);
        p.setBrush(color);
        p.setPen(Qt::NoPen);
        p.drawEllipse(QPointF(15, 17), 2, 2);
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(color, 2.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        QPainterPath mountains;
        mountains.moveTo(11, 28);
        mountains.lineTo(18, 20);
        mountains.lineTo(23, 25);
        mountains.lineTo(28, 19);
        mountains.lineTo(32, 24);
        p.setClipRect(9, 11, 22, 16);
        p.drawPath(mountains);
    } else if (name == "eraser") {
        p.drawLine(9, 30, 24, 30);
        QPainterPath eraser;
        eraser.moveTo(15, 26);
        eraser.lineTo(27, 14);
        eraser.lineTo(33, 20);
        eraser.lineTo(21, 32);
        eraser.closeSubpath();
        p.drawPath(eraser);
    } else if (name == "copy") {
        p.drawRoundedRect(14, 14, 16, 16, 3, 3);
        QPainterPath back;
        back.moveTo(10, 20);
        back.lineTo(10, 11);
        back.lineTo(11, 10);
        back.lineTo(21, 10);
        back.lineTo(22, 11);
        back.lineTo(22, 14);
        p.drawPath(back);
    } else if (name == "qr") {
        p.drawRect(8, 8, 10, 10);
        p.drawRect(22, 8, 10, 10);
        p.drawRect(8, 22, 10, 10);
        p.setPen(Qt::NoPen);
        p.setBrush(color);
        for (double x : {23.0, 28.5})
            for (double y : {23.0, 28.5})
                p.drawRect(QRectF(x, y, 3.5, 3.5));
    } else if (name == "filterUnread") {
        p.setBrush(color);
        p.setPen(Qt::NoPen);
        p.drawEllipse(QPointF(20, 20), 8, 8);
    } else if (name == "filterAnonymous") {
        p.drawRoundedRect(QRectF(6, 15, 28, 11), 5, 5);
        p.setBrush(color);
        p.setPen(Qt::NoPen);
        p.drawEllipse(QPointF(14, 20.5), 2.6, 2.6);
        p.drawEllipse(QPointF(26, 20.5), 2.6, 2.6);
    } else if (name == "densityComfortable") {
        for (int y : {14, 26})
            p.drawLine(6, y, 34, y);
    } else if (name == "densityCozy") {
        for (int y : {11, 20, 29})
            p.drawLine(6, y, 34, y);
    } else if (name == "densityCompact") {
        for (int y : {8, 14, 20, 26, 32})
            p.drawLine(6, y, 34, y);
    } else if (name == "viewPlain") {
        // Fixed-width cells: even dashes, evenly spaced.
        for (int y : {13, 20, 27})
            for (int x : {6, 17, 28})
                p.drawLine(x, y, x + 6, y);
    } else if (name == "viewText") {
        // Prose: ragged line endings.
        p.drawLine(6, 13, 34, 13);
        p.drawLine(6, 20, 27, 20);
        p.drawLine(6, 27, 31, 27);
    } else if (name == "viewMarkdown") {
        p.setFont(QFont(QApplication::font().family(), 15, QFont::Bold));
        p.setPen(color);
        p.drawText(QRectF(0, 0, 40, 40), Qt::AlignCenter, "M↓");
    } else if (name == "viewHex") {
        p.setFont(QFont(QApplication::font().family(), 14, QFont::Bold));
        p.setPen(color);
        p.drawText(QRectF(0, 0, 40, 40), Qt::AlignCenter, "0x");
    } else if (name == "globe") {
        p.drawEllipse(QPointF(20, 20), 12, 12);
        p.drawEllipse(QPointF(20, 20), 5.5, 12);
        p.drawLine(QPointF(8.5, 16), QPointF(31.5, 16));
        p.drawLine(QPointF(8.5, 24), QPointF(31.5, 24));
    } else if (name == "lock") {
        p.drawRoundedRect(QRectF(10, 18, 20, 14), 3, 3);
        QPainterPath shackle;
        shackle.moveTo(14, 18);
        shackle.lineTo(14, 13);
        shackle.arcTo(QRectF(14, 7, 12, 12), 180, -180);
        shackle.lineTo(26, 18);
        p.drawPath(shackle);
    } else if (name == "groups") {
        p.drawEllipse(QPointF(15, 14), 4.5, 4.5);
        p.drawEllipse(QPointF(26, 16), 3.5, 3.5);
        QPainterPath leftBody;
        leftBody.moveTo(7, 30);
        leftBody.cubicTo(7, 23, 23, 23, 23, 30);
        p.drawPath(leftBody);
        QPainterPath rightBody;
        rightBody.moveTo(22, 30);
        rightBody.cubicTo(22, 24.5, 33, 24.5, 33, 30);
        p.drawPath(rightBody);
    } else if (name == "inbox") {
        p.drawLine(8, 18, 8, 30);
        p.drawLine(8, 30, 32, 30);
        p.drawLine(32, 30, 32, 18);
        QPainterPath slot;
        slot.moveTo(8, 18);
        slot.lineTo(15, 18);
        slot.lineTo(18, 24);
        slot.lineTo(22, 24);
        slot.lineTo(25, 18);
        slot.lineTo(32, 18);
        p.drawPath(slot);
    } else if (name == "drafts") {
        QPainterPath doc;
        doc.moveTo(12, 8);
        doc.lineTo(24, 8);
        doc.lineTo(30, 14);
        doc.lineTo(30, 32);
        doc.lineTo(12, 32);
        doc.closeSubpath();
        p.drawPath(doc);
        p.drawLine(24, 8, 24, 14);
        p.drawLine(24, 14, 30, 14);
        p.drawLine(16, 21, 26, 21);
        p.drawLine(16, 26, 26, 26);
    } else if (name == "outbox") {
        p.drawLine(8, 22, 8, 30);
        p.drawLine(8, 30, 32, 30);
        p.drawLine(32, 30, 32, 22);
        p.drawLine(20, 8, 20, 23);
        QPainterPath arrow;
        arrow.moveTo(14, 14);
        arrow.lineTo(20, 8);
        arrow.lineTo(26, 14);
        p.drawPath(arrow);
    } else if (name == "sent") {
        QPainterPath plane;
        plane.moveTo(33, 7);
        plane.lineTo(16, 33);
        plane.lineTo(12, 22);
        plane.lineTo(7, 20);
        plane.closeSubpath();
        p.drawPath(plane);
        p.drawLine(33, 7, 12, 22);
    } else if (name == "chats") {
        QPainterPath bubble;
        bubble.moveTo(12, 8);
        bubble.lineTo(28, 8);
        bubble.quadTo(33, 8, 33, 13);
        bubble.lineTo(33, 24);
        bubble.quadTo(33, 29, 28, 29);
        bubble.lineTo(17, 29);
        bubble.lineTo(9, 35);
        bubble.lineTo(10, 28);
        bubble.quadTo(7, 27, 7, 24);
        bubble.lineTo(7, 13);
        bubble.quadTo(7, 8, 12, 8);
        p.drawPath(bubble);
        p.drawLine(14, 16, 26, 16);
        p.drawLine(14, 22, 23, 22);
    } else if (name == "channels") {
        p.drawLine(8, 15, 32, 15);
        p.drawLine(8, 25, 32, 25);
        p.drawLine(15, 6, 12, 34);
        p.drawLine(25, 6, 22, 34);
    } else if (name == "broadcasts") {
        p.setBrush(color);
        p.setPen(Qt::NoPen);
        p.drawEllipse(QPointF(20, 20), 2.6, 2.6);
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(color, 2.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        QRectF inner(13, 13, 14, 14);
        p.drawArc(inner, -40 * 16, 80 * 16);
        p.drawArc(inner, 140 * 16, 80 * 16);
        QRectF outer(7, 7, 26, 26);
        p.drawArc(outer, -40 * 16, 80 * 16);
        p.drawArc(outer, 140 * 16, 80 * 16);
    } else if (name == "identities") {
        p.drawEllipse(QPointF(20, 14), 6, 6);
        QPainterPath body;
        body.moveTo(9, 32);
        body.cubicTo(9, 24, 15, 21, 20, 21);
        body.cubicTo(25, 21, 31, 24, 31, 32);
        p.drawPath(body);
    } else if (name == "personAdd") {
        // The identities person, shifted left, with a plus beside it.
        p.drawEllipse(QPointF(16, 14), 5.5, 5.5);
        QPainterPath body;
        body.moveTo(6, 31);
        body.cubicTo(6, 24, 11, 21, 16, 21);
        body.cubicTo(21, 21, 26, 24, 26, 31);
        p.drawPath(body);
        p.drawLine(QPointF(31, 12), QPointF(31, 22));
        p.drawLine(QPointF(26, 17), QPointF(36, 17));
    } else if (name == "contacts") {
        // An address book: a bound cover with a person on it and index tabs.
        p.drawRoundedRect(QRectF(9, 6, 21, 28), 3, 3);
        p.drawLine(QPointF(13, 6), QPointF(13, 34));
        p.drawEllipse(QPointF(21.5, 16), 3.5, 3.5);
        QPainterPath body;
        body.moveTo(16, 27);
        body.cubicTo(16, 22.5, 19, 21.5, 21.5, 21.5);
        body.cubicTo(24, 21.5, 27, 22.5, 27, 27);
        p.drawPath(body);
        p.drawLine(QPointF(30, 11), QPointF(33, 11));
        p.drawLine(QPointF(30, 18), QPointF(33, 18));
        p.drawLine(QPointF(30, 25), QPointF(33, 25));
    } else if (name == "settings") {
        // A gear: six teeth round a hole.
        const auto at = [](double degrees, double radius) {
            const double a = qDegreesToRadians(degrees);
            return QPointF(20 + radius * qCos(a), 20 + radius * qSin(a));
        };
        QPainterPath gear;
        gear.moveTo(at(-18, 10));
        for (int tooth = 0; tooth < 6; ++tooth) {
            const double middle = tooth * 60;
            gear.lineTo(at(middle - 18, 10));
            gear.lineTo(at(middle - 10, 14.5));
            gear.lineTo(at(middle + 10, 14.5));
            gear.lineTo(at(middle + 18, 10));
        }
        gear.closeSubpath();
        p.drawPath(gear);
        p.drawEllipse(QPointF(20, 20), 4.5, 4.5);
    } else if (name == "star" || name == "starFilled") {
        // A five-pointed star: the outline for what is the default, and for a post that can be
        // kept; filled for a post that is.
        QPainterPath star;
        for (int point = 0; point < 10; ++point) {
            const double radius = point % 2 == 0 ? 13.0 : 5.6;
            const double angle = qDegreesToRadians(-90.0 + point * 36.0);
            const QPointF at(20 + radius * qCos(angle), 21.3 + radius * qSin(angle));
            if (point == 0)
                star.moveTo(at);
            else
                star.lineTo(at);
        }
        star.closeSubpath();
        if (name == "starFilled")
            p.setBrush(color);
        p.drawPath(star);
    } else if (name == "nickname") {
        // An @, which is what a nickname starts with.
        auto font = QApplication::font();
        font.setPixelSize(30);
        font.setWeight(QFont::DemiBold);
        p.setFont(font);
        p.drawText(QRectF(0, -1, 40, 40), Qt::AlignCenter, "@");
    } else if (name == "question") {
        // A ?, for asking who somebody is.
        auto font = QApplication::font();
        font.setPixelSize(30);
        font.setWeight(QFont::DemiBold);
        p.setFont(font);
        p.drawText(QRectF(0, -1, 40, 40), Qt::AlignCenter, "?");
    } else if (name == "feed") {
        // Three posts one above the other: a stream.
        p.drawRoundedRect(QRectF(8, 8, 24, 6.5), 2.5, 2.5);
        p.drawRoundedRect(QRectF(8, 16.75, 24, 6.5), 2.5, 2.5);
        p.drawRoundedRect(QRectF(8, 25.5, 24, 6.5), 2.5, 2.5);
    } else if (name == "search") {
        // A magnifying glass: the lens and its handle.
        p.drawEllipse(QPointF(18, 18), 9.5, 9.5);
        p.drawLine(QPointF(25, 25), QPointF(33.5, 33.5));
    } else if (name == "file") {
        // A page with its corner folded.
        QPainterPath page;
        page.moveTo(11, 7);
        page.lineTo(23, 7);
        page.lineTo(30, 14);
        page.lineTo(30, 33);
        page.lineTo(11, 33);
        page.closeSubpath();
        p.drawPath(page);
        QPainterPath fold;
        fold.moveTo(23, 7);
        fold.lineTo(23, 14);
        fold.lineTo(30, 14);
        p.drawPath(fold);
    } else if (name == "download") {
        // An arrow down onto a tray.
        p.drawLine(QPointF(20, 8), QPointF(20, 25));
        p.drawLine(QPointF(13, 18), QPointF(20, 25));
        p.drawLine(QPointF(27, 18), QPointF(20, 25));
        p.drawLine(QPointF(9, 32), QPointF(31, 32));
    } else if (name == "attach") {
        // A paperclip, leaning: an outer loop round an inner one.
        p.translate(20, 20);
        p.rotate(40);
        p.translate(-20, -20);
        QPainterPath clip;
        clip.moveTo(14, 13);
        clip.lineTo(14, 27);
        clip.arcTo(QRectF(14, 21, 12, 12), 180, 180);
        clip.lineTo(26, 11);
        clip.arcTo(QRectF(19, 7.5, 7, 7), 0, 180);
        clip.lineTo(19, 25);
        p.drawPath(clip);
    } else if (name == "eye" || name == "eyeOff") {
        // An eye round its pupil; struck through for the one that hides.
        QPainterPath eye;
        eye.moveTo(7, 20);
        eye.quadTo(20, 6, 33, 20);
        eye.quadTo(20, 34, 7, 20);
        p.drawPath(eye);
        p.drawEllipse(QPointF(20, 20), 4.5, 4.5);
        if (name == "eyeOff")
            p.drawLine(QPointF(10, 30), QPointF(30, 10));
    }
    return QIcon(pixmap);
}
QIcon dotIcon(const QColor &color) {
    QPixmap pixmap(16, 16);
    pixmap.fill(Qt::transparent);
    QPainter p(&pixmap);
    p.setRenderHint(QPainter::Antialiasing);
    p.setBrush(color);
    p.setPen(Qt::NoPen);
    p.drawEllipse(QRectF(2, 2, 12, 12));
    return QIcon(pixmap);
}
} // namespace bm
#include "letter_render.moc"
