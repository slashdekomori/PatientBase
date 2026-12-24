#include "imageprocessor.h"

#include <QtGlobal>

QImage ImageProcessor::ConvertToRgb888(const QImage& image) {
    if (image.format() == QImage::Format_RGB888) {
        return image;
    }
    // Отбрасываем альфа-канал (Tesseract её игнорирует, а формат без альфы
    // проще конвертируется в Pix), приводим порядок байтов к RGB.
    return image.convertToFormat(QImage::Format_RGB888,
                                 Qt::AutoColor | Qt::AvoidDither);
}

QImage ImageProcessor::UpscaleIfSmall(const QImage& rgb_image, const Options& options) {
    if (options.upscale_factor <= 1.0 || rgb_image.height() >= options.min_source_height) {
        return rgb_image;
    }

    const int target_width = qRound(rgb_image.width() * options.upscale_factor);
    if (target_width <= 0 || target_width > options.max_upscaled_width) {
        return rgb_image;  // не рискуем памятью, отдаём как есть
    }

    return rgb_image.scaled(target_width, qRound(rgb_image.height() * options.upscale_factor),
                            Qt::KeepAspectRatio, Qt::SmoothTransformation);
}

QImage ImageProcessor::Prepare(const QImage& source, QString* error) {
    return Prepare(source, error, DefaultOptions());
}

QImage ImageProcessor::Prepare(const QImage& source, QString* error,
                               const Options& options) {
    if (source.isNull() || source.width() <= 0 || source.height() <= 0) {
        if (error) {
            *error = QStringLiteral("Пустое изображение: нечего распознавать.");
        }
        return QImage();
    }

    QImage rgb = ConvertToRgb888(source);
    if (rgb.isNull()) {
        if (error) {
            *error = QStringLiteral("Не удалось преобразовать изображение к формату RGB.");
        }
        return QImage();
    }

    // Место для OpenCV-конвейера (контраст/шум/бинаризация/дескью): вход и
    // выход — QImage, поэтому вызовы останутся локальными для этой функции.

    return UpscaleIfSmall(rgb, options);
}

const ImageProcessor::Options& ImageProcessor::DefaultOptions() {
    static const Options kOptions;
    return kOptions;
}
