#include "ocrworker.h"

#include "imageprocessor.h"

OcrWorker::OcrWorker(const OcrSettings& settings, QObject* parent)
    : QObject(parent), settings_(settings) {
    // Для queued-сигнала finished(OcrResult) между потоками.
    qRegisterMetaType<OcrResult>();
}

OcrWorker::~OcrWorker() = default;

void OcrWorker::requestStop() {
    stop_requested_ = true;
}

void OcrWorker::recognize(QImage image) {
    if (stop_requested_) {
        OcrResult cancelled;
        cancelled.cancelled = true;
        emit finished(cancelled);
        return;
    }

    if (!processor_) {
        processor_ = std::make_unique<OcrProcessor>(settings_);
    }

    // Подготовка изображения (проверка пустоты, RGB888, upscale мелкого
    // шрифта) — тоже вне GUI-потока: масштабирование может быть заметным.
    QString prepare_error;
    const QImage prepared = ImageProcessor::Prepare(image, &prepare_error);
    if (prepared.isNull()) {
        OcrResult error_result;
        error_result.error = prepare_error;
        emit finished(error_result);
        return;
    }

    if (stop_requested_) {
        OcrResult cancelled;
        cancelled.cancelled = true;
        emit finished(cancelled);
        return;
    }

    OcrResult result = processor_->ProcessImage(prepared);
    // Окно могли закрыть, пока шло распознавание: результат помечается
    // отменённым, получатель (если ещё жив) его просто проигнорирует.
    if (stop_requested_) {
        result.cancelled = true;
    }
    emit finished(result);
}
