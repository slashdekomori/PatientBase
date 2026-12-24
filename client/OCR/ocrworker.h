#ifndef OCRWORKER_H
#define OCRWORKER_H

#include "ocrprocessor.h"

#include <QImage>
#include <QObject>

#include <atomic>
#include <memory>

// Выполняет распознавание в отдельном потоке. Живёт, пока открыто окно
// результата: Tesseract инициализируется один раз и переиспользуется для
// «Повторить распознавание» (Init занимает ~0.5-2 c).
//
// Потокобезопасность: один воркер = один поток = один OcrProcessor.
// Tesseract принципиально не допускает совместного доступа к TessBaseAPI,
// поэтому экземпляр движка создаётся и используется только внутри воркера.
//
// Отмена: recognize() не прерывает уже идущее распознавание (у Tesseract нет
// безопасного прерывания), но помечает результат cancelled; новые задания
// после requestStop() сразу отвергаются. Завершение потока — через обычный
// QThread::quit() по окончании текущего задания.
class OcrWorker : public QObject
{
    Q_OBJECT

public:
    explicit OcrWorker(const OcrSettings& settings, QObject* parent = nullptr);
    ~OcrWorker() override;

    // Потокобезопасно (atomic). Вызывается из GUI-потока при закрытии окна.
    void requestStop();

public slots:
    // Принимается через queued connection из GUI-потока.
    void recognize(QImage image);

signals:
    // Всегда испускается в ответ на recognize (успех, ошибка или отмена).
    void finished(OcrResult result);

private:
    OcrSettings settings_;
    std::atomic_bool stop_requested_{false};
    // Создаётся лениво внутри рабочего потока (конструктор OcrProcessor
    // лёгкий, тяжёлая инициализация Tesseract — при первом ProcessImage).
    std::unique_ptr<OcrProcessor> processor_;
};

#endif // OCRWORKER_H
