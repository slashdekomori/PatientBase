#include "ocrresultdialog.h"

#include "ui_ocrresultdialog.h"

#include <QApplication>
#include <QClipboard>
#include <QCloseEvent>
#include <QMessageBox>
#include <QThread>
#include <QTimer>

OcrResultDialog::OcrResultDialog(const QImage& region, QWidget* parent)
    : QDialog(parent), ui(new Ui::OcrResultDialog), region_(region) {
    ui->setupUi(this);
    setAttribute(Qt::WA_DeleteOnClose);  // самостоятельная уборка
    // Страховка для пути Esc/reject -> done(): finished испускается и в
    // non-exec показе; deleteLater идемпотентен относительно WA_DeleteOnClose.
    connect(this, &QDialog::finished, this, &QObject::deleteLater);

    connect(ui->CopyButton, &QPushButton::clicked, this, &OcrResultDialog::CopyToClipboard);
    connect(ui->RetryButton, &QPushButton::clicked, this, &OcrResultDialog::RetryRecognition);
    connect(ui->CloseButton, &QPushButton::clicked, this, &QDialog::close);

    StartWorker();
    SetBusy(true);
    SubmitRegion();
}

OcrResultDialog::~OcrResultDialog() {
    StopWorker();
    delete ui;
}

void OcrResultDialog::StartWorker() {
    Q_ASSERT(!ocr_thread_ && !ocr_worker_);

    const OcrSettings settings = OcrSettings::Load();
    ocr_thread_ = new QThread(this);
    ocr_worker_ = new OcrWorker(settings);  // без родителя: переезжает в поток
    ocr_worker_->moveToThread(ocr_thread_);

    connect(ocr_thread_, &QThread::finished, ocr_worker_, &QObject::deleteLater);
    connect(ocr_worker_, &OcrWorker::finished, this, &OcrResultDialog::HandleFinished);

    ocr_thread_->start();
}

void OcrResultDialog::StopWorker() {
    if (worker_stopped_ || !ocr_thread_) {
        return;
    }
    worker_stopped_ = true;

    ocr_worker_->requestStop();   // новые задания не начинаются
    ocr_thread_->quit();          // выйдет из цикла после текущего задания
    if (!ocr_thread_->wait(5000)) {
        // Тяжёлое распознавание не уложилось в 5 c: не убиваем поток
        // принудительно (terminate небезопасен). Отцепляем поток от диалога,
        // чтобы ~QObject не разрушал работающий QThread; поток удалит сам себя.
        qWarning("OCR: рабочий поток не остановился за 5 c");
        disconnect(ocr_worker_, nullptr, this, nullptr);
        ocr_thread_->setParent(nullptr);
        connect(ocr_thread_, &QThread::finished, ocr_thread_, &QThread::deleteLater);
    }
}

void OcrResultDialog::SubmitRegion() {
    if (!ocr_worker_ || worker_stopped_) {
        return;
    }
    // Queued: recognize выполняется в рабочем потоке, QImage копируется.
    QMetaObject::invokeMethod(ocr_worker_, "recognize", Qt::QueuedConnection,
                              Q_ARG(QImage, region_));
}

void OcrResultDialog::SetBusy(bool busy) {
    ui->RetryButton->setEnabled(!busy);
    ui->CopyButton->setEnabled(!busy || !ui->TextEdit->toPlainText().isEmpty());
    ui->StatusLabel->setText(busy ? tr("Идёт распознавание...")
                                  : tr("Текст можно исправить перед копированием."));
    ui->StatusLabel->setVisible(true);
}

void OcrResultDialog::SetSourceInfo(const QString& info) {
    source_info_ = info;
}

void OcrResultDialog::CopyToClipboard() {
    QApplication::clipboard()->setText(ui->TextEdit->toPlainText());
    ui->StatusLabel->setText(tr("Текст скопирован в буфер обмена."));
}

void OcrResultDialog::RetryRecognition() {
    if (!ocr_worker_ || worker_stopped_) {
        return;
    }
    SetBusy(true);
    SubmitRegion();
}

void OcrResultDialog::HandleFinished(OcrResult result) {
    if (result.cancelled) {
        // Окно закрывали, пока шло распознавание: результат не нужен.
        return;
    }
    SetBusy(false);

    if (!result.success) {
        const QString details =
            result.engine_error.isEmpty() ? QString() : QStringLiteral("\n\n%1").arg(result.engine_error);
        QMessageBox::warning(this, tr("Ошибка распознавания"),
                             QStringLiteral("%1%2").arg(result.error, details));
        ui->StatusLabel->setText(tr("Распознавание не выполнено."));
        return;
    }

    ui->TextEdit->setPlainText(result.text);
    if (result.IsEmptyText()) {
        ui->StatusLabel->setText(tr("Текст не распознан. Попробуйте выделить область "
                                    "точнее или повторить распознавание."));
    } else if (!source_info_.isEmpty()) {
        // «Фрагмент 1500x750 px (экран 150%)» - физические пиксели снимка.
        ui->StatusLabel->setText(source_info_);
    }
}

void OcrResultDialog::closeEvent(QCloseEvent* event) {
    StopWorker();
    QDialog::closeEvent(event);
}
