#include "card_view.h"
#include <QBuffer>
#include <QButtonGroup>
#include <QCheckBox>
#include <QFileDialog>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QImageReader>
#include <QImageWriter>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPainter>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QRadioButton>
#include <QTextDocument>
#include <QTextFrame>
#include <QTextTable>
#include <QVBoxLayout>
#include <QtMath>

namespace bm {
namespace {
// Maximum inner width of a 560 px chat bubble after its 12 px left/right margins.
constexpr int kMaxCardWidth = 536;
constexpr int kMaxBoardCellPx = 48;
constexpr int kMinBoardCellPx = 16;

void loadCardMarkdown(QTextDocument &document, const QString &markdown) {
    QTextDocument::MarkdownFeatures features = QTextDocument::MarkdownDialectGitHub;
    features |= QTextDocument::MarkdownNoHTML;
    document.setMarkdown(markdown, features);
    for (QTextFrame *frame : document.rootFrame()->childFrames()) {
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
}

QByteArray readImageBytes(const std::string &src, const CardView::AssetLoader &assetLoader) {
    if (const auto data = bmc::parseCardDataUri(src))
        return QByteArray(reinterpret_cast<const char *>(data->bytes.data()),
                          qsizetype(data->bytes.size()));
    if (assetLoader && bmc::isCardAssetSrc(src))
        return assetLoader(QString::fromStdString(src.substr(6)));
    return {};
}
} // namespace

QColor cardPaletteColor(const QString &name, bool dark) {
    if (name == "text")
        return QColor(dark ? "#e7eef5" : "#1b2530");
    if (name == "muted")
        return QColor(dark ? "#a5b4c1" : "#586c7b");
    if (name == "accent")
        return QColor(dark ? "#73d8c7" : "#126d65");
    if (name == "good")
        return QColor(dark ? "#52c48c" : "#1b7f4b");
    if (name == "bad")
        return QColor(dark ? "#ff8a80" : "#c62828");
    if (name == "warn")
        return QColor(dark ? "#ffb74d" : "#b76e00");
    if (name == "light")
        return QColor(dark ? "#4a5562" : "#f4f1ea");
    if (name == "dark")
        return QColor(dark ? "#2c3540" : "#b58863");
    if (name == "c1")
        return QColor(dark ? "#60a5fa" : "#2563eb");
    if (name == "c2")
        return QColor(dark ? "#a78bfa" : "#7c3aed");
    if (name == "c3")
        return QColor(dark ? "#22d3ee" : "#0891b2");
    if (name == "c4")
        return QColor(dark ? "#34d399" : "#059669");
    if (name == "c5")
        return QColor(dark ? "#fbbf24" : "#d97706");
    if (name == "c6")
        return QColor(dark ? "#fb7185" : "#e11d48");
    if (name == "c7")
        return QColor(dark ? "#818cf8" : "#4f46e5");
    if (name == "c8")
        return QColor(dark ? "#94a3b8" : "#64748b");
    return {};
}

QImage decodeCardImage(const QByteArray &bytes) {
    if (bytes.isEmpty() || size_t(bytes.size()) > bmc::kCardMaxImageBytes)
        return {};
    QBuffer buf;
    buf.setData(bytes);
    buf.open(QIODevice::ReadOnly);
    QImageReader reader(&buf);
    const QByteArray fmt = reader.format().toLower();
    if (fmt != "png" && fmt != "jpeg" && fmt != "jpg")
        return {};
    const QSize declared = reader.size();
    if (declared.isValid() &&
        (declared.width() <= 0 || declared.height() <= 0 ||
         declared.width() > bmc::kCardMaxImageDim || declared.height() > bmc::kCardMaxImageDim))
        return {};
    // 1024x1024 RGBA fits in 4 MiB; cap reader allocation tightly against decompression bombs.
    reader.setAllocationLimit(16);
    QImage image = reader.read();
    if (image.isNull() || image.width() > bmc::kCardMaxImageDim ||
        image.height() > bmc::kCardMaxImageDim)
        return {};
    return image;
}

QString encodePictureDataUri(const QString &filePath, int maxSide) {
    if (filePath.isEmpty())
        return {};
    maxSide = qBound(bmc::kCardMinPictureSize, maxSide, bmc::kCardMaxPictureSize);
    QImageReader reader(filePath);
    const QByteArray fmt = reader.format().toLower();
    if (fmt != "png" && fmt != "jpeg" && fmt != "jpg")
        return {};
    reader.setAutoTransform(true);
    reader.setAllocationLimit(64);
    QImage image = reader.read();
    if (image.isNull())
        return {};
    if (qMax(image.width(), image.height()) > maxSide)
        image = image.scaled(maxSide, maxSide, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    // Paint onto a fresh opaque RGB image so PNG transparency composites cleanly and zero
    // metadata (EXIF, GPS, text chunks) survives re-encoding.
    QImage clean(image.size(), QImage::Format_RGB32);
    clean.fill(Qt::white);
    {
        QPainter p(&clean);
        p.drawImage(0, 0, image);
    }
    QByteArray out;
    QBuffer buf(&out);
    buf.open(QIODevice::WriteOnly);
    QImageWriter writer(&buf, "jpeg");
    writer.setQuality(70);
    if (!writer.write(clean) || out.isEmpty() || size_t(out.size()) > bmc::kCardMaxImageBytes)
        return {};
    return QStringLiteral("data:image/jpeg;base64,") + QString::fromLatin1(out.toBase64());
}

CardBoardWidget::CardBoardWidget(const bmc::CardBlock &block, bool dark, AssetLoader assetLoader,
                                 QWidget *parent)
    : QWidget(parent), id_(QString::fromStdString(block.id)), cols_(block.cols),
      rows_(block.rowsCount), cells_(block.cells), dark_(dark) {
    setObjectName("cardBoard");
    setFocusPolicy(Qt::StrongFocus);
    setCursor(Qt::PointingHandCursor);
    setAccessibleName(tr("Board"));
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);

    pixmaps_.resize(cells_.size());
    for (size_t i = 0; i < cells_.size(); ++i) {
        if (!cells_[i].img.empty()) {
            const auto bytes = readImageBytes(cells_[i].img, assetLoader);
            const QImage img = decodeCardImage(bytes);
            if (!img.isNull())
                pixmaps_[i] = QPixmap::fromImage(img);
        }
    }
    for (size_t i = 0; i < cells_.size(); ++i) {
        if (cells_[i].tap) {
            focused_ = int(i);
            break;
        }
    }
}

void CardBoardWidget::setDark(bool dark) {
    if (dark_ == dark)
        return;
    dark_ = dark;
    update();
}

int CardBoardWidget::cellSize() const {
    if (cols_ <= 0)
        return kMaxBoardCellPx;
    return qBound(kMinBoardCellPx, kMaxCardWidth / cols_, kMaxBoardCellPx);
}

QSize CardBoardWidget::sizeHint() const {
    const int s = cellSize();
    return {cols_ * s + 2, rows_ * s + 2};
}

QSize CardBoardWidget::minimumSizeHint() const {
    return sizeHint();
}

QString CardBoardWidget::labelForCell(int index) const {
    if (index >= 0 && size_t(index) < cells_.size()) {
        const auto text = QString::fromStdString(cells_[size_t(index)].text).trimmed();
        if (!text.isEmpty())
            return text;
    }
    const int col = cols_ > 0 ? index % cols_ : 0;
    const int row = cols_ > 0 ? index / cols_ : 0;
    return QString("%1,%2").arg(col + 1).arg(row + 1);
}

int CardBoardWidget::cellAt(const QPoint &pos) const {
    const int s = cellSize();
    const int col = (pos.x() - 1) / s;
    const int row = (pos.y() - 1) / s;
    if (col < 0 || col >= cols_ || row < 0 || row >= rows_)
        return -1;
    return row * cols_ + col;
}

void CardBoardWidget::activateCell(int index) {
    if (index < 0 || size_t(index) >= cells_.size())
        return;
    if (!cells_[size_t(index)].tap)
        return;
    emit cellActivated(index, labelForCell(index));
}

void CardBoardWidget::paintEvent(QPaintEvent *) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const int s = cellSize();
    const QColor borderColor = dark_ ? QColor("#354553") : QColor("#cfd8df");
    const QColor defaultBg = dark_ ? QColor("#252d36") : QColor("#ffffff");
    const QColor defaultFg = cardPaletteColor("text", dark_);
    const QColor accent = cardPaletteColor("accent", dark_);

    QFont font = this->font();
    font.setPixelSize(qMax(11, qRound(s * 0.52)));
    p.setFont(font);

    for (int r = 0; r < rows_; ++r) {
        for (int c = 0; c < cols_; ++c) {
            const int idx = r * cols_ + c;
            const auto &cell = cells_[size_t(idx)];
            const QRect rect(1 + c * s, 1 + r * s, s, s);
            QColor bg = cell.bg.empty() ? defaultBg
                                        : cardPaletteColor(QString::fromStdString(cell.bg), dark_);
            if (!bg.isValid())
                bg = defaultBg;
            p.fillRect(rect, bg);

            if (cell.mark) {
                QColor hl = accent;
                hl.setAlpha(dark_ ? 80 : 65);
                p.fillRect(rect, hl);
            }

            if (!pixmaps_[size_t(idx)].isNull()) {
                const QRect imgRect = rect.adjusted(3, 3, -3, -3);
                const QPixmap scaled = pixmaps_[size_t(idx)].scaled(
                    imgRect.size(), Qt::KeepAspectRatio, Qt::SmoothTransformation);
                const QPoint topLeft(imgRect.x() + (imgRect.width() - scaled.width()) / 2,
                                     imgRect.y() + (imgRect.height() - scaled.height()) / 2);
                p.drawPixmap(topLeft, scaled);
            } else if (!cell.text.empty()) {
                QColor fg = cell.fg.empty()
                                ? defaultFg
                                : cardPaletteColor(QString::fromStdString(cell.fg), dark_);
                if (!fg.isValid())
                    fg = defaultFg;
                p.setPen(fg);
                p.drawText(rect, Qt::AlignCenter, QString::fromStdString(cell.text));
            }

            p.setPen(QPen(borderColor, 1));
            p.drawRect(rect);

            if (cell.mark) {
                p.setPen(QPen(accent, 2));
                p.drawRect(rect.adjusted(1, 1, -1, -1));
            }
            if (hasFocus() && idx == focused_) {
                p.setPen(QPen(accent, 2, Qt::DashLine));
                p.drawRect(rect.adjusted(2, 2, -2, -2));
            }
        }
    }
}

void CardBoardWidget::mousePressEvent(QMouseEvent *event) {
    if (event->button() != Qt::LeftButton) {
        QWidget::mousePressEvent(event);
        return;
    }
    const int idx = cellAt(event->pos());
    if (idx >= 0) {
        focused_ = idx;
        setFocus(Qt::MouseFocusReason);
        update();
        activateCell(idx);
    }
}

void CardBoardWidget::keyPressEvent(QKeyEvent *event) {
    if (cols_ <= 0 || rows_ <= 0) {
        QWidget::keyPressEvent(event);
        return;
    }
    int col = focused_ % cols_;
    int row = focused_ / cols_;
    switch (event->key()) {
    case Qt::Key_Left:
        if (col > 0)
            --col;
        focused_ = row * cols_ + col;
        update();
        return;
    case Qt::Key_Right:
        if (col + 1 < cols_)
            ++col;
        focused_ = row * cols_ + col;
        update();
        return;
    case Qt::Key_Up:
        if (row > 0)
            --row;
        focused_ = row * cols_ + col;
        update();
        return;
    case Qt::Key_Down:
        if (row + 1 < rows_)
            ++row;
        focused_ = row * cols_ + col;
        update();
        return;
    case Qt::Key_Return:
    case Qt::Key_Enter:
    case Qt::Key_Space:
        activateCell(focused_);
        return;
    default:
        QWidget::keyPressEvent(event);
    }
}

CardView::CardView(QWidget *parent) : QWidget(parent) {
    setObjectName("cardView");
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
    layout_ = new QVBoxLayout(this);
    layout_->setContentsMargins(0, 6, 0, 2);
    layout_->setSpacing(8);
    applyTheme();
}

void CardView::setCard(const bmc::Card &card) {
    card_ = card;
    hasCard_ = true;
    rebuild();
}

void CardView::setDark(bool dark) {
    if (dark_ == dark)
        return;
    dark_ = dark;
    applyTheme();
    for (auto *board : boards_)
        board->setDark(dark_);
}

void CardView::setAssetLoader(AssetLoader loader) {
    assetLoader_ = std::move(loader);
    if (hasCard_)
        rebuild();
}

void CardView::setPicturePicker(PicturePicker picker) {
    picturePicker_ = std::move(picker);
}

QVariantMap CardView::values() const {
    return savedValues_;
}

void CardView::setValues(const QVariantMap &values) {
    savedValues_ = values;
    if (hasCard_)
        rebuild();
}

std::map<std::string, bmc::json::Value> CardView::bmcValues() const {
    std::map<std::string, bmc::json::Value> out;
    for (auto it = savedValues_.cbegin(); it != savedValues_.cend(); ++it) {
        const std::string key = it.key().toStdString();
        const QVariant &v = it.value();
        if (v.typeId() == QMetaType::Bool) {
            out.emplace(key, bmc::json::Value::makeBool(v.toBool()));
        } else if (v.typeId() == QMetaType::QStringList) {
            std::vector<bmc::json::Value> items;
            for (const auto &s : v.toStringList())
                items.push_back(bmc::json::Value::makeString(s.toStdString()));
            out.emplace(key, bmc::json::Value::makeArray(std::move(items)));
        } else {
            out.emplace(key, bmc::json::Value::makeString(v.toString().toStdString()));
        }
    }
    return out;
}

QPixmap CardView::loadPixmap(const std::string &src) const {
    const auto bytes = readImageBytes(src, assetLoader_);
    const QImage img = decodeCardImage(bytes);
    return img.isNull() ? QPixmap() : QPixmap::fromImage(img);
}

void CardView::rebuild() {
    boards_.clear();
    while (auto *item = layout_->takeAt(0)) {
        if (auto *w = item->widget())
            delete w;
        delete item;
    }
    if (!hasCard_)
        return;

    for (const auto &block : card_.blocks) {
        if (auto *w = buildBlock(block, this))
            layout_->addWidget(w);
    }

    if (card_.hasUnknown) {
        auto *notice =
            new QLabel(tr("Part of this card requires a newer version of ynotbit."), this);
        notice->setObjectName("cardUnknownNotice");
        notice->setWordWrap(true);
        notice->setAccessibleName(notice->text());
        layout_->addWidget(notice);
    }
    applyTheme();
}

QWidget *CardView::buildBlock(const bmc::CardBlock &block, QWidget *parent) {
    const QString cardId = QString::fromStdString(card_.id);

    switch (block.type) {
    case bmc::CardBlockType::Text: {
        QTextDocument doc;
        loadCardMarkdown(doc, QString::fromStdString(block.text));
        auto *label = new QLabel(doc.toHtml(), parent);
        label->setObjectName("cardText");
        label->setTextFormat(Qt::RichText);
        label->setWordWrap(true);
        label->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::LinksAccessibleByMouse);
        const QString plain = doc.toPlainText().simplified();
        label->setAccessibleName(plain.isEmpty() ? tr("Text") : plain);
        connect(label, &QLabel::linkActivated, this,
                [this](const QString &link) { emit linkClicked(QUrl(link)); });
        return label;
    }

    case bmc::CardBlockType::Image: {
        auto *label = new QLabel(parent);
        label->setObjectName("cardImage");
        const QString alt = QString::fromStdString(block.alt);
        label->setAccessibleName(alt.isEmpty() ? tr("Image") : alt);
        if (!alt.isEmpty())
            label->setToolTip(alt);
        const QPixmap pm = loadPixmap(block.src);
        if (!pm.isNull()) {
            const int naturalMax = qMax(pm.width(), pm.height());
            const int target = qMin(block.size > 0 ? block.size : naturalMax, kMaxCardWidth);
            if (naturalMax > target || (block.size > 0 && naturalMax != target)) {
                label->setPixmap(
                    pm.scaled(target, target, Qt::KeepAspectRatio, Qt::SmoothTransformation));
            } else {
                label->setPixmap(pm);
            }
        } else {
            label->setText(alt.isEmpty() ? tr("Image could not be loaded") : alt);
            label->setWordWrap(true);
        }
        return label;
    }

    case bmc::CardBlockType::Table: {
        auto *frame = new QFrame(parent);
        frame->setObjectName("cardTable");
        frame->setAccessibleName(tr("Table"));
        auto *grid = new QGridLayout(frame);
        grid->setContentsMargins(0, 0, 0, 0);
        grid->setSpacing(0);
        int rowIdx = 0;
        if (!block.header.empty()) {
            for (size_t c = 0; c < block.header.size(); ++c) {
                auto *cell = new QLabel(QString::fromStdString(block.header[c]), frame);
                cell->setObjectName("cardTableHeader");
                cell->setWordWrap(true);
                cell->setTextInteractionFlags(Qt::TextSelectableByMouse);
                grid->addWidget(cell, rowIdx, int(c));
            }
            ++rowIdx;
        }
        for (const auto &row : block.rows) {
            for (size_t c = 0; c < row.size(); ++c) {
                auto *cell = new QLabel(QString::fromStdString(row[c]), frame);
                cell->setObjectName("cardTableCell");
                cell->setWordWrap(true);
                cell->setTextInteractionFlags(Qt::TextSelectableByMouse);
                grid->addWidget(cell, rowIdx, int(c));
            }
            ++rowIdx;
        }
        return frame;
    }

    case bmc::CardBlockType::Bar: {
        auto *box = new QWidget(parent);
        box->setObjectName("cardBar");
        auto *v = new QVBoxLayout(box);
        v->setContentsMargins(0, 0, 0, 0);
        v->setSpacing(3);
        const QString lblText = QString::fromStdString(block.label);
        if (!lblText.isEmpty()) {
            auto *lbl = new QLabel(lblText, box);
            lbl->setObjectName("cardLabel");
            lbl->setWordWrap(true);
            v->addWidget(lbl);
        }
        auto *bar = new QProgressBar(box);
        bar->setObjectName("cardProgressBar");
        bar->setRange(0, 1000);
        const double ratio = block.max > 0 ? qBound(0.0, block.value / block.max, 1.0) : 0.0;
        bar->setValue(qRound(ratio * 1000.0));
        bar->setTextVisible(false);
        bar->setFixedHeight(10);
        bar->setAccessibleName(lblText.isEmpty() ? tr("Progress") : lblText);
        v->addWidget(bar);
        return box;
    }

    case bmc::CardBlockType::Field: {
        auto *box = new QWidget(parent);
        box->setObjectName("cardField");
        auto *v = new QVBoxLayout(box);
        v->setContentsMargins(0, 0, 0, 0);
        v->setSpacing(4);
        const QString id = QString::fromStdString(block.id);
        const QString lblText = QString::fromStdString(block.label);
        const QString a11y = lblText.isEmpty() ? id : lblText;
        if (!lblText.isEmpty()) {
            auto *lbl = new QLabel(lblText, box);
            lbl->setObjectName("cardLabel");
            lbl->setWordWrap(true);
            v->addWidget(lbl);
        }
        QString initial;
        if (!block.reset && savedValues_.contains(id))
            initial = savedValues_.value(id).toString();
        else
            initial = QString::fromStdString(block.stringValue);
        if (block.maxChars > 0 && initial.size() > block.maxChars)
            initial.truncate(block.maxChars);
        savedValues_[id] = initial;

        if (block.lines <= 1) {
            auto *edit = new QLineEdit(initial, box);
            edit->setObjectName("cardFieldLine");
            edit->setProperty("cardFieldId", id);
            edit->setAccessibleName(a11y);
            if (block.maxChars > 0)
                edit->setMaxLength(block.maxChars);
            connect(edit, &QLineEdit::textChanged, this,
                    [this, id](const QString &t) { savedValues_[id] = t; });
            v->addWidget(edit);
        } else {
            auto *edit = new QPlainTextEdit(initial, box);
            edit->setObjectName("cardFieldMulti");
            edit->setProperty("cardFieldId", id);
            edit->setAccessibleName(a11y);
            const int linePx = edit->fontMetrics().lineSpacing();
            edit->setFixedHeight(linePx * block.lines + 14);
            const int maxChars = block.maxChars;
            connect(edit, &QPlainTextEdit::textChanged, this, [this, edit, id, maxChars] {
                QString t = edit->toPlainText();
                if (maxChars > 0 && t.size() > maxChars) {
                    t.truncate(maxChars);
                    QSignalBlocker blocker(edit);
                    edit->setPlainText(t);
                    auto cursor = edit->textCursor();
                    cursor.movePosition(QTextCursor::End);
                    edit->setTextCursor(cursor);
                }
                savedValues_[id] = t;
            });
            v->addWidget(edit);
        }
        return box;
    }

    case bmc::CardBlockType::Choice: {
        auto *box = new QWidget(parent);
        box->setObjectName("cardChoice");
        auto *v = new QVBoxLayout(box);
        v->setContentsMargins(0, 0, 0, 0);
        v->setSpacing(4);
        const QString id = QString::fromStdString(block.id);
        const QString lblText = QString::fromStdString(block.label);
        if (!lblText.isEmpty()) {
            auto *lbl = new QLabel(lblText, box);
            lbl->setObjectName("cardLabel");
            lbl->setWordWrap(true);
            v->addWidget(lbl);
        }

        if (block.multi) {
            QStringList initial;
            if (!block.reset && savedValues_.contains(id)) {
                initial = savedValues_.value(id).toStringList();
            } else {
                for (const auto &s : block.listValue)
                    initial.append(QString::fromStdString(s));
            }
            savedValues_[id] = initial;
            for (const auto &opt : block.options) {
                const QString optId = QString::fromStdString(opt.id);
                const QString optText = QString::fromStdString(opt.text);
                auto *cb = new QCheckBox(optText, box);
                cb->setObjectName("cardChoiceCheck");
                cb->setProperty("cardChoiceId", id);
                cb->setProperty("cardOptionId", optId);
                cb->setAccessibleName(lblText.isEmpty() ? optText : lblText + ": " + optText);
                cb->setChecked(initial.contains(optId));
                connect(cb, &QCheckBox::toggled, this, [this, id, optId](bool checked) {
                    QStringList list = savedValues_.value(id).toStringList();
                    if (checked) {
                        if (!list.contains(optId))
                            list.append(optId);
                    } else {
                        list.removeAll(optId);
                    }
                    savedValues_[id] = list;
                });
                v->addWidget(cb);
            }
        } else {
            QString initial;
            if (!block.reset && savedValues_.contains(id))
                initial = savedValues_.value(id).toString();
            else
                initial = QString::fromStdString(block.stringValue);
            savedValues_[id] = initial;
            auto *group = new QButtonGroup(box);
            for (const auto &opt : block.options) {
                const QString optId = QString::fromStdString(opt.id);
                const QString optText = QString::fromStdString(opt.text);
                auto *rb = new QRadioButton(optText, box);
                rb->setObjectName("cardChoiceRadio");
                rb->setProperty("cardChoiceId", id);
                rb->setProperty("cardOptionId", optId);
                rb->setAccessibleName(lblText.isEmpty() ? optText : lblText + ": " + optText);
                rb->setChecked(optId == initial);
                group->addButton(rb);
                connect(rb, &QRadioButton::toggled, this, [this, id, optId](bool checked) {
                    if (checked)
                        savedValues_[id] = optId;
                });
                v->addWidget(rb);
            }
        }
        return box;
    }

    case bmc::CardBlockType::Check: {
        const QString id = QString::fromStdString(block.id);
        const QString text = QString::fromStdString(block.text);
        const bool initial = (!block.reset && savedValues_.contains(id))
                                 ? savedValues_.value(id).toBool()
                                 : block.boolValue;
        savedValues_[id] = initial;
        auto *cb = new QCheckBox(text, parent);
        cb->setObjectName("cardCheck");
        cb->setProperty("cardCheckId", id);
        cb->setAccessibleName(text.isEmpty() ? id : text);
        cb->setChecked(initial);
        connect(cb, &QCheckBox::toggled, this,
                [this, id](bool checked) { savedValues_[id] = checked; });
        return cb;
    }

    case bmc::CardBlockType::Picture: {
        auto *box = new QWidget(parent);
        box->setObjectName("cardPicture");
        auto *v = new QVBoxLayout(box);
        v->setContentsMargins(0, 0, 0, 0);
        v->setSpacing(6);
        const QString id = QString::fromStdString(block.id);
        const QString lblText = QString::fromStdString(block.label);
        if (!lblText.isEmpty()) {
            auto *lbl = new QLabel(lblText, box);
            lbl->setObjectName("cardLabel");
            lbl->setWordWrap(true);
            v->addWidget(lbl);
        }
        if (block.reset || !savedValues_.contains(id))
            savedValues_[id] = QString();

        auto *btn = new QPushButton(tr("Choose a picture…"), box);
        btn->setObjectName("cardPictureButton");
        btn->setProperty("cardPictureId", id);
        btn->setCursor(Qt::PointingHandCursor);
        btn->setAccessibleName(lblText.isEmpty() ? btn->text() : lblText + ": " + btn->text());
        v->addWidget(btn, 0, Qt::AlignLeft);

        auto *preview = new QLabel(box);
        preview->setObjectName("cardPicturePreview");
        preview->setAccessibleName(tr("Selected picture preview"));
        preview->hide();
        v->addWidget(preview, 0, Qt::AlignLeft);

        const auto updatePreview = [preview](const QString &uri) {
            if (uri.isEmpty()) {
                preview->clear();
                preview->hide();
                return;
            }
            if (const auto decoded = bmc::parseCardDataUri(uri.toStdString())) {
                const QImage img = decodeCardImage(
                    QByteArray(reinterpret_cast<const char *>(decoded->bytes.data()),
                               qsizetype(decoded->bytes.size())));
                if (!img.isNull()) {
                    preview->setPixmap(QPixmap::fromImage(img));
                    preview->show();
                    return;
                }
            }
            preview->hide();
        };
        updatePreview(savedValues_.value(id).toString());

        const int targetSize = block.size;
        connect(btn, &QPushButton::clicked, this, [this, id, targetSize, updatePreview] {
            QString path;
            if (picturePicker_) {
                path = picturePicker_(this);
            } else {
                path = QFileDialog::getOpenFileName(this, tr("Choose a picture"), {},
                                                    tr("Images (*.png *.jpg *.jpeg)"));
            }
            if (path.isEmpty())
                return;
            const QString uri = encodePictureDataUri(path, targetSize);
            if (!uri.isEmpty()) {
                savedValues_[id] = uri;
                updatePreview(uri);
            }
        });
        return box;
    }

    case bmc::CardBlockType::Button: {
        const QString id = QString::fromStdString(block.id);
        const QString text = QString::fromStdString(block.text);
        auto *btn = new QPushButton(text, parent);
        btn->setObjectName("cardButton");
        btn->setProperty("cardButtonId", id);
        btn->setProperty("cardButtonStyle", block.style == bmc::CardButtonStyle::Primary ? "primary"
                                            : block.style == bmc::CardButtonStyle::Danger
                                                ? "danger"
                                                : "normal");
        btn->setEnabled(block.enabled);
        btn->setCursor(block.enabled ? Qt::PointingHandCursor : Qt::ArrowCursor);
        btn->setAccessibleName(text);
        connect(btn, &QPushButton::clicked, this,
                [this, cardId, id, text] { emit buttonClicked(cardId, id, text, values()); });
        return btn;
    }

    case bmc::CardBlockType::Row: {
        auto *row = new QWidget(parent);
        row->setObjectName("cardRow");
        auto *h = new QHBoxLayout(row);
        h->setContentsMargins(0, 0, 0, 0);
        h->setSpacing(8);
        for (const auto &child : block.children) {
            if (auto *w = buildBlock(child, row))
                h->addWidget(w);
        }
        h->addStretch(1);
        return row;
    }

    case bmc::CardBlockType::Board: {
        const QString boardId = QString::fromStdString(block.id);
        auto *board = new CardBoardWidget(block, dark_, assetLoader_, parent);
        board->setProperty("cardBoardId", boardId);
        boards_.append(board);
        connect(board, &CardBoardWidget::cellActivated, this,
                [this, cardId, boardId](int cell, const QString &label) {
                    emit boardClicked(cardId, boardId, cell, label, values());
                });
        return board;
    }
    }
    return nullptr;
}

void CardView::applyTheme() {
    const QColor text = cardPaletteColor("text", dark_);
    const QColor muted = cardPaletteColor("muted", dark_);
    const QColor accent = cardPaletteColor("accent", dark_);
    const QColor danger = cardPaletteColor("bad", dark_);
    const QString border = dark_ ? "#3d4d5c" : "#cfd8df";
    const QString surface = dark_ ? "#1f2730" : "#ffffff";
    const QString headerBg = dark_ ? "#2a3542" : "#e8edf2";
    const QString primaryFg = dark_ ? "#141b23" : "#ffffff";
    const QString dangerFg = dark_ ? "#141b23" : "#ffffff";

    const QString sheet =
        QString("QLabel#cardLabel{font-weight:600;color:%1;} "
                "QLabel#cardUnknownNotice{color:%2;font-size:11px;font-style:italic;} "
                "QFrame#cardTable{border:1px solid %3;border-radius:4px;} "
                "QLabel#cardTableHeader{background:%4;font-weight:600;padding:4px 8px;"
                "border-bottom:1px solid %3;border-right:1px solid %3;} "
                "QLabel#cardTableCell{padding:4px 8px;border-bottom:1px solid %3;"
                "border-right:1px solid %3;} "
                "QProgressBar#cardProgressBar{border:1px solid %3;border-radius:5px;"
                "background:%5;} "
                "QProgressBar#cardProgressBar::chunk{background:%6;border-radius:4px;} "
                "QLineEdit#cardFieldLine,QPlainTextEdit#cardFieldMulti{background:%5;"
                "border:1px solid %3;border-radius:6px;padding:4px 6px;} "
                "QPushButton#cardButton,QPushButton#cardPictureButton{background:%5;"
                "color:%1;border:1px solid %3;border-radius:6px;padding:5px 12px;} "
                "QPushButton#cardButton:hover,QPushButton#cardPictureButton:hover{"
                "border-color:%6;} "
                "QPushButton#cardButton:disabled{color:%2;} "
                "QPushButton#cardButton[cardButtonStyle=\"primary\"]{background:%6;"
                "color:%7;border-color:%6;font-weight:600;} "
                "QPushButton#cardButton[cardButtonStyle=\"danger\"]{background:%8;"
                "color:%9;border-color:%8;font-weight:600;}")
            .arg(text.name(), muted.name(), border, headerBg, surface, accent.name(), primaryFg,
                 danger.name(), dangerFg);
    if (styleSheet() != sheet)
        setStyleSheet(sheet);
}
} // namespace bm
