#ifndef OCRPROCESSOR_H
#define OCRPROCESSOR_H

#include <QMetaType>
#include <QString>
#include <QStringList>

class QImage;

// Результат распознавания: либо текст, либо описание ошибки.
struct OcrResult {
    bool success = false;
    // true, если воркер остановили до завершения распознавания (результат не нужен).
    bool cancelled = false;
    QString text;
    // Человекочитаемое описание ошибки для пользователя (пусто при успехе).
    QString error;
    // Техническая диагностика движка (код/сообщение Tesseract), для журнала.
    QString engine_error;

    bool IsEmptyText() const { return success && text.trimmed().isEmpty(); }
};
Q_DECLARE_METATYPE(OcrResult)

// Настройки OCR. Читаются из settings.ini ([ocr]: tessdata, languages),
// путь к моделям ищется в нескольких местах, чтобы работали и запуск из IDE,
// и установленное приложение (см. OcrSettings::Load).
struct OcrSettings {
    // Каталог с *.traineddata (пустой, если не найден).
    QString tessdata_path;
    // Список языков через '+', по умолчанию "rus+eng".
    QString languages;

    static OcrSettings Load();

    // true, если для каждого языка из languages есть <lang>.traineddata
    // в tessdata_path. Записывает отсутствующие языки в *missing.
    bool HasLanguageData(QString* missing = nullptr) const;

    // Все каталоги, которые проверяет Load(), — для сообщения об ошибке.
    static QStringList CandidatePaths();

    static const char* kDefaultLanguages;
};

// Обёртка над Tesseract C++ API (tesseract::TessBaseAPI, скрыт через pimpl,
// чтобы заголовки движка не расходились по проекту).
//
// Экземпляр НЕ потокобезопасен и не предназначен для совместного доступа:
// каждый OcrWorker создаёт собственный OcrProcessor внутри рабочего потока.
// Init() ленивый: выполняется при первом ProcessImage (загрузка моделей
// занимает ~0.5-2 c и потому не должен происходить в GUI-потоке).
class OcrProcessor {
public:
    explicit OcrProcessor(const OcrSettings& settings);
    ~OcrProcessor();

    OcrProcessor(const OcrProcessor&) = delete;
    OcrProcessor& operator=(const OcrProcessor&) = delete;

    // Распознаёт текст на изображении. Долгая операция: вызывать только
    // из рабочего потока. Вход пустой/невалидный -> результат с ошибкой,
    // без обращения к движку.
    OcrResult ProcessImage(const QImage& image);

private:
    // Выполняется один раз; при неудаче запоминает ошибку и дальше
    // ProcessImage сразу возвращает её без повторных попыток.
    bool EnsureInitialized(OcrResult* error_result);

    struct Private;
    Private* d_ = nullptr;   // tesseract::TessBaseAPI + флаги инициализации
    OcrSettings settings_;
};

#endif // OCRPROCESSOR_H
