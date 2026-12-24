#ifndef IMAGEPROCESSOR_H
#define IMAGEPROCESSOR_H

#include <QImage>
#include <QString>

// Предварительная обработка изображения перед распознаванием.
//
// Первый этап: только средства QImage — проверка пустоты, приведение к RGB888
// и увеличение мелких фрагментов (LSTM плохо читает мелкий экранный шрифт).
//
// Точки расширения под OpenCV (контраст, шум, бинаризация, коррекция наклона)
// оставлены в ImageProcessor::Prepare — добавлять их туда, не меняя callers.
class ImageProcessor {
public:
    struct Options {
        // Фрагменты ниже этой высоты (физических пикселей) увеличиваются.
        int min_source_height = 40;
        // Во столько раз увеличивается мелкий фрагмент.
        qreal upscale_factor = 3.0;
        // Ограничение итоговой ширины, чтобы не съесть память на больших
        // коэффициентах.
        int max_upscaled_width = 6000;
    };

    // Готовит изображение к распознаванию с параметрами по умолчанию.
    // Ничего не делает с null-входом: возвращает null-изображение и
    // записывает ошибку в *error (если задан). Гарантирует на выходе
    // QImage::Format_RGB888 (или null при ошибке).
    static QImage Prepare(const QImage& source, QString* error = nullptr);

    // То же с явными параметрами предобработки.
    static QImage Prepare(const QImage& source, QString* error,
                          const Options& options);

    static const Options& DefaultOptions();

private:
    // Преобразование в RGB888 (Tesseract-совместимый формат без альфы).
    static QImage ConvertToRgb888(const QImage& image);
    // Upscale мелких фрагментов; без изменений для достаточно крупных.
    static QImage UpscaleIfSmall(const QImage& rgb_image, const Options& options);

    // Зарезервировано под OpenCV-конвейер (этап 2 развития OCR):
    //   - повышение контрастности (CLAHE);
    //   - удаление шума (median/fastNlMeans);
    //   - бинаризация (adaptiveThreshold / Otsu);
    //   - коррекция наклона (minAreaRect / Hough).
    // Пока не реализуются, чтобы не тянуть зависимость OpenCV.
};

#endif // IMAGEPROCESSOR_H
