#include "markdown_edit.h"
#include "appearance.h"
#include "desktop_window.h"
#include "letter_document.h"
#include "letter_render.h"
#include "storage.h"
#include <QAbstractTextDocumentLayout>
#include <QAction>
#include <QApplication>
#include <QContextMenuEvent>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFocusEvent>
#include <QHBoxLayout>
#include <QHideEvent>
#include <QImageReader>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLineEdit>
#include <QLocale>
#include <QMenu>
#include <QMimeData>
#include <QMimeDatabase>
#include <QMouseEvent>
#include <QPainter>
#include <QScrollBar>
#include <QShortcut>
#include <QStandardPaths>
#include <QTextDocument>
#include <QTextDocumentFragment>
#include <QTextList>
#include <QToolButton>
#include <QUrl>
#include <QWheelEvent>
#include <algorithm>
#include <memory>

namespace bm {
ParagraphType paragraphType(const QTextBlock &block) {
    const auto format = block.blockFormat();
    if (format.hasProperty(QTextFormat::BlockCodeFence) ||
        format.hasProperty(QTextFormat::BlockCodeLanguage))
        return ParagraphType::Code;
    if (const int heading = format.headingLevel())
        return ParagraphType(qBound(1, heading, 6));
    if (auto list = block.textList())
        return list->format().style() == QTextListFormat::ListDecimal ? ParagraphType::NumberedList
                                                                      : ParagraphType::BulletList;
    return ParagraphType::Paragraph;
}
// The gutter mark for a type: ¶ for a paragraph, like MarkText.
QString paragraphSymbol(ParagraphType type) {
    switch (type) {
    case ParagraphType::Paragraph:
        return QString::fromUtf8("¶");
    case ParagraphType::BulletList:
        return QString::fromUtf8("•");
    case ParagraphType::NumberedList:
        return "1.";
    case ParagraphType::Code:
        return "</>";
    default:
        return "H" + QString::number(int(type));
    }
}
QString paragraphTypeName(ParagraphType type) {
    switch (type) {
    case ParagraphType::Paragraph:
        return DesktopWindow::tr("Paragraph");
    case ParagraphType::BulletList:
        return DesktopWindow::tr("Bullet list");
    case ParagraphType::NumberedList:
        return DesktopWindow::tr("Numbered list");
    case ParagraphType::Code:
        return DesktopWindow::tr("Code block");
    default:
        return DesktopWindow::tr("Heading %1").arg(int(type));
    }
}
// MarkText's keys (Linux/Windows): Ctrl+Shift+0..6, Ctrl+H, Ctrl+G, Ctrl+Shift+K.
QKeySequence paragraphShortcut(ParagraphType type) {
    switch (type) {
    case ParagraphType::Paragraph:
        return QKeySequence("Ctrl+Shift+0");
    case ParagraphType::BulletList:
        return QKeySequence("Ctrl+H");
    case ParagraphType::NumberedList:
        return QKeySequence("Ctrl+G");
    case ParagraphType::Code:
        return QKeySequence("Ctrl+Shift+K");
    default:
        return QKeySequence("Ctrl+Shift+" + QString::number(int(type)));
    }
}
QTextCharFormat headingCharFormat(int level) {
    QTextCharFormat t;
    t.setFontWeight(QFont::Bold);
    t.setFontPointSize(level == 1 ? 22 : level == 2 ? 18 : 15);
    return t;
}
// Turns the cursor's paragraph into another type. Its quote level stays: a
// quoted paragraph can become a heading or a list item, but stays quoted.
void setParagraphType(QTextCursor cursor, ParagraphType type) {
    auto block = cursor.block();
    const int level = blockQuoteLevel(block);
    const auto was = paragraphType(block);
    if (was == type)
        return;
    cursor.beginEditBlock();
    if (auto list = block.textList()) {
        list->remove(block);
        auto format = cursor.blockFormat();
        format.setIndent(0);
        cursor.setBlockFormat(format);
    }
    auto format = cursor.blockFormat();
    format.setHeadingLevel(0);
    format.clearProperty(QTextFormat::BlockCodeFence);
    format.clearProperty(QTextFormat::BlockCodeLanguage);
    cursor.setBlockFormat(format);
    QTextCursor text(block);
    text.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
    const auto body = block.document()->defaultFont();
    if (was >= ParagraphType::H1 && was <= ParagraphType::H6) {
        QTextCharFormat plain;
        plain.setFontWeight(QFont::Normal);
        plain.setFontPointSize(body.pointSizeF() > 0 ? body.pointSizeF() : 10);
        plain.setProperty(QTextFormat::FontSizeAdjustment, 0);
        text.mergeCharFormat(plain);
    } else if (was == ParagraphType::Code) {
        QTextCharFormat plain;
        plain.setFontFamilies(QStringList{body.family()});
        plain.setFontFixedPitch(false);
        text.mergeCharFormat(plain);
    }
    if (type >= ParagraphType::H1 && type <= ParagraphType::H6) {
        format = cursor.blockFormat();
        format.setHeadingLevel(int(type));
        cursor.setBlockFormat(format);
        text.mergeCharFormat(headingCharFormat(int(type)));
    } else if (type == ParagraphType::BulletList || type == ParagraphType::NumberedList) {
        QTextListFormat list;
        list.setStyle(type == ParagraphType::BulletList ? QTextListFormat::ListDisc
                                                        : QTextListFormat::ListDecimal);
        cursor.createList(list);
    } else if (type == ParagraphType::Code) {
        format = cursor.blockFormat();
        format.setProperty(QTextFormat::BlockCodeFence, QChar('`'));
        cursor.setBlockFormat(format);
        QTextCharFormat code;
        code.setFontFamilies(addressFont().families());
        code.setFontFixedPitch(true);
        text.mergeCharFormat(code);
    }
    setQuoteLevel(cursor.block(), level);
    cursor.endEditBlock();
}

// What a toolbar over a selection does: to the selection, or to the text typed next.
void toggleBold(QTextEdit *edit) {
    QTextCharFormat f;
    f.setFontWeight(edit->fontWeight() == QFont::Bold ? QFont::Normal : QFont::Bold);
    edit->mergeCurrentCharFormat(f);
}
void toggleItalic(QTextEdit *edit) {
    QTextCharFormat f;
    f.setFontItalic(!edit->fontItalic());
    edit->mergeCurrentCharFormat(f);
}
void toggleStrikeOut(QTextEdit *edit) {
    QTextCharFormat f;
    f.setFontStrikeOut(!edit->currentCharFormat().fontStrikeOut());
    edit->mergeCurrentCharFormat(f);
}
void toggleInlineCode(QTextEdit *edit) {
    bool isCode = edit->currentCharFormat().fontFixedPitch();
    QTextCharFormat f;
    f.setFontFixedPitch(!isCode);
    if (!isCode)
        f.setFontFamilies({"monospace"});
    edit->mergeCurrentCharFormat(f);
}
void insertLink(QTextEdit *edit, QWidget *parent) {
    bool ok;
    auto url =
        QInputDialog::getText(parent, DesktopWindow::tr("Insert link"),
                              DesktopWindow::tr("https:// address"), QLineEdit::Normal, {}, &ok);
    QUrl u(url);
    if (!ok || u.scheme() != "https" || u.host().isEmpty())
        return;
    auto c = edit->textCursor();
    QTextCharFormat f;
    f.setAnchor(true);
    f.setAnchorHref(url);
    f.setFontUnderline(true);
    if (c.hasSelection())
        c.mergeCharFormat(f);
    else
        c.insertText(url, f);
}
void clearFormatting(QTextEdit *edit) {
    auto c = edit->textCursor();
    if (c.hasSelection())
        c.setCharFormat(QTextCharFormat());
    else
        edit->setCurrentCharFormat(QTextCharFormat());
}
QString choosePicture(QWidget *parent) {
    // Given no folder, Qt starts a dialog in the working directory: the root, for an app started
    // from the Finder.
    auto folder = QStandardPaths::writableLocation(QStandardPaths::PicturesLocation);
    if (folder.isEmpty() || !QFileInfo(folder).isDir())
        folder = QDir::homePath();
    QFileDialog::Options options;
    if (qApp->testAttribute(Qt::AA_DontUseNativeDialogs))
        options |= QFileDialog::DontUseNativeDialog;
    return QFileDialog::getOpenFileName(
        parent, DesktopWindow::tr("Insert picture"), folder,
        DesktopWindow::tr("Pictures (*.png *.jpg *.jpeg *.gif *.webp *.bmp)"), nullptr, options);
}

PictureResult insertPictureFile(QTextEdit *edit, const QString &path, int room) {
    QImageReader reader(path);
    reader.setAutoTransform(true);
    const auto image = reader.read();
    if (image.isNull())
        return PictureResult::Unreadable;
    const auto url = imageDataUrl(image, qMin(room, kMaxLetterPicture));
    if (url.isEmpty())
        return PictureResult::NoRoom;
    QTextImageFormat format;
    format.setName(url);
    format.setProperty(QTextFormat::ImageAltText, QFileInfo(path).completeBaseName());
    auto cursor = edit->textCursor();
    cursor.beginEditBlock();
    if (!cursor.block().text().isEmpty())
        cursor.insertBlock();
    cursor.insertImage(format);
    cursor.insertBlock();
    cursor.endEditBlock();
    edit->setTextCursor(cursor);
    return PictureResult::Inserted;
}

namespace {
QString fileType(const QString &path) {
    return QMimeDatabase().mimeTypeForFile(path).name();
}
// What a file of this many bytes adds to a letter's text: its data: URL, the reference to it (the
// label, Markdown-escaped, at most twice its length) and the lines round them.
qint64 fileCost(const QString &name, const QString &type, qint64 size) {
    return fileDataUrlLength(name, type, size) + 2 * name.toUtf8().size() + 32;
}
QString amount(qint64 bytes) {
    return QLocale().formattedDataSize(bytes, 0, QLocale::DataSizeTraditionalFormat);
}
} // namespace

FileResult attachFile(QTextEdit *edit, const QString &path, int room) {
    const QFileInfo info(path);
    if (info.isDir())
        return FileResult::Folder;
    if (!info.isFile() || !info.isReadable())
        return FileResult::Unreadable;
    const auto name = info.fileName(), type = fileType(path);
    if (fileCost(name, type, info.size()) > room)
        return FileResult::NoRoom;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return FileResult::Unreadable;
    const auto bytes = file.read(info.size() + 1); // a byte more: one that grew is measured again
    if (file.error() != QFileDevice::NoError)
        return FileResult::Unreadable;
    if (fileCost(name, type, bytes.size()) > room)
        return FileResult::NoRoom;
    auto cursor = edit->textCursor();
    cursor.beginEditBlock();
    if (!cursor.block().text().isEmpty())
        cursor.insertBlock();
    cursor.insertText(QString(QChar::ObjectReplacementCharacter),
                      fileFormat(fileDataUrl(name, type, bytes), name));
    // The text that goes on under it takes nothing of the file's format.
    cursor.insertBlock(cursor.blockFormat(), QTextCharFormat());
    cursor.endEditBlock();
    edit->setTextCursor(cursor);
    edit->setCurrentCharFormat(QTextCharFormat());
    return FileResult::Attached;
}

QStringList attachFiles(QTextEdit *edit, const QStringList &paths, const std::function<int()> &room) {
    QStringList failures;
    for (const auto &path : paths) {
        const int left = room();
        const auto result = attachFile(edit, path, left);
        if (result != FileResult::Attached)
            failures << attachFailure(result, path, left);
    }
    return failures;
}

QString attachFailure(FileResult result, const QString &path, int room) {
    const QFileInfo info(path);
    const auto name = info.fileName().isEmpty() ? QDir::toNativeSeparators(path) : info.fileName();
    switch (result) {
    case FileResult::Folder:
        return DesktopWindow::tr("“%1” is a folder. Attach the files in it, or a zip of it.").arg(name);
    case FileResult::Unreadable:
        return DesktopWindow::tr("“%1” could not be read.").arg(name);
    case FileResult::NoRoom: {
        const auto type = fileType(path);
        const qint64 left = std::max<qint64>(0, room - fileCost(name, type, 0)) / 4 * 3;
        return DesktopWindow::tr("“%1” is %2, and there is room for %3 more: one Bitmessage object "
                                 "carries at most %4.")
            .arg(name, amount(info.size()), amount(left), amount(kMaxLetterText));
    }
    case FileResult::Attached:
        break;
    }
    return {};
}

QStringList chooseAttachments(QWidget *parent) {
    static QString lastFolder; // where the last files came from, this session
    auto folder = lastFolder;
    if (folder.isEmpty() || !QFileInfo(folder).isDir())
        folder = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    if (folder.isEmpty() || !QFileInfo(folder).isDir())
        folder = QDir::homePath();
    QFileDialog::Options options;
    if (qApp->testAttribute(Qt::AA_DontUseNativeDialogs))
        options |= QFileDialog::DontUseNativeDialog;
    const auto paths = QFileDialog::getOpenFileNames(parent, DesktopWindow::tr("Attach files"),
                                                     folder, QString(), nullptr, options);
    if (!paths.isEmpty())
        lastFolder = QFileInfo(paths.first()).absolutePath();
    return paths;
}

bool hasLocalFiles(const QMimeData *mime) {
    if (!mime || !mime->hasUrls())
        return false;
    const auto urls = mime->urls();
    return std::any_of(urls.cbegin(), urls.cend(), [](const QUrl &url) { return url.isLocalFile(); });
}

bool isPictureFile(const QString &path) {
    // By what the file is, not by what a reader of pictures makes of any bytes; drawings (SVG) stay
    // files, as drawn.
    const auto type = fileType(path);
    return type.startsWith("image/") && type != "image/svg+xml" && QImageReader(path).canRead();
}

MarkdownEdit::MarkdownEdit(QWidget *parent) : QTextEdit(parent) {
    for (auto type : {ParagraphType::Paragraph, ParagraphType::H1, ParagraphType::H2,
                      ParagraphType::H3, ParagraphType::H4, ParagraphType::H5, ParagraphType::H6,
                      ParagraphType::BulletList, ParagraphType::NumberedList, ParagraphType::Code})
        shortcut(paragraphShortcut(type), [this, type] { turnInto(type); });
    shortcut(QKeySequence("Ctrl+Shift+E"), [this] { duplicateParagraph(); });
    shortcut(QKeySequence("Ctrl+Shift+N"), [this] { newParagraph(); });
    shortcut(QKeySequence("Ctrl+Shift+D"), [this] { deleteParagraph(); });
    // Text typed next to a file is text: Qt would give it the file's format (its data: URL among
    // it) less the object.
    connect(this, &QTextEdit::cursorPositionChanged, this, [this] {
        if (textCursor().hasSelection()) // setting the format would change the selected text
            return;
        auto format = currentCharFormat();
        if (!format.hasProperty(kFileUrlProperty))
            return;
        for (int property :
             {int(QTextFormat::ObjectType), kFileUrlProperty, kFileLabelProperty, kFileSizeProperty,
              kFileNameProperty, kFileTypeProperty, int(QTextFormat::TextVerticalAlignment)})
            format.clearProperty(property);
        setCurrentCharFormat(format);
    });
}
void MarkdownEdit::dropFiles(const QList<QUrl> &urls) {
    QStringList files;
    for (const auto &url : urls) {
        if (!url.isLocalFile())
            continue;
        const auto path = url.toLocalFile();
        if (onInsertImageRequested && (isPictureFile(path) || !onAttachFilesRequested))
            onInsertImageRequested(path);
        else
            files << path;
    }
    if (!files.isEmpty() && onAttachFilesRequested)
        onAttachFilesRequested(files);
}
void MarkdownEdit::turnInto(ParagraphType type) {
    setParagraphType(textCursor(), type);
}
void MarkdownEdit::duplicateParagraph() {
    const auto block = textCursor().block();
    QTextCursor source(block);
    source.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
    const auto contents = source.selection();
    QTextCursor c(block);
    c.beginEditBlock();
    c.movePosition(QTextCursor::EndOfBlock);
    c.insertBlock(block.blockFormat(), block.charFormat());
    c.insertFragment(contents);
    if (auto list = block.textList())
        list->add(c.block());
    c.endEditBlock();
    setTextCursor(c);
}
// A new, unquoted paragraph below this one: the way to answer inline,
// between quoted paragraphs.
void MarkdownEdit::newParagraph() {
    auto c = textCursor();
    c.beginEditBlock();
    c.movePosition(QTextCursor::EndOfBlock);
    QTextBlockFormat plain;
    plain.setBottomMargin(c.blockFormat().bottomMargin());
    c.insertBlock(plain, QTextCharFormat());
    setQuoteLevel(c.block(), 0);
    c.endEditBlock();
    setTextCursor(c);
}
void MarkdownEdit::deleteParagraph() {
    auto c = textCursor();
    c.beginEditBlock();
    c.movePosition(QTextCursor::StartOfBlock);
    c.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
    if (!c.atEnd())
        c.movePosition(QTextCursor::NextCharacter, QTextCursor::KeepAnchor);
    else if (c.block().previous().isValid()) {
        // The last paragraph: take the break before it instead.
        c.movePosition(QTextCursor::StartOfBlock);
        c.movePosition(QTextCursor::PreviousCharacter);
        c.movePosition(QTextCursor::End, QTextCursor::KeepAnchor);
    }
    c.removeSelectedText();
    c.endEditBlock();
    setTextCursor(c);
}
void MarkdownEdit::contextMenuEvent(QContextMenuEvent *event) {
    std::unique_ptr<QMenu> menu(createStandardContextMenu());
    menu->addSeparator();
    auto action = menu->addAction(DesktopWindow::tr("Insert image..."));
    connect(action, &QAction::triggered, this, [this] {
        if (onInsertImageRequested)
            onInsertImageRequested(QString());
    });
    if (onAttachFilesRequested) {
        auto attach = menu->addAction(DesktopWindow::tr("Attach files..."));
        attach->setObjectName("attachFile");
        connect(attach, &QAction::triggered, this, [this] { onAttachFilesRequested({}); });
    }
    menu->exec(event->globalPos());
}
void MarkdownEdit::paintEvent(QPaintEvent *event) {
    QTextEdit::paintEvent(event);
    paintQuoteBars(this);
}
void MarkdownEdit::keyPressEvent(QKeyEvent *event) {
    if (event->key() == Qt::Key_Space && tryAutoFormat())
        return;
    if (keepQuotes(event))
        return;
    QTextEdit::keyPressEvent(event);
}
// A text that scrolls keeps the wheel, also at its end: the page round it (the Feed the post box is
// in) does not scroll instead. One that shows all of it lets the wheel go on to that page.
void MarkdownEdit::wheelEvent(QWheelEvent *event) {
    QTextEdit::wheelEvent(event);
    if (verticalScrollBar()->maximum() > 0)
        event->accept();
}
namespace {
// The text a copy carries for the editor itself: the selection as a letter writes it.
const QString kMarkdownMime = QStringLiteral("application/x-ynotbit-markdown");
} // namespace
bool MarkdownEdit::canInsertFromMimeData(const QMimeData *source) const {
    // Files from the Finder or the Explorer come as their addresses alone.
    return hasLocalFiles(source) || source->hasFormat(kMarkdownMime) ||
           QTextEdit::canInsertFromMimeData(source);
}
QMimeData *MarkdownEdit::createMimeDataFromSelection() const {
    const auto selection = textCursor().selection();
    QTextDocument copy;
    QTextCursor cursor(&copy);
    cursor.insertFragment(selection);
    auto mime = new QMimeData;
    mime->setData(kMarkdownMime, letterMarkdown(&copy).toUtf8());
    mime->setHtml(selection.toHtml());
    // For other programs: a file is its name after a paperclip, a picture is left out. From the
    // end, so that the places of the ones before stay.
    struct Object {
        int position;
        QString text;
    };
    QList<Object> objects;
    for (auto block = copy.begin(); block.isValid(); block = block.next())
        for (auto it = block.begin(); !it.atEnd(); ++it) {
            const auto format = it.fragment().charFormat();
            if (isFileFormat(format) || format.isImageFormat())
                for (int i = 0; i < it.fragment().length(); ++i)
                    objects.prepend({it.fragment().position() + i,
                                     isFileFormat(format) ? "📎 " + fileLabel(format) : QString()});
        }
    for (const auto &object : std::as_const(objects)) {
        cursor.setPosition(object.position);
        cursor.setPosition(object.position + 1, QTextCursor::KeepAnchor);
        cursor.insertText(object.text, QTextCharFormat());
    }
    mime->setText(copy.toPlainText());
    return mime;
}
void MarkdownEdit::insertFromMimeData(const QMimeData *source) {
    if (source->hasFormat(kMarkdownMime)) {
        insertMarkdown(QString::fromUtf8(source->data(kMarkdownMime)));
        return;
    }
    if (hasLocalFiles(source)) {
        dropFiles(source->urls());
        return;
    }
    if (source->hasText() && looksLikeMarkdown(source->text())) {
        insertMarkdown(source->text());
        return;
    }
    QTextEdit::insertFromMimeData(source);
}
void MarkdownEdit::shortcut(const QKeySequence &keys, std::function<void()> fn) {
    auto s = new QShortcut(keys, this);
    s->setContext(Qt::WidgetShortcut);
    connect(s, &QShortcut::activated, this, std::move(fn));
}
// Quoted paragraphs keep their quote: text can be edited or deleted, but
// a quoted paragraph never merges into an unquoted one (or the reverse),
// which is how Backspace or Delete at a boundary would drop the quote.
// Enter on an empty quoted line leaves the quote, to answer inline.
bool MarkdownEdit::keepQuotes(QKeyEvent *event) {
    auto c = textCursor();
    if (c.hasSelection())
        return false;
    const auto block = c.block();
    const int level = blockQuoteLevel(block);
    const bool empty = block.text().isEmpty();
    if (event->key() == Qt::Key_Backspace && c.atBlockStart()) {
        const auto previous = block.previous();
        if (previous.isValid() && blockQuoteLevel(previous) != level && !empty)
            return true;
    } else if (event->key() == Qt::Key_Delete && c.atBlockEnd()) {
        const auto next = block.next();
        if (next.isValid() && blockQuoteLevel(next) != level) {
            if (!empty || next.text().isEmpty())
                return true;
            // An empty line before a quote: remove it, not the quote.
            c.beginEditBlock();
            c.setBlockFormat(next.blockFormat());
            c.deleteChar();
            c.endEditBlock();
            return true;
        }
    } else if ((event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) && level > 0 &&
               empty && !(event->modifiers() & Qt::ShiftModifier)) {
        setQuoteLevel(block, 0);
        return true;
    }
    return false;
}
void MarkdownEdit::insertMarkdown(const QString &text) {
    QTextDocument doc;
    loadLetter(&doc, text, true);
    // Match this app's own "# "-triggered heading sizes rather than Qt's
    // markdown-parser defaults, so a pasted heading looks the same as one
    // typed by hand.
    for (auto block = doc.begin(); block.isValid(); block = block.next()) {
        int level = block.blockFormat().headingLevel();
        if (level <= 0)
            continue;
        QTextCursor c(block);
        c.setPosition(block.position());
        c.setPosition(block.position() + block.length() - 1, QTextCursor::KeepAnchor);
        c.mergeCharFormat(headingCharFormat(level));
    }
    auto cursor = textCursor();
    cursor.beginEditBlock();
    if (cursor.hasSelection())
        cursor.removeSelectedText();
    QTextCursor docCursor(&doc);
    docCursor.select(QTextCursor::Document);
    cursor.insertFragment(docCursor.selection());
    cursor.endEditBlock();
    setTextCursor(cursor);
}
bool MarkdownEdit::tryAutoFormat() {
    auto cursor = textCursor();
    if (cursor.hasSelection())
        return false;
    auto block = cursor.block();
    auto prefix = block.text().left(cursor.position() - block.position());
    auto apply = [&](const std::function<void(QTextCursor &)> &fn) {
        cursor.beginEditBlock();
        cursor.movePosition(QTextCursor::StartOfBlock, QTextCursor::KeepAnchor);
        cursor.removeSelectedText();
        fn(cursor);
        cursor.endEditBlock();
        setTextCursor(cursor);
        return true;
    };
    if (prefix == "#" || prefix == "##" || prefix == "###")
        return apply([&](QTextCursor &c) { setParagraphType(c, ParagraphType(prefix.size())); });
    if (prefix == "-" || prefix == "*")
        return apply([](QTextCursor &c) { setParagraphType(c, ParagraphType::BulletList); });
    if (prefix == "1.")
        return apply([](QTextCursor &c) { setParagraphType(c, ParagraphType::NumberedList); });
    if (prefix == ">")
        return apply(
            [](QTextCursor &c) { setQuoteLevel(c.block(), blockQuoteLevel(c.block()) + 1); });
    return false;
}
HeadingGutter::HeadingGutter(MarkdownEdit *editor) : editor_(editor) {
    setFixedWidth(34);
    setMouseTracking(true);
    setToolTip(DesktopWindow::tr("Paragraph type"));
    connect(editor_->document(), &QTextDocument::contentsChanged, this, [this] { update(); });
    connect(editor_, &QTextEdit::cursorPositionChanged, this, [this] { update(); });
    connect(editor_->verticalScrollBar(), &QScrollBar::valueChanged, this, [this] { update(); });
}
// The menu for a paragraph, as the gutter shows it.
QMenu *HeadingGutter::menuFor(QTextBlock block) {
    auto cursor = editor_->textCursor();
    if (cursor.block() != block) {
        cursor.setPosition(block.position());
        editor_->setTextCursor(cursor);
    }
    auto menu = new QMenu(this);
    menu->setObjectName("paragraphMenu");
    menu->setAttribute(Qt::WA_DeleteOnClose);
    menu->addSection(DesktopWindow::tr("Turn into"));
    const auto current = paragraphType(block);
    for (auto type :
         {ParagraphType::Paragraph, ParagraphType::H1, ParagraphType::H2, ParagraphType::H3,
          ParagraphType::H4, ParagraphType::H5, ParagraphType::H6, ParagraphType::BulletList,
          ParagraphType::NumberedList, ParagraphType::Code}) {
        auto action = menu->addAction(paragraphSymbol(type) + "   " + paragraphTypeName(type),
                                      editor_, [this, type] { editor_->turnInto(type); });
        action->setObjectName(QString("turnInto_%1").arg(int(type)));
        // Only the current type carries a mark, as in MarkText.
        action->setCheckable(type == current);
        action->setChecked(type == current);
        action->setShortcut(paragraphShortcut(type));
        // Shown as a hint only: the editor owns the key itself.
        action->setShortcutContext(Qt::WidgetShortcut);
        action->setShortcutVisibleInContextMenu(true);
    }
    menu->addSeparator();
    auto insertImageAction = menu->addAction(DesktopWindow::tr("Insert image..."), editor_, [this] {
        if (editor_->onInsertImageRequested)
            editor_->onInsertImageRequested(QString());
    });
    insertImageAction->setObjectName("insertImage");
    if (editor_->onAttachFilesRequested)
        menu->addAction(DesktopWindow::tr("Attach files..."), editor_, [this] {
                if (editor_->onAttachFilesRequested)
                    editor_->onAttachFilesRequested({});
            })->setObjectName("attachFile");
    menu->addSeparator();
    const struct {
        QString name, text;
        QKeySequence keys;
        void (MarkdownEdit::*act)();
    } actions[] = {
        {"duplicateParagraph", DesktopWindow::tr("Duplicate"), QKeySequence("Ctrl+Shift+E"),
         &MarkdownEdit::duplicateParagraph},
        {"newParagraph", DesktopWindow::tr("New paragraph below"), QKeySequence("Ctrl+Shift+N"),
         &MarkdownEdit::newParagraph},
        {"deleteParagraph", DesktopWindow::tr("Delete paragraph"), QKeySequence("Ctrl+Shift+D"),
         &MarkdownEdit::deleteParagraph},
    };
    for (const auto &a : actions) {
        auto action = menu->addAction(a.text, editor_, [this, act = a.act] { (editor_->*act)(); });
        action->setObjectName(a.name);
        action->setShortcut(a.keys);
        action->setShortcutContext(Qt::WidgetShortcut);
        action->setShortcutVisibleInContextMenu(true);
    }
    return menu;
}
QRect HeadingGutter::markRect(const QTextBlock &block) const {
    const auto rect = editor_->document()->documentLayout()->blockBoundingRect(block);
    const int top =
        int(rect.top()) - editor_->verticalScrollBar()->value() + editor_->viewport()->y();
    return QRect(2, top, width() - 6, qMax(18, qMin(int(rect.height()), 26)));
}
void HeadingGutter::paintEvent(QPaintEvent *) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    auto f = p.font();
    f.setPointSize(9);
    f.setBold(true);
    p.setFont(f);
    const auto current = editor_->textCursor().block();
    auto doc = editor_->document();
    for (auto block = doc->begin(); block.isValid(); block = block.next()) {
        const auto rect = markRect(block);
        if (rect.bottom() < 0 || rect.top() > height())
            continue;
        const bool active = block == current || block == hovered_;
        const auto type = paragraphType(block);
        if (!active && (type < ParagraphType::H1 || type > ParagraphType::H6))
            continue;
        if (block == hovered_) {
            auto fill = palette().color(QPalette::Highlight);
            fill.setAlpha(60);
            p.setPen(Qt::NoPen);
            p.setBrush(fill);
            p.drawRoundedRect(rect, 4, 4);
        }
        p.setPen(palette().color(active ? QPalette::Text : QPalette::PlaceholderText));
        p.drawText(rect, Qt::AlignCenter, paragraphSymbol(type));
    }
}
void HeadingGutter::mouseMoveEvent(QMouseEvent *event) {
    const auto block = blockAt(event->position().y());
    if (block != hovered_) {
        hovered_ = block;
        setCursor(block.isValid() ? Qt::PointingHandCursor : Qt::ArrowCursor);
        update();
    }
}
void HeadingGutter::leaveEvent(QEvent *) {
    hovered_ = QTextBlock();
    update();
}
void HeadingGutter::mousePressEvent(QMouseEvent *event) {
    const auto block = blockAt(event->position().y());
    if (!block.isValid())
        return;
    auto menu = menuFor(block);
    menu->popup(mapToGlobal(markRect(block).bottomLeft()));
}
QTextBlock HeadingGutter::blockAt(qreal y) const {
    for (auto block = editor_->document()->begin(); block.isValid(); block = block.next()) {
        const auto rect = editor_->document()->documentLayout()->blockBoundingRect(block);
        const qreal top =
            rect.top() - editor_->verticalScrollBar()->value() + editor_->viewport()->y();
        if (y >= top && y < top + rect.height())
            return block;
    }
    return {};
}

MarkdownPane::MarkdownPane(bool dark, QWidget *parent) : QWidget(parent) {
    edit_ = new MarkdownEdit;
    edit_->setAcceptRichText(false);
    auto doc = new SafeDocument(edit_);
    edit_->setDocument(doc);
    new AddressHighlighter(doc);
    // After the document: the gutter follows the one the editor has when the gutter is made.
    gutter_ = new HeadingGutter(edit_);
    gutter_->setObjectName("headingGutter");
    row_ = new QHBoxLayout(this);
    row_->setContentsMargins(0, 0, 0, 0);
    row_->setSpacing(4);
    row_->addWidget(gutter_);
    row_->addWidget(edit_, 1);
    // Formatting lives on the toolbar that floats over a selection; the actions sit on the editor
    // so that their keys work without it.
    const struct {
        const char *icon, *action, *button;
        QString tip;
        QKeySequence keys;
        std::function<void()> act;
    } formats[] = {
        {"bold", "boldAction", "floatBoldButton", DesktopWindow::tr("Bold"),
         QKeySequence(QKeySequence::Bold), [this] { toggleBold(edit_); }},
        {"italic", "italicAction", "floatItalicButton", DesktopWindow::tr("Italic"),
         QKeySequence(QKeySequence::Italic), [this] { toggleItalic(edit_); }},
        {"strike", "strikeAction", "floatStrikeButton", DesktopWindow::tr("Strikethrough"),
         QKeySequence(), [this] { toggleStrikeOut(edit_); }},
        {"code", "codeAction", "floatCodeButton", DesktopWindow::tr("Inline code"), QKeySequence(),
         [this] { toggleInlineCode(edit_); }},
        {"link", "linkAction", "floatLinkButton", DesktopWindow::tr("Link"), QKeySequence(),
         [this] { insertLink(edit_, this); }},
        {"eraser", "clearFormatAction", "floatClearButton", DesktopWindow::tr("Clear formatting"),
         QKeySequence(), [this] { clearFormatting(edit_); }},
    };
    toolbar_ = new QWidget(this, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowDoesNotAcceptFocus);
    toolbar_->setObjectName("floatingToolbar");
    toolbar_->setAttribute(Qt::WA_ShowWithoutActivating);
    auto buttons = new QHBoxLayout(toolbar_);
    buttons->setContentsMargins(4, 4, 4, 4);
    buttons->setSpacing(2);
    for (const auto &format : formats) {
        auto action = new QAction(materialIcon(format.icon, iconColor(dark)), format.tip, edit_);
        action->setObjectName(format.action);
        action->setProperty("iconName", format.icon); // to draw it again in the other theme
        action->setShortcut(format.keys);
        action->setShortcutContext(Qt::WidgetShortcut);
        edit_->addAction(action);
        connect(action, &QAction::triggered, this, [this, act = format.act] {
            act();
            edit_->setFocus();
        });
        auto button = new QToolButton;
        button->setObjectName(format.button);
        button->setDefaultAction(action);
        button->setIconSize(QSize(20, 20));
        buttons->addWidget(button);
    }
    toolbar_->hide();
    connect(edit_, &QTextEdit::selectionChanged, this, [this] {
        if (edit_->textCursor().hasSelection())
            showToolbar();
        else
            toolbar_->hide();
    });
    edit_->installEventFilter(this);
}
void MarkdownPane::setGutterSpacing(int spacing) {
    row_->setSpacing(spacing);
}
void MarkdownPane::setDark(bool dark) {
    for (auto action : edit_->actions()) {
        const auto name = action->property("iconName").toString();
        if (!name.isEmpty())
            action->setIcon(materialIcon(name, iconColor(dark)));
    }
}
void MarkdownPane::spaceParagraphs() {
    for (auto block = edit_->document()->begin(); block.isValid(); block = block.next()) {
        auto format = block.blockFormat();
        format.setBottomMargin(block.textList() ? 2 : 8);
        QTextCursor(block).setBlockFormat(format);
    }
}
void MarkdownPane::hideToolbar() {
    toolbar_->hide();
}
void MarkdownPane::showToolbar() {
    if (!isVisible())
        return;
    auto cursor = edit_->textCursor();
    cursor.setPosition(qMin(cursor.anchor(), cursor.position()));
    const auto point = edit_->viewport()->mapToGlobal(edit_->cursorRect(cursor).topLeft());
    toolbar_->adjustSize();
    toolbar_->move(point.x(), point.y() - toolbar_->height() - 6);
    toolbar_->show();
}
void MarkdownPane::hideEvent(QHideEvent *event) {
    QWidget::hideEvent(event);
    toolbar_->hide();
}
bool MarkdownPane::eventFilter(QObject *watched, QEvent *event) {
    // The reader moved on to another widget. A menu opening (the paragraph menu) or another window
    // coming to the front (the box that asks for a link, the toolbar itself) is not that.
    if (watched == edit_ && event->type() == QEvent::FocusOut) {
        const auto reason = static_cast<QFocusEvent *>(event)->reason();
        if (reason != Qt::PopupFocusReason && reason != Qt::ActiveWindowFocusReason)
            toolbar_->hide();
    }
    return QWidget::eventFilter(watched, event);
}

} // namespace bm
