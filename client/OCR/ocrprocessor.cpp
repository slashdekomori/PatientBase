#include "ocrprocessor.h"

#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QSettings>
#include <QVariant>

#include <leptonica/allheaders.h>
#include <tesseract/baseapi.h>

#include <cstring>  // memcpy
#include <new>      // std::bad_alloc

namespace {

// Читает строку из settings.ini. QSettings отдает значения с запятой как список,
// поэтому склеиваем обратно (как в sqltable.cpp / casedocumentrepository.cpp).
QString ReadString(const QSettings& settings, const QString& key, const QString& default_value) {
    const QVariant value = settings.value(key, default_value);
    if (value.metaType().id() == QMetaType::QStringList) {
        return value.toStringList().join(",");
    }
    return value.toString();
}

// QImage (RGB888 / Grayscale8) -> Leptonica Pix. Tesseract принимает Pix*,
// владение остаётся у вызывающего (pixDestroy в ProcessImage).
Pix* QImageToPix(const QImage& image) {
    if (image.format() != QImage::Format_RGB888 && image.format() != QImage::Format_Grayscale8) {
        return nullptr;  // PrepareForOcr() должен был нормализовать формат
    }

    const int w = image.width();
    const int h = image.height();
    if (w <= 0 || h <= 0) {
        return nullptr;
    }

    if (image.format() == QImage::Format_Grayscale8) {
        Pix* pix = pixCreate(w, h, 8);
        if (!pix) {
            return nullptr;
        }
        const l_uint32 wpl = pixGetWpl(pix);
        for (int y = 0; y < h; ++y) {
            const uchar* src = image.scanLine(y);
            l_uint32* dst = pixGetData(pix) + static_cast<size_t>(y) * wpl;
            memcpy(dst, src, static_cast<size_t>(w));  // добивка до wpl*4 уже нулевая
        }
        return pix;
    }

    Pix* pix = pixCreate(w, h, 32);
    if (!pix) {
        return nullptr;
    }
    const l_uint32 wpl = pixGetWpl(pix);  // для 32bpp wpl == w
    for (int y = 0; y < h; ++y) {
        const uchar* src = image.scanLine(y);  // 3 байта на пиксель
        l_uint32* dst = pixGetData(pix) + static_cast<size_t>(y) * wpl;
        for (int x = 0; x < w; ++x) {
            dst[x] = 0xFF000000u
                     | (static_cast<l_uint32>(src[3 * x + 0]) << 16)
                     | (static_cast<l_uint32>(src[3 * x + 1]) << 8)
                     |  static_cast<l_uint32>(src[3 * x + 2]);
        }
    }
    return pix;
}

}  // namespace

const char* OcrSettings::kDefaultLanguages = "rus+eng";

OcrSettings OcrSettings::Load() {
    OcrSettings result;
    result.languages = kDefaultLanguages;

    const QString app_dir = QCoreApplication::applicationDirPath();
    QSettings settings(app_dir + "/settings.ini", QSettings::IniFormat);

    const QString languages = ReadString(settings, "ocr/languages", QString());
    if (!languages.trimmed().isEmpty()) {
        result.languages = languages.trimmed();
    }

    const QStringList candidates = CandidatePaths();
    for (const QString& candidate : candidates) {
        OcrSettings probe = result;
        probe.tessdata_path = candidate;
        if (probe.HasLanguageData()) {
            result.tessdata_path = candidate;
            return result;
        }
    }
    // Модели не найдены ни в одном каталоге: путь остаётся пустым,
    // ошибка будет сформирована при инициализации со списком путей.
    return result;
}

QStringList OcrSettings::CandidatePaths() {
    QStringList paths;

    const QString app_dir = QCoreApplication::applicationDirPath();
    QSettings settings(app_dir + "/settings.ini", QSettings::IniFormat);

    // 1. Явно указанный в settings.ini каталог (абсолютный или относительно exe).
    const QString configured = ReadString(settings, "ocr/tessdata", QString()).trimmed();
    if (!configured.isEmpty()) {
        QString expanded = configured;
        if (QDir(expanded).isRelative()) {
            expanded = app_dir + "/" + configured;
        }
        paths << QDir::cleanPath(expanded);
    }

    // 2. tessdata рядом с исполняемым файлом (штатная поставка).
    paths << QDir::cleanPath(app_dir + "/tessdata");

    // 3. Переменная окружения TESSDATA_PREFIX (её же использует сам Tesseract).
    const QByteArray env_prefix = qgetenv("TESSDATA_PREFIX");
    if (!env_prefix.isEmpty()) {
        paths << QDir::cleanPath(QString::fromLocal8Bit(env_prefix));
    }

    // 4. Системные каталоги.
#if defined(Q_OS_UNIX)
    paths << "/usr/share/tesseract-ocr/5/tessdata"
          << "/usr/share/tesseract-ocr/tessdata"
          << "/usr/share/tessdata";
#elif defined(Q_OS_WIN)
    // Удобно для запуска прямо из среды сборки (MSYS2 CLANG64).
    const QByteArray tesseract_prefix = qgetenv("TESSERACT_PREFIX");
    if (!tesseract_prefix.isEmpty()) {
        paths << QDir::cleanPath(QString::fromLocal8Bit(tesseract_prefix) + "/share/tessdata");
    }
#endif

    paths.removeAll(QString());
    return paths;
}

bool OcrSettings::HasLanguageData(QString* missing) const {
    if (tessdata_path.isEmpty()) {
        return false;
    }
    const QDir dir(tessdata_path);
    if (!dir.exists()) {
        return false;
    }
    const QStringList langs = languages.split('+', Qt::SkipEmptyParts);
    bool ok = true;
    for (const QString& lang : langs) {
        const QString trimmed = lang.trimmed();
        if (trimmed.isEmpty()) {
            continue;
        }
        if (!QFileInfo::exists(dir.filePath(trimmed + ".traineddata"))) {
            ok = false;
            if (missing) {
                missing->append(trimmed + ".traineddata");
            }
        }
    }
    return ok && !langs.isEmpty();
}

struct OcrProcessor::Private {
    tesseract::TessBaseAPI api;
    bool initialized = false;
    bool init_failed = false;
    QString init_error;         // человекочитаемое описание
    QString init_engine_error;  // диагностика
};

OcrProcessor::OcrProcessor(const OcrSettings& settings)
    : d_(new Private), settings_(settings) {}

OcrProcessor::~OcrProcessor() {
    delete d_;  // ~TessBaseAPI сам вызывает End()
}

bool OcrProcessor::EnsureInitialized(OcrResult* error_result) {
    if (d_->initialized) {
        return true;
    }
    if (d_->init_failed) {
        // Не пытаемся повторно: после неудачного Init экземпляр ненадёжен.
        if (error_result) {
            error_result->error = d_->init_error;
            error_result->engine_error = d_->init_engine_error;
        }
        return false;
    }

    if (settings_.tessdata_path.isEmpty() || !settings_.HasLanguageData()) {
        d_->init_failed = true;
        QString missing;
        settings_.HasLanguageData(&missing);
        d_->init_error = QObject::tr("Языковые модели OCR не найдены (%1).")
                             .arg(missing.isEmpty() ? settings_.languages : missing);
        d_->init_engine_error =
            QObject::tr("Поиск выполнялся в:\n%1").arg(OcrSettings::CandidatePaths().join("\n"));
        if (error_result) {
            error_result->error = d_->init_error;
            error_result->engine_error = d_->init_engine_error;
        }
        return false;
    }

    // Tesseract открывает файлы моделей через ANSI-fopen: путь должен быть в
    // локальной 8-битной кодировке (CP1251 на русской Windows), а не в UTF-8.
    // Иначе каталоги с кириллицей не открываются и Init возвращает -1.
    // Проверяем обратное преобразование: если путь не представим в системной
    // кодировке, честно сообщаем об этом вместо непонятного «код -1».
    const QByteArray data_path = settings_.tessdata_path.toLocal8Bit();
    if (QString::fromLocal8Bit(data_path.constData(), data_path.size())
        != settings_.tessdata_path) {
        d_->init_failed = true;
        d_->init_error = QObject::tr(
            "Путь к языковым моделям содержит символы, которые OCR-движок не может\n"
            "прочитать в текущей системной кодировке:\n%1\n\n"
            "Переместите приложение (или каталог tessdata) в путь без таких символов.")
            .arg(settings_.tessdata_path);
        if (error_result) {
            error_result->error = d_->init_error;
        }
        return false;
    }
    // Имена языков (rus/eng) - ASCII, но кодировка для единообразия та же.
    const QByteArray language = settings_.languages.toLocal8Bit();

    // Инициализация может бросить std::bad_alloc на повреждённых моделях.
    try {
        const int rc = d_->api.Init(data_path.constData(), language.constData(),
                                    tesseract::OEM_LSTM_ONLY);
        if (rc != 0) {
            d_->init_failed = true;
            d_->init_error = QObject::tr("Не удалось инициализировать OCR-движок "
                                         "(Tesseract, код %1).").arg(rc);
            d_->init_engine_error = QObject::tr("datapath: %1, languages: %2")
                                        .arg(settings_.tessdata_path, settings_.languages);
            if (error_result) {
                error_result->error = d_->init_error;
                error_result->engine_error = d_->init_engine_error;
            }
            return false;
        }
    } catch (const std::bad_alloc&) {
        d_->init_failed = true;
        d_->init_error = QObject::tr("Недостаточно памяти для загрузки языковых моделей OCR.");
        if (error_result) {
            error_result->error = d_->init_error;
        }
        return false;
    }

    // Экранный текст: авто-сегментация, сохранение пробелов, явный DPI
    // (у скриншотов нет метаданных DPI, без подсказки Tesseract выдаёт предупреждение).
    d_->api.SetPageSegMode(tesseract::PSM_AUTO);
    d_->api.SetVariable("user_defined_dpi", "96");
    d_->api.SetVariable("preserve_interword_spaces", "1");

    d_->initialized = true;
    return true;
}

OcrResult OcrProcessor::ProcessImage(const QImage& image) {
    OcrResult result;

    if (image.isNull()) {
        result.error = QObject::tr("Пустое изображение: нечего распознавать.");
        return result;
    }

    if (!EnsureInitialized(&result)) {
        return result;
    }

    Pix* pix = QImageToPix(image);
    if (!pix) {
        result.error = QObject::tr("Не удалось подготовить изображение для распознавания "
                                   "(поддерживаются RGB888 и Grayscale8).");
        return result;
    }

    try {
        d_->api.SetImage(pix);
        char* utf8_text = d_->api.GetUTF8Text();
        if (utf8_text) {
            result.text = QString::fromUtf8(utf8_text);
            delete[] utf8_text;
        } else {
            result.error = QObject::tr("OCR-движок не вернул текст (нехватка памяти "
                                       "или внутренняя ошибка Tesseract).");
        }
    } catch (const std::bad_alloc&) {
        result.error = QObject::tr("Недостаточно памяти для распознавания изображения.");
    }

    pixDestroy(&pix);

    if (result.error.isEmpty()) {
        result.success = true;
    }
    return result;
}
