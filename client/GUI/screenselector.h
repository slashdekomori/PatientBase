#ifndef SCREENSELECTOR_H
#define SCREENSELECTOR_H

#include "OCR/screencapture.h"

#include <QImage>
#include <QObject>
#include <QPointF>
#include <QRectF>

#include <QVector>

class QWidget;

// Режим выделения произвольной прямоугольной области экрана для OCR.
//
// Два режима (по типу снимка из ScreenCapture):
//  1) Живой рабочий стол (Windows / X11): полноэкранные оверлеи на каждый
//     монитор с затемнённым снимком рабочего стола, курсор-перекрестие,
//     рамка выделения поверх. Вырезка идёт из исходного (незатемнённого)
//     снимка, поэтому рамка и затемнение в распознаваемое изображение
//     не попадают.
//  2) Системный снимок (Wayland / XDG Portal): обычное окно с полученным
//     снимком, выделение внутри него (альтернативный сценарий из ТЗ).
//
// Внутреннее состояние выделения хранится в пикселях снимка (физических);
// каждый виджет сам переводит свои локальные координаты в пиксели снимка и
// обратно. Так поддерживаются несколько мониторов с разным DPI,
// отрицательные координаты экранов и разное разрешение.
//
// Завершение: Escape или правая кнопка мыши - Cancelled(); отпускание
// левой кнопки - Selected(QImage), если область не меньше kMinSelectionPx,
// иначе тоже Cancelled(). Объект уничтожает себя (deleteLater) после
// завершения.
class ScreenSelector : public QObject
{
    Q_OBJECT

public:
    explicit ScreenSelector(QWidget* overlay_parent, QObject* parent = nullptr);
    ~ScreenSelector() override;

    // Запускает режим выделения. capture должен быть успешным
    // (ScreenCaptureResult::success), иначе ничего не происходит.
    void Start(const ScreenCaptureResult& capture);

    // Минимальная сторона выделяемой области в пикселях снимка.
    static constexpr int kMinSelectionPx = 10;

signals:
    // Вырезанный фрагмент (физические пиксели, без затемнения и рамки).
    void Selected(QImage region);
    void Cancelled();

protected:
    // Escape в любом окне приложения завершает выделение: фокус может
    // оказаться на любом из нескольких оверлеев.
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    friend class ScreenOverlayWidget;
    friend class ImageWindowWidget;

    // Точки приходят в пикселях снимка от виджетов.
    void BeginSelection(const QPointF& image_point);
    void UpdateSelection(const QPointF& image_point);
    void FinishSelection();
    void Cancel(const char* reason = "general");

    QRectF SelectionRect() const;   // нормализованный прямоугольник в пикселях снимка
    void RepaintAll();
    void Cleanup();                 // закрыть окна, снять фильтр (идемпотентно)
    QImage CropSelection() const;

    ScreenCaptureResult capture_;
    QWidget* overlay_parent_ = nullptr;
    QVector<QWidget*> widgets_;
    bool active_ = false;
    bool selecting_ = false;
    QPointF press_image_;
    QPointF current_image_;
};

#endif // SCREENSELECTOR_H
