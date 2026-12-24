#ifndef SCREENCAPTURE_H
#define SCREENCAPTURE_H

#include <QImage>
#include <QPointF>
#include <QRect>
#include <QSizeF>
#include <QString>
#include <QVector>

#include <memory>

// Один монитор внутри составного снимка рабочего стола: связывает
// логические координаты QScreen с блоком физических пикселей снимка.
struct ScreenCaptureBlock {
    // Логическая геометрия QScreen::geometry() на виртуальном рабочем столе.
    QRect logical_geometry;
    // Позиция блока внутри снимка, физические пиксели.
    QPoint image_offset;
    // Фактический размер блока в снимке, физические пиксели.
    QSizeF image_size;
    // devicePixelRatio экрана.
    qreal dpr = 1.0;

    // Логическая точка рабочего стола -> пиксель снимка (принадлежащий этому
    // блоку). Используется и при компоновке снимка, и при вырезании области,
    // поэтому между мониторами с разным DPI отображение согласовано.
    inline QPointF MapToImage(const QPointF& logical) const {
        return QPointF(logical.x() - logical_geometry.x(), logical.y() - logical_geometry.y())
               * dpr + QPointF(image_offset);
    }

    // Пиксель снимка -> логическая точка рабочего стола (обратное отображение
    // для рисования оверлея).
    inline QPointF MapToLogical(const QPointF& image_pixel) const {
        const QPointF local = (image_pixel - QPointF(image_offset)) / dpr;
        return QPointF(local.x() + logical_geometry.x(), local.y() + logical_geometry.y());
    }

    inline bool ContainsLogical(const QPointF& logical) const {
        return QRectF(logical_geometry).contains(logical);
    }
};

// Результат захвата экрана.
struct ScreenCaptureResult {
    bool success = false;
    // Снимок, физические пиксели.
    QImage image;
    // false: снимок получен системным механизмом (XDG Portal, Wayland) и не
    // отображается поверх живого рабочего стола - выделение происходит в
    // отдельном окне поверх этого снимка.
    bool is_live_desktop = true;
    // Логические границы рабочего стола, покрытые снимком (объединение
    // geometry() всех экранов). Для портального снимка не заданы.
    QRectF desktop_bounds;
    // Описание мониторов внутри снимка (только для is_live_desktop).
    QVector<ScreenCaptureBlock> blocks;
    QString error;
};

// Абстракция механизма захвата: OCR-логика не зависит от того, откуда
// взялось изображение (прямой Qt-захват или системный портал).
class ScreenCaptureBackend {
public:
    virtual ~ScreenCaptureBackend();
    virtual QString name() const = 0;
    // Синхронный захват всего рабочего стола. В Wayland-сессии может показать
    // системный диалог разрешения (ожидание внутри локального event loop).
    virtual ScreenCaptureResult CaptureDesktop() = 0;
};

// Фабрика: выбирает backend по фактической графической среде
// (Windows / X11 -> Qt-захват; Wayland -> XDG Screenshot Portal).
class ScreenCapture {
public:
    // nullptr + *error, если ни один механизм в текущей среде недоступен.
    static std::unique_ptr<ScreenCaptureBackend> CreateBackend(QString* error = nullptr);

    // Отображение фактической среды для диагностики/сообщений об ошибках.
    static QString PlatformDescription();
};

#endif // SCREENCAPTURE_H
