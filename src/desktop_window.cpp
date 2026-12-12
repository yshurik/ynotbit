#include "address_delegate.h"
#include "address_label.h"
#include "ellipsis_label.h"
#include "desktop_window.h"
#include "app_badge.h"
#include "pybm_import_dialog.h"
#include "rail_badge.h"
#include "settings_pane.h"
#include "new_vault_dialog.h"
#include "nickname_dialog.h"
#include "coolname.h"
#include "session.h"
#include "i18n.h"
#include "quoting.h"
#include "letter_document.h"
#include "letter_render.h"
#include "feed_view.h"
#include "find_people_dialog.h"
#include "chats_pane.h"
#include "new_chat_dialog.h"
#include "join_channel_dialog.h"
#include "subscribe_dialog.h"
#include "nick_client.h"
#include "tray_icon.h"
#include "mac_integration.h"
#include "updates.h"
#include "qrcodegen.hpp"
#include <QCryptographicHash>
#include <QDesktopServices>
#include <QFileInfo>
#include <QSettings>
#include <QStandardPaths>
#include <QTextList>
#include <QtWidgets>

namespace bm {
namespace {
// What Quit does: ends the app, which asks every window to close first, so a draft that can't be
// saved keeps it going. Tests put their own here.
std::function<void()> &quitHandler() {
    static std::function<void()> handler = [] { QCoreApplication::quit(); };
    return handler;
}
// A letter's trust class, the way a postal border once told you how a piece
// of mail got to you before you read a word of it: plain domestic mail had
// no border; airmail carried a red/blue diagonal stripe; special/urgent
// service used green and yellow. Here: an ordinary direct letter, a chan
// post signed by a known member, a chan post signed anonymously with the
// chan's own shared key (delivery.cpp's chanBroadcast path -- sender ==
// recipient is how that's recognized, matching MessageModel's anonymous
// filter), and a public broadcast.
enum class LetterKind { Personal, ChanPersonal, ChanAnonymous, Broadcast };
LetterKind classifyLetter(const QString &folder, const QString &from, const QString &to) {
    if (folder == "Broadcasts")
        return LetterKind::Broadcast;
    if (folder == "Channels")
        return from == to ? LetterKind::ChanAnonymous : LetterKind::ChanPersonal;
    return LetterKind::Personal;
}
struct KindColors {
    QColor a, b;
    bool diagonal;
};
// Solid accent for a chan-personal post; green/yellow diagonal for broadcast
// (echoing old special-delivery markings). Chan-anonymous gets a translucent
// gray diagonal rather than a loud color -- it should read as "unattributed"
// rather than "urgent", and alpha over whatever's underneath keeps it legible
// on both a dark and a light palette without a separate color per theme.
KindColors kindColors(LetterKind kind, const QPalette &palette) {
    // Every letter's border shares one faint ground -- the theme's own text
    // colour at low alpha, so it reads as a near-white watermark on a light
    // theme and the reverse on a dark one -- and only the stripes laid over
    // it say what kind of letter this is. A fixed gray would look like a
    // smudge on light themes and vanish on dark ones.
    const auto ink = palette.color(QPalette::WindowText);
    const QColor ground(ink.red(), ink.green(), ink.blue(), 18);
    switch (kind) {
    case LetterKind::Personal:
        // A direct letter (Inbox/Outbox/Sent/...). Saturated enough to still
        // read as green over a dark pane that already leans blue/teal.
        return {ground, QColor(30, 170, 60, 60), true};
    case LetterKind::ChanPersonal:
        // A chan post from a known member.
        return {ground, QColor(60, 125, 217, 60), true};
    case LetterKind::ChanAnonymous:
        // No colour at all: nobody vouches for it.
        return {ground, QColor(ink.red(), ink.green(), ink.blue(), 7), true};
    case LetterKind::Broadcast:
        return {QColor("#2e8b57"), QColor("#e0b400"), true};
    }
    return {{}, {}, false};
}
// The diagonal stripes are one continuous pattern rotated about a single
// shared origin, then revealed through whatever region is clipped in --
// so the same lines keep running unbroken wherever they cross a clip edge.
void paintDiagonalStripes(QPainter &p, QPoint origin, int span, KindColors c) {
    p.setPen(Qt::NoPen);
    p.setBrush(c.b);
    p.translate(origin);
    p.rotate(45);
    for (int x = -span; x < span; x += 8)
        p.drawRect(x, -span, 4, span * 2);
}
// Paints a full border ring around outer, bandWidth thick on all four sides,
// for a letter's kind -- used for the reader pane and message window frames.
// The diagonal pattern is drawn once from outer's own center and clipped to
// the ring, so it continues seamlessly around each corner instead of the
// four sides showing four unrelated, misaligned patterns.
void paintKindBorder(QPainter &p, QRect outer, int bandWidth, LetterKind kind,
                     const QPalette &palette) {
    if (outer.isEmpty())
        return;
    const auto c = kindColors(kind, palette);
    QRegion ring(outer);
    ring -= outer.adjusted(bandWidth, bandWidth, -bandWidth, -bandWidth);
    p.save();
    p.setClipRegion(ring);
    p.fillRect(outer, c.a);
    if (c.diagonal)
        paintDiagonalStripes(p, outer.center(), outer.width() + outer.height(), c);
    p.restore();
}
// A delivery state code ("awaiting_ack") as the reader sees it. Unknown codes
// fall back to the code itself, spaced and capitalized.
QString deliveryStateLabel(const QString &state) {
    struct Label {
        const char *source, *comment;
    };
    // "delivery state" keeps these apart from same-looking words elsewhere,
    // e.g. the Sent folder.
    static const QHash<QString, Label> labels{
        {"queued", QT_TRANSLATE_NOOP3("bm::DesktopWindow", "Queued", "delivery state")},
        {"awaiting_pubkey", QT_TRANSLATE_NOOP3("bm::DesktopWindow", "Awaiting recipient key", "delivery state")},
        {"key_available", QT_TRANSLATE_NOOP3("bm::DesktopWindow", "Recipient key available", "delivery state")},
        {"calculating_ack", QT_TRANSLATE_NOOP3("bm::DesktopWindow", "Preparing receipt", "delivery state")},
        {"calculating_message", QT_TRANSLATE_NOOP3("bm::DesktopWindow", "Proof of work", "delivery state")},
        {"mining", QT_TRANSLATE_NOOP3("bm::DesktopWindow", "Proof of work", "delivery state")},
        {"prepared", QT_TRANSLATE_NOOP3("bm::DesktopWindow", "Prepared", "delivery state")},
        {"ready", QT_TRANSLATE_NOOP3("bm::DesktopWindow", "Ready", "delivery state")},
        {"publishing", QT_TRANSLATE_NOOP3("bm::DesktopWindow", "Submitting to relay", "delivery state")},
        {"offered", QT_TRANSLATE_NOOP3("bm::DesktopWindow", "Offered to peers", "delivery state")},
        {"published", QT_TRANSLATE_NOOP3("bm::DesktopWindow", "Published", "delivery state")},
        {"sent", QT_TRANSLATE_NOOP3("bm::DesktopWindow", "Sent", "delivery state")},
        {"awaiting_ack", QT_TRANSLATE_NOOP3("bm::DesktopWindow", "Awaiting acknowledgment", "delivery state")},
        {"acknowledged", QT_TRANSLATE_NOOP3("bm::DesktopWindow", "Acknowledged", "delivery state")},
        {"rejected", QT_TRANSLATE_NOOP3("bm::DesktopWindow", "Rejected", "delivery state")},
        {"failed", QT_TRANSLATE_NOOP3("bm::DesktopWindow", "Failed", "delivery state")},
        {"expired", QT_TRANSLATE_NOOP3("bm::DesktopWindow", "Expired", "delivery state")},
        {"cancelled", QT_TRANSLATE_NOOP3("bm::DesktopWindow", "Cancelled", "delivery state")},
    };
    if (labels.contains(state)) {
        const auto known = labels.value(state);
        return DesktopWindow::tr(known.source, known.comment);
    }
    auto label = state;
    label.replace('_', ' ');
    if (!label.isEmpty())
        label[0] = label[0].toUpper();
    return label;
}
class LetterDelegate : public QStyledItemDelegate {
  public:
    LetterDelegate(QObject *parent, QString density)
        : QStyledItemDelegate(parent), density_(std::move(density)) {}
    QSize sizeHint(const QStyleOptionViewItem &, const QModelIndex &) const override {
        if (density_ == "compact")
            return {280, 30};
        if (density_ == "cozy")
            return {280, 58};
        return {280, 94};
    }
    void paint(QPainter *p, const QStyleOptionViewItem &o, const QModelIndex &i) const override {
        p->save();
        const auto pal = o.palette;
        p->fillRect(o.rect, o.state & QStyle::State_Selected ? pal.highlight() : pal.base());
        const bool unread = i.data(Qt::UserRole + 9).toBool();
        // Drafts/Outbox/Sent are always from you -- your own identicon on every
        // row would be noise, so show who the letter is going to instead.
        const auto folder = i.data(Qt::UserRole + 6).toString();
        const bool useRecipient = folder == "Drafts" || folder == "Outbox" || folder == "Sent";
        const auto identityAddress = i.data(Qt::UserRole + (useRecipient ? 3 : 2)).toString();
        // The correspondent's local name (contact, subscription or own
        // identity), when there is one.
        // An anonymous chan post is "from" the chan itself, whose name the
        // chan page already shows.
        const bool anonymousPost = i.data(Qt::UserRole + 2) == i.data(Qt::UserRole + 3);
        const auto name =
            anonymousPost ? QString() : i.data(Qt::UserRole + (useRecipient ? 13 : 12)).toString();
        // The nickname the correspondent goes by, in the colour of the nickbot that vouches for it.
        const auto nick =
            anonymousPost ? QString() : i.data(Qt::UserRole + (useRecipient ? 16 : 14)).toString();
        const int nickColor = i.data(Qt::UserRole + (useRecipient ? 17 : 15)).toInt();
        const auto withName = [&](const QString &line) {
            return name.isEmpty() ? line : line.isEmpty() ? name : name + " · " + line;
        };
        const int iconSize = density_ == "compact" ? 20 : density_ == "cozy" ? 28 : 34;
        if (!identityAddress.isEmpty()) {
            auto icon = identiconPixmap(identityAddress, iconSize);
            p->drawPixmap(o.rect.left() + 12, o.rect.top() + (o.rect.height() - iconSize) / 2, icon);
        }
        const int textLeft = 12 + iconSize + 10;
        auto text = [&](int y, QString value, bool bold, QColor color) {
            QFont font = o.font;
            if (value.contains("BM-"))
                font.setFamilies(addressFont().families());
            font.setBold(bold);
            p->setFont(font);
            p->setPen(color);
            QRect r = o.rect.adjusted(textLeft, y, -16, 0);
            r.setHeight(24);
            p->drawText(
                r, Qt::AlignVCenter,
                QFontMetrics(font).elidedText(singleLine(value), Qt::ElideRight, r.width()));
        };
        // A line that begins with the correspondent: the nickname coloured, then the rest.
        auto nameLine = [&](int y, const QString &line, QColor color) {
            if (nick.isEmpty()) {
                text(y, withName(line), false, color);
                return;
            }
            QFont font = o.font;
            p->setFont(font);
            QRect r = o.rect.adjusted(textLeft, y, -16, 0);
            r.setHeight(24);
            const QFontMetrics metrics(font);
            const auto head = QFontMetrics(font).elidedText(nick, Qt::ElideRight, r.width());
            p->setPen(nickColor >= 0 ? nickbotColor(nickColor) : color);
            p->drawText(r, Qt::AlignVCenter | Qt::AlignLeft, head);
            const auto rest = withName(line);
            const int used = metrics.horizontalAdvance(head);
            if (rest.isEmpty() || used >= r.width())
                return;
            p->setPen(color);
            r.setLeft(r.left() + used);
            p->drawText(r, Qt::AlignVCenter | Qt::AlignLeft,
                        metrics.elidedText(" · " + singleLine(rest), Qt::ElideRight, r.width()));
        };
        const auto preview = i.data(Qt::UserRole + 5).toString();
        const bool cryptic = looksCryptic(i.data(Qt::UserRole + 4).toString(), preview);
        const auto subject = cryptic ? crypticLabel(i.data(Qt::UserRole + 1).toString())
                                     : i.data(Qt::UserRole + 4).toString();
        const auto previewLine = cryptic ? QString() : preview;
        if (density_ == "compact") {
            text(3, subject, unread, pal.text().color());
        } else if (density_ == "cozy") {
            text(8, subject, unread, pal.text().color());
            nameLine(32, previewLine, pal.placeholderText().color());
        } else {
            text(10, subject, unread, pal.text().color());
            text(36, previewLine, false, pal.placeholderText().color());
            auto state = i.data(Qt::UserRole + 7).toString();
            const auto stateColor =
                state == "acknowledged"
                    ? QColor(pal.base().color().lightness() < 128 ? "#8ce0b2" : "#17643b")
                    : pal.placeholderText().color();
            nameLine(62,
                     state.isEmpty() ? i.data(Qt::UserRole + 11).toString()
                                     : deliveryStateLabel(state),
                     stateColor);
        }
        p->setPen(pal.mid().color());
        p->drawLine(o.rect.bottomLeft(), o.rect.bottomRight());
        p->restore();
    }

  private:
    QString density_;
};
// The reader pane's own envelope border, echoing the selected letter's kind
// on all four edges of the message content -- subject, metadata and body sit
// inside it, the way a letter sits inside its envelope. A plain letter draws
// no border and reserves no margin for one.
class KindFrame : public QWidget {
  public:
    explicit KindFrame(QWidget *parent = nullptr) : QWidget(parent) {
        layout_ = new QVBoxLayout(this);
        layout_->setSpacing(14);
        layout_->setContentsMargins(0, 0, 0, 0);
    }
    QVBoxLayout *contentLayout() const {
        return layout_;
    }
    void setKind(LetterKind kind) {
        kind_ = kind;
        setProperty("letterKind", int(kind));
        // A gap between the border and its content -- otherwise the toolbar
        // sits flush against the inner edge of the stripe with no breathing
        // room. Every kind now paints some border, so the inset is constant.
        const int inset = kBand + 3;
        layout_->setContentsMargins(inset, inset, inset, inset);
        update();
    }
  protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        paintKindBorder(p, rect(), kBand, kind_, palette());
    }

  private:
    static constexpr int kBand = 5;
    QVBoxLayout *layout_;
    LetterKind kind_ = LetterKind::Personal;
};
QPushButton *button(QString text, QBoxLayout *layout, std::function<void()> fn) {
    auto b = new QPushButton(text);
    layout->addWidget(b);
    QObject::connect(b, &QPushButton::clicked, b, std::move(fn));
    return b;
}
// An icon button is named for a screen reader as its tip is.
QToolButton *named(QToolButton *b, const QString &name) {
    b->setAccessibleName(name);
    return b;
}
// A card's icon buttons in a row, drawn as a feed card's actions.
QWidget *cardActions(const QList<QToolButton *> &buttons, bool dark) {
    auto group = new QWidget;
    group->setObjectName("cardActions");
    styleActionGroup(group, dark);
    auto row = new QHBoxLayout(group);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(0);
    for (int i = 0; i < buttons.size(); ++i) {
        row->addWidget(buttons[i]);
        placeInActionGroup(buttons[i], 0, i, 1, int(buttons.size()));
    }
    return group;
}
// Folder names double as keys (English, untranslated); the markers let lupdate
// collect them, and the rail and heading translate them for display.
const QVector<QPair<QString, QString>> kFolderIcons = {
    {QT_TRANSLATE_NOOP("bm::DesktopWindow", "Inbox"), "inbox"},
    {QT_TRANSLATE_NOOP("bm::DesktopWindow", "Drafts"), "drafts"},
    {QT_TRANSLATE_NOOP("bm::DesktopWindow", "Outbox"), "outbox"},
    {QT_TRANSLATE_NOOP("bm::DesktopWindow", "Sent"), "sent"},
    {QT_TRANSLATE_NOOP("bm::DesktopWindow", "Channels"), "channels"},
    {"Broadcasts", "broadcasts"}, // shown as "Subscriptions": see folderTitle()
    {QT_TRANSLATE_NOOP("bm::DesktopWindow", "Archive"), "archive"},
    {QT_TRANSLATE_NOOP("bm::DesktopWindow", "Trash"), "delete"},
    {QT_TRANSLATE_NOOP("bm::DesktopWindow", "Identities"), "identities"},
    {QT_TRANSLATE_NOOP("bm::DesktopWindow", "Contacts"), "contacts"},
    {QT_TRANSLATE_NOOP("bm::DesktopWindow", "Settings"), "settings"},
    {QT_TRANSLATE_NOOP("bm::DesktopWindow", "Chats"), "chats"},
};
// A folder's displayed name. Received broadcasts are kept under "Broadcasts",
// but the page is the senders you follow: "Subscriptions", as in PyBitmessage.
QString folderTitle(const QString &key) {
    if (key == "Broadcasts")
        return DesktopWindow::tr("Subscriptions");
    return DesktopWindow::tr(key.toUtf8().constData());
}
// Paragraph types, as MarkText's "Turn into" menu offers them.
enum class ParagraphType { Paragraph, H1, H2, H3, H4, H5, H6, BulletList, NumberedList, Code };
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
    case ParagraphType::Paragraph: return QString::fromUtf8("¶");
    case ParagraphType::BulletList: return QString::fromUtf8("•");
    case ParagraphType::NumberedList: return "1.";
    case ParagraphType::Code: return "</>";
    default: return "H" + QString::number(int(type));
    }
}
QString paragraphTypeName(ParagraphType type) {
    switch (type) {
    case ParagraphType::Paragraph: return DesktopWindow::tr("Paragraph");
    case ParagraphType::BulletList: return DesktopWindow::tr("Bullet list");
    case ParagraphType::NumberedList: return DesktopWindow::tr("Numbered list");
    case ParagraphType::Code: return DesktopWindow::tr("Code block");
    default: return DesktopWindow::tr("Heading %1").arg(int(type));
    }
}
// MarkText's keys (Linux/Windows): Ctrl+Shift+0..6, Ctrl+H, Ctrl+G, Ctrl+Shift+K.
QKeySequence paragraphShortcut(ParagraphType type) {
    switch (type) {
    case ParagraphType::Paragraph: return QKeySequence("Ctrl+Shift+0");
    case ParagraphType::BulletList: return QKeySequence("Ctrl+H");
    case ParagraphType::NumberedList: return QKeySequence("Ctrl+G");
    case ParagraphType::Code: return QKeySequence("Ctrl+Shift+K");
    default: return QKeySequence("Ctrl+Shift+" + QString::number(int(type)));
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
class MarkdownEdit : public QTextEdit {
  public:
    explicit MarkdownEdit(QWidget *parent = nullptr) : QTextEdit(parent) {
        for (auto type : {ParagraphType::Paragraph, ParagraphType::H1, ParagraphType::H2,
                          ParagraphType::H3, ParagraphType::H4, ParagraphType::H5,
                          ParagraphType::H6, ParagraphType::BulletList,
                          ParagraphType::NumberedList, ParagraphType::Code})
            shortcut(paragraphShortcut(type), [this, type] { turnInto(type); });
        shortcut(QKeySequence("Ctrl+Shift+E"), [this] { duplicateParagraph(); });
        shortcut(QKeySequence("Ctrl+Shift+N"), [this] { newParagraph(); });
        shortcut(QKeySequence("Ctrl+Shift+D"), [this] { deleteParagraph(); });
    }
    void turnInto(ParagraphType type) {
        setParagraphType(textCursor(), type);
    }
    void duplicateParagraph() {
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
    void newParagraph() {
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
    void deleteParagraph() {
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

    std::function<void(const QString &)> onInsertImageRequested;

  protected:
    void contextMenuEvent(QContextMenuEvent *event) override {
        std::unique_ptr<QMenu> menu(createStandardContextMenu());
        menu->addSeparator();
        auto action = menu->addAction(DesktopWindow::tr("Insert image..."));
        connect(action, &QAction::triggered, this, [this] {
            if (onInsertImageRequested)
                onInsertImageRequested(QString());
        });
        menu->exec(event->globalPos());
    }
    void paintEvent(QPaintEvent *event) override {
        QTextEdit::paintEvent(event);
        paintQuoteBars(this);
    }
    void keyPressEvent(QKeyEvent *event) override {
        if (event->key() == Qt::Key_Space && tryAutoFormat())
            return;
        if (keepQuotes(event))
            return;
        QTextEdit::keyPressEvent(event);
    }
    void insertFromMimeData(const QMimeData *source) override {
        if (source->hasUrls()) {
            bool handled = false;
            for (const auto &url : source->urls()) {
                if (url.isLocalFile()) {
                    if (onInsertImageRequested)
                        onInsertImageRequested(url.toLocalFile());
                    handled = true;
                }
            }
            if (handled) return;
        }
        if (source->hasText() && looksLikeMarkdown(source->text())) {
            insertMarkdown(source->text());
            return;
        }
        QTextEdit::insertFromMimeData(source);
    }

  private:
    void shortcut(const QKeySequence &keys, std::function<void()> fn) {
        auto s = new QShortcut(keys, this);
        s->setContext(Qt::WidgetShortcut);
        connect(s, &QShortcut::activated, this, std::move(fn));
    }
    // Quoted paragraphs keep their quote: text can be edited or deleted, but
    // a quoted paragraph never merges into an unquoted one (or the reverse),
    // which is how Backspace or Delete at a boundary would drop the quote.
    // Enter on an empty quoted line leaves the quote, to answer inline.
    bool keepQuotes(QKeyEvent *event) {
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
        } else if ((event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) &&
                   level > 0 && empty && !(event->modifiers() & Qt::ShiftModifier)) {
            setQuoteLevel(block, 0);
            return true;
        }
        return false;
    }
    void insertMarkdown(const QString &text) {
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
    bool tryAutoFormat() {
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
            return apply([](QTextCursor &c) { setQuoteLevel(c.block(), blockQuoteLevel(c.block()) + 1); });
        return false;
    }
};
// The paragraph gutter, after MarkText: the paragraph under the mouse (or
// holding the cursor) shows its type -- ¶, H1..H6, a list or code mark --
// and clicking it opens "Turn into" and the paragraph actions. Headings
// always show their level.
class HeadingGutter : public QWidget {
  public:
    explicit HeadingGutter(MarkdownEdit *editor) : editor_(editor) {
        setFixedWidth(34);
        setMouseTracking(true);
        setToolTip(DesktopWindow::tr("Paragraph type"));
        connect(editor_->document(), &QTextDocument::contentsChanged, this, [this] { update(); });
        connect(editor_, &QTextEdit::cursorPositionChanged, this, [this] { update(); });
        connect(editor_->verticalScrollBar(), &QScrollBar::valueChanged, this,
                [this] { update(); });
    }
    // The menu for a paragraph, as the gutter shows it.
    QMenu *menuFor(QTextBlock block) {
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
        for (auto type : {ParagraphType::Paragraph, ParagraphType::H1, ParagraphType::H2,
                          ParagraphType::H3, ParagraphType::H4, ParagraphType::H5,
                          ParagraphType::H6, ParagraphType::BulletList,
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
    QRect markRect(const QTextBlock &block) const {
        const auto rect = editor_->document()->documentLayout()->blockBoundingRect(block);
        const int top = int(rect.top()) - editor_->verticalScrollBar()->value() +
                        editor_->viewport()->y();
        return QRect(2, top, width() - 6, qMax(18, qMin(int(rect.height()), 26)));
    }

  protected:
    void paintEvent(QPaintEvent *) override {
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
    void mouseMoveEvent(QMouseEvent *event) override {
        const auto block = blockAt(event->position().y());
        if (block != hovered_) {
            hovered_ = block;
            setCursor(block.isValid() ? Qt::PointingHandCursor : Qt::ArrowCursor);
            update();
        }
    }
    void leaveEvent(QEvent *) override {
        hovered_ = QTextBlock();
        update();
    }
    void mousePressEvent(QMouseEvent *event) override {
        const auto block = blockAt(event->position().y());
        if (!block.isValid())
            return;
        auto menu = menuFor(block);
        menu->popup(mapToGlobal(markRect(block).bottomLeft()));
    }

  private:
    QTextBlock blockAt(qreal y) const {
        for (auto block = editor_->document()->begin(); block.isValid(); block = block.next()) {
            const auto rect = editor_->document()->documentLayout()->blockBoundingRect(block);
            const qreal top = rect.top() - editor_->verticalScrollBar()->value() +
                              editor_->viewport()->y();
            if (y >= top && y < top + rect.height())
                return block;
        }
        return {};
    }
    MarkdownEdit *editor_;
    QTextBlock hovered_;
};
class QrCodeView : public QWidget {
  public:
    explicit QrCodeView(const QString &text, QWidget *parent = nullptr)
        : QWidget(parent), code_(qrcodegen::QrCode::encodeText(text.toUtf8().constData(),
                                                                qrcodegen::QrCode::Ecc::MEDIUM)) {
        setFixedSize(220, 220);
    }

  protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.fillRect(rect(), Qt::white);
        int modules = code_.getSize();
        double scale = double(width()) / modules;
        p.setPen(Qt::NoPen);
        p.setBrush(Qt::black);
        for (int y = 0; y < modules; ++y)
            for (int x = 0; x < modules; ++x)
                if (code_.getModule(x, y))
                    p.drawRect(QRectF(x * scale, y * scale, scale, scale));
    }

  private:
    qrcodegen::QrCode code_;
};
// Letters and composers rank with the main window: they don't block it, and aren't
// kept above it as its transient children. They still belong to it as QObjects.
void makePeerWindow(QDialog *window) {
    window->setModal(false);
    window->winId();
    if (auto handle = window->windowHandle())
        handle->setTransientParent(nullptr);
}
class Composer : public QDialog {
    Session &session_;
    QString id_, original_;
    QComboBox *sender_;
    QLineEdit *to_, *subject_;
    QPushButton *modePrivate_, *modePublic_;
    QWidget *floatingToolbar_;
    MarkdownEdit *body_;
    QLabel *status_, *sizeLabel_;
    QProgressBar *sizeBar_;
    QPushButton *send_;
    QTimer autosave_, measure_;
    bool dirty_ = false, bodyEdited_ = false;
    QString bodyText() const {
        // ynotbit's own Markdown writer: Qt's export drops quoting from
        // headings and joins the line after a list into the list.
        return bodyEdited_ ? letterMarkdown(body_->document()) : original_;
    }
    // A picture from a file, into the letter at the cursor as a data: URL
    // (see imageDataUrl): shrunk to the room the letter has left.
    void insertPicture(const QString &path) {
        QImageReader reader(path);
        reader.setAutoTransform(true);
        const auto image = reader.read();
        const auto fail = [this](const QString &text) {
            status_->setText(text);
            status_->show();
        };
        if (image.isNull()) {
            fail(DesktopWindow::tr("That file is not a picture ynotbit can read."));
            return;
        }
        // Room for the reference and its definition line besides the URL.
        const int room = kMaxLetterText - letterTextBytes(subject_->text(), bodyText()) - 64;
        const auto url = imageDataUrl(image, qMin(room, kMaxLetterPicture));
        if (url.isEmpty()) {
            fail(DesktopWindow::tr("No room left in this letter for that picture."));
            return;
        }
        QTextImageFormat format;
        format.setName(url);
        format.setProperty(QTextFormat::ImageAltText, QFileInfo(path).completeBaseName());
        auto cursor = body_->textCursor();
        cursor.beginEditBlock();
        if (!cursor.block().text().isEmpty())
            cursor.insertBlock();
        cursor.insertImage(format);
        cursor.insertBlock();
        cursor.endEditBlock();
        body_->setTextCursor(cursor);
        body_->setFocus();
        status_->hide();
        measure();
    }
    // The letter's size against the most one Bitmessage object carries; a
    // letter over it can still be kept as a draft, but not sent.
    void measure() {
        const int size = letterTextBytes(subject_->text(), bodyText());
        const auto amount = [](qint64 bytes) {
            return QLocale().formattedDataSize(bytes, 0, QLocale::DataSizeTraditionalFormat);
        };
        const bool over = size > kMaxLetterText;
        const bool near = size > kMaxLetterText * 9 / 10;
        sizeBar_->setValue(int(qMin<qint64>(size, kMaxLetterText) * 1000 / kMaxLetterText));
        sizeLabel_->setText(DesktopWindow::tr("%1 of %2").arg(amount(size), amount(kMaxLetterText)));
        const QString color = over ? "#d64545" : near ? "#c98a1e" : "#7c8b96";
        sizeBar_->setStyleSheet(QString("QProgressBar{border:0;border-radius:2px;background:rgba(124,139,150,0.25);}"
                                        "QProgressBar::chunk{border-radius:2px;background:%1;}")
                                    .arg(color));
        sizeLabel_->setStyleSheet(over || near ? QString("color:%1;").arg(color) : QString());
        sizeBar_->setProperty("over", over);
        send_->setEnabled(!over);
        send_->setDefault(!over); // disabling a default button drops its default
        send_->setToolTip(over ? DesktopWindow::tr("Too large to send: Bitmessage carries at most %1 "
                                                   "per letter. Shorten it, or trim the quote.")
                                     .arg(amount(kMaxLetterText))
                               : QString());
    }
    bool save() {
        if (!dirty_)
            return true;
        auto body = bodyText();
        auto id = session_.saveLetter(id_, sender_->currentData().toString(), to_->text(),
                                      subject_->text(), body,
                                      modePublic_->isChecked() ? "broadcast" : "direct");
        if (id.isEmpty()) {
            status_->setText(session_.error());
            status_->show();
            return false;
        }
        id_ = id;
        dirty_ = false;
        status_->hide();
        return true;
    }

  public:
    Composer(Session &session, QVariantMap letter, bool reply, bool forward, bool dark, QWidget *parent)
        : QDialog(parent), session_(session) {
        setObjectName("composer");
        setWindowIcon(windowLogo());
        setWindowTitle(forward ? DesktopWindow::tr("Forward") : (reply ? DesktopWindow::tr("Reply") : DesktopWindow::tr("Write a letter")));
        resize(740, 650);
        setAttribute(Qt::WA_DeleteOnClose);
        makePeerWindow(this);
        // The letter's envelope: the same striped border as the reader, for
        // the kind of letter this will be once sent.
        auto outer = new QVBoxLayout(this);
        outer->setContentsMargins(0, 0, 0, 0);
        auto kindFrame = new KindFrame;
        kindFrame->setObjectName("composerKindStripe");
        outer->addWidget(kindFrame);
        auto layout = new QVBoxLayout;
        layout->setContentsMargins(16, 16, 16, 16);
        layout->setSpacing(12);
        kindFrame->contentLayout()->addLayout(layout);
        // Private/Public is one choice: a segmented switch (styled with the
        // app's other switches), its explanation beside it.
        auto modeRow = new QHBoxLayout;
        modeRow->setSpacing(14);
        auto modeSwitch = new QWidget;
        modeSwitch->setObjectName("modeSwitch");
        auto switchLayout = new QHBoxLayout(modeSwitch);
        switchLayout->setContentsMargins(0, 0, 0, 0);
        switchLayout->setSpacing(0);
        modePrivate_ = new QPushButton;
        modePrivate_->setObjectName("modePrivateButton");
        modePrivate_->setCheckable(true);
        modePrivate_->setChecked(true);
        modePublic_ = new QPushButton;
        modePublic_->setObjectName("modePublicButton");
        modePublic_->setCheckable(true);
        auto modeGroup = new QButtonGroup(this);
        modeGroup->setExclusive(true);
        modeGroup->addButton(modePrivate_);
        modeGroup->addButton(modePublic_);
        switchLayout->addWidget(modePrivate_);
        switchLayout->addWidget(modePublic_);
        modeRow->addWidget(modeSwitch, 0, Qt::AlignVCenter);
        auto modeHint = new QLabel;
        modeHint->setObjectName("modeHint");
        modeHint->setWordWrap(true);
        {
            auto f = modeHint->font();
            f.setPointSizeF(f.pointSizeF() * 0.9);
            modeHint->setFont(f);
        }
        modeRow->addWidget(modeHint, 1, Qt::AlignVCenter);
        layout->addLayout(modeRow);
        sender_ = new QComboBox;
        sender_->setFont(addressFont());
        sender_->setObjectName("senderSelector");
        auto identities = session.identities();
        for (auto value : identities) {
            auto identity = value.toMap();
            sender_->addItem(identity["label"].toString(), identity["address"]);
        }
        auto from = letter[reply ? "to" : "from"].toString();
        int n = sender_->findData(from);
        if (n >= 0)
            sender_->setCurrentIndex(n);
        // From, To and Subject, each named on its left.
        auto fields = new QGridLayout;
        fields->setHorizontalSpacing(10);
        fields->setVerticalSpacing(8);
        fields->setColumnStretch(1, 1);
        auto fieldLabel = [](const QString &text, QWidget *buddy) {
            auto label = new QLabel(text);
            label->setBuddy(buddy);
            label->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
            return label;
        };
        fields->addWidget(fieldLabel(DesktopWindow::tr("From:"), sender_), 0, 0);
        fields->addWidget(sender_, 0, 1);
        layout->addLayout(fields);
        auto updateModeLabels = [this, identities, modeHint, kindFrame] {
            bool channel = false;
            for (auto value : identities) {
                auto identity = value.toMap();
                if (identity["address"] == sender_->currentData()) {
                    channel = identity["chan"].toBool();
                    break;
                }
            }
            const bool privately = modePrivate_->isChecked();
            kindFrame->setKind(channel ? (privately ? LetterKind::ChanPersonal : LetterKind::ChanAnonymous)
                                       : (privately ? LetterKind::Personal : LetterKind::Broadcast));
            modePrivate_->setText(channel ? DesktopWindow::tr("Personal") : DesktopWindow::tr("Private mail"));
            modePublic_->setText(channel ? DesktopWindow::tr("Anonymous") : DesktopWindow::tr("Public mail"));
            if (modePrivate_->isChecked())
                modeHint->setText(channel
                                       ? DesktopWindow::tr("Encrypted to the channel's shared address. Anyone who "
                                         "knows the channel phrase can read it.")
                                       : DesktopWindow::tr("Encrypted to one recipient. Only they can read it."));
            else
                modeHint->setText(
                    channel
                        ? DesktopWindow::tr("Sent as the channel to everyone subscribed. Your own identity isn't "
                          "revealed.")
                        : DesktopWindow::tr("Sent to everyone subscribed to your address. Anyone can read it."));
        };
        updateModeLabels();
        connect(sender_, &QComboBox::currentIndexChanged, this, updateModeLabels);
        connect(modePrivate_, &QPushButton::toggled, this, updateModeLabels);
        modePublic_->setChecked(!reply && letter["kind"] == "broadcast");
        modePrivate_->setChecked(reply || letter["kind"] != "broadcast");
        to_ = new QLineEdit;
        to_->setFont(addressFont());
        to_->setObjectName("recipientField");
        to_->setPlaceholderText(DesktopWindow::tr("Recipient · BM-address"));
        to_->setText(reply ? letter[letter["folder"] == "Channels" ? "to" : "from"].toString()
                           : (forward ? QString() : letter["to"].toString()));
        // The address book, three ways: completion on name or address, a
        // picker listing every contact, and a line naming the recipient.
        const auto contacts = session.contacts();
        auto completions = new QStandardItemModel(this);
        auto picker = new QMenu(this);
        picker->setObjectName("contactsPickerMenu");
        for (auto v : contacts) {
            const auto c = v.toMap();
            const auto address = c["address"].toString(), label = c["label"].toString();
            auto item = new QStandardItem(label + " — " + address);
            item->setData(address, Qt::UserRole);
            completions->appendRow(item);
            picker->addAction(QIcon(identiconPixmap(address, 18)), label, this,
                              [this, address] { to_->setText(address); });
        }
        auto completer = new QCompleter(completions, this);
        completer->setObjectName("recipientCompleter");
        completer->setCaseSensitivity(Qt::CaseInsensitive);
        completer->setFilterMode(Qt::MatchContains);
        to_->setCompleter(completer);
        // Choosing "Name — BM-…" leaves just the address in the field.
        connect(completer, qOverload<const QModelIndex &>(&QCompleter::activated), this,
                [this](const QModelIndex &index) {
                    const auto address = index.data(Qt::UserRole).toString();
                    QTimer::singleShot(0, this, [this, address] { to_->setText(address); });
                });
        auto toLabel = fieldLabel(DesktopWindow::tr("To:"), to_);
        toLabel->setObjectName("recipientLabel");
        fields->addWidget(toLabel, 1, 0);
        auto toRow = new QHBoxLayout;
        toRow->setSpacing(6);
        toRow->addWidget(to_, 1);
        fields->addLayout(toRow, 1, 1);
        auto pickerButton = new QPushButton;
        pickerButton->setObjectName("contactsPickerButton");
        pickerButton->setIcon(materialIcon("contacts", iconColor(dark)));
        pickerButton->setIconSize(QSize(18, 18));
        pickerButton->setToolTip(DesktopWindow::tr("Choose from contacts"));
        pickerButton->setMenu(picker);
        pickerButton->setVisible(!contacts.isEmpty());
        toRow->addWidget(pickerButton);
        subject_ = new QLineEdit;
        subject_->setObjectName("subjectField");
        subject_->setPlaceholderText(DesktopWindow::tr("Subject"));
        auto subject = singleLine(letter["subject"].toString());
        if (reply && !subject.startsWith("Re:", Qt::CaseInsensitive))
            subject.prepend("Re: ");
        if (forward && !subject.startsWith("Fwd:", Qt::CaseInsensitive))
            subject.prepend("Fwd: ");
        subject_->setText(subject);
        fields->addWidget(fieldLabel(DesktopWindow::tr("Subject:"), subject_), 2, 0);
        fields->addWidget(subject_, 2, 1);
        body_ = new MarkdownEdit;
        body_->setObjectName("bodyField");
        body_->setAcceptRichText(false);
        body_->onInsertImageRequested = [this](const QString &path) {
            if (path.isEmpty()) {
                QFileDialog::Options options;
                if (qApp->testAttribute(Qt::AA_DontUseNativeDialogs))
                    options |= QFileDialog::DontUseNativeDialog;
                const auto selectedPath = QFileDialog::getOpenFileName(
                    this, DesktopWindow::tr("Insert picture"), {},
                    DesktopWindow::tr("Pictures (*.png *.jpg *.jpeg *.gif *.webp *.bmp)"), nullptr, options);
                if (!selectedPath.isEmpty())
                    insertPicture(selectedPath);
            } else {
                insertPicture(path);
            }
        };
        auto doc = new SafeDocument(body_);
        body_->setDocument(doc);
        new AddressHighlighter(doc);
        original_ = (reply || forward) ? QString() : letter["body"].toString();
        const bool freshLetter = (reply || forward) || letter["hash"].toString().isEmpty();
        if (freshLetter)
            original_ = kSignature;
        if (reply || forward) {
            // Email style: room to write at the top, the signature, then the
            // letter being answered, quoted with ">" under an attribution --
            // all in this one editor. Quoted paragraphs can be edited but keep
            // their quote (see MarkdownEdit).
            const auto from = letter["from"].toString();
            const auto name = session_.nameFor(from);
            const auto when = QDateTime::fromSecsSinceEpoch(letter["storedAt"].toLongLong());
            original_ += "\n\n" +
                         quoteForReply(letter["body"].toString(),
                                       forward 
                                         ? DesktopWindow::tr("-------- Forwarded message --------\nFrom: %2\nDate: %1\n")
                                           .arg(formatDateTime(when), name.isEmpty() ? from : name)
                                         : DesktopWindow::tr("On %1, %2 wrote:")
                                           .arg(formatDateTime(when), name.isEmpty() ? from : name));
        }
        loadLetter(doc, original_, true);
        // Paragraphs are blocks, not blank lines: give them room to breathe,
        // as the reader does. New paragraphs inherit it.
        for (auto block = doc->begin(); block.isValid(); block = block.next()) {
            auto format = block.blockFormat();
            format.setBottomMargin(block.textList() ? 2 : 8);
            QTextCursor(block).setBlockFormat(format);
        }
        if (freshLetter) {
            // Leading blank lines in the markdown source get collapsed by the
            // parser, so the separator has to be inserted as real blocks instead.
            QTextCursor c(doc);
            c.insertBlock();
            c.insertBlock();
        }
        doc->clearUndoRedoStacks();
        // QTextEdit otherwise inherits the final imported fragment's format,
        // which can be an image object rather than a text insertion format.
        body_->moveCursor(QTextCursor::Start);
        body_->setCurrentCharFormat(QTextCharFormat());
        body_->setPlaceholderText(DesktopWindow::tr("Take your time. Write something worth sending."));
        auto bodyRow = new QHBoxLayout;
        bodyRow->setContentsMargins(0, 0, 0, 0);
        bodyRow->setSpacing(4);
        auto gutter = new HeadingGutter(body_);
        gutter->setObjectName("headingGutter");
        bodyRow->addWidget(gutter);
        bodyRow->addWidget(body_, 1);
        layout->addLayout(bodyRow, 1);
        auto icon = [dark](QString name) { return materialIcon(name, iconColor(dark)); };
        // Formatting lives on the toolbar that floats over a selection; the
        // actions sit on the editor so their shortcuts work without it.
        auto format = [&](QString iconName, QString objName, QString tip,
                          std::function<void()> fn) {
            auto a = new QAction(icon(iconName), tip, body_);
            a->setObjectName(objName);
            a->setShortcutContext(Qt::WidgetShortcut);
            body_->addAction(a);
            connect(a, &QAction::triggered, this, [this, fn] {
                fn();
                body_->setFocus();
            });
            return a;
        };
        auto bold = format("bold", "boldAction", DesktopWindow::tr("Bold"), [this] {
            QTextCharFormat f;
            f.setFontWeight(body_->fontWeight() == QFont::Bold ? QFont::Normal : QFont::Bold);
            body_->mergeCurrentCharFormat(f);
        });
        bold->setShortcut(QKeySequence::Bold);
        auto italic = format("italic", "italicAction", DesktopWindow::tr("Italic"), [this] {
            QTextCharFormat f;
            f.setFontItalic(!body_->fontItalic());
            body_->mergeCurrentCharFormat(f);
        });
        italic->setShortcut(QKeySequence::Italic);
        auto strike = format("strike", "strikeAction", DesktopWindow::tr("Strikethrough"), [this] {
            QTextCharFormat f;
            f.setFontStrikeOut(!body_->currentCharFormat().fontStrikeOut());
            body_->mergeCurrentCharFormat(f);
        });
        auto code = format("code", "codeAction", DesktopWindow::tr("Inline code"), [this] {
            bool isCode = body_->currentCharFormat().fontFixedPitch();
            QTextCharFormat f;
            f.setFontFixedPitch(!isCode);
            if (!isCode)
                f.setFontFamilies({"monospace"});
            body_->mergeCurrentCharFormat(f);
        });
        auto link = format("link", "linkAction", DesktopWindow::tr("Link"), [this] {
            bool ok;
            auto url = QInputDialog::getText(this, DesktopWindow::tr("Insert link"), DesktopWindow::tr("https:// address"),
                                             QLineEdit::Normal, {}, &ok);
            QUrl u(url);
            if (!ok || u.scheme() != "https" || u.host().isEmpty())
                return;
            auto c = body_->textCursor();
            QTextCharFormat f;
            f.setAnchor(true);
            f.setAnchorHref(url);
            f.setFontUnderline(true);
            if (c.hasSelection())
                c.mergeCharFormat(f);
            else
                c.insertText(url, f);
        });
        auto clear = format("eraser", "clearFormatAction", DesktopWindow::tr("Clear formatting"), [this] {
            auto c = body_->textCursor();
            if (c.hasSelection())
                c.setCharFormat(QTextCharFormat());
            else
                body_->setCurrentCharFormat(QTextCharFormat());
        });
        floatingToolbar_ = new QWidget(this, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowDoesNotAcceptFocus);
        floatingToolbar_->setObjectName("floatingToolbar");
        floatingToolbar_->setAttribute(Qt::WA_ShowWithoutActivating);
        auto floatLayout = new QHBoxLayout(floatingToolbar_);
        floatLayout->setContentsMargins(4, 4, 4, 4);
        floatLayout->setSpacing(2);
        for (auto [action, name] : {std::pair{bold, "floatBoldButton"}, {italic, "floatItalicButton"},
                                    {strike, "floatStrikeButton"}, {code, "floatCodeButton"},
                                    {link, "floatLinkButton"}, {clear, "floatClearButton"}}) {
            auto b = new QToolButton;
            b->setObjectName(name);
            b->setDefaultAction(action);
            b->setIconSize(QSize(20, 20));
            floatLayout->addWidget(b);
        }
        floatingToolbar_->hide();
        connect(body_, &QTextEdit::selectionChanged, this, [this] {
            if (!body_->textCursor().hasSelection()) {
                floatingToolbar_->hide();
                return;
            }
            auto cursor = body_->textCursor();
            cursor.setPosition(qMin(cursor.anchor(), cursor.position()));
            auto rect = body_->cursorRect(cursor);
            auto point = body_->viewport()->mapToGlobal(rect.topLeft());
            floatingToolbar_->adjustSize();
            floatingToolbar_->move(point.x(), point.y() - floatingToolbar_->height() - 6);
            floatingToolbar_->show();
        });
        status_ = new QLabel;
        status_->setWordWrap(true);
        status_->hide();
        layout->addWidget(status_);
        auto actions = new QHBoxLayout;
        layout->addLayout(actions);
        auto discard = button(DesktopWindow::tr("Discard draft"), actions, [this] {
            if (!id_.isEmpty())
                session_.moveLetter(id_, "Trash");
            dirty_ = false;
            QDialog::done(QDialog::Rejected);
        });
        discard->setObjectName("discardButton");

        actions->addStretch();
        // The size meter, beside the buttons it decides about.
        auto meter = new QWidget;
        meter->setObjectName("sizeMeter");
        meter->setToolTip(DesktopWindow::tr("The letter's size, out of the most one Bitmessage object "
                                            "carries. Larger letters also take longer to prepare "
                                            "(proof of work)."));
        auto meterLayout = new QVBoxLayout(meter);
        meterLayout->setContentsMargins(0, 0, 8, 0);
        meterLayout->setSpacing(3);
        sizeLabel_ = new QLabel;
        sizeLabel_->setObjectName("sizeLabel");
        {
            auto f = sizeLabel_->font();
            f.setPointSizeF(f.pointSizeF() * 0.85);
            sizeLabel_->setFont(f);
        }
        sizeLabel_->setAlignment(Qt::AlignRight);
        sizeBar_ = new QProgressBar;
        sizeBar_->setObjectName("sizeBar");
        sizeBar_->setRange(0, 1000);
        sizeBar_->setTextVisible(false);
        sizeBar_->setFixedSize(110, 4);
        meterLayout->addWidget(sizeLabel_, 0, Qt::AlignRight);
        meterLayout->addWidget(sizeBar_, 0, Qt::AlignRight);
        actions->addWidget(meter, 0, Qt::AlignVCenter);
        auto addMenuBtn = new QPushButton("+");
        addMenuBtn->setObjectName("addMenuButton");
        auto addMenu = new QMenu(addMenuBtn);
        auto insertImageAction = addMenu->addAction(DesktopWindow::tr("Insert image..."));
        insertImageAction->setObjectName("insertImageAction");
        connect(insertImageAction, &QAction::triggered, this, [this] {
            if (body_->onInsertImageRequested)
                body_->onInsertImageRequested(QString());
        });
        addMenuBtn->setMenu(addMenu);
        actions->addWidget(addMenuBtn);
        button(DesktopWindow::tr("Save a draft"), actions, [this] {
            dirty_ = true;
            if (save())
                accept();
        })->setObjectName("saveDraftButton");
        auto send = send_ = button(DesktopWindow::tr("Send"), actions, [this] {
            dirty_ = true;
            if (save() && session_.sendLetter(id_))
                accept();
            else {
                status_->setText(session_.error());
                status_->show();
            }
        });
        send->setObjectName("sendButton");
        makeDefault(send);
        id_ = (reply || forward) ? QString() : letter["hash"].toString();
        dirty_ = (reply || forward);
        auto changed = [this] {
            dirty_ = true;
            autosave_.start(800);
        };
        autosave_.setSingleShot(true);
        connect(&autosave_, &QTimer::timeout, this, [this] { save(); });
        measure_.setSingleShot(true);
        connect(&measure_, &QTimer::timeout, this, [this] { measure(); });
        connect(body_, &QTextEdit::textChanged, this, [this, changed] {
            bodyEdited_ = true;
            changed();
            measure_.start(250);
        });
        connect(subject_, &QLineEdit::textChanged, this, [this] { measure_.start(250); });
        measure();
        connect(to_, &QLineEdit::textEdited, this, changed);
        connect(subject_, &QLineEdit::textEdited, this, changed);
        connect(sender_, &QComboBox::currentIndexChanged, this, changed);
        // Public mail has no recipient: the whole To row goes.
        auto showRecipient = [this, toLabel, pickerButton, hasContacts = !contacts.isEmpty()] {
            const bool shown = !modePublic_->isChecked();
            to_->setVisible(shown);
            toLabel->setVisible(shown);
            pickerButton->setVisible(shown && hasContacts);
        };
        connect(modePublic_, &QPushButton::toggled, this, [showRecipient, changed] {
            showRecipient();
            changed();
        });
        showRecipient();
        connect(&session_, &Session::aboutToCloseMailbox, this, [this] {
            if (save())
                accept();
        });
    }
    void reject() override {
        if (save()) {
            QDialog::reject();
            return;
        }
        // A draft that can't be saved must not trap its window.
        QMessageBox box(QMessageBox::Warning, windowTitle(),
                        DesktopWindow::tr("This draft couldn't be saved: %1").arg(session_.error()),
                        QMessageBox::NoButton, this);
        box.setObjectName("unsavedDraftBox");
        box.setInformativeText(
            DesktopWindow::tr("Close anyway? Changes since the last save will be lost."));
        auto close = box.addButton(DesktopWindow::tr("Close without saving"),
                                   QMessageBox::DestructiveRole);
        close->setObjectName("closeWithoutSavingButton");
        box.setDefaultButton(box.addButton(DesktopWindow::tr("Keep editing"), QMessageBox::RejectRole));
        box.exec();
        if (box.clickedButton() == close) {
            dirty_ = false;
            QDialog::reject();
        }
    }
};
// The plain / text / markdown / hex switch. Owns its buttons rather than
// having them found by name, because the pop-out window is a child of the
// main window: two sets of identically named buttons would otherwise make
// every findChild lookup ambiguous.
class ViewSwitch : public QWidget {
  public:
    ViewSwitch(QColor iconColor, std::function<void(BodyView)> changed) {
        setProperty("viewSwitch", true); // styled by property: both instances share the rules
        // Hug the buttons: stretched by a taller row, the rounded border would
        // leave a gap around them.
        setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        auto layout = new QHBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(0);
        auto group = new QButtonGroup(this);
        group->setExclusive(true);
        for (int i = 0; i < 4; ++i) {
            auto btn = buttons_[i] = new QToolButton;
            btn->setObjectName(QString("view_") + kViews[i].id);
            btn->setCheckable(true);
            btn->setFixedSize(28, 28); // matches the actions pill's height beside it
            btn->setIconSize(QSize(20, 20));
            btn->setToolTip(DesktopWindow::tr(kViews[i].label));
            btn->setCursor(Qt::PointingHandCursor);
            group->addButton(btn);
            // clicked(), not toggled(): setMode() checks a button itself after
            // detection, and that must not bounce back as a second render.
            QObject::connect(btn, &QToolButton::clicked, this, [this, changed] { changed(mode()); });
            layout->addWidget(btn);
        }
        setIconColor(iconColor);
    }
    BodyView mode() const {
        for (int i = 0; i < 4; ++i)
            if (buttons_[i]->isChecked())
                return BodyView(i);
        return BodyView::Plain;
    }
    void setMode(BodyView mode) {
        buttons_[int(mode)]->setChecked(true);
    }
    void setIconColor(QColor color) {
        for (int i = 0; i < 4; ++i)
            buttons_[i]->setIcon(materialIcon(kViews[i].icon, color));
    }

  private:
    // Indexed by BodyView.
    static constexpr struct { const char *id, *icon, *label; } kViews[] = {
        {"plain", "viewPlain", QT_TRANSLATE_NOOP("bm::DesktopWindow", "Plain text, fixed width")},
        {"text", "viewText", QT_TRANSLATE_NOOP("bm::DesktopWindow", "Text")},
        {"markdown", "viewMarkdown", QT_TRANSLATE_NOOP("bm::DesktopWindow", "Markdown")},
        {"hex", "viewHex", QT_TRANSLATE_NOOP("bm::DesktopWindow", "Hex")},
    };
    QToolButton *buttons_[4];
};
// Shows a letter in the given mode. Plain and hex are the fixed-width modes,
// and the subject rides along: if a body needed a monospace grid to make
// sense, its subject does too.
void showLetterBody(QTextBrowser *body, QTextEdit *subject, const QString &subjectText,
                    const QString &text, BodyView mode) {
    renderBody(body, text, mode);
    setSubject(subject, subjectText, mode);
}
// Add or rename an address-book entry. With no address given, a valid one on
// the clipboard is offered; validation is live and Save only enables for an
// address the book will take.
// A column of fixed width whose minimum height is what its contents need at
// that width. Qt counts a word-wrapped label's minimum before knowing the
// width, so a label wrapping onto more lines (Windows' font, longer
// translations) took the room of the widgets below it.
class FixedWidthColumn : public QWidget {
  public:
    using QWidget::QWidget;

  protected:
    bool event(QEvent *event) override {
        const bool handled = QWidget::event(event);
        if ((event->type() == QEvent::LayoutRequest || event->type() == QEvent::Resize) &&
            layout())
            setMinimumHeight(layout()->totalHeightForWidth(width()));
        return handled;
    }
};
// One line, shortened in the middle to fit ("/Users/…/a.bmvault"), the whole
// text in its tooltip. A word-wrapped path made the box's height depend on
// where the lines happened to break, and long ones were cut off.
class ElidedLabel : public QLabel {
  public:
    using QLabel::QLabel;
    void setFullText(const QString &text) {
        full_ = text;
        setToolTip(text);
        elide();
    }

  protected:
    void resizeEvent(QResizeEvent *event) override {
        QLabel::resizeEvent(event);
        elide();
    }

  private:
    void elide() {
        QLabel::setText(fontMetrics().elidedText(full_, Qt::ElideMiddle, width()));
    }
    QString full_;
};
// The identities table's cells: the local name carries a pill for what the identity is (the default
// one, a chan), and a nickname cell that is empty says what it is for.
class IdentityDelegate : public AddressDelegate {
  public:
    using AddressDelegate::AddressDelegate;

    void paint(QPainter *painter, const QStyleOptionViewItem &option,
               const QModelIndex &index) const override {
        AddressDelegate::paint(painter, option, index);
        QStyleOptionViewItem opt = option;
        initStyleOption(&opt, index);
        const auto style = opt.widget ? opt.widget->style() : QApplication::style();
        const auto text = style->subElementRect(QStyle::SE_ItemViewItemText, &opt, opt.widget);
        const int margin = style->pixelMetric(QStyle::PM_FocusFrameHMargin, &opt, opt.widget) + 1;
        const bool selected = opt.state & QStyle::State_Selected;
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        if (index.column() == 1 && opt.text.isEmpty()) {
            const auto hint = index.data(DesktopWindow::kIdentityHintRole).toString();
            if (!hint.isEmpty()) {
                auto font = opt.font;
                font.setItalic(true);
                painter->setFont(font);
                painter->setPen(
                    opt.palette.color(selected ? QPalette::HighlightedText : QPalette::Mid));
                const auto room = text.adjusted(margin, 0, -margin, 0);
                painter->drawText(
                    room, Qt::AlignVCenter | Qt::AlignLeft,
                    QFontMetrics(font).elidedText(hint, Qt::ElideRight, room.width()));
            }
        } else if (index.column() == 2) {
            struct Pill {
                QString text;
                bool strong;
            };
            QList<Pill> pills;
            if (index.data(DesktopWindow::kIdentityDefaultRole).toBool())
                pills.push_back({DesktopWindow::tr("Default"), true});
            if (index.data(DesktopWindow::kIdentityChanRole).toBool())
                pills.push_back({DesktopWindow::tr("Channel"), false});
            auto small = opt.font;
            small.setPixelSize(11);
            small.setWeight(QFont::DemiBold);
            const QFontMetrics metrics(small);
            painter->setFont(small);
            int x = text.left() + margin + opt.fontMetrics.horizontalAdvance(opt.text) + 10;
            for (const auto &pill : pills) {
                const QRect box(x, opt.rect.center().y() - (metrics.height() + 4) / 2,
                                metrics.horizontalAdvance(pill.text) + 14, metrics.height() + 4);
                if (box.right() > opt.rect.right() - 4)
                    break;
                // On the selection's colour a pill is drawn the other way round, to stay seen.
                const auto ground = selected      ? opt.palette.color(QPalette::HighlightedText)
                                    : pill.strong ? opt.palette.color(QPalette::Highlight)
                                                  : opt.palette.color(QPalette::Mid);
                const auto ink = selected      ? opt.palette.color(QPalette::Highlight)
                                 : pill.strong ? opt.palette.color(QPalette::HighlightedText)
                                               : opt.palette.color(QPalette::Text);
                painter->setPen(Qt::NoPen);
                painter->setBrush(ground);
                painter->drawRoundedRect(box, 5, 5);
                painter->setPen(ink);
                painter->drawText(box, Qt::AlignCenter, pill.text);
                x = box.right() + 6;
            }
        }
        painter->restore();
    }
};
class ContactDialog : public QDialog {
  public:
    ContactDialog(Session &session, QString address, QString label, QWidget *parent)
        : QDialog(parent), session_(session) {
        setObjectName("contactDialog");
        setWindowTitle(label.isEmpty() ? DesktopWindow::tr("Add contact") : DesktopWindow::tr("Rename contact"));
        setMinimumWidth(460);
        if (address.isEmpty()) {
            const auto clip = QApplication::clipboard()->text().trimmed();
            if (session_.contactProblem(clip).isEmpty())
                address = clip;
        }
        auto layout = new QVBoxLayout(this);
        layout->setSpacing(8);
        layout->addWidget(new QLabel(DesktopWindow::tr("Name")));
        name_ = new QLineEdit(label);
        name_->setObjectName("contactNameField");
        name_->setPlaceholderText(DesktopWindow::tr("How this person appears in ynotbit"));
        layout->addWidget(name_);
        // Shown while the name in the field is the one offered from the address.
        hint_ = new QLabel(DesktopWindow::tr("Suggested from the address. Type to use your own name."));
        hint_->setObjectName("contactNameHint");
        hint_->setWordWrap(true);
        hint_->setStyleSheet("color:palette(mid);font-size:12px;");
        hint_->hide();
        layout->addWidget(hint_);
        layout->addWidget(new QLabel(DesktopWindow::tr("Address")));
        address_ = new QLineEdit(address);
        address_->setObjectName("contactAddressField");
        address_->setFont(addressFont());
        address_->setPlaceholderText(DesktopWindow::tr("BM-…"));
        // A rename keeps the address; changing it would be a different contact.
        address_->setReadOnly(!label.isEmpty());
        layout->addWidget(address_);
        note_ = new QLabel;
        note_->setObjectName("contactProblem");
        note_->setWordWrap(true);
        note_->setStyleSheet("color:palette(mid);font-size:12px;");
        layout->addWidget(note_);
        auto private_ = new QLabel(DesktopWindow::tr("Names are private to this mailbox and never sent to anyone."));
        private_->setWordWrap(true);
        private_->setStyleSheet("color:palette(mid);font-size:11px;");
        layout->addWidget(private_);
        auto buttons = new QHBoxLayout;
        buttons->addStretch();
        auto cancel = new QPushButton(DesktopWindow::tr("Cancel"));
        cancel->setObjectName("contactCancelButton");
        connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
        buttons->addWidget(cancel);
        save_ = new QPushButton(DesktopWindow::tr("Save"));
        save_->setObjectName("contactSaveButton");
        makeDefault(save_);
        connect(save_, &QPushButton::clicked, this, [this] {
            if (session_.addContact(address_->text(), name_->text()))
                accept();
            else
                note_->setText(session_.error());
        });
        buttons->addWidget(save_);
        layout->addLayout(buttons);
        connect(address_, &QLineEdit::textChanged, this, [this] { validate(); });
        connect(name_, &QLineEdit::textChanged, this, [this] { showHint(); });
        validate();
        if (!offered_.isEmpty())
            name_->selectAll(); // Enter keeps the offered name; typing replaces it
        (address.isEmpty() ? address_ : name_)->setFocus();
    }

  private:
    void validate() {
        const auto address = address_->text().trimmed();
        const auto problem = address.isEmpty() ? QString() : session_.contactProblem(address);
        const bool known =
            problem.isEmpty() && !address_->isReadOnly() && session_.isContact(address);
        auto note = problem;
        if (known)
            note = DesktopWindow::tr("Already a contact, as “%1”. Saving renames it.")
                       .arg(session_.nameFor(address));
        note_->setText(note);
        save_->setEnabled(!address.isEmpty() && problem.isEmpty());
        // A new address brings the name made from it, until a name of your own is typed. An
        // address already in the book gets none: saving it would rename the contact.
        const auto previous = offered_;
        offered_ = address.isEmpty() || !problem.isEmpty() || known || address_->isReadOnly()
                       ? QString()
                       : addressTitle(address);
        if (name_->text().isEmpty() || name_->text() == previous)
            name_->setText(offered_);
        showHint();
    }
    void showHint() {
        hint_->setVisible(!offered_.isEmpty() && name_->text() == offered_);
    }
    Session &session_;
    QLineEdit *name_, *address_;
    QLabel *note_, *hint_;
    QString offered_; // the name made from the address, while it is a valid new one
    QPushButton *save_;
};
// The reader's body: the letter's rendering, as tall as its text, in the reader
// that scrolls it together with the subject and details. Never scrolling on its
// own, it leaves the wheel to the reader; the paging keys move the reader too,
// and a selection dragged past its edge scrolls it.
class ReaderBody : public LetterView {
  public:
    explicit ReaderBody(QScrollArea *reader) : reader_(reader) {
        setDocument(new SafeDocument(this));
        setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded); // hex dumps don't wrap
        connect(document()->documentLayout(),
                &QAbstractTextDocumentLayout::documentSizeChanged, this,
                [this](const QSizeF &size) { fit(size); });
    }

  protected:
    void resizeEvent(QResizeEvent *event) override {
        LetterView::resizeEvent(event);
        fit(laidOut_);
    }
    void keyPressEvent(QKeyEvent *event) override {
        // The keys that paged the body on its own page the reader.
        auto action = QAbstractSlider::SliderNoAction;
        if (!(event->modifiers() & ~(Qt::ShiftModifier | Qt::KeypadModifier))) {
            switch (event->key()) {
            case Qt::Key_Space:
                action = event->modifiers().testFlag(Qt::ShiftModifier)
                             ? QAbstractSlider::SliderPageStepSub
                             : QAbstractSlider::SliderPageStepAdd;
                break;
            case Qt::Key_PageUp: action = QAbstractSlider::SliderPageStepSub; break;
            case Qt::Key_PageDown: action = QAbstractSlider::SliderPageStepAdd; break;
            case Qt::Key_Up: action = QAbstractSlider::SliderSingleStepSub; break;
            case Qt::Key_Down: action = QAbstractSlider::SliderSingleStepAdd; break;
            case Qt::Key_Home: action = QAbstractSlider::SliderToMinimum; break;
            case Qt::Key_End: action = QAbstractSlider::SliderToMaximum; break;
            default: break;
            }
        }
        if (action == QAbstractSlider::SliderNoAction) {
            LetterView::keyPressEvent(event);
            return;
        }
        reader_->verticalScrollBar()->triggerAction(action);
        event->accept();
    }
    void mouseMoveEvent(QMouseEvent *event) override {
        LetterView::mouseMoveEvent(event);
        dragAt_ = event->globalPosition().toPoint();
        if ((event->buttons() & Qt::LeftButton) && overEdge() != 0)
            autoScroll_.start(40, this);
        else
            autoScroll_.stop();
    }
    void mouseReleaseEvent(QMouseEvent *event) override {
        autoScroll_.stop();
        LetterView::mouseReleaseEvent(event);
    }
    void timerEvent(QTimerEvent *event) override {
        if (event->timerId() != autoScroll_.timerId()) {
            LetterView::timerEvent(event);
            return;
        }
        const int over = overEdge();
        if (over == 0) {
            autoScroll_.stop();
            return;
        }
        auto bar = reader_->verticalScrollBar();
        bar->setValue(bar->value() + over);
        // The selection reaches what the pointer is over now.
        QMouseEvent move(QEvent::MouseMove, viewport()->mapFromGlobal(dragAt_), dragAt_,
                         Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        LetterView::mouseMoveEvent(&move);
    }

  private:
    // As tall as the text laid out so far, as the layout reports it. Asking the
    // document for its size would lay a long letter out in full before it is
    // first shown; the layout does the rest in steps, reporting each.
    void fit(const QSizeF &laidOut) {
        laidOut_ = laidOut;
        const auto bar = horizontalScrollBar();
        const int h = qCeil(laidOut.height()) + 2 * frameWidth() +
                      (bar->maximum() > 0 ? bar->sizeHint().height() : 0);
        if (h != minimumHeight())
            setMinimumHeight(h);
    }
    // How far the dragging pointer is above (negative) or below the reader's view.
    int overEdge() const {
        const int y = reader_->viewport()->mapFromGlobal(dragAt_).y();
        const int height = reader_->viewport()->height();
        return y < 0 ? y : y > height ? y - height : 0;
    }
    QScrollArea *reader_;
    QSizeF laidOut_;
    QBasicTimer autoScroll_;
    QPoint dragAt_;
};
} // namespace
// A link in a letter or a chat comes from a stranger: https only, and only once the
// reader has said yes.
static void openLinkAfterAsking(QWidget *parent, const QUrl &url) {
    if (url.scheme() != "https")
        return;
    const auto question =
        DesktopWindow::tr("Open this link in your browser?\n%1").arg(url.toDisplayString());
    if (QMessageBox::question(parent, DesktopWindow::tr("Open link"), question) == QMessageBox::Yes)
        QDesktopServices::openUrl(url);
}
// One letter as the reader pane and a message window both show it: its
// actions and view switch, subject, From / To, delivery status and timeline,
// and body, inside the envelope border of the letter's kind. The window that
// holds it decides what composing, saving a contact and opening a window mean.
class LetterPane : public KindFrame {
  public:
    std::function<void(QVariantMap letter, bool reply, bool forward)> compose;
    // Add an address to the book; true when saved.
    std::function<bool(QString address)> addContact;
    // Set only where the pane offers Open in new window.
    std::function<void(QVariantMap letter)> openWindow;

    LetterPane(Session &session, bool dark, bool withOpenWindow, QWidget *parent = nullptr)
        : KindFrame(parent), session_(session), dark_(dark) {
        setObjectName("letterKindStripe");
        auto frame = contentLayout();
        toolbar_ = new QToolBar;
        toolbar_->setObjectName("actionsToolbar");
        toolbar_->setToolButtonStyle(Qt::ToolButtonIconOnly);
        toolbar_->setIconSize(QSize(22, 22));
        const auto addAction = [this](const char *name, const char *icon, const char *text,
                                std::function<void()> act) {
            auto action = toolbar_->addAction(materialIcon(icon, iconColor(dark_)), DesktopWindow::tr(text));
            action->setObjectName(name);
            action->setProperty("materialIcon", icon);
            connect(action, &QAction::triggered, this, std::move(act));
            return action;
        };
        addAction("editAction", "edit", QT_TRANSLATE_NOOP("bm::DesktopWindow", "Edit / Send"),
            [this] { compose(letter_, false, false); });
        addAction("replyAction", "reply", QT_TRANSLATE_NOOP("bm::DesktopWindow", "Reply"),
            [this] { compose(letter_, true, false); });
        addAction("forwardAction", "forward", QT_TRANSLATE_NOOP("bm::DesktopWindow", "Forward"),
            [this] { compose(letter_, false, true); });
        addAction("archiveAction", "archive", QT_TRANSLATE_NOOP("bm::DesktopWindow", "Archive"),
            [this] { session_.moveLetter(hash(), "Archive"); });
        addAction("trashAction", "delete", QT_TRANSLATE_NOOP("bm::DesktopWindow", "Trash"),
            [this] { session_.moveLetter(hash(), "Trash"); });
        // Trash- and Outbox-only actions; showLetter shows the ones that apply.
        const struct { const char *name, *icon, *text; void (Session::*act)(QString); }
            folderActions[] = {
                {"restoreAction", "restore", QT_TRANSLATE_NOOP("bm::DesktopWindow", "Restore"), &Session::restoreLetter},
                {"deletePermanentlyAction", "deleteForever", QT_TRANSLATE_NOOP("bm::DesktopWindow", "Delete permanently"), &Session::deleteLetter},
                {"retryAction", "retry", QT_TRANSLATE_NOOP("bm::DesktopWindow", "Retry"), &Session::retryLetter},
                {"cancelDeliveryAction", "cancel", QT_TRANSLATE_NOOP("bm::DesktopWindow", "Cancel delivery"), &Session::cancelLetter},
            };
        for (const auto &f : folderActions)
            addAction(f.name, f.icon, f.text, [this, act = f.act] { (session_.*act)(hash()); })
                ->setVisible(false);
        if (withOpenWindow)
            addAction("openWindowAction", "openWindow",
                QT_TRANSLATE_NOOP("bm::DesktopWindow", "Open in new window"),
                [this] { openWindow(letter_); });
        // The letter's own actions on the left, how it is rendered on the right.
        actions_ = new QWidget;
        auto toolRow = new QHBoxLayout(actions_);
        toolRow->setContentsMargins(0, 0, 0, 0);
        toolRow->addWidget(toolbar_);
        toolRow->addStretch();
        viewSwitch_ = new ViewSwitch(iconColor(dark_), [this](BodyView) { renderBody(); });
        viewSwitch_->setObjectName("viewSwitch");
        toolRow->addWidget(viewSwitch_);
        frame->addWidget(actions_);
        // Subject, details and body scroll as one under the toolbar, so a long
        // letter gets the whole pane once scrolled down.
        scroll_ = new QScrollArea;
        scroll_->setObjectName("readerScroll");
        scroll_->setWidgetResizable(true);
        scroll_->setFrameShape(QFrame::NoFrame);
        scroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        // Always shown, so the text never re-wraps when the bar appears.
        scroll_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
        auto content = new QWidget;
        auto column = new QVBoxLayout(content);
        column->setContentsMargins(0, 0, 0, 0);
        column->setSpacing(frame->spacing());
        subject_ = subjectArea(column, "subject");
        details_ = new QWidget;
        auto metadata = new QGridLayout(details_);
        metadata->setContentsMargins(0, 0, 0, 0);
        metadata->setHorizontalSpacing(14);
        metadata->setVerticalSpacing(6);
        metadata->setColumnStretch(2, 1);
        // From / To: the correspondent's local name (when there is one), then the
        // address itself -- always shown, so a name can never stand in for a
        // different sender -- then a button to save an unknown address.
        fromAddress_ = new AddressLabel;
        toAddress_ = new AddressLabel;
        fromAddress_->setObjectName("messageAddresses");
        toAddress_->setObjectName("toAddress");
        fromName_ = new QLabel;
        toName_ = new QLabel;
        fromName_->setObjectName("fromName");
        toName_->setObjectName("toName");
        int addressRow = 0;
        for (auto [name, field] : {std::pair{fromName_, fromAddress_}, {toName_, toAddress_}}) {
            field->setFont(addressFont());
            field->setTextFormat(Qt::PlainText);
            field->setWordWrap(true);
            field->setTextInteractionFlags(Qt::TextSelectableByMouse);
            name->setTextFormat(
                Qt::RichText); // the name's own text is escaped: see ShownName::html
            name->setStyleSheet("font-weight:600;");
            name->setTextInteractionFlags(Qt::TextSelectableByMouse);
            name->hide();
            auto add = new QToolButton;
            add->setObjectName(addressRow == 0 ? "addSenderContact" : "addRecipientContact");
            add->setProperty("addressAction", true);
            add->setFixedSize(22, 22);
            add->setIcon(materialIcon("personAdd", iconColor(dark_)));
            add->setIconSize(QSize(14, 14));
            add->setAutoRaise(true);
            add->setCursor(Qt::PointingHandCursor);
            add->setToolTip(DesktopWindow::tr("Add to contacts"));
            add->hide();
            connect(add, &QToolButton::clicked, this, [this, field] {
                if (addContact(field->text()))
                    updateCorrespondents();
            });
            (addressRow == 0 ? addFromContact_ : addToContact_) = add;
            // For a contact with no nickname: the default nickbot is asked, and the answer, which
            // takes minutes, is kept with the contact.
            auto ask = new QToolButton;
            ask->setObjectName(addressRow == 0 ? "askSenderNickname" : "askRecipientNickname");
            ask->setProperty("addressAction", true);
            ask->setFixedSize(22, 22);
            ask->setIcon(materialIcon("question", iconColor(dark_)));
            ask->setIconSize(QSize(14, 14));
            ask->setAutoRaise(true);
            ask->setCursor(Qt::PointingHandCursor);
            ask->setToolTip(ChatsPane::askNicknameTip(false));
            ask->setAccessibleName(ask->toolTip());
            ask->hide();
            connect(ask, &QToolButton::clicked, this, [this, field] {
                session_.askNickname(field->text());
                updateCorrespondents();
            });
            (addressRow == 0 ? askFromNickname_ : askToNickname_) = ask;
            auto label = new QLabel(addressRow == 0 ? DesktopWindow::tr("From") : DesktopWindow::tr("To"));
            if (addressRow == 1) {
                label->setObjectName("toLabel");
                toLabel_ = label;
            }
            metadata->addWidget(label, addressRow, 0, Qt::AlignTop);
            metadata->addWidget(name, addressRow, 1, Qt::AlignTop);
            auto addressCell = new QHBoxLayout;
            addressCell->setContentsMargins(0, 0, 0, 0);
            addressCell->setSpacing(4);
            addressCell->addWidget(field);
            addressCell->addWidget(add, 0, Qt::AlignTop);
            addressCell->addWidget(ask, 0, Qt::AlignTop);
            addressCell->addStretch();
            metadata->addLayout(addressCell, addressRow++, 2);
        }
        deliveryStatus_ = new QLabel;
        deliveryStatus_->setObjectName("deliveryStatus");
        deliveryStatus_->setTextFormat(Qt::PlainText);
        metadata->addWidget(deliveryStatus_, 2, 1, 1, 2, Qt::AlignLeft);
        deliveryError_ = new QLabel;
        deliveryError_->setTextFormat(Qt::PlainText);
        deliveryError_->setWordWrap(true);
        metadata->addWidget(deliveryError_, 3, 1, 1, 2);
        timeline_ = new QLabel;
        timeline_->setObjectName("messageTimeline");
        timeline_->setTextFormat(Qt::RichText);
        timeline_->setTextInteractionFlags(Qt::TextSelectableByMouse);
        timeline_->setToolTip(DesktopWindow::tr(
            "Times are local. Received in mailbox is when the object was decrypted "
            "and saved, which may be after network arrival while locked. Sent to "
            "peers is a relay offer, not a read receipt."));
        metadata->addWidget(timeline_, 4, 0, 1, 3);
        column->addWidget(details_);
        body_ = new ReaderBody(scroll_);
        body_->setObjectName("readerBody");
        new AddressHighlighter(body_->document());
        body_->setOpenLinks(false);
        body_->setFrameShape(QFrame::NoFrame);
        column->addWidget(body_, 1);
        scroll_->setWidget(content);
        frame->addWidget(scroll_, 1);
        connect(body_, &QTextBrowser::anchorClicked, this,
                [this](QUrl url) { openLinkAfterAsking(this, url); });
        clear(DesktopWindow::tr("No letter selected"));
        // A question to a nickbot is over, answered or not: the ask buttons that wait for it are
        // ready again, or gone.
        connect(&session_.nicks(), &NickClient::lookupFinished, this,
                [this] { updateCorrespondents(); });
    }
    const QVariantMap &letter() const {
        return letter_;
    }
    QString hash() const {
        return letter_.value("hash").toString();
    }
    void showLetter(QVariantMap letter) {
        letter_ = std::move(letter);
        const auto folder = letter_["folder"].toString();
        setKind(classifyLetter(folder, letter_["from"].toString(), letter_["to"].toString()));
        fromAddress_->setText(letter_["from"].toString());
        // A broadcast's recipient is its own sender: no To line.
        const bool broadcast = folder == "Broadcasts";
        toAddress_->setText(broadcast ? QString() : letter_["to"].toString());
        toAddress_->setVisible(!broadcast);
        toLabel_->setVisible(!broadcast);
        updateCorrespondents();
        deliveryError_->setText(letter_["deliveryError"].toString());
        deliveryError_->setVisible(!deliveryError_->text().isEmpty());
        details_->show();
        refreshTimeline();
        // Each letter opens in the mode its own content calls for; the switch is
        // then free for the reader to override on this letter.
        viewSwitch_->setMode(detectBodyView(letter_["subject"].toString(), letter_["body"].toString()));
        renderBody();
        actions_->show();
        action("editAction")->setVisible(folder == "Drafts");
        action("replyAction")->setVisible(folder != "Drafts");
        action("restoreAction")->setVisible(folder == "Trash");
        action("deletePermanentlyAction")->setVisible(folder == "Trash");
        action("retryAction")->setVisible(folder == "Outbox");
        action("cancelDeliveryAction")->setVisible(folder == "Outbox");
    }
    // No letter: the subject area carries what the pane shows instead.
    void clear(const QString &subject) {
        letter_.clear();
        body_->clear();
        setSubject(subject_, subject);
        fromAddress_->clear();
        toAddress_->clear();
        updateCorrespondents();
        deliveryStatus_->clear();
        deliveryError_->clear();
        timeline_->clear();
        details_->hide();
        actions_->hide();
        setKind(LetterKind::Personal);
    }
    void refreshTimeline() {
        if (hash().isEmpty())
            return;
        const auto events = session_.deliveryHistory(hash());
        QString html = "<table cellspacing='0' cellpadding='2'>";
        auto row = [&](const QString &label, const QString &time) {
            html += "<tr><td style='padding-right:16px'>" + label.toHtmlEscaped() + "</td><td>" +
                    time.toHtmlEscaped() + "</td></tr>";
        };
        if (events.isEmpty()) {
            const auto folder = letter_.value("folder").toString();
            const auto label = folder == "Drafts" ? DesktopWindow::tr("Draft saved")
                                                  : (folder == "Inbox" || folder == "Channels" ||
                                                             folder == "Broadcasts"
                                                         ? DesktopWindow::tr("Received in mailbox")
                                                         : DesktopWindow::tr("Saved in mailbox"));
            row(label, formatDateTime(
                           QDateTime::fromSecsSinceEpoch(letter_.value("storedAt").toLongLong()),
                           true));
        } else {
            const QMap<QString, QString> labels{
                {"queued", DesktopWindow::tr("Queued")},
                {"awaiting_pubkey", DesktopWindow::tr("Requested recipient key")},
                {"key_available", DesktopWindow::tr("Recipient key available")},
                {"calculating_ack", DesktopWindow::tr("Receipt preparation started")},
                {"calculating_message", DesktopWindow::tr("Message preparation started")},
                {"prepared", DesktopWindow::tr("Prepared")},
                {"publishing", DesktopWindow::tr("Submitted to relay")},
                {"published", DesktopWindow::tr("Sent to peers")},
                {"awaiting_ack", DesktopWindow::tr("Sent to peers")},
                {"acknowledged", DesktopWindow::tr("Acknowledged")},
                {"failed", DesktopWindow::tr("Failed")},
                {"expired", DesktopWindow::tr("Expired")},
                {"cancelled", DesktopWindow::tr("Cancelled")}};
            // Show the latest occurrence of each recorded stage; the full history
            // remains available in More, including retries and detailed explanations.
            QMap<QString, int> latest;
            for (int i = 0; i < events.size(); ++i)
                latest[events[i].toMap().value("state").toString()] = i;
            for (int i = 0; i < events.size(); ++i) {
                const auto event = events[i].toMap();
                const auto state = event.value("state").toString();
                if (labels.contains(state) && latest.value(state) == i)
                    row(labels.value(state), event.value("time").toString());
                if (state != "key_available" && state != "prepared")
                    letter_["state"] = state;
            }
            const auto current = letter_.value("state").toString();
            bool currentShown = false;
            for (const auto &event : events)
                if (event.toMap().value("state").toString() == current)
                    currentShown = true;
            if (!current.isEmpty() && !currentShown) {
                row(deliveryStateLabel(current), formatDateTime(QDateTime::currentDateTime(), true));
            }
        }
        timeline_->setText(html + "</table>");
        updateDeliveryStatus();
    }
    void updateCorrespondents() {
        for (auto [name, field, add, ask] :
             {std::tuple{fromName_, fromAddress_, addFromContact_, askFromNickname_},
              {toName_, toAddress_, addToContact_, askToNickname_}}) {
            const auto address = field->text();
            // The user's name for it and the nickname it goes by, the nickname in its colour.
            const auto shown =
                shownName(address, session_.nameFor(address), session_.nicks().nicknameOf(address));
            name->setText(shown.html());
            name->setVisible(!shown.empty());
            // Offered for any foreign address not yet in the book -- including a
            // subscription, whose label is not a contact.
            const bool offered = !address.isEmpty() && session_.contactProblem(address).isEmpty() &&
                                 !session_.isContact(address);
            add->setVisible(offered);
            // A contact with no nickname can be asked about: a nickbot's answer is kept with a
            // contact, and dropped for anyone else.
            auto &nicks = session_.nicks();
            const bool askable = !address.isEmpty() && session_.isContact(address) &&
                                 nicks.nicknameOf(address).text.isEmpty() &&
                                 nicks.registrationProblem().isEmpty();
            const bool asking = askable && nicks.asking(address);
            ask->setVisible(askable);
            ask->setEnabled(!asking);
            ask->setToolTip(ChatsPane::askNicknameTip(asking));
            ask->setAccessibleName(ask->toolTip());
            // A name that is not in the address book comes from a subscription, which the tip says:
            // a name beside a button that adds the address looks like a contact that is added.
            QStringList tip;
            if (offered && !shown.local.isEmpty() && namedBySubscription(address))
                tip << DesktopWindow::tr("Named by your subscription; not in your contacts");
            if (!shown.bot.isEmpty())
                tip << shown.bot;
            name->setToolTip(tip.join("\n"));
        }
    }
    void setDark(bool dark) {
        dark_ = dark;
        const auto color = iconColor(dark);
        for (auto action : toolbar_->actions())
            action->setIcon(materialIcon(action->property("materialIcon").toString(), color));
        viewSwitch_->setIconColor(color);
        for (auto add : {addFromContact_, addToContact_})
            add->setIcon(materialIcon("personAdd", color));
        for (auto ask : {askFromNickname_, askToNickname_})
            ask->setIcon(materialIcon("question", color));
        updateDeliveryStatus();
    }

  private:
    bool namedBySubscription(const QString &address) const {
        for (const auto &v : session_.subscriptions())
            if (const auto m = v.toMap();
                m["address"].toString() == address && !m["label"].toString().trimmed().isEmpty())
                return true;
        return false;
    }
    QAction *action(const char *name) const {
        return toolbar_->findChild<QAction *>(name);
    }
    void renderBody() {
        showLetterBody(body_, subject_, letter_["subject"].toString(), letter_["body"].toString(),
                       viewSwitch_->mode());
        // Each letter, and each view of it, starts at the top.
        scroll_->verticalScrollBar()->setValue(0);
    }
    void updateDeliveryStatus() {
        const auto state = letter_.value("state").toString();
        const bool success = state == "acknowledged";
        const auto label = deliveryStateLabel(state);
        deliveryStatus_->setText(label);
        deliveryStatus_->setVisible(!label.isEmpty());
        deliveryStatus_->setToolTip(
            success ? DesktopWindow::tr("Recipient acknowledged delivery. This is not a read receipt.")
                    : QString());
        deliveryStatus_->setStyleSheet(
            QString("QLabel {color:%1;background:%2;border-radius:6px;padding:4px 9px;font-weight:600;}")
                .arg(success ? (dark_ ? "#8ce0b2" : "#17643b") : (dark_ ? "#c1cdd7" : "#435867"),
                     success ? (dark_ ? "#183d2b" : "#e0f3e7") : (dark_ ? "#263440" : "#e8edf1")));
    }
    Session &session_;
    bool dark_;
    QVariantMap letter_;
    QToolBar *toolbar_;
    ViewSwitch *viewSwitch_;
    QWidget *actions_, *details_;
    QScrollArea *scroll_;
    QTextEdit *subject_;
    QLabel *fromAddress_, *toAddress_, *fromName_, *toName_, *toLabel_;
    QLabel *deliveryStatus_, *deliveryError_, *timeline_;
    QToolButton *addFromContact_, *addToContact_, *askFromNickname_, *askToNickname_;
    QTextBrowser *body_;
};
namespace {
class MessageWindow : public QDialog {
  public:
    MessageWindow(Session &session, QVariantMap letter, bool dark, QWidget *parent)
        : QDialog(parent), session_(session), dark_(dark) {
        setObjectName("messageWindow");
        setWindowIcon(windowLogo());
        setAttribute(Qt::WA_DeleteOnClose);
        makePeerWindow(this);
        setWindowTitle(singleLine(letter["subject"].toString()).left(80));
        resize(720, 680);
        auto layout = new QVBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        pane_ = new LetterPane(session_, dark, false);
        pane_->compose = [this](QVariantMap letter, bool reply, bool forward) {
            // Owned by the main window, so closing this letter doesn't take the reply with it.
            (new Composer(session_, letter, reply, forward, dark_, this->parentWidget()))->show();
        };
        pane_->addContact = [this](QString address) {
            ContactDialog dialog(session_, address, {}, this);
            return dialog.exec() == QDialog::Accepted;
        };
        layout->addWidget(pane_);
        pane_->showLetter(std::move(letter));
        connect(&session_, &Session::messagesChanged, this, [this] { pane_->refreshTimeline(); },
                Qt::QueuedConnection);
        connect(&session_, &Session::changed, this, [this] { pane_->updateCorrespondents(); });
    }
    void setDark(bool dark) {
        dark_ = dark;
        pane_->setDark(dark);
    }

  private:
    Session &session_;
    bool dark_;
    LetterPane *pane_;
};
} // namespace
DesktopWindow::DesktopWindow(Session &session, QString soundThemesDir) : session_(session) {
    setObjectName("desktopWindow");
    setWindowIcon(windowLogo());
    sounds_.setThemesDir(std::move(soundThemesDir));
    // Unpack the built-in theme now rather than at the first arrival, so the
    // settings page has something to list and a sound is never missed.
    sounds_.prepare();
    connect(&session_, &Session::incomingChat, this, [this] { sounds_.notify("new-chat"); });
    connect(&session_, &Session::incomingLetter, this, [this] { sounds_.notify("new-mail"); });
    listDensity_ = QSettings().value("listDensity", "comfortable").toString();
    // Older versions kept one collapse for the rail of all its pages, and no longer write it: a
    // page never changed since has it still, so a reader who had collapsed the rail finds every
    // page collapsed, to expand one by one.
    const bool collapsedBefore = QSettings().value("channelRailCollapsed", false).toBool();
    for (const QString page : {"Channels", "Broadcasts", "Chats"})
        railCollapsed_[page] = QSettings().value("railCollapsed/" + page, collapsedBefore).toBool();
    if (listDensity_ != "compact" && listDensity_ != "cozy" && listDensity_ != "comfortable")
        listDensity_ = "comfortable";
    resize(1160, 780);
    setMinimumSize(900, 620);
    auto central = new QWidget;
    setCentralWidget(central);
    auto outer = new QVBoxLayout(central);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);
    auto header = new QWidget;
    header->setObjectName("header");
    auto top = new QHBoxLayout(header);
    top->setContentsMargins(24, 18, 24, 18);
    auto logo = new QLabel;
    logo->setPixmap(appLogo().pixmap(64, 64));
    logo->setFixedSize(64, 64);
    top->addWidget(logo);
    // The name with the version, ynotbit-0.7.0, where the application knows it.
    const auto version = QCoreApplication::applicationVersion();
    const auto name = version.isEmpty() ? QString("ynotbit") : "ynotbit-" + version;
    auto brand =
        new QLabel(QString("<b style='font-size:20px'>%1</b><br><span "
                           "style='font-size:10px'>%2</span><br><span "
                           "style='font-size:9px;color:palette(mid)'>%3</span>")
                       .arg(name.toHtmlEscaped(), tr("PRIVATE CORRESPONDENCE").toHtmlEscaped(),
                            tr("Your keys. Your mailbox.").toHtmlEscaped()));
    brand->setObjectName("brand");
    top->addWidget(brand);
    top->addStretch();
    // The Flatpak and snap builds carry no sponsor banner.
    if (!qEnvironmentVariableIsSet("FLATPAK_ID") && !qEnvironmentVariableIsSet("SNAP")) {
        auto adBanner = new QPushButton("🌙  NightTrader Exchange — your keys, your coins");
        adBanner->setObjectName("adBanner");
        adBanner->setCursor(Qt::PointingHandCursor);
        adBanner->setToolTip("https://retro.nighttrader.exchange");
        adBanner->setStyleSheet(
            "QPushButton{background:qlineargradient(x1:0,y1:0,x2:1,y2:0,stop:0 #2b1055,stop:1 "
            "#7597de);color:white;border:0;border-radius:8px;padding:8px 18px;font-size:12px;"
            "font-weight:600;} QPushButton:hover{background:qlineargradient(x1:0,y1:0,x2:1,y2:0,"
            "stop:0 #34136a,stop:1 #86a5e6);}");
        connect(adBanner, &QPushButton::clicked, this,
                [] { QDesktopServices::openUrl(QUrl("https://retro.nighttrader.exchange")); });
        top->addWidget(adBanner);
    }
    top->addStretch();
    button(tr("Close mailbox"), top, [this] { session_.closeMailbox(); })
        ->setObjectName("closeMailboxButton");
    button(tr("Lock vault"), top, [this] { session_.lock(); })->setObjectName("lockButton");
    outer->addWidget(header);
    error_ = new QLabel;
    error_->setWordWrap(true);
    error_->setContentsMargins(20, 8, 20, 8);
    outer->addWidget(error_);
    // A newer ynotbit announced by its signed release broadcast.
    updateBanner_ = new QWidget;
    updateBanner_->setObjectName("updateBanner");
    updateBanner_->setAttribute(Qt::WA_StyledBackground);
    auto updateRow = new QHBoxLayout(updateBanner_);
    updateRow->setContentsMargins(20, 6, 20, 6);
    updateLabel_ = new QLabel;
    updateLabel_->setObjectName("updateLabel");
    updateRow->addWidget(updateLabel_, 1);
    button(tr("Download"), updateRow, [this] {
        QDesktopServices::openUrl(QUrl(updates::releaseUrl(session_.availableUpdate())));
    })->setObjectName("updateDownloadButton");
    button(tr("Dismiss"), updateRow, [this] { session_.dismissUpdate(); })
        ->setObjectName("updateDismissButton");
    updateBanner_->hide();
    outer->addWidget(updateBanner_);
    auto splitWidget = new QWidget;
    auto split = new QHBoxLayout(splitWidget);
    split->setContentsMargins(0, 0, 0, 0);
    split->setSpacing(0);
    outer->addWidget(splitWidget, 1);
    auto side = new QWidget;
    side->setObjectName("sidebar");
    side->setFixedWidth(66);
    auto nav = new QVBoxLayout(side);
    nav->setContentsMargins(12, 14, 12, 14);
    nav->setSpacing(6);
    nav->setAlignment(Qt::AlignHCenter);
    auto write = new QPushButton;
    write->setObjectName("writeButton");
    write->setFixedSize(38, 38);
    write->setIconSize(QSize(24, 24));
    write->setIcon(materialIcon("compose", iconColor(appearance_.dark())));
    write->setCursor(Qt::PointingHandCursor);
    connect(write, &QPushButton::clicked, this, [this] {
        if (folders_->currentRow() == 11)
            newChat();
        else if (folders_->currentRow() == 4 && !activeChannelAddress_.isEmpty())
            compose({{"to", activeChannelAddress_}, {"from", activeChannelAddress_}});
        else if (folders_->currentRow() == 5)
            compose({{"kind", "broadcast"}}); // the Broadcasts page writes one
        else
            compose();
    });
    nav->addWidget(write);
    nav->addSpacing(4);
    auto divider = new QFrame;
    divider->setFrameShape(QFrame::HLine);
    divider->setFixedWidth(32);
    divider->setStyleSheet("background:palette(mid);max-height:1px;border:0;");
    nav->addWidget(divider);
    nav->addSpacing(2);
    // folders_ stays the selection model driving all existing folder-change logic
    // below; the visible UI is the icon rail built from kFolderIcons instead.
    folders_ = new QListWidget(side);
    folders_->setObjectName("folders");
    folders_->addItems({"Inbox", "Drafts", "Outbox", "Sent", "Channels", "Broadcasts", "Archive",
                        "Trash", "Identities", "Contacts", "Settings", "Chats"});
    folders_->hide();
    auto folderGroup = new QButtonGroup(this);
    folderGroup->setExclusive(true);
    const int firstFolderPosition = nav->count();
    for (int i = 0; i < kFolderIcons.size(); ++i) {
        const auto &[label, iconName] = kFolderIcons[i];
        auto icon = new QToolButton;
        icon->setObjectName("folderIcon_" + label);
        icon->setCheckable(true);
        icon->setChecked(i == 0);
        icon->setFixedSize(38, 38);
        icon->setIconSize(QSize(24, 24));
        icon->setIcon(materialIcon(iconName, iconColor(appearance_.dark())));
        icon->setToolTip(folderTitle(label));
        icon->setCursor(Qt::PointingHandCursor);
        // Where there can be something new, the icon says how much (updateRailBadges).
        if (label == "Chats" || label == "Inbox" || label == "Channels" || label == "Broadcasts")
            new RailBadge(icon);
        folderGroup->addButton(icon);
        connect(icon, &QToolButton::clicked, this, [this, i] {
            // Without a mailbox the gear is the rail's one working button: a
            // second click closes Settings again.
            if (i == 10 && folders_->currentRow() == 10 && !session_.mailboxOpen())
                folders_->setCurrentRow(lastFolder_);
            else
                folders_->setCurrentRow(i);
        });
        // Keep existing folder IDs stable; Chats is first only in the visible rail.
        if (label == "Chats")
            nav->insertWidget(firstFolderPosition, icon);
        else
            nav->addWidget(icon);
    }
    nav->addStretch();
    split->addWidget(side);
    auto rail = channelRail_ = new QWidget;
    rail->setObjectName("channelRail");
    rail->setFixedWidth(190);
    auto railOuter = new QVBoxLayout(rail);
    railOuter->setContentsMargins(10, 5, 2, 12);
    railOuter->setSpacing(4);
    auto railHead = new QLabel(tr("CHANNELS"));
    railHead->setObjectName("channelRailHeading");
    railHead->setStyleSheet("font-size:11px;font-weight:700;color:palette(mid);");
    railOuter->addWidget(railHead);
    auto railScroll = new QScrollArea;
    railScroll->setObjectName("channelRailScroll");
    railScroll->setWidgetResizable(true);
    railScroll->setFrameShape(QFrame::NoFrame);
    railScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto railList = new QWidget;
    channelChipLayout_ = new QVBoxLayout(railList);
    channelChipLayout_->setContentsMargins(0, 4, 0, 0);
    channelChipLayout_->setSpacing(2);
    railScroll->setWidget(railList);
    railOuter->addWidget(railScroll, 1);
    button(tr("+ Join or create…"), railOuter, [this] {
        if (folders_->currentRow() == 11)
            newChat();
        else if (folders_->currentRow() == 5)
            subscribe();
        else
            joinChannel();
        refreshChannels();
    })->setObjectName("joinOrCreateChannelButton");
    button({}, railOuter, [this] {
        setChannelRailCollapsed(!railCollapsed());
    })->setObjectName("channelRailToggle");
    split->addWidget(rail);
    refreshChannels();
    auto middle = listColumn_ = new QWidget;
    middle->setObjectName("listColumn");
    middle->setFixedWidth(300);
    auto mid = new QVBoxLayout(middle);
    mid->setContentsMargins(3, 5, 3, 0);
    mid->setSpacing(2);
    heading_ = new QLabel(tr("Inbox").toUpper());
    heading_->setObjectName("listHeading");
    heading_->setStyleSheet("font-size:11px;font-weight:700;color:palette(mid);");
    mid->addWidget(heading_);
    auto search = search_ = new QLineEdit;
    search->setObjectName("messageSearch");
    search->setPlaceholderText(tr("Search this folder"));
    search->setClearButtonEnabled(true);
    mid->addWidget(search);
    // A search reads every letter in the background; this shows how far it got.
    auto searchBar = searchProgress_ = new QProgressBar;
    searchBar->setObjectName("searchProgress");
    searchBar->setRange(0, 100);
    searchBar->setTextVisible(false);
    searchBar->setFixedHeight(3);
    searchBar->setStyleSheet("QProgressBar{border:0;border-radius:1px;background:rgba(124,139,150,0.25);}"
                             "QProgressBar::chunk{border-radius:1px;background:palette(highlight);}");
    auto keepSpace = searchBar->sizePolicy();
    keepSpace.setRetainSizeWhenHidden(true);
    searchBar->setSizePolicy(keepSpace);
    searchBar->hide();
    mid->addWidget(searchBar);
    connect(session_.messageModel(), &MessageModel::searchStateChanged, this, [this] {
        const auto model = session_.messageModel();
        searchProgress_->setVisible(model->searching());
        searchProgress_->setValue(model->searchProgress());
        updateListCount();
    });
    auto debounce = new QTimer(this);
    debounce->setSingleShot(true);
    connect(search, &QLineEdit::textChanged, this, [debounce] { debounce->start(250); });
    connect(debounce, &QTimer::timeout, this, [this, search] {
        session_.messageModel()->setSearch(search->text());
        updateListCount();
    });
    auto densityRow = new QHBoxLayout;
    densityRow->setContentsMargins(0, 0, 0, 0);
    auto filterSwitch = new QWidget;
    filterSwitch->setObjectName("filterSwitch");
    auto filterSwitchLayout = new QHBoxLayout(filterSwitch);
    filterSwitchLayout->setContentsMargins(0, 0, 0, 0);
    filterSwitchLayout->setSpacing(0);
    const struct { const char *id, *icon, *label; } filters[] = {
        {"unread", "filterUnread", QT_TRANSLATE_NOOP("bm::DesktopWindow", "Unread only")},
        {"anonymous", "filterAnonymous", QT_TRANSLATE_NOOP("bm::DesktopWindow", "Anonymous only")},
    };
    for (const auto &f : filters) {
        auto btn = new QToolButton;
        btn->setObjectName(QString("filter_") + f.id);
        btn->setCheckable(true);
        btn->setFixedSize(26, 26);
        btn->setIconSize(QSize(16, 16));
        btn->setIcon(materialIcon(f.icon, iconColor(appearance_.dark())));
        btn->setToolTip(tr(f.label));
        btn->setCursor(Qt::PointingHandCursor);
        connect(btn, &QToolButton::toggled, this, [this, id = QString(f.id)](bool on) {
            if (id == "unread")
                session_.messageModel()->setUnreadOnly(on);
            else
                session_.messageModel()->setAnonymousOnly(on);
            updateListCount();
        });
        filterSwitchLayout->addWidget(btn);
    }
    densityRow->addWidget(filterSwitch);
    densityRow->addStretch();
    listCountLabel_ = new QLabel;
    listCountLabel_->setObjectName("listCountLabel");
    listCountLabel_->setStyleSheet("font-size:11px;color:palette(mid);");
    densityRow->addWidget(listCountLabel_);
    densityRow->addStretch();
    auto densitySwitch = new QWidget;
    densitySwitch->setObjectName("densitySwitch");
    auto densitySwitchLayout = new QHBoxLayout(densitySwitch);
    densitySwitchLayout->setContentsMargins(0, 0, 0, 0);
    densitySwitchLayout->setSpacing(0);
    auto densityGroup = new QButtonGroup(this);
    densityGroup->setExclusive(true);
    const struct { const char *id, *icon, *label; } densities[] = {
        {"comfortable", "densityComfortable", QT_TRANSLATE_NOOP("bm::DesktopWindow", "Comfortable")},
        {"cozy", "densityCozy", QT_TRANSLATE_NOOP("bm::DesktopWindow", "Cozy")},
        {"compact", "densityCompact", QT_TRANSLATE_NOOP("bm::DesktopWindow", "Compact")},
    };
    for (const auto &d : densities) {
        auto btn = new QToolButton;
        btn->setObjectName(QString("density_") + d.id);
        btn->setCheckable(true);
        btn->setChecked(listDensity_ == d.id);
        btn->setFixedSize(26, 26);
        btn->setIconSize(QSize(16, 16));
        btn->setIcon(materialIcon(d.icon, iconColor(appearance_.dark())));
        btn->setToolTip(tr(d.label));
        btn->setCursor(Qt::PointingHandCursor);
        densityGroup->addButton(btn);
        connect(btn, &QToolButton::clicked, this, [this, id = QString(d.id)] {
            setListDensity(id);
        });
        densitySwitchLayout->addWidget(btn);
    }
    densityRow->addWidget(densitySwitch);
    mid->addLayout(densityRow);
    letters_ = new QListView;
    letters_->setObjectName("letters");
    letters_->setModel(session_.messageModel());
    letterDelegate_ = new LetterDelegate(letters_, listDensity_);
    letters_->setItemDelegate(letterDelegate_);
    letters_->setUniformItemSizes(true);
    letters_->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    letters_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    // Right-click: what applies to the whole list. Mark all as read is grey while the list has
    // nothing unread.
    letters_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(letters_, &QWidget::customContextMenuRequested, this, [this](const QPoint &at) {
        QMenu menu(this);
        menu.setObjectName("lettersMenu");
        auto markAll = menu.addAction(tr("Mark all as read"));
        markAll->setObjectName("markAllReadAction");
        markAll->setEnabled(session_.messageModel()->hasUnread());
        if (menu.exec(letters_->viewport()->mapToGlobal(at)) == markAll)
            session_.messageModel()->markAllRead();
    });
    mid->addWidget(letters_, 1);
    split->addWidget(middle);
    reader_ = new QWidget;
    auto read = new QVBoxLayout(reader_);
    read->setContentsMargins(0, 0, 0, 0);
    read->setSpacing(14);
    pane_ = new LetterPane(session_, appearance_.dark(), true);
    pane_->compose = [this](QVariantMap letter, bool reply, bool forward) {
        compose(letter, reply, forward);
    };
    pane_->addContact = [this](QString address) { return editContact(address); };
    pane_->openWindow = [this](QVariantMap letter) {
        (new MessageWindow(session_, letter, appearance_.dark(), this))->show();
    };
    read->addWidget(pane_, 1);
    chats_ = new ChatsPane;
    read->addWidget(chats_, 1);
    connect(chats_, &ChatsPane::sendRequested, this,
            [this](const QString &from, const QString &body) {
                if (session_.sendChat(from, Session::chatPeer(activeChatKey_), body)) {
                    chats_->clearComposer();
                    refreshChannels();
                }
            });
    connect(chats_, &ChatsPane::linkClicked, this,
            [this](const QUrl &url) { openLinkAfterAsking(this, url); });
    connect(chats_, &ChatsPane::addContactRequested, this, [this](const QString &peer) {
        if (editContact(peer))
            updateChatOffers();
    });
    connect(chats_, &ChatsPane::askNicknameRequested, this, [this](const QString &peer) {
        session_.askNickname(peer);
        updateChatOffers();
    });
    // A question to a nickbot is over, answered or not: the button that waits for it is ready, or
    // gone.
    connect(&session_.nicks(), &NickClient::lookupFinished, this, [this] { updateChatOffers(); });
    // The reader has scrolled up to the top of what is shown: a page more of older messages.
    connect(chats_, &ChatsPane::olderRequested, this, [this] {
        chatWindow_ += kChatPage;
        bool older = false;
        const auto thread = chatThread(&older);
        chats_->setMessages(thread, older);
        shownChats_ = QVariantList{shownChats_.value(0), thread};
    });
    welcomeStack_ = new QStackedWidget;
    welcomeStack_->setObjectName("welcomeStack");
    // State 1: vault locked (or none chosen yet). A vault target is shown with an
    // inline password field instead of a modal dialog; recents let you switch targets.
    lockedPage_ = new QWidget;
    // Scrolls rather than squeezes when the window is shorter than the card
    // (Windows lets it get that short): squeezed, every box clips its text.
    auto lockedScroll = new QScrollArea;
    lockedScroll->setObjectName("lockedScroll");
    lockedScroll->setWidgetResizable(true);
    lockedScroll->setFrameShape(QFrame::NoFrame);
    lockedScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    lockedScroll->viewport()->setAutoFillBackground(false);
    auto lockedPageLayout = new QVBoxLayout(lockedPage_);
    lockedPageLayout->setContentsMargins(0, 0, 0, 0);
    lockedPageLayout->addWidget(lockedScroll);
    auto lockedContent = new QWidget;
    lockedContent->setObjectName("lockedContent");
    lockedContent->setAutoFillBackground(false);
    lockedScroll->setWidget(lockedContent);
    auto lockedOuter = new QVBoxLayout(lockedContent);
    lockedOuter->addStretch();
    auto lockedCard = new FixedWidthColumn;
    lockedCard->setFixedWidth(380);
    auto lockedCardLayout = new QVBoxLayout(lockedCard);
    lockedCardLayout->setSpacing(14);
    auto lockedTitle =
        new QLabel("<b style='font-size:16px'>" + tr("Vault locked").toHtmlEscaped() + "</b>");
    lockedCardLayout->addWidget(lockedTitle);
    auto lockedSubtitle = new QLabel(tr("Choose a vault file and enter its passphrase to unlock."));
    lockedSubtitle->setObjectName("lockedSubtitle");
    lockedSubtitle->setStyleSheet("color:palette(mid);");
    lockedSubtitle->setWordWrap(true);
    lockedCardLayout->addWidget(lockedSubtitle);
    auto authGroup = new QWidget;
    authGroup->setObjectName("vaultAuthGroup");
    auto authLayout = new QVBoxLayout(authGroup);
    authLayout->setContentsMargins(0, 0, 0, 0);
    authLayout->setSpacing(8);
    auto vaultBox = new QWidget;
    vaultBox->setObjectName("vaultBox");
    vaultBox->setStyleSheet(
        "QWidget#vaultBox{border:1px solid palette(mid);border-radius:8px;}");
    // Spacing from the layout, not stylesheet padding: on macOS that padding
    // shrinks the inside without growing the box, clipping the name and path.
    vaultBox->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    auto vaultBoxLayout = new QVBoxLayout(vaultBox);
    vaultBoxLayout->setContentsMargins(12, 10, 12, 10);
    vaultBoxLayout->setSpacing(2);
    lockedVaultName_ = new QLabel;
    lockedVaultName_->setObjectName("lockedVaultName");
    lockedVaultName_->setStyleSheet("font-weight:700;");
    lockedVaultPath_ = new ElidedLabel;
    lockedVaultPath_->setObjectName("lockedVaultPath");
    lockedVaultPath_->setFont(addressFont());
    // However long the path, it doesn't widen the card.
    lockedVaultPath_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    lockedVaultPath_->setStyleSheet("color:palette(mid);font-size:11px;");
    vaultBoxLayout->addWidget(lockedVaultName_);
    vaultBoxLayout->addWidget(lockedVaultPath_);
    authLayout->addWidget(vaultBox);
    vaultPasswordField_ = new QLineEdit;
    vaultPasswordField_->setObjectName("vaultPasswordField");
    vaultPasswordField_->setEchoMode(QLineEdit::Password);
    vaultPasswordField_->setPlaceholderText(tr("Passphrase"));
    authLayout->addWidget(vaultPasswordField_);
    vaultUnlockButton_ = new QPushButton(tr("Unlock vault"));
    vaultUnlockButton_->setObjectName("vaultUnlockButton");
    authLayout->addWidget(vaultUnlockButton_);
    lockedCardLayout->addWidget(authGroup);
    auto lockedRecentsLabel = new QLabel(tr("RECENT VAULTS"));
    lockedRecentsLabel->setStyleSheet("color:palette(mid);font-size:11px;font-weight:700;");
    lockedCardLayout->addWidget(lockedRecentsLabel);
    auto lockedRecentsContainer = new QWidget;
    lockedRecentsLayout_ = new QVBoxLayout(lockedRecentsContainer);
    lockedRecentsLayout_->setContentsMargins(0, 0, 0, 0);
    lockedCardLayout->addWidget(lockedRecentsContainer);
    button(tr("Open vault file from disk…"), lockedCardLayout,
           [this] { session_.beginVaultOpen(); })
        ->setObjectName("openVaultButton");
    button(tr("Create a new vault…"), lockedCardLayout, [this] {
        newVault();
    })->setObjectName("createVaultButton");
    lockedOuter->addWidget(lockedCard, 0, Qt::AlignHCenter);
    lockedOuter->addStretch();
    welcomeStack_->addWidget(lockedPage_);
    connect(vaultPasswordField_, &QLineEdit::returnPressed, vaultUnlockButton_,
            &QPushButton::click);
    connect(vaultUnlockButton_, &QPushButton::clicked, this, [this] {
        session_.choosePendingVault(targetVaultPath_);
        session_.submitVaultPassword(vaultPasswordField_->text());
        vaultPasswordField_->clear();
    });
    // State 2: vault unlocked, no mailbox open yet.
    noMailboxPage_ = new QWidget;
    auto noMailOuter = new QVBoxLayout(noMailboxPage_);
    noMailOuter->addStretch();
    auto noMailCard = new QWidget;
    noMailCard->setFixedWidth(380);
    auto noMailLayout = new QVBoxLayout(noMailCard);
    noMailLayout->setSpacing(14);
    auto noMailTitle =
        new QLabel("<b style='font-size:16px'>" + tr("No mailbox open").toHtmlEscaped() + "</b>");
    noMailLayout->addWidget(noMailTitle);
    auto noMailSubtitle =
        new QLabel(tr("Your vault is unlocked. Choose a mailbox to open, or open one from disk."));
    noMailSubtitle->setStyleSheet("color:palette(mid);");
    noMailSubtitle->setWordWrap(true);
    noMailLayout->addWidget(noMailSubtitle);
    auto noMailRecentsLabel = new QLabel(tr("RECENT MAILBOXES"));
    noMailRecentsLabel->setStyleSheet("color:palette(mid);font-size:11px;font-weight:700;");
    noMailLayout->addWidget(noMailRecentsLabel);
    auto noMailRecentsContainer = new QWidget;
    noMailboxRecentsLayout_ = new QVBoxLayout(noMailRecentsContainer);
    noMailboxRecentsLayout_->setContentsMargins(0, 0, 0, 0);
    noMailLayout->addWidget(noMailRecentsContainer);
    button(tr("Open mailbox file from disk…"), noMailLayout, [this] { session_.openMailbox(); })
        ->setObjectName("openMailboxButton");
    button(tr("Create a new mailbox…"), noMailLayout, [this] { session_.createMailbox(); })
        ->setObjectName("createMailboxButton");
    noMailOuter->addWidget(noMailCard, 0, Qt::AlignHCenter);
    noMailOuter->addStretch();
    welcomeStack_->addWidget(noMailboxPage_);
    read->addWidget(welcomeStack_, 1);
    // Identities and chans: a table like the address book's. The buttons for the selected row sit
    // in the toolbar beside New identity.
    identities_ = new QWidget;
    identities_->setObjectName("identitiesPane");
    auto identitiesOuter = new QVBoxLayout(identities_);
    identitiesOuter->setContentsMargins(4, 4, 4, 0);
    identitiesOuter->setSpacing(8);
    auto identitiesHeadRow = new QHBoxLayout;
    auto identitiesTitleCol = new QVBoxLayout;
    auto identitiesHeading = new QLabel(tr("Identities & chans"));
    identitiesHeading->setObjectName("identitiesHeading");
    identitiesHeading->setStyleSheet("font-size:20px;font-weight:600;");
    identitiesTitleCol->addWidget(identitiesHeading);
    auto identitiesSub = new EllipsisLabel(tr("Addresses you can send mail from"));
    identitiesSub->setStyleSheet("color:palette(mid);font-size:12px;");
    identitiesTitleCol->addWidget(identitiesSub);
    identitiesHeadRow->addLayout(identitiesTitleCol);
    identitiesHeadRow->addStretch();
    identitiesHeadRow->setSpacing(8);
    // Icons, as the address book's: what is for the selected row in one pill, the page's own two
    // buttons in another. Each tip is also the button's name for a screen reader.
    identityNickname_ = named(
        actionButton("identityNicknameButton", "nickname", tr("Nickname…"), appearance_.dark()),
        tr("Nickname…"));
    identityCopy_ =
        named(actionButton("copyAddressButton", "copy", tr("Copy address"), appearance_.dark()),
              tr("Copy address"));
    identityQr_ = named(actionButton("showQrButton", "qr", tr("Show QR code"), appearance_.dark()),
                        tr("Show QR code"));
    identityDefault_ = named(
        actionButton("setDefaultIdentityButton", "star", tr("Set as default"), appearance_.dark()),
        tr("Set as default"));
    identityRename_ = named(
        actionButton("renameIdentityButton", "rename", tr("Rename identity"), appearance_.dark()),
        tr("Rename identity"));
    identityDelete_ = named(
        actionButton("deleteIdentityButton", "delete", tr("Delete identity"), appearance_.dark()),
        tr("Delete identity"));
    connect(identityNickname_, &QToolButton::clicked, this,
            [this] { askForNickname(selectedIdentity(0)); });
    // The session says when the vault changed; the later redraw is for the change that comes with
    // no signal, and by then the click's own handler is over.
    const auto afterChange = [this] {
        QTimer::singleShot(0, this, [this] { refreshIdentities(); });
    };
    connect(identityCopy_, &QToolButton::clicked, this, [this] {
        if (const auto address = selectedIdentity(0); !address.isEmpty()) {
            session_.copyAddress(address);
            QToolTip::showText(QCursor::pos(), tr("Address copied"), identitiesTree_, {}, 1500);
        }
    });
    connect(identityQr_, &QToolButton::clicked, this, [this] {
        if (const auto address = selectedIdentity(0); !address.isEmpty())
            showAddressQr(address, selectedIdentity(2));
    });
    connect(identityDefault_, &QToolButton::clicked, this, [this, afterChange] {
        if (const auto address = selectedIdentity(0); !address.isEmpty()) {
            session_.setDefaultIdentity(address);
            afterChange();
        }
    });
    connect(identityRename_, &QToolButton::clicked, this, [this, afterChange] {
        if (const auto address = selectedIdentity(0); !address.isEmpty()) {
            session_.renameIdentity(address);
            afterChange();
        }
    });
    connect(identityDelete_, &QToolButton::clicked, this, [this, afterChange] {
        if (const auto address = selectedIdentity(0); !address.isEmpty()) {
            session_.deleteIdentity(address);
            afterChange();
        }
    });
    identityActions_ = cardActions({identityNickname_, identityCopy_, identityQr_, identityDefault_,
                                    identityRename_, identityDelete_},
                                   appearance_.dark());
    identitiesHeadRow->addWidget(identityActions_);
    // For a computer that has only the keys of an identity: the nicknames it was given elsewhere
    // are asked of the nickbot, as the address book's check does for the contacts.
    identitiesCheck_ = named(
        actionButton(
            "checkIdentityNicknamesButton", "nickname",
            "<b>" + tr("Check nicknames").toHtmlEscaped() + "</b><br>" +
                tr("Ask the nickbot for the nicknames of all your identities").toHtmlEscaped(),
            appearance_.dark()),
        tr("Check nicknames"));
    identityJoin_ = named(
        actionButton("joinChannelButton", "channels", tr("Join a channel…"), appearance_.dark()),
        tr("Join a channel…"));
    identityNew_ = named(
        actionButton("newIdentityButton", "personAdd", tr("New identity"), appearance_.dark()),
        tr("New identity"));
    connect(identitiesCheck_, &QToolButton::clicked, this, [this] { checkIdentityNicknames(); });
    connect(identityJoin_, &QToolButton::clicked, this, [this] {
        joinChannel();
        refreshIdentities();
    });
    connect(identityNew_, &QToolButton::clicked, this, [this] { newIdentity(); });
    identityTools_ =
        cardActions({identitiesCheck_, identityJoin_, identityNew_}, appearance_.dark());
    identitiesHeadRow->addWidget(identityTools_);
    for (int i = 0; i < identitiesHeadRow->count(); ++i)
        if (auto item = identitiesHeadRow->itemAt(i); item->widget())
            identitiesHeadRow->setAlignment(item->widget(), Qt::AlignVCenter);
    identitiesOuter->addLayout(identitiesHeadRow);
    identitiesFilter_ = new QLineEdit;
    identitiesFilter_->setObjectName("identitiesFilter");
    identitiesFilter_->setPlaceholderText(tr("Filter by name, nickname or address"));
    identitiesFilter_->setClearButtonEnabled(true);
    connect(identitiesFilter_, &QLineEdit::textChanged, this, [this] { refreshIdentities(); });
    identitiesOuter->addWidget(identitiesFilter_);
    identitiesCheckNote_ = new QLabel;
    identitiesCheckNote_->setObjectName("identitiesCheckNote");
    identitiesCheckNote_->setWordWrap(true);
    identitiesCheckNote_->hide();
    identitiesOuter->addWidget(identitiesCheckNote_);
    identitiesModel_ = new QStandardItemModel(this);
    identitiesModel_->setHorizontalHeaderLabels({tr("Address"), tr("Nickname"), tr("Local name")});
    identitiesSorted_ = new QSortFilterProxyModel(this);
    identitiesSorted_->setSourceModel(identitiesModel_);
    identitiesSorted_->setSortCaseSensitivity(Qt::CaseInsensitive);
    identitiesTree_ = new QTreeView;
    identitiesTree_->setObjectName("identitiesTree");
    identitiesTree_->setModel(identitiesSorted_);
    identitiesTree_->setRootIsDecorated(false);
    identitiesTree_->setItemsExpandable(false);
    identitiesTree_->setUniformRowHeights(true);
    identitiesTree_->setAllColumnsShowFocus(true);
    identitiesTree_->setSelectionMode(QAbstractItemView::SingleSelection);
    identitiesTree_->setSelectionBehavior(QAbstractItemView::SelectRows);
    identitiesTree_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    identitiesTree_->setIconSize(QSize(24, 24));
    identitiesTree_->setTextElideMode(Qt::ElideMiddle);
    identitiesTree_->setItemDelegate(new IdentityDelegate(identitiesTree_));
    identitiesTree_->setContextMenuPolicy(Qt::CustomContextMenu);
    // The vault's own order, until a header is clicked.
    identitiesTree_->header()->setSortIndicator(-1, Qt::AscendingOrder);
    identitiesTree_->setSortingEnabled(true);
    identitiesTree_->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    identitiesTree_->header()->resizeSection(1, 180);
    identitiesTree_->header()->setStretchLastSection(true);
    connect(identitiesTree_->selectionModel(), &QItemSelectionModel::selectionChanged, this,
            [this] { updateIdentityActions(); });
    // A double-click does what its cell is about: copy an address, ask for a nickname, rename.
    connect(identitiesTree_, &QTreeView::doubleClicked, this, [this](const QModelIndex &index) {
        const auto address = index.sibling(index.row(), 0).data().toString();
        if (address.isEmpty())
            return;
        if (index.column() == 0)
            identityCopy_->click();
        else if (index.column() == 1) {
            if (!index.sibling(index.row(), 2).data(kIdentityChanRole).toBool())
                askForNickname(address);
        } else
            identityRename_->click();
    });
    connect(identitiesTree_, &QWidget::customContextMenuRequested, this,
            [this](const QPoint &at) { identityMenu(at); });
    auto copyShortcut = new QShortcut(QKeySequence::Copy, identitiesTree_);
    copyShortcut->setContext(Qt::WidgetShortcut);
    connect(copyShortcut, &QShortcut::activated, this, [this] { identityCopy_->click(); });
    identitiesEmpty_ = new QLabel;
    identitiesEmpty_->setObjectName("identitiesEmpty");
    identitiesEmpty_->setWordWrap(true);
    identitiesEmpty_->setAlignment(Qt::AlignHCenter | Qt::AlignTop);
    identitiesEmpty_->setStyleSheet("color:palette(mid);padding:24px;");
    identitiesOuter->addWidget(identitiesEmpty_, 1);
    identitiesOuter->addWidget(identitiesTree_, 1);
    updateIdentityActions();
    read->addWidget(identities_);
    // Subscriptions: a feed of the selected sender's posts instead of the list
    // and the reader.
    feed_ = new FeedView(session_);
    feed_->hide();
    read->addWidget(feed_, 1);
    // A letter to the sender of a post, blank: the way Write a letter on a contact opens one.
    connect(feed_, &FeedView::messageRequested, this,
            [this](const QString &address) { compose({{"to", address}}); });
    connect(feed_, &FeedView::openRequested, this, [this](const QVariantMap &letter) {
        (new MessageWindow(session_, letter, appearance_.dark(), this))->show();
    });
    connect(feed_, &FeedView::addContactRequested, this, [this](const QString &address) {
        if (editContact(address))
            feed_->setSource(feed_->source(), feed_->label()); // names on every card
    });
    // A post read in the feed may clear its sender's bold in the rail.
    connect(&session_, &Session::messageRead, this, [this] {
        if (folders_->currentRow() == 5)
            QTimer::singleShot(0, this, [this] { refreshChannels(); });
    });
    // The address book: a table of other people. The buttons for the selected row sit in the
    // toolbar beside Add contact.
    contacts_ = new QWidget;
    contacts_->setObjectName("contactsPane");
    auto contactsOuter = new QVBoxLayout(contacts_);
    contactsOuter->setContentsMargins(4, 4, 4, 0);
    contactsOuter->setSpacing(8);
    auto contactsHeadRow = new QHBoxLayout;
    auto contactsTitleCol = new QVBoxLayout;
    auto contactsHeading = new QLabel(tr("Contacts"));
    contactsHeading->setObjectName("contactsHeading");
    contactsHeading->setStyleSheet("font-size:20px;font-weight:600;");
    contactsTitleCol->addWidget(contactsHeading);
    auto contactsSub =
        new EllipsisLabel(tr("People you write to. Names are private to this mailbox."));
    contactsSub->setStyleSheet("color:palette(mid);font-size:12px;");
    contactsTitleCol->addWidget(contactsSub);
    contactsHeadRow->addLayout(contactsTitleCol);
    contactsHeadRow->addStretch();
    contactsHeadRow->setSpacing(8);
    // Icons, with a tip that is also the button's name for a screen reader. First what is for the
    // selected contact, in a pill; then what is for the address book, in another.
    contactWrite_ = named(
        actionButton("writeToContactButton", "compose", tr("Write a letter"), appearance_.dark()),
        tr("Write a letter"));
    contactChat_ = named(
        actionButton("chatWithContactButton", "chats", tr("Chat"), appearance_.dark()), tr("Chat"));
    contactCopy_ = named(
        actionButton("copyContactAddressButton", "copy", tr("Copy address"), appearance_.dark()),
        tr("Copy address"));
    contactRename_ = named(
        actionButton("renameContactButton", "rename", tr("Rename contact"), appearance_.dark()),
        tr("Rename contact"));
    contactDelete_ = named(
        actionButton("deleteContactButton", "delete", tr("Delete contact"), appearance_.dark()),
        tr("Delete contact"));
    connect(contactWrite_, &QToolButton::clicked, this, [this] { writeToContact(); });
    connect(contactChat_, &QToolButton::clicked, this,
            [this] { chatWithContact(selectedContact(0)); });
    connect(contactCopy_, &QToolButton::clicked, this,
            [this] { session_.copyAddress(selectedContact(0)); });
    connect(contactRename_, &QToolButton::clicked, this, [this] {
        const auto address = selectedContact(0);
        if (!address.isEmpty() && editContact(address, selectedContact(2)))
            QTimer::singleShot(0, this, [this] { refreshContacts(); });
    });
    connect(contactDelete_, &QToolButton::clicked, this, [this] {
        const auto address = selectedContact(0), name = selectedContact(2);
        if (address.isEmpty() ||
            QMessageBox::question(this, tr("Delete contact"),
                                  tr("Remove “%1” from contacts? Letters to and from "
                                     "this address are kept.")
                                      .arg(name)) != QMessageBox::Yes)
            return;
        session_.removeContact(address);
        QTimer::singleShot(0, this, [this] { refreshContacts(); });
    });
    contactActions_ =
        cardActions({contactWrite_, contactChat_, contactCopy_, contactRename_, contactDelete_},
                    appearance_.dark());
    contactsHeadRow->addWidget(contactActions_);
    contactFind_ =
        named(actionButton("findPeopleButton", "search", tr("Find people…"), appearance_.dark()),
              tr("Find people…"));
    contactsCheck_ =
        named(actionButton(
                  "checkNicknamesButton", "nickname",
                  "<b>" + tr("Check nicknames").toHtmlEscaped() + "</b><br>" +
                      tr("Ask the nickbot for the nicknames of all your contacts").toHtmlEscaped(),
                  appearance_.dark()),
              tr("Check nicknames"));
    contactAdd_ =
        named(actionButton("addContactButton", "personAdd", tr("Add contact…"), appearance_.dark()),
              tr("Add contact…"));
    connect(contactFind_, &QToolButton::clicked, this, [this] {
        FindPeopleDialog dialog(session_, this);
        dialog.exec();
        refreshContacts();
    });
    connect(contactsCheck_, &QToolButton::clicked, this, [this] { checkContactNicknames(); });
    connect(contactAdd_, &QToolButton::clicked, this, [this] {
        if (editContact({}))
            refreshContacts();
    });
    contactTools_ = cardActions({contactFind_, contactsCheck_, contactAdd_}, appearance_.dark());
    contactsHeadRow->addWidget(contactTools_);
    for (int i = 0; i < contactsHeadRow->count(); ++i)
        if (auto item = contactsHeadRow->itemAt(i); item->widget())
            contactsHeadRow->setAlignment(item->widget(), Qt::AlignVCenter);
    contactsOuter->addLayout(contactsHeadRow);
    contactsFilter_ = new QLineEdit;
    contactsFilter_->setObjectName("contactsFilter");
    contactsFilter_->setPlaceholderText(tr("Filter by name or address"));
    contactsFilter_->setClearButtonEnabled(true);
    connect(contactsFilter_, &QLineEdit::textChanged, this, [this] { refreshContacts(); });
    contactsOuter->addWidget(contactsFilter_);
    contactsCheckNote_ = new QLabel;
    contactsCheckNote_->setObjectName("contactsCheckNote");
    contactsCheckNote_->setWordWrap(true);
    contactsCheckNote_->hide();
    contactsOuter->addWidget(contactsCheckNote_);
    contactsModel_ = new QStandardItemModel(this);
    contactsModel_->setHorizontalHeaderLabels({tr("Address"), tr("Nickname"), tr("Local name")});
    contactsSorted_ = new QSortFilterProxyModel(this);
    contactsSorted_->setSourceModel(contactsModel_);
    contactsSorted_->setSortCaseSensitivity(Qt::CaseInsensitive);
    contactsTree_ = new QTreeView;
    contactsTree_->setObjectName("contactsTree");
    contactsTree_->setModel(contactsSorted_);
    contactsTree_->setRootIsDecorated(false);
    contactsTree_->setItemsExpandable(false);
    contactsTree_->setUniformRowHeights(true);
    contactsTree_->setAllColumnsShowFocus(true);
    contactsTree_->setSelectionMode(QAbstractItemView::SingleSelection);
    contactsTree_->setSelectionBehavior(QAbstractItemView::SelectRows);
    contactsTree_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    contactsTree_->setIconSize(QSize(24, 24));
    contactsTree_->setTextElideMode(Qt::ElideMiddle);
    contactsTree_->setItemDelegate(new AddressDelegate(contactsTree_));
    // The address book's own order, until a header is clicked.
    contactsTree_->header()->setSortIndicator(-1, Qt::AscendingOrder);
    contactsTree_->setSortingEnabled(true);
    contactsTree_->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    contactsTree_->header()->resizeSection(1, 180);
    contactsTree_->header()->setStretchLastSection(true);
    connect(contactsTree_->selectionModel(), &QItemSelectionModel::selectionChanged, this,
            [this] { updateContactActions(); });
    connect(contactsTree_, &QTreeView::doubleClicked, this, [this] { writeToContact(); });
    contactsEmpty_ = new QLabel;
    contactsEmpty_->setObjectName("contactsEmpty");
    contactsEmpty_->setWordWrap(true);
    contactsEmpty_->setAlignment(Qt::AlignHCenter | Qt::AlignTop);
    contactsEmpty_->setStyleSheet("color:palette(mid);padding:24px;");
    contactsOuter->addWidget(contactsEmpty_, 1);
    contactsOuter->addWidget(contactsTree_, 1);
    updateContactActions();
    read->addWidget(contacts_);
    split->addWidget(reader_, 1);
    status_ = new QLabel;
    status_->setObjectName("statusBar");
    status_->setContentsMargins(24, 12, 24, 12);
    outer->addWidget(status_);
    // The vault's items, the mailbox's, then the copy and the app's own. What has nothing to work
    // on is grey, and each Open recent is a list of the session's (updateFileMenu).
    auto file = menuBar()->addMenu(tr("File"));
    file->addAction(tr("New vault…"), this, &DesktopWindow::newVault)
        ->setObjectName("createVaultAction");
    file->addAction(tr("Open vault…"), &session_, &Session::beginVaultOpen)
        ->setObjectName("openVaultAction");
    recentVaultsMenu_ = file->addMenu(tr("Open recent vault"));
    recentVaultsMenu_->setObjectName("recentVaultsMenu");
    closeVaultAction_ =
        file->addAction(tr("Close vault"), QKeySequence("Ctrl+L"), &session_, &Session::lock);
    closeVaultAction_->setObjectName("closeVaultAction");
    file->addSeparator();
    newMailboxAction_ = file->addAction(tr("New mailbox…"), &session_, &Session::createMailbox);
    newMailboxAction_->setObjectName("createMailboxAction");
    openMailboxAction_ = file->addAction(tr("Open mailbox…"), &session_, &Session::openMailbox);
    openMailboxAction_->setObjectName("openMailboxAction");
    recentMailboxesMenu_ = file->addMenu(tr("Open recent mailbox"));
    recentMailboxesMenu_->setObjectName("recentMailboxesMenu");
    closeMailboxAction_ = file->addAction(tr("Close mailbox"), &session_, &Session::closeMailbox);
    closeMailboxAction_->setObjectName("closeMailboxAction");
    file->addSeparator();
    importPyBitmessageAction_ =
        file->addAction(tr("Import PyBitmessage data…"), this, &DesktopWindow::importPyBitmessage);
    importPyBitmessageAction_->setObjectName("importPyBitmessageAction");
    backupAction_ = file->addAction(tr("Back up mailbox and vault…"), &session_, &Session::backup);
    backupAction_->setObjectName("backupAction");
    auto settingsAction = file->addAction(tr("Settings…"), QKeySequence(Qt::CTRL | Qt::Key_Comma),
                                          this, &DesktopWindow::openSettings);
    settingsAction->setObjectName("settingsAction");
    settingsAction->setMenuRole(QAction::PreferencesRole); // the app menu on macOS
#ifndef Q_OS_MACOS
    // The window's close hides it into the notification area, so Quit is in its menu too. (On macOS
    // the application menu has it.)
    file->addAction(tr("Quit"), QKeySequence::Quit, this, &DesktopWindow::quitApp)
        ->setObjectName("quitAction");
#endif
    updateFileMenu();
    auto network = menuBar()->addMenu(tr("Network"));
    networkEnabledAction_ = network->addAction(tr("Network enabled"));
    networkEnabledAction_->setCheckable(true);
    networkEnabledAction_->setChecked(session_.networkEnabled());
    connect(networkEnabledAction_, &QAction::toggled, &session_, &Session::setNetworkEnabled);
    network->addAction(tr("Restart node"), &session_, &Session::restartNode);
    auto identity = menuBar()->addMenu(tr("Identity"));
    createIdentityAction_ =
        identity->addAction(tr("Create identity…"), this, &DesktopWindow::newIdentity);
    createIdentityAction_->setObjectName("createIdentityAction");
    identity->addAction(tr("Join or create chan…"), this, &DesktopWindow::joinChannel);
    identity->addAction(tr("Import keys.dat…"), &session_, &Session::importIdentities);
    identity->addAction(tr("Subscribe to broadcasts…"), this, &DesktopWindow::subscribe);
    identity->addAction(tr("Manage subscriptions…"), this, [this] {
        // Each by the name the Subscriptions page gives it, not by the one it was made under.
        QHash<QString, QString> shownAs;
        for (const auto &source : session_.broadcastSources())
            shownAs[source.toMap()["address"].toString()] = source.toMap()["label"].toString();
        QStringList labels, addresses;
        for (auto v : session_.subscriptions()) {
            const auto address = v.toMap()["address"].toString();
            // The page shows the address itself for one that has no name.
            const auto name = shownAs.value(address);
            labels << (name.isEmpty() || name == address ? QString() : name + " · ") + address;
            addresses << address;
        }
        bool ok;
        QInputDialog dialog(this);
        dialog.setWindowTitle(tr("Unsubscribe"));
        dialog.setLabelText(tr("Subscription"));
        dialog.setComboBoxItems(labels);
        dialog.setComboBoxEditable(false);
        dialog.setFont(addressFont());
        ok = dialog.exec() == QDialog::Accepted;
        auto value = dialog.textValue();
        if (ok && labels.contains(value))
            session_.unsubscribe(addresses[labels.indexOf(value)]);
    });
    connect(&appearance_, &Appearance::changed, this, &DesktopWindow::updateTheme);
    connect(&session_, &Session::changed, this, &DesktopWindow::updateState);
    connect(&session_, &Session::messagesChanged, this, &DesktopWindow::refreshChannels);
    connect(
        &session_, &Session::messagesChanged, this,
        [this] {
            pane_->refreshTimeline();
        },
        Qt::QueuedConnection);
    // Let the controller leave its guarded operation before the inline password
    // field submits a password through that same controller.
    connect(&session_, &Session::vaultPasswordRequired, this, &DesktopWindow::showVaultPasswordFor,
            Qt::QueuedConnection);
    connect(&session_, &Session::vaultPasswordAccepted, this,
            [this] { vaultPasswordField_->clear(); });
    connect(&session_, &Session::aboutToCloseMailbox, this, [this] {
        pane_->clear(tr("No letter selected"));
    });
    connect(letters_->selectionModel(), &QItemSelectionModel::currentChanged, this,
            [this](QModelIndex i) {
                if (i.isValid())
                    selectMessage(i.data(Qt::UserRole + 1).toString());
                else {
                    pane_->clear(tr("No letter selected"));
                }
            });
    connect(letters_, &QListView::doubleClicked, this, [this](QModelIndex i) {
        if (!i.isValid())
            return;
        auto message = session_.message(i.data(Qt::UserRole + 1).toString());
        if (message["folder"] == "Drafts")
            compose(message);
        else
            (new MessageWindow(session_, message, appearance_.dark(), this))->show();
    });
    connect(session_.messageModel(), &QAbstractItemModel::modelReset, this, [this] {
        const auto hash = pane_->hash();
        const int row = session_.messageModel()->rowForHash(hash);
        if (row >= 0) {
            // New mail arriving reloads the whole model; re-anchor on the same
            // message instead of dropping the reader pane out from under
            // whoever is mid-read.
            const auto idx = session_.messageModel()->index(row);
            letters_->setCurrentIndex(idx);
            letters_->scrollTo(idx);
            return;
        }
        pane_->clear(tr("No letter selected"));
    });
    connect(folders_, &QListWidget::currentTextChanged, this, [this](QString folder) {
        if (auto icon = findChild<QToolButton *>("folderIcon_" + folder))
            icon->setChecked(true);
        // Folder names are keys; the heading shows the translated name.
        heading_->setText(folderTitle(folder).toUpper());
        if (folder == "Channels" || folder == "Broadcasts" || folder == "Chats")
            refreshChannels();
        session_.messageModel()->setFolder(folder);
        pane_->clear(folder == "Identities" ? tr("Identities & chans")
                      : folder == "Contacts"   ? "Contacts"
                                               : tr("No letter selected"));
        if (folder == "Identities")
            refreshIdentities();
        if (folder == "Contacts")
            refreshContacts();
        if (folder == "Settings" && !settings_) {
            // Made when first opened: its Sending page looks for a GPU, which
            // takes a second.
            settings_ = new SettingsPane(session_, appearance_, listDensity_, sounds_);
            connect(settings_, &SettingsPane::densityChosen, this, &DesktopWindow::setListDensity);
            static_cast<QVBoxLayout *>(reader_->layout())->addWidget(settings_, 1);
        }
        if (folder != "Settings")
            lastFolder_ = folders_->currentRow();
        updateState();
    });
    // The app lives in the notification area once its window is closed.
    tray_ = new TrayIcon({tr("Show ynotbit"), tr("Hide ynotbit"), tr("New letter"), tr("New chat"),
                          tr("Settings…"), tr("Quit")},
                         this);
    connect(tray_, &TrayIcon::showRequested, this, &DesktopWindow::bringToFront);
    connect(tray_, &TrayIcon::showHideRequested, this, [this] {
        if (isVisible() && !isMinimized())
            hide();
        else
            bringToFront();
    });
    // A letter is a window of its own, and needs no inbox behind it; a chat is chosen and shown
    // here, so the window comes first.
    connect(tray_, &TrayIcon::newLetterRequested, this, [this] { compose(); });
    connect(tray_, &TrayIcon::newChatRequested, this, [this] {
        bringToFront();
        newChat();
    });
    connect(tray_, &TrayIcon::settingsRequested, this, [this] {
        bringToFront();
        openSettings();
    });
    connect(tray_, &TrayIcon::quitRequested, this, &DesktopWindow::quitApp);
    folders_->setCurrentRow(0);
    updateTheme();
    updateState();
}
void DesktopWindow::updateTheme() {
    bool dark = appearance_.dark();
    chats_->setDark(dark);
    if (feed_)
        feed_->setDark(dark);
    // The error line under the header: an amber ground, so a refused action is not missed.
    error_->setStyleSheet(dark ? "background:#5a3d00;color:#ffd98a;font-weight:600;"
                                 "border-bottom:1px solid #8a5f00;"
                               : "background:#ffe8b3;color:#5c3b00;font-weight:600;"
                                 "border-bottom:1px solid #e0b24a;");
    setStyleSheet(
        QString(
            "QWidget{font-size:13px;} QMainWindow,QDialog{background:%1;} "
            "QWidget#sidebar{background:%2;} QWidget#header{background:%3;} "
            "QWidget#statusBar{background:%3;font-size:11px;} "
            "QPushButton,QLineEdit,QComboBox{padding:9px;border:1px solid %4;border-radius:6px;} "
            // A setting that another one has taken over (the proxy, while Tor is detected).
            "QWidget#settingsPane QLineEdit:disabled{background:%2;color:palette(placeholder-text);} "
            "QPushButton:hover{background:%2;} QListView,QTextEdit{border:0;} "
            "QListWidget::item{padding:10px;} QListWidget::item:selected{background:%5;color:%6;} "
            // A transparent ground on every item: only a drawn item (the selected one) gets its
            // padding, and the rows would shift when selected.
            "QTreeView#contactsTree,QTreeView#findPeopleResults{border:0;} "
            "QTreeView#contactsTree::item,QTreeView#findPeopleResults::item{padding:5px 6px;"
            "background:transparent;} "
            "QTreeView#contactsTree::item:selected,QTreeView#findPeopleResults::item:selected{"
            "background:%5;color:%6;} "
            "QToolBar{border:0;spacing:3px;} "
            // No bold on :default either: default buttons are bold by their own
            // font (makeDefault), and any dialog button is :default while focused.
            "QPushButton:default{background:%6;color:%1;border-color:%6;} "
            "QPushButton:default:hover{background:%6;border-color:%4;} "
            "QPushButton#contactsPickerButton::menu-indicator{image:none;width:0;} "
            "QWidget#updateBanner{background:%5;} QLabel#updateLabel{color:%6;font-weight:600;} "
            // No bold on :checked -- it would widen the label past its size hint.
            "QWidget#modeSwitch{border:1px solid %4;border-radius:7px;background:transparent;} "
            "QWidget#modeSwitch QPushButton{border:0;border-radius:0;background:transparent;"
            "padding:7px 14px;} "
            "QWidget#modeSwitch QPushButton:hover{background:%3;} "
            "QWidget#modeSwitch QPushButton:checked{background:%5;color:%6;} "
            "QWidget#modeSwitch QPushButton#modePrivateButton{border-top-left-radius:6px;"
            "border-bottom-left-radius:6px;border-right:1px solid %4;} "
            "QWidget#modeSwitch QPushButton#modePublicButton{border-top-right-radius:6px;"
            "border-bottom-right-radius:6px;} "
            "QPushButton#writeButton{background:transparent;border:1px solid %4;"
            "border-radius:8px;padding:0;} "
            "QPushButton#writeButton:hover{background:%3;} "
            "QWidget#sidebar QToolButton{border:1px solid %4;border-radius:8px;"
            "background:transparent;padding:0;} "
            "QWidget#sidebar QToolButton:hover{background:%3;} "
            "QWidget#sidebar QToolButton:checked{background:%5;} "
            "QWidget#densitySwitch{border:1px solid %4;border-radius:7px;background:transparent;} "
            "QWidget#densitySwitch QToolButton{border:0;border-radius:0;"
            "background:transparent;padding:0;} "
            "QWidget#densitySwitch QToolButton:hover{background:%3;} "
            "QWidget#densitySwitch QToolButton:checked{background:%5;} "
            "QWidget#densitySwitch QToolButton#density_comfortable{"
            "border-top-left-radius:6px;border-bottom-left-radius:6px;"
            "border-right:1px solid %4;} "
            "QWidget#densitySwitch QToolButton#density_cozy{border-right:1px solid %4;} "
            "QWidget#densitySwitch QToolButton#density_compact{"
            "border-top-right-radius:6px;border-bottom-right-radius:6px;} "
            "QWidget#filterSwitch{border:1px solid %4;border-radius:7px;background:transparent;} "
            "QWidget#filterSwitch QToolButton{border:0;border-radius:0;"
            "background:transparent;padding:0;} "
            "QWidget#filterSwitch QToolButton:hover{background:%3;} "
            "QWidget#filterSwitch QToolButton:checked{background:%5;} "
            "QWidget#filterSwitch QToolButton#filter_unread{"
            "border-top-left-radius:6px;border-bottom-left-radius:6px;"
            "border-right:1px solid %4;} "
            "QWidget#filterSwitch QToolButton#filter_anonymous{"
            "border-top-right-radius:6px;border-bottom-right-radius:6px;} "
            "QToolBar#actionsToolbar{"
            "border:1px solid %4;border-radius:8px;background:transparent;"
            "spacing:0;padding:1px;} "
            "QToolBar#actionsToolbar QToolButton{"
            "border:0;border-radius:0;background:transparent;padding:2px;} "
            "QToolBar#actionsToolbar QToolButton:hover{background:%3;} "
            // The buttons beside an address, wherever they are: a pill of one.
            "QToolButton[addressAction=\"true\"]{border:1px solid %4;border-radius:6px;"
            "background:transparent;padding:0;} "
            "QToolButton[addressAction=\"true\"]:hover{background:%3;} "
            "QWidget[viewSwitch=\"true\"]{border:1px solid "
            "%4;border-radius:7px;background:transparent;} "
            "QWidget[viewSwitch=\"true\"] QToolButton{border:0;border-radius:0;"
            "background:transparent;padding:0;} "
            "QWidget[viewSwitch=\"true\"] QToolButton:hover{background:%3;} "
            "QWidget[viewSwitch=\"true\"] QToolButton:checked{background:%5;} "
            "QWidget[viewSwitch=\"true\"] QToolButton#view_plain{"
            "border-top-left-radius:6px;border-bottom-left-radius:6px;"
            "border-right:1px solid %4;} "
            "QWidget[viewSwitch=\"true\"] QToolButton#view_text{border-right:1px solid %4;} "
            "QWidget[viewSwitch=\"true\"] QToolButton#view_markdown{border-right:1px solid %4;} "
            "QWidget[viewSwitch=\"true\"] QToolButton#view_hex{"
            "border-top-right-radius:6px;border-bottom-right-radius:6px;}")
            .arg(dark ? "#141b23" : "#f5f7fa", dark ? "#17212b" : "#f1f5f7",
                 dark ? "#1b2530" : "#ffffff", dark ? "#354553" : "#dbe3e8",
                 dark ? "#234b46" : "#dcebe8", dark ? "#73d8c7" : "#126d65"));
    letters_->viewport()->update();
    pane_->setDark(dark);
    for (auto window : findChildren<QDialog *>("messageWindow"))
        static_cast<MessageWindow *>(window)->setDark(dark);
    const auto color = iconColor(dark);
    findChild<QPushButton *>("writeButton")->setIcon(materialIcon("compose", color));
    for (const auto &[id, icon] : {std::pair{"density_comfortable", "densityComfortable"},
                                   {"density_cozy", "densityCozy"},
                                   {"density_compact", "densityCompact"},
                                   {"filter_unread", "filterUnread"},
                                   {"filter_anonymous", "filterAnonymous"}})
        findChild<QToolButton *>(id)->setIcon(materialIcon(icon, color));
    for (const auto &[label, iconName] : kFolderIcons)
        findChild<QToolButton *>("folderIcon_" + label)->setIcon(materialIcon(iconName, color));
    updateRailBadges(true);
    // The Feed's icon on the Subscriptions rail is drawn in the theme's colour (the senders'
    // identicons are not), and the system's theme can turn with the page shown.
    if (folders_->currentRow() == 5 && session_.mailboxOpen())
        refreshChannels();
    // The contacts toolbar is made once: its icons and its pill follow the theme.
    contactWrite_->setIcon(materialIcon("compose", color));
    contactChat_->setIcon(materialIcon("chats", color));
    contactCopy_->setIcon(materialIcon("copy", color));
    contactRename_->setIcon(materialIcon("rename", color));
    contactDelete_->setIcon(materialIcon("delete", color));
    contactFind_->setIcon(materialIcon("search", color));
    contactsCheck_->setIcon(materialIcon("nickname", color));
    contactAdd_->setIcon(materialIcon("personAdd", color));
    styleActionGroup(contactActions_, dark);
    styleActionGroup(contactTools_, dark);
    // So is the identities toolbar, and the table's muted and nickbot colours.
    identityNickname_->setIcon(materialIcon("nickname", color));
    identityCopy_->setIcon(materialIcon("copy", color));
    identityQr_->setIcon(materialIcon("qr", color));
    identityDefault_->setIcon(materialIcon("star", color));
    identityRename_->setIcon(materialIcon("rename", color));
    identityDelete_->setIcon(materialIcon("delete", color));
    identitiesCheck_->setIcon(materialIcon("nickname", color));
    identityJoin_->setIcon(materialIcon("channels", color));
    identityNew_->setIcon(materialIcon("personAdd", color));
    styleActionGroup(identityActions_, dark);
    styleActionGroup(identityTools_, dark);
    if (identities_->isVisible())
        refreshIdentities(true);
}
void DesktopWindow::updateState() {
    updateFileMenu(); // first: a mailbox that opens must not leave its items grey until the next
                      // tick
    // A mailbox that has not dealt with PyBitmessage's data is offered the import as it opens. Not
    // from here: this runs inside the session's signal, and the box is a window of its own.
    if (session_.mailboxOpen())
        if (const auto folder = session_.takePyBitmessageOffer(); !folder.isEmpty())
            QTimer::singleShot(0, this, [this, folder] { offerPyBitmessageImport(folder); });
    // A mailbox opens on Subscriptions with the Feed selected. (The session's welcome source, the
    // digest, is only the sign that this is an opening.)
    if (session_.mailboxOpen())
        if (const auto welcome = session_.takeWelcomeSource(); !welcome.isEmpty()) {
            activeBroadcastAddress_ = FeedView::kAll;
            if (folders_->currentRow() != 5) {
                folders_->setCurrentRow(5); // runs updateState again
                return;
            }
            // Already on the page, as when a mailbox is closed and opened there: the rest of this
            // run shows the page again.
            refreshChannels();
        }
    setWindowTitle(session_.document() + " — ynotbit");
    updateTray();
    AppBadge::set(session_.unreadTotal()); // on the Dock, taskbar or launcher icon
    error_->setText(session_.error());
    error_->setVisible(!session_.error().isEmpty());
    const auto update = session_.availableUpdate();
    updateLabel_->setText(tr("ynotbit %1 is available (you have %2).")
                              .arg(update, QCoreApplication::applicationVersion()));
    updateBanner_->setVisible(!update.isEmpty());
    {
        QSignalBlocker block(networkEnabledAction_); // toggling it restarts the node
        networkEnabledAction_->setChecked(session_.networkEnabled());
    }
    findChild<QPushButton *>("lockButton")->setVisible(session_.unlocked());
    findChild<QPushButton *>("closeMailboxButton")->setVisible(session_.mailboxOpen());
    const bool channelPage = folders_->currentRow() == 4;
    const bool broadcastPage = folders_->currentRow() == 5;
    const bool mailboxState = session_.mailboxOpen();
    const bool chatsPage = mailboxState && folders_->currentItem() &&
                           folders_->currentRow() == 11;
    if (!mailboxState) {
        activeChatKey_.clear();
        startedChats_.clear();
        chats_->setConversation({}, {}, {}, {}, false);
        chats_->setMessages({});
    }
    chats_->setVisible(chatsPage);
    auto write = findChild<QPushButton *>("writeButton");
    write->setToolTip(chatsPage       ? tr("New chat")
                      : channelPage   ? tr("Write to channel")
                      : broadcastPage ? tr("Write a broadcast")
                                      : tr("Write a letter"));
    write->setEnabled(mailboxState && (!channelPage || !activeChannelAddress_.isEmpty()));
    channelRail_->setVisible(mailboxState && (channelPage || broadcastPage || chatsPage));
    heading_->setVisible(!channelPage && !broadcastPage);
    channelRail_->setEnabled(session_.unlocked());
    createIdentityAction_->setEnabled(session_.unlocked());
    updateListCount();
    const auto identities = session_.unlocked() ? session_.identities() : QVariantList();
    if (identities != channelIdentities_) {
        channelIdentities_ = identities;
        refreshChannels();
    }
    // The page follows the vault, and the nicknames that come in as the session ticks. Later, not
    // now: the change may be a button's own, mid-click.
    if (folders_->currentRow() == 8 && mailboxState)
        QTimer::singleShot(0, this, [this] {
            if (folders_->currentRow() == 8)
                refreshIdentities();
        });
    // After refreshChannels(), which may have picked a different active chan.
    // Whole sentences, so languages can inflect "folder"/"channel" as they need.
    QString placeholder = tr("Search this folder");
    if (channelPage) {
        placeholder = tr("Search this channel");
        for (auto v : session_.channels())
            if (v.toMap()["address"].toString() == activeChannelAddress_)
                placeholder = tr("Search %1").arg(v.toMap()["label"].toString());
    }
    // Subscriptions or update notices changed: the Broadcasts rail follows.
    if (const auto sources = session_.broadcastSources(); sources != shownBroadcastSources_) {
        shownBroadcastSources_ = sources;
        if (broadcastPage)
            QTimer::singleShot(0, this, [this] { refreshChannels(); });
    }
    if (broadcastPage) {
        placeholder = tr("Search these broadcasts");
        for (auto v : shownBroadcastSources_)
            if (v.toMap()["address"].toString() == activeBroadcastAddress_)
                placeholder = tr("Search %1").arg(v.toMap()["label"].toString());
    }
    search_->setPlaceholderText(placeholder);
    // A contact or subscription added, renamed or removed anywhere redraws every
    // view of names.
    if (const auto subscriptions = session_.subscriptions(); subscriptions != shownSubscriptions_) {
        shownSubscriptions_ = subscriptions;
        pane_->updateCorrespondents();
    }
    updateContactsCheck();
    updateIdentitiesCheck();
    if (const auto contacts = session_.contacts(); contacts != shownContacts_) {
        shownContacts_ = contacts;
        pane_->updateCorrespondents();
        if (folders_->currentRow() == 9)
            refreshContacts();
        if (folders_->currentRow() == 11)
            refreshChannels();
    }
    // A chat arrived, or one sent moved on (queued, sent, delivered): the rail and
    // the open conversation follow, with no click. What comes while a conversation is
    // looked at (open, in the window in use) is read as it comes.
    if (chatsPage) {
        const auto local = Session::chatLocal(activeChatKey_);
        const auto peer = Session::chatPeer(activeChatKey_);
        if (isActiveWindow() && !peer.isEmpty())
            session_.markChatRead(local, peer);
        const auto thread = chatThread(nullptr);
        if (QVariantList{session_.chatConversations(), thread} != shownChats_)
            refreshChannels();
        updateChatOffers(); // nickbots turned on or off, a nickname set elsewhere
    }
    updateRailBadges();
    // Identities, Contacts and Settings are whole-pane pages: no letter list, no
    // reader. Settings needs no mailbox.
    const bool settingsPage = folders_->currentRow() == 10;
    const bool contactsPage = folders_->currentRow() == 9 && mailboxState;
    const bool identityPage = (folders_->currentRow() == 8 && mailboxState) || contactsPage;
    // The rail stays without a mailbox, for Settings; the folders need one.
    for (const auto &[label, iconName] : kFolderIcons)
        if (label != "Settings")
            findChild<QToolButton *>("folderIcon_" + label)->setEnabled(mailboxState);
    // Outbox only while letters wait in it, or while it is the page shown:
    // emptied under the reader, it goes once they leave.
    findChild<QToolButton *>("folderIcon_Outbox")
        ->setVisible(mailboxState &&
                     (folders_->currentRow() == 2 || session_.messageCount("Outbox", {}) > 0));
    // Subscriptions is a feed: no letter list, no reader.
    const bool feedPage = folders_->currentRow() == 5 && mailboxState;
    listColumn_->setVisible(mailboxState && !identityPage && !feedPage && !settingsPage && !chatsPage);
    feed_->setVisible(feedPage);
    welcomeStack_->setVisible(!mailboxState && !settingsPage);
    if (!mailboxState) {
        if (session_.unlocked()) {
            welcomeStack_->setCurrentWidget(noMailboxPage_);
            refreshRecentMailboxes();
        } else {
            const bool justFoundTarget =
                targetVaultPath_.isEmpty() && !session_.vaultPath().isEmpty();
            if (justFoundTarget)
                targetVaultPath_ = session_.vaultPath();
            welcomeStack_->setCurrentWidget(lockedPage_);
            updateLockedScreen();
            if (justFoundTarget)
                // A remembered vault is found on startup without going through
                // showVaultPasswordFor() -- focus the password field here too, once
                // it's actually the visible page, so typing can start immediately.
                vaultPasswordField_->setFocus();
        }
    }
    pane_->setVisible(mailboxState && !identityPage && !feedPage && !settingsPage && !chatsPage);
    identities_->setVisible(identityPage && !contactsPage);
    contacts_->setVisible(contactsPage);
    if (settings_)
        settings_->setVisible(settingsPage);
    // "Tor" first, in whatever state the window is: the node goes through it.
    status_->setText(
        (session_.torInUse() ? QStringLiteral("Tor · ") : QString()) +
        (!session_.unlocked()
             ? tr("Vault locked") +
                   (targetVaultPath_.isEmpty()
                        ? QString()
                        : " · " + QFileInfo(targetVaultPath_).fileName()) +
                   " · " + tr("keys not loaded")
         : !mailboxState
             ? tr("Vault unlocked · no mailbox loaded")
             : session_.status() + " · " +
                   tr("cached objects: %1 · %2 MB")
                       .arg(session_.objectCount())
                       .arg(session_.cacheBytes() / 1048576.0, 0, 'f', 1) +
                   "\n" + session_.activity()));
}
void DesktopWindow::updateChatOffers() {
    const auto peer = Session::chatPeer(activeChatKey_);
    if (peer.isEmpty() || !session_.mailboxOpen()) {
        chats_->setPeerOffers(false, false);
        return;
    }
    auto &nicks = session_.nicks();
    const bool contact = session_.isContact(peer);
    // The nickname a nickbot gives is kept with a contact: for anyone else the answer is dropped.
    const bool ask =
        contact && nicks.nicknameOf(peer).text.isEmpty() && nicks.registrationProblem().isEmpty();
    chats_->setPeerOffers(!contact && session_.contactProblem(peer).isEmpty(), ask,
                          ask && nicks.asking(peer));
}
// A chat shows a window of its newest messages: kChatWindow, and a page more for each time the
// reader has scrolled up to the top of what is shown. Another chat starts afresh.
QVariantList DesktopWindow::chatThread(bool *older) {
    if (chatWindowKey_ != activeChatKey_) {
        chatWindowKey_ = activeChatKey_;
        chatWindow_ = kChatWindow;
    }
    return session_.chatMessages(Session::chatLocal(activeChatKey_),
                                 Session::chatPeer(activeChatKey_), chatWindow_, older);
}
void DesktopWindow::refreshChannels() {
    // One shared rail for channels, subscriptions, and chats.
    const bool broadcasts = folders_->currentRow() == 5;
    updateRailTexts();
    const bool chats = folders_->currentRow() == 11;
    const bool collapsed = railCollapsed(); // as this page has it; the others keep theirs
    // Chats: each chat of the vault's identities, the newest first, those started here
    // and not yet written in before them. A chat is between one identity and a peer, so
    // one peer can be in the list twice.
    QVariantList conversations; // those of the mailbox
    const auto chatEntries = [&] {
        conversations = session_.chatConversations();
        QSet<QString> listed, mine;
        for (const auto &conversation : conversations)
            listed.insert(conversation.toMap().value("key").toString());
        for (const auto &identity : session_.identities())
            if (!identity.toMap().value("chan").toBool())
                mine.insert(identity.toMap().value("address").toString());
        const auto labels = session_.names();
        QVariantList result;
        for (const auto &key : startedChats_) {
            const auto local = Session::chatLocal(key), peer = Session::chatPeer(key);
            if (listed.contains(key) || !mine.contains(local))
                continue;
            result << QVariantMap{{"key", key},
                                  {"address", peer},
                                  {"label", labels.value(peer, peer)},
                                  {"local", local},
                                  {"localLabel", labels.value(local, local)}};
        }
        return result + conversations;
    };
    // Which identity a chat is under is shown when there are several.
    int ownIdentities = 0;
    if (chats)
        for (const auto &identity : session_.identities())
            if (!identity.toMap().value("chan").toBool())
                ++ownIdentities;
    const bool severalIdentities = ownIdentities > 1;
    const QString idKey = chats ? "key" : "address"; // what tells one entry from another
    auto entries = chats        ? chatEntries()
                   : broadcasts ? session_.broadcastSources()
                                : session_.channels();
    // Subscriptions starts with the Feed, every sender's posts in one stream, and Starred, the
    // posts kept with a star. Neither is a source (the session's list is what the rail's change
    // check compares), and neither has an address: their keys start with *.
    if (broadcasts) {
        entries.prepend(QVariantMap{{"address", FeedView::kStarred},
                                    {"label", tr("Starred")},
                                    {"subscribed", false},
                                    {"updates", false}});
        entries.prepend(QVariantMap{{"address", FeedView::kAll},
                                    {"label", tr("Feed")},
                                    {"subscribed", false},
                                    {"updates", false}});
    }
    auto &active = chats        ? activeChatKey_
                   : broadcasts ? activeBroadcastAddress_
                                : activeChannelAddress_;
    bool stillJoined = false;
    for (auto v : entries)
        stillJoined = stillJoined || v.toMap()[idKey].toString() == active;
    if (!stillJoined)
        active = entries.isEmpty() ? QString() : entries.first().toMap()[idKey].toString();
    // What has come in the open chat is read when it is looked at: this window the one in
    // use.
    if (chats && isActiveWindow() && !active.isEmpty() &&
        session_.markChatRead(Session::chatLocal(active), Session::chatPeer(active)) > 0)
        entries = chatEntries();
    QHash<QString, QVariantMap> chatInfo; // what each chat row shows
    if (chats)
        for (const auto &entry : entries)
            chatInfo[entry.toMap()["key"].toString()] = entry.toMap();
    // What a chip shows of its chan's state: whether it is the selected one, and
    // unread mail. A chat row shows its newest message instead.
    const auto dress = [&](QPushButton *chip, const QString &chipKey) {
        chip->setChecked(chipKey == active);
        if (auto row = qobject_cast<ChatRow *>(chip)) {
            const auto info = chatInfo.value(chipKey);
            row->setCollapsed(collapsed);
            row->setVia(severalIdentities ? info.value("local").toString() : QString(),
                        info.value("localLabel").toString());
            row->setSummary(info.value("body").toString(), info.value("received").toLongLong(),
                            info.value("outgoing").toBool()
                                ? chatTickFor(info.value("state").toString())
                                : ChatTick::None,
                            info.value("unread").toInt());
            return;
        }
        const auto &chipAddress = chipKey; // not a chat: its key is its address
        const bool feed = broadcasts && chipAddress == FeedView::kAll;
        const bool kept = broadcasts && chipAddress == FeedView::kStarred;
        // (Starred has no unread of its own: no post is from it, and its posts are read where
        // they are shown.)
        const bool unread = !chats && (feed         ? session_.unreadCounts().broadcasts > 0
                                       : broadcasts ? session_.broadcastUnread(chipAddress)
                                                    : session_.channelUnread(chipAddress));
        // What the chip draws: the sender's identicon, or the icon of the Feed or of Starred.
        const auto picture = [&] {
            return feed || kept
                       ? materialIcon(feed ? "feed" : "star", iconColor(appearance_.dark()))
                             .pixmap(18, 18)
                       : identiconPixmap(chipAddress, 18);
        };
        if (collapsed) {
            // No name to embolden when collapsed: unread mail is a dot on the
            // identicon's corner instead.
            QPixmap badge(24, 24);
            badge.fill(Qt::transparent);
            QPainter p(&badge);
            p.drawPixmap(3, 3, picture());
            if (unread) {
                p.setRenderHint(QPainter::Antialiasing);
                // On the selected chip the background is the highlight colour
                // itself, so the dot takes the text colour drawn on it.
                const bool selected = chipAddress == active;
                p.setPen(
                    QPen(palette().color(selected ? QPalette::Highlight : QPalette::Window), 1.5));
                p.setBrush(
                    palette().color(selected ? QPalette::HighlightedText : QPalette::Highlight));
                p.drawEllipse(QRectF(16.5, 0.75, 7, 7));
            }
            p.end();
            chip->setIcon(QIcon(badge));
            chip->setIconSize(QSize(24, 24));
        } else {
            chip->setIcon(QIcon(picture()));
            chip->setIconSize(QSize(18, 18));
        }
        auto f = chip->font();
        f.setBold(unread);
        chip->setFont(f);
    };
    // The same chans as shown: only the selection and unread mail can have
    // changed, so the chips stay. Made anew, the rail painted empty for a
    // moment before they showed, a blink at every switch.
    QString shown =
        QString("%1 %2 %3 %4").arg(broadcasts).arg(chats).arg(collapsed).arg(appearance_.dark());
    // A new message moves its conversation up the chat list: the rows are moved, not
    // made again, so the list is not told by its order.
    auto listed = entries;
    if (chats)
        std::sort(listed.begin(), listed.end(), [](const QVariant &a, const QVariant &b) {
            return a.toMap()["key"].toString() < b.toMap()["key"].toString();
        });
    for (auto v : listed) {
        const auto item = v.toMap();
        shown += '\n' + item[idKey].toString() + '\t' + item["label"].toString() + '\t' +
                 QString::number(item["subscribed"].toBool()) +
                 QString::number(item["updates"].toBool());
    }
    if (shown == railShown_) {
        for (int i = 0; i < channelChipLayout_->count(); ++i)
            if (auto chip = qobject_cast<QPushButton *>(channelChipLayout_->itemAt(i)->widget()))
                dress(chip, chip->property("key").toString());
        if (chats)
            for (int place = 0; place < entries.size(); ++place)
                for (int i = 0; i < channelChipLayout_->count(); ++i) {
                    auto chip = channelChipLayout_->itemAt(i)->widget();
                    if (chip && chip->property("key").toString() ==
                                    entries[place].toMap()["key"].toString()) {
                        if (i != place) {
                            channelChipLayout_->removeWidget(chip);
                            channelChipLayout_->insertWidget(place, chip);
                        }
                        break;
                    }
                }
    } else {
        railShown_ = shown;
        while (auto item = channelChipLayout_->takeAt(0)) {
            delete item->widget();
            delete item;
        }
        for (auto v : entries) {
            auto item = v.toMap();
            auto chipAddress = item["address"].toString();
            auto chipKey = item[idKey].toString(); // a chat's is its identity and its peer
            auto label = item["label"].toString();
            // Collapsed, the rail is a column of identicons; the name moves to
            // the tooltip.
            QPushButton *chip = chats ? new ChatRow(chipAddress, label)
                                      : new QPushButton(collapsed ? QString() : label);
            chip->setObjectName("channelChip");
            chip->setCheckable(true);
            // One selected at a time, and a click on it keeps it selected.
            chip->setAutoExclusive(true);
            chip->setProperty("address", chipAddress);
            chip->setProperty("key", chipKey);
            chip->setStyleSheet(
                QString("QPushButton{text-align:%1;padding:%2;border:0;"
                        "border-radius:6px;} QPushButton:checked{"
                        "background:palette(highlight);"
                        "color:palette(highlighted-text);}")
                    .arg(collapsed ? "center" : "left", collapsed ? "5px 4px" : "8px 10px"));
            chip->setCursor(Qt::PointingHandCursor);
            const bool collection = broadcasts && FeedView::isCollection(chipAddress);
            if (collection) // not an address: only its name
                chip->setToolTip("<b>" + label.toHtmlEscaped() + "</b>");
            else if (!chats) // a chat row words its own, with the identity
                chip->setToolTip(
                    (label != chipAddress ? "<b>" + label.toHtmlEscaped() + "</b>" : QString()) +
                    "<pre>" + chipAddress.toHtmlEscaped() + "</pre>");
            connect(chip, &QPushButton::clicked, this, [this, chipKey, broadcasts, chats] {
                (chats        ? activeChatKey_
                 : broadcasts ? activeBroadcastAddress_
                              : activeChannelAddress_) = chipKey;
                if (!chats) // the Feed and Starred are many senders': no channel
                    session_.messageModel()->setChannel(
                        broadcasts && FeedView::isCollection(chipKey) ? QString() : chipKey);
                updateState();
                QTimer::singleShot(0, this, [this] { refreshChannels(); });
                if (chats)
                    chats_->focusComposer(); // a chat is for writing in
            });
            if (broadcasts && chipAddress != FeedView::kStarred) {
                // Right-click: copy the address, read what it posted, or stop following this
                // sender. The Feed has no address, and is no one to stop following: it only reads
                // everything. Starred has no menu: it has no address, and nothing of its own to
                // read or to stop.
                const bool subscribed = item["subscribed"].toBool();
                const bool updatesSource = item["updates"].toBool();
                chip->setContextMenuPolicy(Qt::CustomContextMenu);
                connect(
                    chip, &QWidget::customContextMenuRequested, this,
                    [this, chip, chipAddress, subscribed, updatesSource](const QPoint &at) {
                        QMenu menu(this);
                        menu.setObjectName("broadcastSourceMenu");
                        const bool feedChip = chipAddress == FeedView::kAll;
                        if (!feedChip)
                            menu.addAction(tr("Copy address"))->setObjectName("copySourceAddress");
                        auto markRead = menu.addAction(tr("Mark all as read"));
                        markRead->setObjectName("markSourceRead");
                        markRead->setEnabled(feedChip ? session_.unreadCounts().broadcasts > 0
                                                      : session_.broadcastUnread(chipAddress));
                        // (The Feed is neither subscribed to nor a source of updates.)
                        if (updatesSource && session_.updateNotices())
                            menu.addAction(tr("Turn off update notices"))
                                ->setObjectName("turnOffUpdates");
                        else if (subscribed)
                            menu.addAction(tr("Unsubscribe"))->setObjectName("unsubscribeSource");
                        // Acted on once the menu is closed: these redraw the rail,
                        // and with it this chip.
                        const auto chosen = menu.exec(chip->mapToGlobal(at));
                        const auto what = chosen ? chosen->objectName() : QString();
                        if (what == "copySourceAddress")
                            session_.copyAddress(chipAddress);
                        else if (what == "markSourceRead")
                            session_.markBroadcastsRead(feedChip ? QString() : chipAddress);
                        else if (what == "turnOffUpdates")
                            session_.setUpdateNotices(false);
                        else if (what == "unsubscribeSource")
                            session_.unsubscribe(chipAddress);
                    });
            }
            dress(chip, chipKey);
            channelChipLayout_->addWidget(chip);
        }
        channelChipLayout_->addStretch();
    }
    if (chats) {
        QString label, localLabel;
        for (const auto &entry : entries)
            if (entry.toMap()["key"].toString() == active) {
                label = entry.toMap()["label"].toString();
                localLabel = entry.toMap()["localLabel"].toString();
            }
        const auto local = Session::chatLocal(active), peer = Session::chatPeer(active);
        chats_->setConversation(local, localLabel, peer, label, severalIdentities);
        updateChatOffers();
        bool older = false;
        const auto thread = chatThread(&older);
        chats_->setMessages(thread, older);
        shownChats_ = QVariantList{conversations, thread};
    } else {
        session_.messageModel()->setChannel(broadcasts && FeedView::isCollection(active) ? QString()
                                                                                         : active);
    }
    if (broadcasts) {
        QString label;
        for (auto v : entries)
            if (v.toMap()["address"].toString() == active)
                label = v.toMap()["label"].toString();
        if (feed_->source() != active || feed_->label() != label)
            feed_->setSource(active, label);
        else
            feed_->refresh();
    }
    if (folders_->currentRow() == 4)
        heading_->setText(tr("Channels"));
}
// A page of the rail that has anything new says how much on its icon, wherever the reader is: a
// letter or chat that comes while another page is open would go unseen otherwise. (The number
// is also kept on the button, as "unread".)
void DesktopWindow::updateRailBadges(bool force) {
    const auto counts = session_.unreadCounts();
    const bool dark = appearance_.dark();
    for (const auto &[page, count] : {std::pair<QString, int>{"Chats", counts.chats},
                                      {"Inbox", counts.inbox},
                                      {"Channels", counts.channels},
                                      {"Broadcasts", counts.broadcasts}}) {
        auto button = findChild<QToolButton *>("folderIcon_" + page);
        auto badge = button ? button->findChild<RailBadge *>() : nullptr;
        if (!badge ||
            (!force && button->property("unread").toInt() == count && badge->dark() == dark))
            continue;
        button->setProperty("unread", count);
        badge->setDark(dark); // by the theme and not the palette: this runs while the theme changes
        badge->setCount(count);
    }
}
QString DesktopWindow::railPage() const {
    const int folder = folders_->currentRow();
    return folder == 11 ? "Chats" : folder == 5 ? "Broadcasts" : "Channels";
}
bool DesktopWindow::railCollapsed() const {
    return railCollapsed_.value(railPage());
}
void DesktopWindow::updateRailTexts() {
    const bool broadcasts = folders_->currentRow() == 5;
    const bool chats = folders_->currentRow() == 11;
    const bool collapsed = railCollapsed();
    // A column of names, or of identicons alone, as the page now shown has it: the rail
    // changes with the page. Setting what is set already does nothing, so this costs
    // nothing at every refresh.
    channelRail_->setFixedWidth(collapsed ? 50 : 190);
    static_cast<QVBoxLayout *>(channelRail_->layout())
        ->setContentsMargins(collapsed ? 6 : 10, 5, collapsed ? 4 : 2, 12);
    auto heading = channelRail_->findChild<QLabel *>("channelRailHeading");
    heading->setAlignment(collapsed ? Qt::AlignHCenter : Qt::AlignLeft);
    heading->setText(collapsed    ? (chats        ? "⋯"
                                     : broadcasts ? "@"
                                                  : "#")
                     : chats      ? tr("Chats").toUpper()
                     : broadcasts ? tr("SUBSCRIPTIONS")
                                  : tr("CHANNELS"));
    auto toggle = channelRail_->findChild<QPushButton *>("channelRailToggle");
    toggle->setText(collapsed ? ">>>" : "<<<");
    toggle->setToolTip(
        chats ? (collapsed ? tr("Expand the chat list") : tr("Collapse the chat list"))
              : (collapsed ? tr("Expand the channel list") : tr("Collapse the channel list")));
    auto join = channelRail_->findChild<QPushButton *>("joinOrCreateChannelButton");
    join->setText(collapsed    ? "+"
                  : chats      ? tr("New chat")
                  : broadcasts ? tr("+ Subscribe…")
                               : tr("+ Join or create…"));
    join->setToolTip(!collapsed   ? QString()
                     : chats      ? tr("New chat")
                     : broadcasts ? tr("Subscribe to broadcasts")
                                  : tr("Join or create a chan"));
}
void DesktopWindow::setChannelRailCollapsed(bool collapsed) {
    const auto page = railPage();
    railCollapsed_[page] = collapsed;
    QSettings().setValue("railCollapsed/" + page, collapsed);
    refreshChannels();
}
void DesktopWindow::setListDensity(QString density) {
    if (density == listDensity_)
        return;
    listDensity_ = density;
    QSettings().setValue("listDensity", density);
    if (auto button = findChild<QToolButton *>("density_" + density))
        button->setChecked(true);
    if (settings_)
        settings_->showDensity(density);
    delete letterDelegate_;
    letterDelegate_ = new LetterDelegate(letters_, density);
    letters_->setItemDelegate(letterDelegate_);
}
void DesktopWindow::updateListCount() {
    auto model = session_.messageModel();
    const int shown = model->rowCount();
    if (!model->search().isEmpty()) {
        listCountLabel_->setText(model->searching() ? tr("%1 found, searching…").arg(shown)
                                                    : tr("%1 found").arg(shown));
        return;
    }
    const int total = model->totalCount();
    listCountLabel_->setText(shown == total ? tr("%1 total").arg(total)
                                            : tr("%1 of %2 total").arg(shown).arg(total));
}
void DesktopWindow::selectMessage(const QString &id) {
    QVariantMap letter;
    try {
        letter = session_.message(id);
    } catch (const std::exception &e) {
        error_->setText(e.what());
        error_->show();
        return;
    }
    pane_->showLetter(letter);
    session_.readLetter(id);
}
bool DesktopWindow::editContact(QString address, QString label) {
    ContactDialog dialog(session_, address, label, this);
    return dialog.exec() == QDialog::Accepted;
}
void DesktopWindow::compose(QVariantMap letter, bool reply, bool forward) {
    if (!session_.mailboxOpen())
        return;
    if (letter.contains("hash"))
        letter = session_.message(letter["hash"].toString());
    // In front, though the app may be asleep in the notification area behind other windows.
    auto composer = new Composer(session_, letter, reply, forward, appearance_.dark(), this);
    composer->show();
    composer->activateWindow();
    mac::activateApp();
}
void DesktopWindow::bringToFront() {
    const bool shown = isVisible() && !isMinimized();
    setWindowState((windowState() & ~Qt::WindowMinimized) | Qt::WindowActive);
    show();
    if (shown)
        raise(); // one that was shown may be behind others; one just shown is in front
    activateWindow();
    mac::activateApp();
}
void DesktopWindow::setQuitHandlerForTesting(std::function<void()> handler) {
    quitHandler() = handler ? std::move(handler) : [] { QCoreApplication::quit(); };
}
void DesktopWindow::quitApp() {
    quitHandler()();
}
void DesktopWindow::updateTray() {
    if (!tray_)
        return;
    tray_->setWindowShown(isVisible() && !isMinimized());
    tray_->setMailboxOpen(session_.mailboxOpen());
    // With the icon there, the app does not end with its last window, however that went: a letter
    // closed last, the window being hidden, would end it. (A letter's parent is the window.)
    QApplication::setQuitOnLastWindowClosed(!tray_->active());
}
void DesktopWindow::showEvent(QShowEvent *event) {
    QMainWindow::showEvent(event);
    updateTray();
}
void DesktopWindow::hideEvent(QHideEvent *event) {
    QMainWindow::hideEvent(event);
    updateTray();
}
void DesktopWindow::changeEvent(QEvent *event) {
    QMainWindow::changeEvent(event);
    if (event->type() == QEvent::WindowStateChange)
        updateTray();
}
void DesktopWindow::closeEvent(QCloseEvent *event) {
    // With the icon in the notification area, closing the window only hides it: the app lives
    // there, and Quit is in its menu. The close is allowed all the same, so Cmd+Q and a log out,
    // which close every window before they end the app, are not held up. Letters and composers
    // stay as they are: they are windows of their own.
    const bool resident = tray_ && tray_->active();
    QApplication::setQuitOnLastWindowClosed(!resident);
    if (resident) {
        QMainWindow::closeEvent(event);
        return;
    }
    // Letters and composers are windows of their own; closing the main window closes them
    // too, and a draft that refuses to close keeps the app open.
    for (auto window : findChildren<QDialog *>()) {
        if (window->objectName() == "composer" || window->objectName() == "messageWindow")
            window->close();
    }
    for (auto window : findChildren<QDialog *>("composer")) {
        if (window->isVisible()) {
            event->ignore();
            return;
        }
    }
    QMainWindow::closeEvent(event);
}
void DesktopWindow::showVaultPasswordFor(QString path) {
    targetVaultPath_ = path;
    // The password goes in on the lock screen, which Settings may be covering.
    if (folders_->currentRow() == 10)
        folders_->setCurrentRow(lastFolder_);
    updateLockedScreen();
    vaultPasswordField_->setFocus();
}
void DesktopWindow::updateLockedScreen() {
    const bool hasTarget = !targetVaultPath_.isEmpty();
    lockedVaultName_->setText(QFileInfo(targetVaultPath_).fileName());
    static_cast<ElidedLabel *>(lockedVaultPath_)->setFullText(targetVaultPath_);
    findChild<QWidget *>("vaultAuthGroup")->setVisible(hasTarget);
    vaultUnlockButton_->setText(tr("Unlock vault"));
    refreshRecentVaults();
}
void DesktopWindow::refreshRecentVaults() {
    while (auto item = lockedRecentsLayout_->takeAt(0)) {
        delete item->widget();
        delete item;
    }
    for (auto v : session_.recentVaults()) {
        auto m = v.toMap();
        auto path = m["path"].toString();
        auto row = button(m["name"].toString(), lockedRecentsLayout_,
                          [this, path] { showVaultPasswordFor(path); });
        row->setObjectName("recentVaultRow");
        row->setToolTip(path);
    }
}
void DesktopWindow::refreshRecentMailboxes() {
    while (auto item = noMailboxRecentsLayout_->takeAt(0)) {
        delete item->widget();
        delete item;
    }
    for (auto v : session_.recentMailboxes()) {
        auto m = v.toMap();
        auto path = m["path"].toString();
        auto row = button(m["name"].toString(), noMailboxRecentsLayout_,
                          [this, path] { session_.openMailboxAt(path); });
        row->setObjectName("recentMailboxRow");
        row->setToolTip(path);
    }
}
void DesktopWindow::updateFileMenu() {
    const bool vault = session_.unlocked(), mailbox = session_.mailboxOpen();
    closeVaultAction_->setEnabled(vault);
    newMailboxAction_->setEnabled(vault);
    openMailboxAction_->setEnabled(vault);
    recentMailboxesMenu_->menuAction()->setEnabled(vault);
    closeMailboxAction_->setEnabled(mailbox);
    importPyBitmessageAction_->setEnabled(
        vault && mailbox); // identities go to the vault, letters to the mailbox
    backupAction_->setEnabled(mailbox);
    // A list is filled again only when the session's has changed.
    if (const auto recent = session_.recentVaults();
        recent != shownRecentVaults_ || recentVaultsMenu_->isEmpty()) {
        shownRecentVaults_ = recent;
        fillRecentMenu(recentVaultsMenu_, recent, tr("No recent vaults"),
                       [this](const QString &path) { session_.beginVaultOpenAt(path); });
    }
    if (const auto recent = session_.recentMailboxes();
        recent != shownRecentMailboxes_ || recentMailboxesMenu_->isEmpty()) {
        shownRecentMailboxes_ = recent;
        fillRecentMenu(recentMailboxesMenu_, recent, tr("No recent mailboxes"),
                       [this](const QString &path) { session_.openMailboxAt(path); });
    }
}
void DesktopWindow::importPyBitmessage() {
    PyBitmessageImportDialog dialog(session_, session_.pyBitmessageFolders(), this);
    dialog.setWindowModality(Qt::WindowModal); // a sheet on macOS
    dialog.exec();
}
// The offer: a box of its own, a sheet on macOS, that the window does not wait for. Import… goes on
// to the dialog of the File menu once the box is gone; Not now leaves the mailbox as it was, so the
// offer comes again when it opens next; Don't ask again marks the mailbox.
void DesktopWindow::offerPyBitmessageImport(const QString &folder) {
    if (!session_.mailboxOpen()) // closed again before the box had its turn
        return;
    auto box = new QMessageBox(QMessageBox::Question, tr("PyBitmessage data found"),
                               tr("Import your PyBitmessage data into this mailbox?"),
                               QMessageBox::NoButton, this);
    box->setObjectName("pybmOfferBox");
    box->setAttribute(Qt::WA_DeleteOnClose);
    box->setInformativeText(
        tr("ynotbit found PyBitmessage's data in %1. Your identities, chans, address book, "
           "subscriptions and letters can come over. PyBitmessage's own files are only read, "
           "never changed.")
            .arg(QDir::toNativeSeparators(folder)) +
        "\n\n" + tr("You can also do this later with Import PyBitmessage data… in the File menu."));
    auto import = box->addButton(tr("Import…"), QMessageBox::AcceptRole);
    import->setObjectName("pybmOfferImportButton");
    auto later = box->addButton(tr("Not now"), QMessageBox::RejectRole);
    later->setObjectName("pybmOfferLaterButton");
    auto never = box->addButton(tr("Don't ask again"), QMessageBox::DestructiveRole);
    never->setObjectName("pybmOfferNeverButton");
    box->setDefaultButton(import);
    box->setEscapeButton(later);
    // The mailbox it is about is going: the offer goes with it, as a Not now.
    connect(&session_, &Session::aboutToCloseMailbox, box, &QDialog::reject);
    connect(box, &QDialog::finished, this, [this, box, import, never] {
        if (box->clickedButton() == never)
            session_.settlePyBitmessageImport();
        else if (box->clickedButton() == import)
            QTimer::singleShot(0, this, &DesktopWindow::importPyBitmessage); // once the box is gone
    });
    box->open();
}
void DesktopWindow::fillRecentMenu(QMenu *menu, const QVariantList &recent, const QString &none,
                                   const std::function<void(const QString &)> &open) {
    menu->clear();
    menu->setToolTipsVisible(true);
    for (const auto &entry : recent) {
        const auto path = entry.toMap()["path"].toString();
        auto action =
            menu->addAction(entry.toMap()["name"].toString(), this, [open, path] { open(path); });
        action->setToolTip(path); // the name alone does not say which of two files it is
    }
    if (recent.isEmpty())
        menu->addAction(none)->setEnabled(false);
}
void DesktopWindow::refreshIdentities(bool force) {
    auto &nicks = session_.nicks();
    const auto filter = identitiesFilter_->text().trimmed();
    const auto nicknames = nicks.nicknames();                 // said by a nickbot, or set by hand
    const bool offer = nicks.registrationProblem().isEmpty(); // a nickname can be asked for at all
    QVariantList rows;
    QStringList addresses;
    for (const auto &v : session_.identities()) {
        const auto m = v.toMap();
        const auto address = m["address"].toString();
        const bool chan = m["chan"].toBool();
        const auto info = nicknames.value(address);
        const auto registration = chan ? QVariantMap() : nicks.registration(address);
        const auto state = registration["state"].toString();
        // The nickname that stands is shown. A try that waits or failed is shown where none stands,
        // and told in the tip where one does.
        QString nick = info.text, tip = info.bot, kind = nick.isEmpty() ? QString() : "stands";
        if (state == "waiting" || state == "refused" || state == "noanswer") {
            const auto words = NickClient::describe(registration);
            tip = tip.isEmpty() ? words : tip + "\n" + words;
            if (nick.isEmpty()) {
                nick = registration["nick"].toString();
                kind = state;
            }
        }
        addresses << address;
        rows << QVariantMap{{"address", address},
                            {"label", m["label"]},
                            {"chan", chan},
                            {"default", m["default"]},
                            {"nick", nick},
                            {"kind", kind},
                            {"color", info.color},
                            {"tip", tip},
                            {"hint", nick.isEmpty() && !chan && offer}};
    }
    // Drawn again only when what it is drawn from has changed: a redraw costs the selection.
    const QVariantList shown{rows, filter, appearance_.dark()};
    if (!force && shown == shownIdentities_)
        return;
    shownIdentities_ = shown;
    const auto kept = selectedIdentity(0); // the selected identity stays selected
    // An identity that was not there when the table was last drawn is the one just made, joined or
    // imported: it is selected, so that its buttons are ready.
    QString added;
    for (int i = 0; i < addresses.size() && !shownIdentityAddresses_.isEmpty(); ++i)
        if (!shownIdentityAddresses_.contains(addresses[i])) {
            added = addresses[i];
            break;
        }
    shownIdentityAddresses_ = addresses;
    const auto ratio = identitiesTree_->devicePixelRatioF();
    const auto muted = identitiesTree_->palette().color(QPalette::Mid);
    identitiesModel_->removeRows(0, identitiesModel_->rowCount());
    for (const auto &v : rows) {
        const auto row = v.toMap();
        const auto address = row["address"].toString(), label = row["label"].toString(),
                   nick = row["nick"].toString(), kind = row["kind"].toString();
        if (!filter.isEmpty() && !label.contains(filter, Qt::CaseInsensitive) &&
            !address.contains(filter, Qt::CaseInsensitive) &&
            !nick.contains(filter, Qt::CaseInsensitive))
            continue;
        auto identicon =
            identiconPixmap(address, qRound(identitiesTree_->iconSize().width() * ratio));
        identicon.setDevicePixelRatio(ratio);
        auto addressItem = new QStandardItem(QIcon(identicon), address);
        // A try that has not come to a nickname says so in words: a selected row is drawn in the
        // selection's colours, and the state must not depend on the colour of its text.
        auto nickItem = new QStandardItem(kind == "waiting"    ? tr("%1 (waiting)").arg(nick)
                                          : kind == "refused"  ? tr("%1 (refused)").arg(nick)
                                          : kind == "noanswer" ? tr("%1 (no answer)").arg(nick)
                                                               : nick);
        if (kind == "stands" && row["color"].toInt() >= 0)
            nickItem->setForeground(nickbotColor(row["color"].toInt()));
        else if (kind == "waiting")
            nickItem->setForeground(muted);
        else if (kind == "refused" || kind == "noanswer")
            nickItem->setForeground(QColor("#d93025"));
        if (!row["tip"].toString().isEmpty())
            nickItem->setToolTip(row["tip"].toString());
        if (row["hint"].toBool())
            nickItem->setData(tr("Register a nickname…"), kIdentityHintRole);
        auto nameItem = new QStandardItem(label);
        nameItem->setData(row["default"].toBool(), kIdentityDefaultRole);
        nameItem->setData(row["chan"].toBool(), kIdentityChanRole);
        for (auto item : {addressItem, nickItem, nameItem})
            item->setFlags(Qt::ItemIsSelectable | Qt::ItemIsEnabled);
        identitiesModel_->appendRow({addressItem, nickItem, nameItem});
    }
    const auto select = [this](const QString &address) {
        for (int row = 0; row < identitiesSorted_->rowCount() && !address.isEmpty(); ++row) {
            const auto index = identitiesSorted_->index(row, 0);
            if (index.data().toString() == address) {
                identitiesTree_->setCurrentIndex(index);
                identitiesTree_->scrollTo(index);
                return true;
            }
        }
        return false;
    };
    // With nothing selected (and no filter to blame) the page opens on the default identity.
    if (!select(added) && !select(kept) && filter.isEmpty()) {
        QString target = rows.isEmpty() ? QString() : rows.first().toMap()["address"].toString();
        for (const auto &v : rows)
            if (v.toMap()["default"].toBool())
                target = v.toMap()["address"].toString();
        select(target);
    }
    const bool any = identitiesModel_->rowCount() > 0;
    identitiesTree_->setVisible(any);
    identitiesEmpty_->setVisible(!any);
    if (!any)
        identitiesEmpty_->setText(rows.isEmpty() ? tr("No identities yet.\n\nMake one with the "
                                                      "person-plus button in the toolbar above, or "
                                                      "join a chan with the # button.")
                                                 : tr("No identity matches “%1”.").arg(filter));
    updateIdentityActions();
}
QString DesktopWindow::selectedIdentity(int column) const {
    const auto rows = identitiesTree_->selectionModel()->selectedRows(column);
    return rows.isEmpty() ? QString() : rows.first().data().toString();
}
void DesktopWindow::updateIdentityActions() {
    const auto rows = identitiesTree_->selectionModel()->selectedRows(2);
    const bool selected = !rows.isEmpty();
    const bool chan = selected && rows.first().data(kIdentityChanRole).toBool();
    const bool isDefault = selected && rows.first().data(kIdentityDefaultRole).toBool();
    for (QWidget *b :
         QList<QWidget *>{identityCopy_, identityQr_, identityRename_, identityDelete_})
        b->setEnabled(selected);
    identityDefault_->setEnabled(selected && !isDefault);
    identityNickname_->setEnabled(selected && !chan); // a chan has no nickname to ask for
}
// What the toolbar does, for the row that was clicked.
void DesktopWindow::identityMenu(const QPoint &at) {
    const auto index = identitiesTree_->indexAt(at);
    if (!index.isValid())
        return;
    identitiesTree_->setCurrentIndex(index.sibling(index.row(), 0));
    updateIdentityActions();
    QMenu menu(this);
    const auto add = [&](const QString &text, QAbstractButton *button) {
        auto action = menu.addAction(text);
        action->setEnabled(button->isEnabled());
        connect(action, &QAction::triggered, button, &QAbstractButton::click);
    };
    add(identityCopy_->toolTip(), identityCopy_);
    add(identityQr_->toolTip(), identityQr_);
    menu.addSeparator();
    add(identityDefault_->toolTip(), identityDefault_);
    add(identityNickname_->toolTip(), identityNickname_);
    add(identityRename_->toolTip(), identityRename_);
    menu.addSeparator();
    add(identityDelete_->toolTip(), identityDelete_);
    menu.exec(identitiesTree_->viewport()->mapToGlobal(at));
}
void DesktopWindow::showAddressQr(const QString &address, const QString &label) {
    QDialog dialog(this);
    dialog.setObjectName("qrDialog");
    dialog.setWindowTitle(label);
    auto qrLayout = new QVBoxLayout(&dialog);
    qrLayout->addWidget(new QrCodeView(address, &dialog), 0, Qt::AlignHCenter);
    auto addressText = new QLabel(address);
    addressText->setFont(addressFont());
    addressText->setWordWrap(true);
    addressText->setAlignment(Qt::AlignHCenter);
    addressText->setTextFormat(Qt::PlainText);
    addressText->setTextInteractionFlags(Qt::TextSelectableByMouse);
    qrLayout->addWidget(addressText);
    auto buttonsRow = new QHBoxLayout;
    button(tr("Copy address"), buttonsRow, [this, address] { session_.copyAddress(address); });
    auto closeButton = new QPushButton(tr("Close"));
    closeButton->setObjectName("qrCloseButton");
    connect(closeButton, &QPushButton::clicked, &dialog, &QDialog::accept);
    buttonsRow->addWidget(closeButton);
    qrLayout->addLayout(buttonsRow);
    dialog.exec();
}
void DesktopWindow::askForNickname(const QString &address) {
    if (address.isEmpty())
        return;
    QString label;
    for (const auto &v : session_.identities())
        if (v.toMap()["address"].toString() == address)
            label = v.toMap()["label"].toString();
    NicknameDialog dialog(session_, address, label, this);
    dialog.exec();
    refreshIdentities();
}
void DesktopWindow::refreshContacts() {
    const auto kept = selectedContact(0); // the selected contact stays selected
    const auto filter = contactsFilter_->text().trimmed();
    const auto all = session_.contacts();
    const auto ratio = contactsTree_->devicePixelRatioF();
    contactsModel_->removeRows(0, contactsModel_->rowCount());
    for (auto v : all) {
        auto m = v.toMap();
        const auto address = m["address"].toString();
        const auto label = m["label"].toString();
        const auto nickname = m["nickname"].toString();
        if (!filter.isEmpty() && !label.contains(filter, Qt::CaseInsensitive) &&
            !address.contains(filter, Qt::CaseInsensitive) &&
            !nickname.contains(filter, Qt::CaseInsensitive))
            continue;
        auto identicon =
            identiconPixmap(address, qRound(contactsTree_->iconSize().width() * ratio));
        identicon.setDevicePixelRatio(ratio);
        auto addressItem = new QStandardItem(QIcon(identicon), address);
        auto nicknameItem = new QStandardItem(nickname); // empty until something names it
        // In the colour of the nickbot that vouches for it, which the tip names.
        if (const int color = m.value("nickColor", -1).toInt(); color >= 0 && !nickname.isEmpty()) {
            nicknameItem->setForeground(nickbotColor(color));
            nicknameItem->setToolTip(m["nickBot"].toString());
        }
        auto nameItem = new QStandardItem(label);
        for (auto item : {addressItem, nicknameItem, nameItem})
            item->setFlags(Qt::ItemIsSelectable | Qt::ItemIsEnabled);
        contactsModel_->appendRow({addressItem, nicknameItem, nameItem});
    }
    for (int row = 0; row < contactsSorted_->rowCount() && !kept.isEmpty(); ++row) {
        const auto index = contactsSorted_->index(row, 0);
        if (index.data().toString() == kept) {
            contactsTree_->setCurrentIndex(index);
            break;
        }
    }
    const bool any = contactsModel_->rowCount() > 0;
    contactsTree_->setVisible(any);
    contactsEmpty_->setVisible(!any);
    if (!any)
        contactsEmpty_->setText(
            all.isEmpty() ? tr("No contacts yet.\n\nAdd one with the person-plus button in the "
                               "toolbar above, or with the one beside an address in a letter "
                               "you are reading.")
                          : tr("No contact matches “%1”.").arg(filter));
    updateContactActions();
}
QString DesktopWindow::selectedContact(int column) const {
    const auto rows = contactsTree_->selectionModel()->selectedRows(column);
    return rows.isEmpty() ? QString() : rows.first().data().toString();
}
// The nickbot is asked, for every contact, only when the user presses the button.
void DesktopWindow::checkContactNicknames() {
    QString problem;
    contactsChecking_ = session_.nicks().checkContacts(&problem) > 0;
    if (contactsChecking_)
        setContactsNote(tr("Asking the nickbot for the nicknames of your contacts. The answers "
                           "take a few minutes."),
                        false);
    else
        setContactsNote(problem, true);
    updateContactsCheck();
}
void DesktopWindow::updateContactsCheck() {
    if (!session_.mailboxOpen()) { // nothing of a check outlives its mailbox
        contactsChecking_ = false;
        setContactsNote({}, false);
        contactsCheck_->setEnabled(true);
        return;
    }
    const bool checking = session_.nicks().checking();
    contactsCheck_->setEnabled(!checking);
    if (contactsChecking_ && !checking) {
        contactsChecking_ = false;
        setContactsNote(
            tr("Checked your contacts. The nicknames the nickbot has are in the table."), false);
    }
}
void DesktopWindow::setContactsNote(const QString &text, bool problem) {
    contactsCheckNote_->setText(text);
    contactsCheckNote_->setStyleSheet(problem ? "color:#d93025;" : "color:palette(mid);");
    contactsCheckNote_->setVisible(!text.isEmpty());
}
// The same for the identities, and again only when the user presses the button.
void DesktopWindow::checkIdentityNicknames() {
    QString problem;
    identitiesChecking_ = session_.nicks().checkIdentities(&problem) > 0;
    if (identitiesChecking_)
        setIdentitiesNote(tr("Asking the nickbot for the nicknames of your identities. The "
                             "answers take a few minutes."),
                          false);
    else
        setIdentitiesNote(problem, true);
    updateIdentitiesCheck();
}
void DesktopWindow::updateIdentitiesCheck() {
    if (!session_.mailboxOpen()) { // nothing of a check outlives its mailbox
        identitiesChecking_ = false;
        setIdentitiesNote({}, false);
        identitiesCheck_->setEnabled(true);
        return;
    }
    const bool checking = session_.nicks().checking();
    identitiesCheck_->setEnabled(!checking);
    if (identitiesChecking_ && !checking) {
        identitiesChecking_ = false;
        setIdentitiesNote(
            tr("Checked your identities. The nicknames the nickbot has are in the table."), false);
    }
}
void DesktopWindow::setIdentitiesNote(const QString &text, bool problem) {
    identitiesCheckNote_->setText(text);
    identitiesCheckNote_->setStyleSheet(problem ? "color:#d93025;" : "color:palette(mid);");
    identitiesCheckNote_->setVisible(!text.isEmpty());
}
void DesktopWindow::updateContactActions() {
    const bool selected = !selectedContact(0).isEmpty();
    for (QWidget *button : QList<QWidget *>{contactWrite_, contactChat_, contactCopy_,
                                            contactRename_, contactDelete_})
        button->setEnabled(selected);
    // Write is a letter to a person and the chat with a bot, which answers there.
    const auto write = selected && isBot(selectedContact(1), selectedContact(2))
                           ? tr("Chat with this bot")
                           : tr("Write a letter");
    contactWrite_->setToolTip(write);
    contactWrite_->setAccessibleName(write);
}
bool DesktopWindow::isBot(const QString &nickname, const QString &localName) {
    return nickname.startsWith('/') || localName.startsWith('/');
}
void DesktopWindow::writeToContact() {
    const auto address = selectedContact(0);
    if (address.isEmpty())
        return;
    if (isBot(selectedContact(1), selectedContact(2)))
        chatWithContact(address);
    else
        compose({{"to", address}});
}
void DesktopWindow::chatWithContact(const QString &peer) {
    if (peer.isEmpty())
        return;
    // The chat there is, under its own identity: one started here and not written in yet, else
    // the newest of the mailbox's.
    for (const auto &key : startedChats_)
        if (Session::chatPeer(key) == peer) {
            startChat(Session::chatLocal(key), peer);
            return;
        }
    for (const auto &conversation : session_.chatConversations()) {
        const auto chat = conversation.toMap();
        if (chat.value("address").toString() == peer) {
            startChat(chat.value("local").toString(), peer);
            return;
        }
    }
    // A new one: under the only identity there is, else the dialog asks which (and says so when
    // there is none).
    QStringList own;
    for (const auto &identity : session_.identities())
        if (!identity.toMap().value("chan").toBool())
            own << identity.toMap().value("address").toString();
    if (own.size() == 1) {
        startChat(own.first(), peer);
        return;
    }
    NewChatDialog dialog(session_, appearance_.dark(), this);
    dialog.setPeer(peer);
    if (dialog.exec() == QDialog::Accepted)
        startChat(dialog.identity(), dialog.peer());
}
void DesktopWindow::newVault() {
    // Nothing to ask: an open vault holds nothing unsaved, and stays open
    // until the new one takes its place.
    // Where the last vault is, if there is one: the user keeps the files together.
    auto folder = session_.vaultPath().isEmpty() ? QString()
                                                  : QFileInfo(session_.vaultPath()).absolutePath();
    if (folder.isEmpty() || !QFileInfo(folder).isDir())
        folder = Session::defaultFolder();
    NewVaultDialog dialog(session_, folder,
                          appearance_.dark(), this);
    if (dialog.exec() == QDialog::Accepted)
        targetVaultPath_ = session_.vaultPath(); // locked again, the lock screen offers it
}
void DesktopWindow::newIdentity() {
    NewVaultDialog dialog(session_, {}, appearance_.dark(), this, NewVaultDialog::IdentityOnly);
    if (dialog.exec() == QDialog::Accepted)
        refreshIdentities();
}
// The identity is chosen here, once: a chat keeps it, and another identity is another chat.
void DesktopWindow::newChat() {
    NewChatDialog dialog(session_, appearance_.dark(), this);
    if (dialog.exec() == QDialog::Accepted)
        startChat(dialog.identity(), dialog.peer());
}
void DesktopWindow::joinChannel() {
    JoinChannelDialog dialog(appearance_.dark(), this);
    if (dialog.exec() == QDialog::Accepted)
        session_.joinChannel(dialog.phrase(), dialog.name(), dialog.expectedAddress());
}
void DesktopWindow::subscribe() {
    SubscribeDialog dialog(session_, this);
    dialog.exec(); // it subscribes itself
}
void DesktopWindow::startChat(const QString &local, const QString &peer) {
    const auto key = Session::chatKey(local, peer);
    startedChats_.removeAll(key);
    startedChats_.prepend(key);
    activeChatKey_ = key;
    if (folders_->currentRow() == 11)
        refreshChannels();
    else
        folders_->setCurrentRow(11); // the page's change shows the chat
    chats_->focusComposer();
}
void DesktopWindow::openSettings() {
    folders_->setCurrentRow(10); // Settings, the rail's last page
}
} // namespace bm
