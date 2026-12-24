#ifndef OCRRESULTDIALOG_H
#define OCRRESULTDIALOG_H

#include "OCR/ocrworker.h"

#include <QDialog>
#include <QImage>

class QThread;

namespace Ui {
class OcrResultDialog;
}

// Окно результата OCR: распознанный текст (редактируемый), копирование в
// буфер обмена, повторное распознавание того же фрагмента.
//
// Владеет рабочим потоком с OcrWorker: Tesseract инициализируется один раз
// при первом распознавании и переиспользуется при «Повторить». При закрытии
// (крестик, Esc, закрытие главного окна) поток корректно останавливается:
// текущее распознавание не прерывается принудительно, но его результат
// отбрасывается.
class OcrResultDialog : public QDialog
{
    Q_OBJECT

public:
    explicit OcrResultDialog(const QImage& region, QWidget* parent = nullptr);
    ~OcrResultDialog() override;

    // Информация об источнике для статус-строки («Фрагмент 1500x750 px
    // (экран 150%)»): видно, что в OCR ушли физические пиксели.
    void SetSourceInfo(const QString& info);

protected:
    void closeEvent(QCloseEvent* event) override;

private slots:
    void CopyToClipboard();
    void RetryRecognition();
    void HandleFinished(OcrResult result);

private:
    void StartWorker();
    void StopWorker();     // requestStop + quit + wait; вызывается один раз
    void SubmitRegion();   // отправить снимок в воркер (queued)
    void SetBusy(bool busy);

    Ui::OcrResultDialog* ui;
    QImage region_;        // исходный фрагмент для «Повторить распознавание»
    QString source_info_;  // размер фрагмента/DPI для статус-строки
    QThread* ocr_thread_ = nullptr;
    OcrWorker* ocr_worker_ = nullptr;
    bool worker_stopped_ = false;
};

#endif // OCRRESULTDIALOG_H
