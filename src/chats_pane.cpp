#include "chats_pane.h"
#include "card_view.h"
#include "letter_render.h"
#include <QTextDocument>
#include <QTextFrame>
#include <QTextTable>
#include <QtWidgets>
#include <bmc/bot_trailer.h>
#include <bmc/card.h>

namespace bm {
namespace {
QFont scaled(QFont font, double factor) {
    if (font.pixelSize() > 0)
        font.setPixelSize(qMax(9, qRound(font.pixelSize() * factor)));
    else
        font.setPointSizeF(font.pointSizeF() * factor);
    return font;
}
QString tickName(ChatTick tick) {
    switch (tick) {
    case ChatTick::Pending:
        return "pending";
    case ChatTick::Sent:
        return "sent";
    case ChatTick::Delivered:
        return "delivered";
    case ChatTick::Failed:
        return "failed";
    case ChatTick::None:
        break;
    }
    return {};
}
QString tickText(ChatTick tick) {
    switch (tick) {
    case ChatTick::Pending:
        return ChatsPane::tr("Waiting to be sent");
    case ChatTick::Sent:
        return ChatsPane::tr("Sent to the network");
    case ChatTick::Delivered:
        return ChatsPane::tr("Delivered");
    case ChatTick::Failed:
        return ChatsPane::tr("Not delivered");
    case ChatTick::None:
        break;
    }
    return {};
}
// Delivered is the accent, a failure red, the rest quiet: the theme's own colours (the
// palette's Link and PlaceholderText), by the theme, which is known while a palette
// may still be changing.
QColor tickColor(ChatTick tick, bool dark) {
    if (tick == ChatTick::Delivered)
        return QColor(dark ? "#73d8c7" : "#126d65");
    if (tick == ChatTick::Failed)
        return QColor(dark ? "#ff8a80" : "#c62828");
    return QColor(dark ? "#a5b4c1" : "#586c7b");
}
// The tick as a picture: a clock, a check, two checks, or a ring with a stroke.
QPixmap tickPixmap(ChatTick tick, const QColor &color, int size, qreal ratio) {
    QPixmap pixmap(QSize(size, size) * ratio);
    pixmap.setDevicePixelRatio(ratio);
    pixmap.fill(Qt::transparent);
    QPainter p(&pixmap);
    p.setRenderHint(QPainter::Antialiasing);
    p.scale(size / 16.0, size / 16.0);
    p.setPen(QPen(color, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    const auto check = [&p](double dx) {
        QPainterPath path;
        path.moveTo(1.8 + dx, 8.6);
        path.lineTo(5 + dx, 11.8);
        path.lineTo(10.2 + dx, 5);
        p.drawPath(path);
    };
    switch (tick) {
    case ChatTick::Pending:
        p.drawEllipse(QPointF(8, 8), 5.6, 5.6);
        p.drawLine(QPointF(8, 8), QPointF(8, 4.8));
        p.drawLine(QPointF(8, 8), QPointF(10.4, 9.4));
        break;
    case ChatTick::Sent:
        check(2);
        break;
    case ChatTick::Delivered:
        check(0);
        check(3.6);
        break;
    case ChatTick::Failed:
        p.drawEllipse(QPointF(8, 8), 5.8, 5.8);
        p.drawLine(QPointF(8, 5), QPointF(8, 8.8));
        p.drawPoint(QPointF(8, 11));
        break;
    case ChatTick::None:
        break;
    }
    return pixmap;
}
// A message's time: the clock time of one from today, the date too for an older
// one (the date alone where there is little room).
QString messageTime(qint64 seconds, bool dateAlone = false) {
    const auto when = QDateTime::fromSecsSinceEpoch(seconds);
    const QLocale locale;
    // The system locale makes a date formatter for every format it is asked for, and a
    // conversation asks for hundreds: the formats are kept for the locale in use, briefly.
    static QString kept, time, date, both;
    static QElapsedTimer age;
    if (!age.isValid() || age.hasExpired(10000) || kept != locale.name()) {
        kept = locale.name();
        time = locale.timeFormat(QLocale::ShortFormat);
        date = locale.dateFormat(QLocale::ShortFormat);
        both = locale.dateTimeFormat(QLocale::ShortFormat);
        age.start();
    }
    if (when.date() == QDate::currentDate())
        return locale.toString(when.time(), time);
    return dateAlone ? locale.toString(when.date(), date) : locale.toString(when, both);
}
// A message on one line, without its Markdown.
QString plainLine(const QString &markdown) {
    QTextDocument document;
    document.setMarkdown(markdown, QTextDocument::MarkdownNoHTML);
    return document.toPlainText().simplified();
}
// The window's colours (DesktopWindow::updateTheme), by theme: the card and the chip
// are drawn in them.
struct Tones {
    QString surface, border, accent, accentHover, window, muted;
};
Tones tones(bool dark) {
    return dark ? Tones{"#1b2530", "#354553", "#73d8c7", "#8fe3d4", "#141b23", "#a5b4c1"}
                : Tones{"#ffffff", "#dbe3e8", "#126d65", "#0f5c55", "#f5f7fa", "#586c7b"};
}
// An identity's or a peer's picture, sharp at any pixel ratio.
QPixmap addressPixmap(const QString &address, int size, qreal ratio) {
    auto pixmap = identiconPixmap(address, qRound(size * ratio));
    pixmap.setDevicePixelRatio(ratio);
    return pixmap;
}
// The peer's address on one line: as wide as its text when the header has the room, so that the
// buttons beside it are beside its end, and clipped when it has not, where they keep theirs.
class HeaderAddress : public QLabel {
  public:
    using QLabel::QLabel;
    QSize minimumSizeHint() const override {
        return {0, QLabel::minimumSizeHint().height()};
    }
};
// A message's Markdown as GitHub reads it (tables, strikethrough, bare links), with no HTML. The
// importer's tables have no lines and no room in their cells: a hairline and some padding are
// given here, to the table of the label and to that of its height alike.
void loadMarkdown(QTextDocument &document, const QString &markdown) {
    QTextDocument::MarkdownFeatures features = QTextDocument::MarkdownDialectGitHub;
    features |= QTextDocument::MarkdownNoHTML;
    document.setMarkdown(markdown, features);
    for (QTextFrame *frame : document.rootFrame()->childFrames())
        if (auto table = qobject_cast<QTextTable *>(frame)) {
            auto format = table->format();
            format.setCellPadding(5);
            format.setCellSpacing(0);
            format.setBorder(1);
            format.setBorderStyle(QTextFrameFormat::BorderStyle_Solid);
            format.setBorderBrush(QColor(128, 128, 128, 110));
            table->setFormat(format);
        }
}
// A message's text. QLabel sizes rich text by laying it out again and again (for its hint, its
// minimum, and its height at a width), several times what one layout takes, and a window of
// bubbles is that many times over. This label answers its size from one layout of the same
// text in a QTextDocument; QLabel itself lays the text out only when it is painted. The
// document is made of the label's own HTML, as QLabel makes its own: the tables of the HTML
// are not the importer's (a cell spacing, a border, are read from their attributes), and a
// height from the importer's tables would be a few pixels short for each row.
class BodyLabel : public QLabel {
  public:
    BodyLabel(const QString &markdown, QWidget *parent) : QLabel(parent) {
        QTextDocument source;
        loadMarkdown(source, markdown);
        html_ = source.toHtml();
        setText(html_);
        QTextDocument document;
        document.setHtml(html_);
        setObjectName("chatBody");
        setTextFormat(Qt::RichText);
        setWordWrap(true);
        // A wrapping label asks for a narrow, tall box. A message is as wide as its
        // text, up to what the bubble allows (560 less its margins).
        const double ideal = document.idealWidth();
        ideal_ = qMin(qCeil(ideal) + 2, 536);
        setMinimumWidth(ideal_);
        // That layout was of the text on its lines as written: it is the answer at any width
        // the text fits in (the document's margin, 4 on each side, is not the label's).
        fits_ = qCeil(ideal) - 8 + 1;
        flat_ = qCeil(document.size().height()) - 8;
        setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::LinksAccessibleByMouse);
    }
    bool hasHeightForWidth() const override {
        return true;
    }
    int heightForWidth(int width) const override {
        if (width >= fits_)
            return flat_;
        if (width != width_) {
            // As the label's own document: no margin around the text, and the font the HTML
            // above names (the application's), not the widget's.
            QTextDocument document;
            document.setDocumentMargin(0);
            // And wrapped as QLabel wraps: at word boundaries only, a longer word is not broken.
            QTextOption option = document.defaultTextOption();
            option.setWrapMode(QTextOption::WordWrap);
            document.setDefaultTextOption(option);
            document.setHtml(html_);
            document.setTextWidth(width);
            width_ = width;
            height_ = qCeil(document.size().height());
        }
        return height_;
    }
    QSize sizeHint() const override {
        return {ideal_, heightForWidth(ideal_)};
    }
    QSize minimumSizeHint() const override {
        return {ideal_, heightForWidth(536)};
    }

  private:
    QString html_;
    int ideal_ = 0, fits_ = 0, flat_ = 0;
    mutable int width_ = -1, height_ = 0;
};
} // namespace
ChatTick chatTickFor(const QString &state) {
    static const QSet<QString> pending = {"queued",          "awaiting_pubkey",
                                          "calculating_ack", "calculating_message",
                                          "ready",           "publishing"};
    if (pending.contains(state))
        return ChatTick::Pending;
    if (state == "awaiting_ack" || state == "published")
        return ChatTick::Sent;
    if (state == "acknowledged")
        return ChatTick::Delivered;
    if (state == "failed" || state == "expired" || state == "cancelled")
        return ChatTick::Failed;
    return ChatTick::None; // "received", or a state nobody sent
}
ChatRow::ChatRow(const QString &address, const QString &name, QWidget *parent)
    : QPushButton(name, parent), address_(address), name_(name) {
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    updateTip();
}
void ChatRow::setSummary(const QString &body, qint64 received, ChatTick tick, int unread) {
    if (body == body_ && received == received_ && tick == tick_ && unread == unread_)
        return;
    if (body != body_) {
        body_ = body;
        preview_ = plainLine(body);
    }
    received_ = received;
    tick_ = tick;
    unread_ = unread;
    update();
}
void ChatRow::setVia(const QString &address, const QString &name) {
    if (address == via_ && name == viaName_)
        return;
    via_ = address;
    viaName_ = name;
    updateTip();
    update();
}
void ChatRow::setGroup(bool group, bool isPublic) {
    if (group == group_ && isPublic == groupPublic_)
        return;
    group_ = group;
    groupPublic_ = isPublic;
    updateTip();
    update();
}
void ChatRow::setRequestsRow(bool requests) {
    if (requests == requestsRow_)
        return;
    requestsRow_ = requests;
    updateTip();
    update();
}
// The peer's name above its address, and the identity the chat is under.
void ChatRow::updateTip() {
    if (requestsRow_) {
        setToolTip("<b>" + name_.toHtmlEscaped() + "</b>");
        return;
    }
    auto tip = (name_ != address_ ? "<b>" + name_.toHtmlEscaped() + "</b>" : QString()) + "<pre>" +
               address_.toHtmlEscaped() + "</pre>";
    if (!via_.isEmpty())
        tip += ChatsPane::tr("Send as") + " <b>" + viaName_.toHtmlEscaped() + "</b>";
    setToolTip(tip);
}
void ChatRow::setCollapsed(bool collapsed) {
    if (collapsed == collapsed_)
        return;
    collapsed_ = collapsed;
    setText(collapsed ? QString() : name_); // collapsed, the name is in the tooltip
    updateGeometry();
    update();
}
QSize ChatRow::sizeHint() const {
    return collapsed_ ? QSize(40, 44) : QSize(176, 54);
}
QSize ChatRow::minimumSizeHint() const {
    return collapsed_ ? QSize(40, 44) : QSize(120, 54);
}
void ChatRow::paintEvent(QPaintEvent *) {
    QStylePainter p(this);
    QStyleOptionButton option;
    initStyleOption(&option);
    option.text.clear();
    option.icon = QIcon();
    p.drawControl(QStyle::CE_PushButton, option); // the background the style sheet gives it
    p.setRenderHint(QPainter::Antialiasing);
    const bool selected = isChecked();
    const QColor ground = palette().color(selected ? QPalette::Highlight : QPalette::Window);
    const QColor text =
        palette().color(selected ? QPalette::HighlightedText : QPalette::WindowText);
    QColor muted = selected ? text : palette().color(QPalette::PlaceholderText);
    if (selected)
        muted.setAlphaF(0.75);
    const QColor accent = palette().color(QPalette::Link);
    const QColor onAccent = accent.lightness() > 150 ? QColor("#10202b") : QColor(Qt::white);
    const qreal ratio = devicePixelRatioF();
    // The identity the chat is under, small on the corner of the peer's picture, in a ring
    // of the row's own colour.
    const auto drawVia = [&](int x, int y, int size) {
        if (via_.isEmpty())
            return;
        p.setPen(Qt::NoPen);
        p.setBrush(ground);
        p.drawRoundedRect(QRect(x - 2, y - 2, size + 4, size + 4), 3, 3);
        p.drawPixmap(x, y, addressPixmap(via_, size, ratio));
    };
    const auto drawLock = [&](int x, int y, int size) {
        if (!group_)
            return;
        p.setPen(Qt::NoPen);
        p.setBrush(ground);
        p.drawRoundedRect(QRect(x - 2, y - 2, size + 4, size + 4), 4, 4);
        const auto pix = materialIcon(groupPublic_ ? "globe" : "lock", selected ? text : muted)
                             .pixmap(QSize(size, size), ratio);
        p.drawPixmap(x, y, pix);
    };
    const auto drawAvatar = [&](int x, int y, int size) {
        if (requestsRow_) {
            const auto pix =
                materialIcon("groups", selected ? text : accent).pixmap(QSize(size, size), ratio);
            p.drawPixmap(x, y, pix);
        } else {
            p.drawPixmap(x, y, addressPixmap(address_, size, ratio));
        }
    };
    const auto count = [&] { return unread_ > 99 ? QString("99+") : QString::number(unread_); };
    if (collapsed_) {
        const int x = (width() - 26) / 2, y = (height() - 26) / 2;
        drawAvatar(x, y, 26);
        if (group_)
            drawLock(x + 26 - 11, y + 26 - 11, 13);
        else
            drawVia(x + 26 - 8, y + 26 - 8, 12);
        if (unread_ > 0) {
            QFont font = scaled(this->font(), 0.8);
            font.setBold(true);
            const int w = qMax(15, QFontMetrics(font).horizontalAdvance(count()) + 8);
            const QRect box(width() - w - 1, 2, w, 15);
            p.setPen(QPen(ground, 1.5));
            p.setBrush(accent);
            p.drawRoundedRect(box, 7.5, 7.5);
            p.setPen(onAccent);
            p.setFont(font);
            p.drawText(box, Qt::AlignCenter, count());
        }
        return;
    }
    const int pad = 8, size = 32, gap = 8;
    const int left = pad + size + gap, right = width() - pad;
    const int avatarTop = (height() - size) / 2;
    drawAvatar(pad, avatarTop, size);
    if (group_)
        drawLock(pad + size - 13, avatarTop + size - 13, 15);
    else
        drawVia(pad + size - 10, avatarTop + size - 10, 15);
    QFont nameFont = font();
    nameFont.setWeight(QFont::DemiBold);
    const QFont smallFont = scaled(font(), 0.85);
    const QFontMetrics nameMetrics(nameFont), smallMetrics(smallFont), lineMetrics(font());
    const int nameHeight = nameMetrics.height(), lineHeight = lineMetrics.height();
    const bool second = !preview_.isEmpty() || unread_ > 0;
    const int top = (height() - (second ? nameHeight + 3 + lineHeight : nameHeight)) / 2;
    int edge = right;
    if (received_) {
        const auto time = messageTime(received_, true);
        const int w = smallMetrics.horizontalAdvance(time);
        edge -= w;
        p.setFont(smallFont);
        p.setPen(muted);
        p.drawText(QRect(edge, top, w, nameHeight), Qt::AlignVCenter | Qt::AlignRight, time);
    }
    if (tick_ != ChatTick::None) {
        const int s = 12;
        edge -= s + 3;
        const bool dark = palette().color(QPalette::Window).lightness() < 128;
        p.drawPixmap(edge, top + (nameHeight - s) / 2,
                     tickPixmap(tick_, tickColor(tick_, dark), s, ratio));
    }
    const int nameWidth = qMax(0, edge - 6 - left);
    p.setFont(nameFont);
    p.setPen(text);
    p.drawText(QRect(left, top, nameWidth, nameHeight), Qt::AlignVCenter | Qt::AlignLeft,
               nameMetrics.elidedText(name_, name_ == address_ ? Qt::ElideMiddle : Qt::ElideRight,
                                      nameWidth));
    if (!second)
        return;
    const int line = top + nameHeight + 3;
    int end = right;
    if (unread_ > 0) {
        QFont font = scaled(this->font(), 0.85);
        font.setBold(true);
        const int w = qMax(18, QFontMetrics(font).horizontalAdvance(count()) + 10);
        const QRect box(right - w, line + (lineHeight - 18) / 2, w, 18);
        p.setPen(Qt::NoPen);
        p.setBrush(accent);
        p.drawRoundedRect(box, 9, 9);
        p.setPen(onAccent);
        p.setFont(font);
        p.drawText(box, Qt::AlignCenter, count());
        end = box.left() - 6;
    }
    const int previewWidth = qMax(0, end - left);
    p.setFont(font());
    p.setPen(unread_ > 0 ? text : muted);
    p.drawText(QRect(left, line, previewWidth, lineHeight), Qt::AlignVCenter | Qt::AlignLeft,
               lineMetrics.elidedText(preview_, Qt::ElideRight, previewWidth));
}
ChatsPane::ChatsPane(QWidget *parent) : QWidget(parent) {
    setObjectName("chatsPane");
    auto layout = new QVBoxLayout(this);
    layout->setContentsMargins(4, 4, 4, 0);
    auto conversation = new QWidget;
    conversation->setObjectName("chatConversation");
    auto right = new QVBoxLayout(conversation);
    right->setContentsMargins(0, 0, 0, 0);
    right->setSpacing(0);
    // The header: the peer, and at the right the identity the chat is under. Its edges
    // are the bubbles' and the composer's.
    auto header = new QWidget;
    header->setObjectName("chatHeader");
    auto head = new QHBoxLayout(header);
    head->setContentsMargins(20, 10, 20, 10);
    head->setSpacing(10);
    avatar_ = new QLabel;
    avatar_->setObjectName("chatAvatar");
    avatar_->setFixedSize(32, 32);
    head->addWidget(avatar_);
    auto names = new QVBoxLayout;
    names->setSpacing(4);
    title_ = new QLabel;
    title_->setObjectName("chatTitle");
    title_->setTextFormat(Qt::PlainText);
    title_->setStyleSheet("font-size:15px;font-weight:600;");
    names->addWidget(title_);
    // The address, and beside its end what can be done about the peer (setPeerOffers): add them to
    // the address book, ask a nickbot for their nickname.
    auto addressRow = new QHBoxLayout;
    addressRow->setContentsMargins(0, 0, 0, 0);
    addressRow->setSpacing(4);
    address_ = new HeaderAddress;
    address_->setObjectName("chatAddress");
    address_->setTextFormat(Qt::PlainText);
    address_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    address_->setStyleSheet("color:palette(placeholder-text);font-size:12px;");
    addressRow->addWidget(address_);
    const auto peerButton = [&](const char *name, const QString &tip) {
        auto button = new QToolButton;
        button->setObjectName(name);
        button->setProperty("addressAction", true); // drawn as the window's address buttons
        button->setFixedSize(22, 22);
        button->setIconSize(QSize(14, 14));
        button->setAutoRaise(true);
        button->setCursor(Qt::PointingHandCursor);
        button->setToolTip(tip);
        button->setAccessibleName(tip);
        button->hide();
        addressRow->addWidget(button, 0, Qt::AlignVCenter);
        return button;
    };
    addContact_ = peerButton("addChatContact", tr("Add to contacts"));
    askNickname_ = peerButton("askChatNickname", askNicknameTip(false));
    connect(addContact_, &QToolButton::clicked, this, [this] { emit addContactRequested(contact_); });
    connect(askNickname_, &QToolButton::clicked, this,
            [this] { emit askNicknameRequested(contact_); });
    addressRow->addStretch();
    names->addLayout(addressRow);
    head->addLayout(names, 1);
    identityChip_ = new QFrame;
    identityChip_->setObjectName("chatIdentity");
    auto chip = new QHBoxLayout(identityChip_);
    chip->setContentsMargins(10, 3, 12, 3);
    chip->setSpacing(6);
    auto sendAs = new QLabel(tr("Send as"));
    sendAs->setStyleSheet("color:palette(placeholder-text);font-size:11px;");
    chip->addWidget(sendAs);
    identityIcon_ = new QLabel;
    identityIcon_->setFixedSize(18, 18);
    chip->addWidget(identityIcon_);
    identityName_ = new QLabel;
    identityName_->setObjectName("chatIdentityName");
    identityName_->setTextFormat(Qt::PlainText);
    chip->addWidget(identityName_);
    head->addWidget(identityChip_, 0, Qt::AlignVCenter);
    right->addWidget(header);

    scroll_ = new QScrollArea;
    scroll_->setObjectName("chatMessagesScroll");
    scroll_->setWidgetResizable(true);
    scroll_->setFrameShape(QFrame::NoFrame);
    scroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    // The reader is at the end while the bar is. New messages are laid out later
    // than setMessages() returns, so the bar is followed as its range grows.
    auto bar = scroll_->verticalScrollBar();
    connect(bar, &QScrollBar::valueChanged, this, [this, bar](int value) {
        atEnd_ = value >= bar->maximum() - 4;
        checkOlder();
    });
    connect(bar, &QScrollBar::rangeChanged, this, [this, bar](int, int maximum) {
        if (atEnd_)
            bar->setValue(maximum);
        checkOlder();
    });
    auto messageContainer = new QWidget;
    messages_ = new QVBoxLayout(messageContainer);
    messages_->setContentsMargins(20, 16, 20, 16);
    messages_->setSpacing(12);
    messages_->addStretch();
    scroll_->setWidget(messageContainer);
    welcomeTitle_ = new QLabel;
    welcomeTitle_->setParent(messageContainer);
    welcomeTitle_->setAlignment(Qt::AlignCenter);
    welcomeTitle_->setWordWrap(true);
    welcomeTitle_->setStyleSheet("font-size:16px;font-weight:600;");
    messages_->insertWidget(0, welcomeTitle_, 1);
    right->addWidget(scroll_, 1);
    // The composer: one rounded card with the field, which grows with its text, and the
    // send button, round, at its foot.
    composeBar_ = new QWidget;
    composeBar_->setObjectName("chatComposerBar");
    auto composer = new QVBoxLayout(composeBar_);
    composer->setContentsMargins(20, 6, 20, 16);
    card_ = new QFrame;
    card_->setObjectName("chatCard");
    auto cardLayout = new QHBoxLayout(card_);
    cardLayout->setContentsMargins(10, 6, 6, 6);
    cardLayout->setSpacing(8);
    miniAppBtn_ = new QToolButton;
    miniAppBtn_->setObjectName("chatMiniAppButton");
    miniAppBtn_->setText(tr("Mini app…"));
    miniAppBtn_->setToolTip(tr("Send a mini app"));
    miniAppBtn_->setAccessibleName(tr("Mini app menu"));
    miniAppBtn_->setPopupMode(QToolButton::InstantPopup);
    miniAppBtn_->setAutoRaise(true);
    miniAppBtn_->setCursor(Qt::PointingHandCursor);
    miniAppMenu_ = new QMenu(miniAppBtn_);
    miniAppMenu_->setObjectName("chatMiniAppMenu");
    auto *pollAction = miniAppMenu_->addAction(tr("Poll"));
    connect(pollAction, &QAction::triggered, this, [this] {
        if (!contact_.isEmpty() && !identity_.isEmpty())
            emit sendBuiltinMiniAppRequested(identity_, QStringLiteral("poll"));
    });
    auto *chessAction = miniAppMenu_->addAction(tr("Chess"));
    connect(chessAction, &QAction::triggered, this, [this] {
        if (!contact_.isEmpty() && !identity_.isEmpty())
            emit sendBuiltinMiniAppRequested(identity_, QStringLiteral("chess"));
    });
    miniAppMenu_->addSeparator();
    auto *fromFileAction = miniAppMenu_->addAction(tr("From a file…"));
    connect(fromFileAction, &QAction::triggered, this, [this] {
        if (!contact_.isEmpty() && !identity_.isEmpty())
            emit sendMiniAppFileRequested(identity_);
    });
    openFolderAction_ = miniAppMenu_->addAction(tr("Open a mini app from a folder…"));
    openFolderAction_->setVisible(false);
    connect(openFolderAction_, &QAction::triggered, this,
            [this] { emit openMiniAppFolderRequested(); });
    miniAppBtn_->setMenu(miniAppMenu_);
    cardLayout->addWidget(miniAppBtn_, 0, Qt::AlignBottom);
    input_ = new QPlainTextEdit;
    input_->setObjectName("chatComposer");
    input_->setFrameShape(QFrame::NoFrame);
    input_->document()->setDocumentMargin(0);
    input_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    input_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    input_->setPlaceholderText(tr("Write a message…"));
    input_->setAccessibleName(tr("Chat message"));
    input_->setToolTip(tr("Enter sends, Shift+Enter starts a new line"));
    input_->installEventFilter(this); // Enter sends, and the card shows the focus
    cardLayout->addWidget(input_, 1, Qt::AlignVCenter);
    send_ = new QPushButton;
    send_->setObjectName("chatSendButton");
    send_->setFixedSize(36, 36);
    send_->setIconSize(QSize(18, 18));
    send_->setCursor(Qt::PointingHandCursor);
    send_->setToolTip(tr("Send message"));
    send_->setAccessibleName(tr("Send message"));
    send_->setEnabled(false);
    cardLayout->addWidget(send_, 0, Qt::AlignBottom);
    composer->addWidget(card_);
    right->addWidget(composeBar_);
    layout->addWidget(conversation, 1);
    connect(input_, &QPlainTextEdit::textChanged, this, [this] { updateSend(); });
    connect(input_->document()->documentLayout(), &QAbstractTextDocumentLayout::documentSizeChanged,
            this, [this] { fitComposer(); });
    connect(send_, &QPushButton::clicked, this,
            [this] { emit sendRequested(identity_, input_->toPlainText()); });
    fitComposer();
    applyTheme();
    setConversation({}, {}, {}, {}, false);
}
void ChatsPane::setConversation(const QString &identity, const QString &identityLabel,
                                const QString &peer, const QString &peerLabel, bool showIdentity) {
    contact_ = peer;
    identity_ = identity;
    const qreal ratio = devicePixelRatioF();
    title_->setText(peer.isEmpty()        ? tr("Your conversations")
                    : peerLabel.isEmpty() ? peer
                                          : peerLabel);
    address_->setText(peer);
    address_->setVisible(!peer.isEmpty());
    avatar_->setVisible(!peer.isEmpty());
    if (!peer.isEmpty())
        avatar_->setPixmap(addressPixmap(peer, 32, ratio));
    else
        avatar_->clear();
    const auto name = identityLabel.isEmpty() ? identity : identityLabel;
    identityName_->setText(name);
    if (!identity.isEmpty())
        identityIcon_->setPixmap(addressPixmap(identity, 18, ratio));
    identityChip_->setToolTip("<b>" + name.toHtmlEscaped() + "</b><pre>" +
                              identity.toHtmlEscaped() + "</pre>");
    identityChip_->setVisible(showIdentity && !identity.isEmpty() && !peer.isEmpty());
    welcomeTitle_->setText(peer.isEmpty() ? tr("Select a chat, or start a new one")
                                          : tr("No chat messages yet"));
    composeBar_->setVisible(!peer.isEmpty());
    card_->setEnabled(!identity.isEmpty());
    setPeerOffers(false, false); // the last peer's were for them: the window says again
    updateSend();
}
void ChatsPane::setPeerOffers(bool add, bool ask, bool asking) {
    const bool peer = !contact_.isEmpty();
    addContact_->setVisible(peer && add);
    askNickname_->setVisible(peer && ask);
    askNickname_->setEnabled(!asking);
    askNickname_->setToolTip(askNicknameTip(asking));
    askNickname_->setAccessibleName(askNickname_->toolTip());
}
QString ChatsPane::askNicknameTip(bool asking) {
    return asking ? tr("Asked a nickbot. The answer takes a few minutes.")
                  : tr("Ask a nickbot for this person's nickname");
}
QString ChatsPane::contact() const {
    return contact_;
}
QString ChatsPane::identity() const {
    return identity_;
}
void ChatsPane::clearComposer() {
    input_->clear();
}
void ChatsPane::focusComposer() {
    input_->setFocus();
}
void ChatsPane::updateSend() {
    send_->setEnabled(!contact_.isEmpty() && !identity_.isEmpty() &&
                      !input_->toPlainText().trimmed().isEmpty());
}
// The field is as tall as its text (as the layout has it: a line is not always the font's
// line spacing), up to six lines; more scrolls, and only then is there a scrollbar.
void ChatsPane::fitComposer() {
    const auto layout = input_->document()->documentLayout();
    int text = 0;
    for (auto block = input_->document()->begin(); block.isValid(); block = block.next())
        text += qCeil(layout->blockBoundingRect(block).height());
    const int line = input_->fontMetrics().lineSpacing();
    input_->setFixedHeight(qBound(line, text, 6 * line));
    input_->setVerticalScrollBarPolicy(text > 6 * line ? Qt::ScrollBarAsNeeded
                                                       : Qt::ScrollBarAlwaysOff);
}
// The card takes the accent while its field has the focus. A style sheet reads a property,
// not a state, so the style is told when it changes.
void ChatsPane::showFocus(bool focused) {
    card_->setProperty("focused", focused);
    card_->style()->unpolish(card_);
    card_->style()->polish(card_);
}
// Enter sends, as in a chat; Shift+Enter is the line break. With nothing to send, Enter
// does nothing: it would only leave a blank line before the text.
bool ChatsPane::eventFilter(QObject *watched, QEvent *event) {
    if (watched == input_) {
        if (event->type() == QEvent::FocusIn) {
            showFocus(true);
        } else if (event->type() == QEvent::FocusOut) {
            showFocus(false);
        } else if (event->type() == QEvent::KeyPress) {
            const auto key = static_cast<QKeyEvent *>(event);
            if ((key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) &&
                !(key->modifiers() & Qt::ShiftModifier)) {
                if (send_->isEnabled())
                    send_->click();
                return true;
            }
        }
    }
    return QWidget::eventFilter(watched, event);
}
// A bubble's tick: how far a message of ours has got, a small picture with its meaning as
// the tooltip; a message received has none.
void ChatsPane::setTick(Row &row) {
    const bool outgoing = row.data.value("outgoing").toBool();
    const auto tick = outgoing ? chatTickFor(row.data.value("state").toString()) : ChatTick::None;
    if (tick == ChatTick::None) {
        delete row.tick;
        row.tick = nullptr;
        return;
    }
    if (!row.tick) {
        row.tick = new QLabel(row.bubble);
        row.tick->setObjectName("chatTick");
        row.footer->addWidget(row.tick);
        row.tick->show();
    }
    row.tick->setProperty("tick", tickName(tick));
    row.tick->setToolTip(tickText(tick));
    row.tick->setPixmap(tickPixmap(tick, tickColor(tick, dark_), 14, devicePixelRatioF()));
}
ChatsPane::Row ChatsPane::makeRow(const QVariantMap &item) {
    Row row;
    row.id = item.value("id").toString();
    row.data = item;
    const bool outgoing = item.value("outgoing").toBool();
    // Made under the thread it goes into: moved there afterwards, every widget of the bubble
    // would be styled twice.
    row.widget = new QWidget(scroll_->widget());
    auto rowLayout = new QHBoxLayout(row.widget);
    rowLayout->setContentsMargins(0, 0, 0, 0);
    if (outgoing) rowLayout->addStretch(1);
    // The bubble's colour and its time's are the pane's style sheet's (applyTheme): a style
    // sheet of its own on every bubble would be styled again for each of its widgets.
    auto bubble = new QWidget(row.widget);
    row.bubble = bubble;
    bubble->setObjectName(outgoing ? "outgoingChatBubble" : "incomingChatBubble");
    bubble->setMaximumWidth(560);
    auto bubbleLayout = new QVBoxLayout(bubble);
    bubbleLayout->setContentsMargins(12, 8, 12, 8);
    const auto bodyText = item.value("body").toString();
    const auto json = item.value("json").toString();
    const auto miniApp = item.value("miniapp").toMap();
    const bool hasMiniApp = !miniApp.isEmpty();
    const auto card = (!outgoing && !hasMiniApp && !json.isEmpty())
                          ? bmc::parseCardFromTrailer(json.toStdString())
                          : std::nullopt;
    if (hasMiniApp) {
        const QString instId = miniApp.value("instanceId").toString();
        const QString appName = miniApp.value("name").toString();
        const QString appVer = miniApp.value("version").toString();
        const bool needsNewer = miniApp.value("needsNewer").toBool();
        const bool opened = miniApp.value("opened").toBool();
        const bool unread = miniApp.value("unread").toBool();
        const bool full = miniApp.value("full").toBool();
        const QString appError = miniApp.value("error").toString();

        auto *header = new QHBoxLayout;
        header->setContentsMargins(0, 0, 0, 4);
        header->setSpacing(6);
        const QByteArray iconBytes = miniApp.value("iconBytes").toByteArray();
        if (!iconBytes.isEmpty()) {
            const QImage img = decodeCardImage(iconBytes);
            if (!img.isNull()) {
                auto *ico = new QLabel(bubble);
                ico->setObjectName("miniAppIcon");
                ico->setPixmap(QPixmap::fromImage(img).scaled(20, 20, Qt::KeepAspectRatio,
                                                              Qt::SmoothTransformation));
                header->addWidget(ico);
            }
        }
        auto *title = new QLabel(appVer.isEmpty() ? appName : appName + " " + appVer, bubble);
        title->setObjectName("miniAppTitle");
        header->addWidget(title);
        if (unread) {
            auto *dot = new QLabel(QStringLiteral("●"), bubble);
            dot->setObjectName("miniAppUnreadDot");
            dot->setToolTip(tr("Updated"));
            dot->setAccessibleName(tr("Mini app updated"));
            header->addWidget(dot);
        }
        header->addStretch(1);
        auto *delBtn = new QToolButton(bubble);
        delBtn->setObjectName("miniAppDeleteButton");
        delBtn->setText(QStringLiteral("×"));
        delBtn->setToolTip(tr("Delete mini app"));
        delBtn->setAccessibleName(tr("Delete mini app"));
        delBtn->setAutoRaise(true);
        delBtn->setCursor(Qt::PointingHandCursor);
        const QString msgId = row.id;
        connect(delBtn, &QToolButton::clicked, this,
                [this, msgId] { emit deleteMiniAppRequested(msgId); });
        header->addWidget(delBtn);
        bubbleLayout->addLayout(header);

        if (needsNewer) {
            auto *newer = new QLabel(tr("Needs a newer ynotbit"), bubble);
            newer->setObjectName("miniAppNeedsNewer");
            newer->setWordWrap(true);
            bubbleLayout->addWidget(newer);
        } else if (!opened) {
            auto *box = new QFrame(bubble);
            box->setObjectName("miniAppPlaceholder");
            auto *v = new QVBoxLayout(box);
            v->setContentsMargins(10, 8, 10, 8);
            v->setSpacing(6);
            const QString meta =
                tr("%1 · from %2")
                    .arg(QLocale().formattedDataSize(miniApp.value("sizeBytes").toLongLong()),
                         miniApp.value("sender").toString());
            auto *metaLbl = new QLabel(meta, box);
            metaLbl->setObjectName("miniAppMeta");
            metaLbl->setWordWrap(true);
            v->addWidget(metaLbl);
            if (!miniApp.value("senderIsContact").toBool()) {
                auto *warn = new QLabel(tr("From someone not in your contacts"), box);
                warn->setObjectName("miniAppStrangerWarning");
                warn->setWordWrap(true);
                v->addWidget(warn);
            }
            auto *openBtn = new QPushButton(tr("Open"), box);
            openBtn->setObjectName("miniAppOpenButton");
            openBtn->setCursor(Qt::PointingHandCursor);
            openBtn->setAccessibleName(tr("Open %1").arg(appName));
            connect(openBtn, &QPushButton::clicked, this,
                    [this, instId] { emit openMiniAppRequested(instId); });
            v->addWidget(openBtn, 0, Qt::AlignLeft);
            bubbleLayout->addWidget(box);
        } else {
            if (full) {
                auto *fullLbl =
                    new QLabel(tr("This app is full and accepts no more updates."), bubble);
                fullLbl->setObjectName("miniAppFullNotice");
                fullLbl->setWordWrap(true);
                bubbleLayout->addWidget(fullLbl);
            }
            if (!appError.isEmpty()) {
                auto *errLbl = new QLabel(appError, bubble);
                errLbl->setObjectName("miniAppError");
                errLbl->setWordWrap(true);
                bubbleLayout->addWidget(errLbl);
            }
            const QString lastCard = miniApp.value("lastCard").toString();
            if (const auto parsed = bmc::parseCard(lastCard.toStdString())) {
                auto *cardView = new CardView(bubble);
                cardView->setDark(dark_);
                if (assetLoader_) {
                    auto loader = assetLoader_;
                    cardView->setAssetLoader([loader, instId](const QString &assetPath) {
                        return loader(instId, assetPath);
                    });
                }
                cardView->setCard(*parsed.card);
                connect(cardView, &CardView::linkClicked, this, &ChatsPane::linkClicked);
                connect(cardView, &CardView::buttonClicked, this,
                        [this, instId](const QString &, const QString &buttonId, const QString &,
                                       const QVariantMap &values) {
                            emit miniAppEventRequested(
                                instId, {{"type", "button"}, {"id", buttonId}, {"values", values}});
                        });
                connect(cardView, &CardView::boardClicked, this,
                        [this, instId](const QString &, const QString &boardId, int cell,
                                       const QString &, const QVariantMap &values) {
                            emit miniAppEventRequested(instId, {{"type", "board"},
                                                                {"id", boardId},
                                                                {"cell", cell},
                                                                {"values", values}});
                        });
                bubbleLayout->addWidget(cardView);
            }
        }
    } else if (!bodyText.trimmed().isEmpty() || !card) {
        auto body = new BodyLabel(bodyText, bubble);
        // A stranger's link: the window asks before opening one, as for a letter.
        connect(body, &QLabel::linkActivated, this,
                [this](const QString &link) { emit linkClicked(QUrl(link)); });
        bubbleLayout->addWidget(body);
    }
    if (card) {
        auto cardView = new CardView(bubble);
        cardView->setDark(dark_);
        cardView->setCard(*card);
        connect(cardView, &CardView::linkClicked, this, &ChatsPane::linkClicked);
        connect(cardView, &CardView::buttonClicked, this,
                [this, cardView](const QString &cardId, const QString &buttonId,
                                 const QString &buttonText, const QVariantMap &) {
                    if (contact_.isEmpty() || identity_.isEmpty())
                        return;
                    const auto reply =
                        bmc::formatCardButtonReply(cardId.toStdString(), buttonId.toStdString(),
                                                   buttonText.toStdString(), cardView->bmcValues());
                    emit cardReplyRequested(identity_, QString::fromStdString(reply));
                });
        connect(cardView, &CardView::boardClicked, this,
                [this, cardView](const QString &cardId, const QString &boardId, int cell,
                                 const QString &label, const QVariantMap &) {
                    if (contact_.isEmpty() || identity_.isEmpty())
                        return;
                    const auto reply =
                        bmc::formatCardBoardReply(cardId.toStdString(), boardId.toStdString(), cell,
                                                  label.toStdString(), cardView->bmcValues());
                    emit cardReplyRequested(identity_, QString::fromStdString(reply));
                });
        bubbleLayout->addWidget(cardView);
    }
    // Under the text, at the right: its time, and for ours how far it has got.
    row.footer = new QHBoxLayout;
    row.footer->setContentsMargins(0, 0, 0, 0);
    row.footer->setSpacing(4);
    row.footer->addStretch(1);
    // A bot's reply carries its JSON: one click copies it, with indents.
    if (!json.isEmpty() && !hasMiniApp) {
        auto copy = new QToolButton(bubble);
        copy->setObjectName("chatJsonButton");
        copy->setText("{ }");
        copy->setToolTip(tr("Copy JSON"));
        copy->setAccessibleName(tr("Copy JSON"));
        copy->setAutoRaise(true);
        copy->setCursor(Qt::PointingHandCursor);
        connect(copy, &QToolButton::clicked, copy, [copy, json] {
            QApplication::clipboard()->setText(
                QString::fromStdString(bmc::indentJson(json.toStdString())));
            copy->setToolTip(tr("Copied"));
            QToolTip::showText(copy->mapToGlobal(QPoint(0, copy->height())), tr("Copied"), copy);
            QTimer::singleShot(1500, copy, [copy] { copy->setToolTip(tr("Copy JSON")); });
        });
        row.footer->addWidget(copy);
    }
    auto details = new QLabel(messageTime(item.value("received").toLongLong()), bubble);
    details->setObjectName("chatDetails");
    row.footer->addWidget(details);
    setTick(row);
    bubbleLayout->addLayout(row.footer);
    rowLayout->addWidget(bubble);
    if (!outgoing) rowLayout->addStretch(1);
    return row;
}
// Puts the messages' bubbles in at the given place, above or below the others. The layout
// is held back until all are in, and lays them out once: laid out after each, the text of
// every bubble would be laid out again and again.
void ChatsPane::insertRows(int index, const QVariantList &items) {
    messages_->setEnabled(false);
    for (const auto &value : items) {
        auto row = makeRow(value.toMap());
        messages_->insertWidget(index, row.widget);
        // A layout shows a new widget only later, and a hidden one takes no room: a layout
        // pass in between would see a shorter conversation, and the bar with it.
        row.widget->show();
        rows_.insert(index++, row);
    }
    messages_->setEnabled(true);
    messages_->activate();
}
// Every bubble made anew: another conversation, or the theme's colours.
void ChatsPane::rebuild(const QVariantList &messages) {
    while (messages_->count() > 1) {
        auto item = messages_->takeAt(0);
        if (item->widget() != welcomeTitle_) delete item->widget();
        delete item;
    }
    rows_.clear();
    if (welcomeTitle_->parentWidget() != scroll_->widget())
        welcomeTitle_->setParent(scroll_->widget());
    welcomeTitle_->setVisible(messages.isEmpty());
    if (messages.isEmpty()) {
        messages_->insertWidget(0, welcomeTitle_, 1);
        return;
    }
    insertRows(0, messages);
    auto bar = scroll_->verticalScrollBar();
    if (atEnd_)
        bar->setValue(bar->maximum());
}
void ChatsPane::setMessages(const QVariantList &messages, bool hasOlder) {
    const bool sameThread = shownContact_ == contact_ && shownIdentity_ == identity_;
    hasOlder_ = hasOlder;
    // Asked for what it shows, in the same colours: nothing to redraw. A redraw
    // would drop a selection or the link under the pointer.
    if (sameThread && shownDark_ == dark_ && messages == shown_) {
        checkOlder();
        return;
    }
    // Where the bubbles shown sit among the messages: older ones may have come above them,
    // newer ones below, and one of ours may have moved on. These are made or changed alone;
    // what else differs, or no bubble at all, is a conversation to draw afresh.
    int start = -1;
    if (sameThread && shownDark_ == dark_ && !rows_.isEmpty()) {
        for (int i = 0; i < messages.size() && start < 0; ++i)
            if (messages[i].toMap().value("id").toString() == rows_.first().id)
                start = i;
        if (start >= 0 && start + rows_.size() > messages.size())
            start = -1;
        for (int i = 0; start >= 0 && i < rows_.size(); ++i) {
            const auto item = messages[start + i].toMap();
            const auto &was = rows_[i].data;
            if (item.value("id") != was.value("id") || item.value("body") != was.value("body") ||
                item.value("outgoing") != was.value("outgoing") ||
                item.value("received") != was.value("received") ||
                item.value("json") != was.value("json") ||
                item.value("miniapp") != was.value("miniapp"))
                start = -1;
        }
    }
    if (start < 0) {
        if (!sameThread)
            atEnd_ = true; // another conversation opens at its newest message
        rebuild(messages);
    } else {
        const int shownCount = rows_.size();
        for (int i = 0; i < shownCount; ++i) {
            const auto item = messages[start + i].toMap();
            if (item != rows_[i].data) {
                rows_[i].data = item;
                setTick(rows_[i]);
            }
        }
        if (start > 0) {
            // Older bubbles come in above the reader: the first one in view stays where it is.
            auto bar = scroll_->verticalScrollBar();
            QWidget *anchor = nullptr;
            int offset = 0;
            if (!atEnd_)
                for (const auto &row : rows_)
                    if (row.widget->geometry().bottom() > bar->value()) {
                        anchor = row.widget;
                        offset = anchor->y() - bar->value();
                        break;
                    }
            insertRows(0, messages.mid(0, start));
            if (anchor) {
                // Until the area has been told the new height, the bubbles are squeezed into the
                // old one: let it know, then put the first one in view back where it was.
                QCoreApplication::sendPostedEvents(scroll_->widget(), QEvent::LayoutRequest);
                QCoreApplication::sendPostedEvents(scroll_->viewport(), QEvent::LayoutRequest);
                QCoreApplication::sendPostedEvents(scroll_, QEvent::LayoutRequest);
                bar->setValue(anchor->y() - offset);
            }
        }
        if (start + shownCount < messages.size())
            insertRows(rows_.size(), messages.mid(start + shownCount));
    }
    shown_ = messages;
    shownContact_ = contact_;
    shownIdentity_ = identity_;
    shownDark_ = dark_;
    askedOlder_ = false;
    checkOlder();
}
// Within two screens of the oldest message shown, and older ones kept: ask for them, once.
// Looked at a moment later, when the layout has come to rest and the bar says the truth.
void ChatsPane::checkOlder() {
    if (checkQueued_)
        return;
    checkQueued_ = true;
    QMetaObject::invokeMethod(
        this,
        [this] {
            checkQueued_ = false;
            auto bar = scroll_->verticalScrollBar();
            // A page not shown yet, or a layout not done, has a bar that says nothing: the
            // range changing once it is done asks again.
            auto content = scroll_->widget();
            if (!isVisible() || content->height() < messages_->totalHeightForWidth(content->width()))
                return;
            if (hasOlder_ && !askedOlder_ && !rows_.isEmpty() &&
                bar->value() - bar->minimum() < 2 * bar->pageStep()) {
                askedOlder_ = true;
                emit olderRequested();
            }
        },
        Qt::QueuedConnection);
}
// The card, the chip and the send button, in the window's own colours: a white field with
// a hairline, rounded, the accent on focus; the send button the accent, the window's
// colour on it (quiet when there is nothing to send).
void ChatsPane::applyTheme() {
    const auto t = tones(dark_);
    const auto sheet =
        QString("QFrame#chatCard{background:%1;border:1px solid %2;border-radius:14px;} "
                "QFrame#chatCard[focused=\"true\"]{border-color:%3;} "
                "QFrame#chatCard:disabled{background:transparent;} "
                "QPlainTextEdit#chatComposer{background:transparent;border:0;padding:0;} "
                "QPushButton#chatSendButton{background:%3;border:0;border-radius:18px;"
                "padding:0;} "
                "QPushButton#chatSendButton:hover{background:%4;} "
                "QPushButton#chatSendButton:disabled{background:%2;} "
                "QFrame#chatIdentity{background:transparent;border:1px solid %2;"
                "border-radius:13px;} "
                "QWidget#outgoingChatBubble{background:%5;border-radius:10px;} "
                "QWidget#incomingChatBubble{background:%6;border-radius:10px;} "
                "QLabel#chatDetails{color:palette(placeholder-text);font-size:11px;} "
                "QToolButton#chatJsonButton{color:palette(placeholder-text);font-size:11px;"
                "border:0;padding:0 4px;} "
                "QToolButton#chatJsonButton:hover{color:%3;} "
                "QToolButton#chatMiniAppButton{color:%3;border:0;padding:4px 8px;"
                "font-weight:600;} "
                "QToolButton#chatMiniAppButton::menu-indicator{image:none;} "
                "QLabel#miniAppTitle{font-weight:600;} "
                "QLabel#miniAppUnreadDot{color:%3;font-size:12px;} "
                "QFrame#miniAppPlaceholder{border:1px solid %2;border-radius:8px;} "
                "QLabel#miniAppMeta,QLabel#miniAppNeedsNewer,QLabel#miniAppFullNotice{"
                "color:palette(placeholder-text);font-size:12px;} "
                "QLabel#miniAppStrangerWarning,QLabel#miniAppError{color:%7;font-size:12px;} "
                "QPushButton#miniAppOpenButton{background:%3;color:%8;border:0;"
                "border-radius:6px;padding:5px 14px;font-weight:600;}")
            .arg(t.surface, t.border, t.accent, t.accentHover, dark_ ? "#174944" : "#def4ef",
                 dark_ ? "#30343c" : "#f2f3f5", dark_ ? "#ff8a80" : "#c62828", t.window);
    if (styleSheet() != sheet)
        setStyleSheet(sheet);
    const qreal ratio = devicePixelRatioF();
    const auto glyph = [&](const QString &color) {
        return materialIcon("sent", QColor(color)).pixmap(QSize(18, 18), ratio);
    };
    QIcon icon;
    icon.addPixmap(glyph(t.window), QIcon::Normal);
    icon.addPixmap(glyph(t.muted), QIcon::Disabled);
    send_->setIcon(icon);
    addContact_->setIcon(materialIcon("personAdd", iconColor(dark_)));
    askNickname_->setIcon(materialIcon("question", iconColor(dark_)));
}
void ChatsPane::setDark(bool dark) {
    const bool changed = dark != dark_;
    dark_ = dark;
    applyTheme();
    if (changed)
        setMessages(shown_); // the bubbles' colours
}
void ChatsPane::setMiniAppAssetLoader(MiniAppAssetLoader loader) {
    assetLoader_ = std::move(loader);
}
void ChatsPane::setDeveloperMode(bool on) {
    developerMode_ = on;
    if (openFolderAction_)
        openFolderAction_->setVisible(on);
}
} // namespace bm
