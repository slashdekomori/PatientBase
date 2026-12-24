#include "screenselector.h"

#include <QDebug>
#include <QEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPaintEvent>
#include <QScreen>
#include <QWidget>

#include <algorithm>
#include <cmath>

namespace {

constexpr int kDimAlpha = 110;      // затемнение вне выделения
constexpr int kFrameWidth = 2;      // толщина рамки выделения
constexpr int kImageMargin = 12;    // поля окна вокруг снимка (режим снимка)

}  // namespace

// ---------------------------------------------------------------------------
// Полноэкранный оверлей одного монитора (режим живого рабочего стола).
// ---------------------------------------------------------------------------
class ScreenOverlayWidget : public QWidget {
public:
    ScreenOverlayWidget(QScreen* screen, int block_index, ScreenSelector* owner)
        : QWidget(owner->overlay_parent_,
                  Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::Tool),
          owner_(owner),
          block_index_(block_index) {
        setObjectName(QStringLiteral("ocr_screen_overlay_%1").arg(block_index));
        setCursor(Qt::CrossCursor);
        setScreen(screen);
        showFullScreen();
    }

protected:
    void paintEvent(QPaintEvent*) override {
        const ScreenCaptureBlock& block = owner_->capture_.blocks[block_index_];
        const QRectF source(QPointF(block.image_offset), block.image_size);

        QPainter painter(this);
        // Затемнённый снимок этого монитора (снимок сделан до появления
        // оверлея, так что на нём нет ни оверлея, ни рамки).
        painter.drawImage(QRectF(rect()), owner_->capture_.image, source);
        painter.fillRect(rect(), QColor(0, 0, 0, kDimAlpha));

        const QRectF selection = SelectionLocal();
        if (!selection.isEmpty()) {
            // Внутри выделения показываем чистое изображение.
            painter.save();
            painter.setClipRect(selection.toRect());
            painter.drawImage(QRectF(rect()), owner_->capture_.image, source);
            painter.restore();

            painter.setPen(QPen(QColor(255, 255, 255), kFrameWidth));
            painter.drawRect(selection);
            DrawSizeHint(painter, selection);
        }
    }

    void mousePressEvent(QMouseEvent* event) override {
        if (!owner_->active_) {
            return;
        }
        if (event->button() == Qt::RightButton) {
            owner_->Cancel("mouse-right");
        } else if (event->button() == Qt::LeftButton) {
            owner_->BeginSelection(ImagePoint(event->globalPosition()));
        }
    }

    void mouseMoveEvent(QMouseEvent* event) override {
        if (owner_->active_) {
            owner_->UpdateSelection(ImagePoint(event->globalPosition()));
        }
    }

    void mouseReleaseEvent(QMouseEvent* event) override {
        if (owner_->active_ && event->button() == Qt::LeftButton) {
            owner_->FinishSelection();
        }
    }

    void closeEvent(QCloseEvent* event) override {
        event->ignore();  // Alt+F4 = отмена, окна убирает ScreenSelector
        if (owner_->active_) {
            owner_->Cancel("window-close");
        }
    }

private:
    // Глобальная логическая точка (рабочий стол) -> пиксель снимка.
    QPointF ImagePoint(const QPointF& global_logical) const {
        return owner_->capture_.blocks[block_index_].MapToImage(global_logical);
    }

    // Прямоугольник выделения (пиксели снимка) -> локальные координаты виджета.
    QRectF SelectionLocal() const {
        const QRectF selection = owner_->SelectionRect();
        if (selection.isEmpty()) {
            return QRectF();
        }
        const ScreenCaptureBlock& block = owner_->capture_.blocks[block_index_];
        const QPointF origin(block.logical_geometry.x(), block.logical_geometry.y());
        const QPointF top_left = block.MapToLogical(selection.topLeft()) - origin;
        const QPointF bottom_right = block.MapToLogical(selection.bottomRight()) - origin;
        return QRectF(top_left, bottom_right).normalized();
    }

    void DrawSizeHint(QPainter& painter, const QRectF& selection) const {
        const QRectF image_selection = owner_->SelectionRect();
        const QString text = QStringLiteral("%1 x %2")
                                 .arg(qRound(image_selection.width()))
                                 .arg(qRound(image_selection.height()));
        const QFontMetrics metrics(font());
        QRect box = metrics.boundingRect(text).adjusted(-6, -3, 6, 3);
        box.translate(selection.topLeft().toPoint() + QPoint(8, 8));
        painter.fillRect(box, QColor(0, 0, 0, 200));
        painter.setPen(Qt::white);
        painter.drawText(box, Qt::AlignCenter, text);
    }

    ScreenSelector* owner_;
    int block_index_;
};

// ---------------------------------------------------------------------------
// Окно с системным снимком (режим портала / Wayland, а также автотесты).
// ---------------------------------------------------------------------------
class ImageWindowWidget : public QWidget {
public:
    explicit ImageWindowWidget(ScreenSelector* owner)
        : QWidget(nullptr, Qt::Window),
          owner_(owner) {
        setObjectName(QStringLiteral("ocr_image_window"));
        setWindowTitle(QStringLiteral("OCR: выделите область с текстом"));
        setCursor(Qt::CrossCursor);
        show();
        activateWindow();
        raise();
    }

    void SetImage(const QImage& image) {
        image_ = image;
        resize(ComputeInitialSize());
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override {
        if (image_.isNull()) {
            return;
        }
        ComputeDisplayTransform();

        QPainter painter(this);
        painter.fillRect(rect(), QColor(24, 24, 24));

        const QRectF destination(display_offset_,
                                 QSizeF(image_.width() * display_scale_,
                                        image_.height() * display_scale_));
        painter.drawImage(destination, image_, QRectF(image_.rect()));
        painter.fillRect(rect(), QColor(0, 0, 0, kDimAlpha));

        const QRectF selection = SelectionLocal();
        if (!selection.isEmpty()) {
            painter.save();
            painter.setClipRect(selection.toRect());
            painter.drawImage(destination, image_, QRectF(image_.rect()));
            painter.restore();
            painter.setPen(QPen(QColor(255, 255, 255), kFrameWidth));
            painter.drawRect(selection);
        }

        DrawHint(painter);
    }

    void resizeEvent(QResizeEvent*) override { update(); }

    void mousePressEvent(QMouseEvent* event) override {
        if (!owner_->active_) {
            return;
        }
        if (event->button() == Qt::RightButton) {
            owner_->Cancel("mouse-right");
        } else if (event->button() == Qt::LeftButton) {
            owner_->BeginSelection(ImagePoint(event->position()));
        }
    }

    void mouseMoveEvent(QMouseEvent* event) override {
        if (owner_->active_) {
            owner_->UpdateSelection(ImagePoint(event->position()));
        }
    }

    void mouseReleaseEvent(QMouseEvent* event) override {
        if (owner_->active_ && event->button() == Qt::LeftButton) {
            owner_->FinishSelection();
        }
    }

    void closeEvent(QCloseEvent* event) override {
        event->ignore();  // закрытие = отмена, окна убирает ScreenSelector
        if (owner_->active_) {
            owner_->Cancel("window-close");
        }
    }

private:
    QSize ComputeInitialSize() const {
        QSize size = image_.size();
        const QScreen* screen = QGuiApplication::primaryScreen();
        if (screen) {
            const QSize bounds = screen->availableGeometry().size() * 4 / 5;
            size = size.boundedTo(bounds.expandedTo(QSize(420, 320)));
        }
        return size.expandedTo(QSize(420, 320));
    }

    // Вписывает снимок в окно, сохраняя пропорции; считает scale и смещение.
    void ComputeDisplayTransform() {
        const qreal available_w = qMax(1, width() - 2 * kImageMargin);
        const qreal available_h = qMax(1, height() - 2 * kImageMargin - kHintHeight);
        display_scale_ = std::min(available_w / image_.width(),
                                  available_h / image_.height());
        display_scale_ = std::max<qreal>(display_scale_, 0.01);
        const qreal shown_w = image_.width() * display_scale_;
        const qreal shown_h = image_.height() * display_scale_;
        display_offset_ = QPointF((width() - shown_w) / 2.0,
                                  kHintHeight + (height() - kHintHeight - shown_h) / 2.0);
    }

    // Локальная точка окна -> пиксель снимка.
    QPointF ImagePoint(const QPointF& local) const {
        return QPointF((local.x() - display_offset_.x()) / display_scale_,
                       (local.y() - display_offset_.y()) / display_scale_);
    }

    // Прямоугольник выделения (пиксели снимка) -> локальные координаты окна.
    QRectF SelectionLocal() const {
        const QRectF selection = owner_->SelectionRect();
        if (selection.isEmpty()) {
            return QRectF();
        }
        const QPointF top_left = selection.topLeft() * display_scale_ + display_offset_;
        const QPointF bottom_right = selection.bottomRight() * display_scale_ + display_offset_;
        return QRectF(top_left, bottom_right).normalized();
    }

    void DrawHint(QPainter& painter) {
        painter.setPen(QColor(200, 200, 200));
        painter.drawText(QRect(kImageMargin, 2, width() - 2 * kImageMargin, kHintHeight - 4),
                         Qt::AlignVCenter | Qt::AlignLeft,
                         QStringLiteral("Выделите область с текстом мышью. "
                                        "Esc или правая кнопка мыши - отмена."));
    }

    static constexpr int kHintHeight = 26;

    ScreenSelector* owner_;
    QImage image_;
    qreal display_scale_ = 1.0;
    QPointF display_offset_;
};

// ---------------------------------------------------------------------------
// ScreenSelector
// ---------------------------------------------------------------------------

ScreenSelector::ScreenSelector(QWidget* overlay_parent, QObject* parent)
    : QObject(parent), overlay_parent_(overlay_parent) {}

ScreenSelector::~ScreenSelector() {
    Cleanup();  // на случай уничтожения до завершения выделения
}

void ScreenSelector::Start(const ScreenCaptureResult& capture) {
    if (active_ || !capture.success || capture.image.isNull()) {
        return;
    }
    capture_ = capture;
    active_ = true;
    qApp->installEventFilter(this);

    if (capture_.is_live_desktop) {
        // Блоки снимка строятся в том же порядке, что и QGuiApplication::screens()
        // (см. QtGrabBackend), поэтому i-й оверлей соответствует i-му блоку.
        const QList<QScreen*> screens = QGuiApplication::screens();
        const int count = qMin(capture_.blocks.size(), screens.size());
        for (int i = 0; i < count; ++i) {
            widgets_.append(new ScreenOverlayWidget(screens[i], i, this));
        }
        if (widgets_.isEmpty()) {
            Cancel("no-screens");
        }
    } else {
        auto* window = new ImageWindowWidget(this);
        window->SetImage(capture_.image);
        widgets_.append(window);
    }
}

void ScreenSelector::BeginSelection(const QPointF& image_point) {
    if (!active_) {
        return;
    }
    qDebug("OCR select: begin at %.1f, %.1f", image_point.x(), image_point.y());
    selecting_ = true;
    press_image_ = current_image_ = image_point;
    RepaintAll();
}

void ScreenSelector::UpdateSelection(const QPointF& image_point) {
    if (!selecting_) {
        return;
    }
    current_image_ = image_point;
    RepaintAll();
}

void ScreenSelector::FinishSelection() {
    if (!selecting_) {
        qDebug("OCR select: release without active selection");
        return;
    }
    selecting_ = false;

    const QRectF selection = SelectionRect();
    qDebug("OCR select: finish, rect %.1f x %.1f px", selection.width(), selection.height());
    if (selection.width() < kMinSelectionPx || selection.height() < kMinSelectionPx) {
        Cancel("too-small");  // нулевая или слишком маленькая область
        return;
    }

    const QImage region = CropSelection();
    if (region.isNull()) {
        Cancel("crop-empty");
        return;
    }

    Cleanup();
    emit Selected(region);
    deleteLater();
}

void ScreenSelector::Cancel(const char* reason) {
    if (!active_) {
        return;
    }
    qDebug("OCR select: cancelled (%s)", reason);
    Cleanup();
    emit Cancelled();
    deleteLater();
}

QRectF ScreenSelector::SelectionRect() const {
    return QRectF(press_image_, current_image_).normalized();
}

QImage ScreenSelector::CropSelection() const {
    // Вырезка из исходного снимка: затемнение и рамка в оверлее здесь
    // не участвуют физически.
    const QRectF selection = SelectionRect();
    QRect physical(qRound(selection.left()), qRound(selection.top()),
                   qRound(selection.width()), qRound(selection.height()));
    physical = physical.intersected(capture_.image.rect());
    if (physical.width() < kMinSelectionPx || physical.height() < kMinSelectionPx) {
        return QImage();
    }
    return capture_.image.copy(physical);
}

void ScreenSelector::RepaintAll() {
    for (QWidget* widget : widgets_) {
        widget->update();
    }
}

void ScreenSelector::Cleanup() {
    active_ = false;
    selecting_ = false;
    if (qApp) {
        qApp->removeEventFilter(this);
    }
    for (QWidget* widget : widgets_) {
        widget->hide();
        widget->deleteLater();
    }
    widgets_.clear();
}

bool ScreenSelector::eventFilter(QObject* watched, QEvent* event) {
    if (active_ && event->type() == QEvent::KeyPress) {
        auto* key_event = static_cast<QKeyEvent*>(event);
        if (key_event->key() == Qt::Key_Escape) {
            Cancel("escape");
            return true;
        }
    }
    return QObject::eventFilter(watched, event);
}
