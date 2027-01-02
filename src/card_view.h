#pragma once
#include <QColor>
#include <QImage>
#include <QUrl>
#include <QVariantMap>
#include <QWidget>
#include <bmc/card.h>
#include <functional>
#include <map>
#include <string>

class QVBoxLayout;

namespace bm {
// Maps one of the 16 card palette names (docs/mini-apps.md) to the light or dark theme colour.
// Returns an invalid QColor for unknown names.
QColor cardPaletteColor(const QString &name, bool dark);

// Decodes a PNG or JPEG byte array for a card, enforcing format and the 1024x1024 dimension limit.
QImage decodeCardImage(const QByteArray &bytes);

// Decodes a user-chosen PNG/JPEG file, scales its longer side to at most maxSide (clamped 64..400),
// and re-encodes it as a JPEG at quality 70 (stripping EXIF and other metadata). Returns a
// "data:image/jpeg;base64,..." URI or an empty string on error.
QString encodePictureDataUri(const QString &filePath, int maxSide = bmc::kCardDefaultPictureSize);

// Square-cell interactive grid for a card's "board" block. Supports mouse clicks and keyboard
// navigation (arrow keys + Enter/Space).
class CardBoardWidget : public QWidget {
    Q_OBJECT
  public:
    using AssetLoader = std::function<QByteArray(const QString &assetPath)>;

    CardBoardWidget(const bmc::CardBlock &block, bool dark, AssetLoader assetLoader = {},
                    QWidget *parent = nullptr);
    void setDark(bool dark);
    int cols() const {
        return cols_;
    }
    int rows() const {
        return rows_;
    }
    int focusedCell() const {
        return focused_;
    }
    int cellSize() const;
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

  signals:
    void cellActivated(int cell, const QString &label);

  protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;

  private:
    QString labelForCell(int index) const;
    int cellAt(const QPoint &pos) const;
    void activateCell(int index);

    QString id_;
    int cols_ = 0;
    int rows_ = 0;
    std::vector<bmc::CardBoardCell> cells_;
    std::vector<QPixmap> pixmaps_;
    int focused_ = 0;
    bool dark_ = false;
};

// Native Qt widget that renders any validated bmc::Card inside a chat bubble or Feed card.
class CardView : public QWidget {
    Q_OBJECT
  public:
    using AssetLoader = std::function<QByteArray(const QString &assetPath)>;
    // Optional override for choosing a picture file (defaults to QFileDialog::getOpenFileName).
    using PicturePicker = std::function<QString(QWidget *parent)>;

    explicit CardView(QWidget *parent = nullptr);
    void setCard(const bmc::Card &card);
    void setDark(bool dark);
    void setAssetLoader(AssetLoader loader);
    void setPicturePicker(PicturePicker picker);

    // Current values of all field, choice, check, and picture controls in the card.
    QVariantMap values() const;
    // Restores previously typed/selected values (e.g. when a pooled FeedCard is re-bound).
    void setValues(const QVariantMap &values);
    std::map<std::string, bmc::json::Value> bmcValues() const;

  signals:
    void buttonClicked(const QString &cardId, const QString &buttonId, const QString &buttonText,
                       const QVariantMap &values);
    void boardClicked(const QString &cardId, const QString &boardId, int cell, const QString &label,
                      const QVariantMap &values);
    void linkClicked(const QUrl &url);

  private:
    void rebuild();
    void applyTheme();
    QWidget *buildBlock(const bmc::CardBlock &block, QWidget *parent);
    QPixmap loadPixmap(const std::string &src) const;

    bmc::Card card_;
    bool hasCard_ = false;
    bool dark_ = false;
    AssetLoader assetLoader_;
    PicturePicker picturePicker_;
    QVBoxLayout *layout_ = nullptr;
    QVariantMap savedValues_;
    QList<CardBoardWidget *> boards_;
};
} // namespace bm
