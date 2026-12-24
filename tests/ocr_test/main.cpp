// Автономная проверка OCR-конвейера PatientBase (без БД и главного окна):
//   движок (рус/англ/смешанный/мелкий/многострочный текст),
//   рабочий поток OcrWorker,
//   окно выделения ScreenSelector (синтетический снимок + QTest-мышь),
//   полная цепочка «захват экрана -> выделение -> OCR» вручную (--select).
//
// Модели ищутся как в приложении (OcrSettings::Load), либо явно:
//   ocr_test --tessdata C:/msys64/clang64/share/tessdata

#include "GUI/capturecountdown.h"
#include "GUI/ocrresultdialog.h"
#include "GUI/screenselector.h"
#include "OCR/imageprocessor.h"
#include "OCR/ocrprocessor.h"
#include "OCR/ocrworker.h"
#include "OCR/screencapture.h"

#include <QApplication>
#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QEventLoop>
#include <QFont>
#include <QFontMetrics>
#include <QImage>
#include <QKeyEvent>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QSqlDatabase>
#include <QThread>
#include <QTimer>
#include <QVariant>
#include <QtTest>

#include <cstdio>

namespace {

QImage RenderTextImage(const QStringList& lines, int font_px,
                       const QColor& background = Qt::white,
                       const QColor& foreground = Qt::black) {
    QFont font;
    font.setPixelSize(font_px);
    font.setFamily(QStringLiteral("Noto Sans"));
    const QFontMetrics metrics(font);

    int width = 40;
    for (const QString& line : lines) {
        width = qMax(width, metrics.horizontalAdvance(line) + 40);
    }
    const int line_height = metrics.height();
    QImage image(width, 20 + line_height * lines.size(), QImage::Format_RGB888);
    image.fill(background);

    QPainter painter(&image);
    painter.setFont(font);
    painter.setPen(foreground);
    for (int i = 0; i < lines.size(); ++i) {
        painter.drawText(20, 10 + line_height * i + metrics.ascent(), lines[i]);
    }
    painter.end();
    return image;
}

// Сравнение с точностью до пробелов: OCR может «съесть» межсловные пробелы.
QString SquashSpaces(const QString& text) {
    QString result;
    result.reserve(text.size());
    bool skip = true;
    for (const QChar ch : text) {
        if (ch.isSpace()) {
            if (!skip) {
                result += QLatin1Char(' ');
            }
            skip = true;
        } else {
            result += ch;
            skip = false;
        }
    }
    while (result.endsWith(QLatin1Char(' '))) {
        result.chop(1);
    }
    return result;
}

struct EngineCase {
    const char* name;
    QStringList lines;
    int font_px;
    QStringList expected;  // каждое слово должно встретиться в результате
};

int RunEngineTests(const OcrSettings& settings) {
    const EngineCase cases[] = {
        {"русский текст",
         {QStringLiteral("Пациент Иванов Иван Иванович, 1985 года рождения"),
          QStringLiteral("Диагноз: закрытый перелом лучевой кости")},
         28,
         {QStringLiteral("Иванов"), QStringLiteral("перелом")}},
        {"английский текст",
         {QStringLiteral("Patient John Smith, 42 years old"),
          QStringLiteral("Diagnosis: fracture of the radius")},
         28,
         {QStringLiteral("Smith"), QStringLiteral("fracture")}},
        {"смешанный текст",
         {QStringLiteral("Операция: ORIF, пластина на лучевую кость"),
          QStringLiteral("Анестезия: general anesthesia, 120 minutes")},
         28,
         {QStringLiteral("лучевую"), QStringLiteral("ORIF"), QStringLiteral("anesthesia")}},
        {"мелкий шрифт",
         {QStringLiteral("Результат: гемоглобин 140 г/л"),
          QStringLiteral("Result: hemoglobin 140 g/l")},
         13,
         {QStringLiteral("гемоглобин"), QStringLiteral("hemoglobin")}},
        {"многострочный текст",
         {QStringLiteral("Жалобы: боль в области предплечья"),
          QStringLiteral("Anamnesis morbi: травма 3 дня назад"),
          QStringLiteral("Состояние удовлетворительное, сознание ясное"),
          QStringLiteral("Рекомендован постельный режим на 2 суток")},
         24,
         {QStringLiteral("предплечья"), QStringLiteral("Anamnesis"),
          QStringLiteral("сознание"), QStringLiteral("режим")}},
    };

    int failures = 0;
    OcrProcessor processor(settings);
    for (const EngineCase& test_case : cases) {
        const QImage image = RenderTextImage(test_case.lines, test_case.font_px);
        const QImage prepared = ImageProcessor::Prepare(image);
        printf("[%s] шрифт %d px, изображение %dx%d\n", test_case.name, test_case.font_px,
               prepared.width(), prepared.height());

        const OcrResult result = processor.ProcessImage(prepared);
        if (!result.success) {
            printf("  FAIL: ошибка распознавания: %s\n", qPrintable(result.error));
            ++failures;
            continue;
        }
        const QString actual = SquashSpaces(result.text);
        bool case_ok = !actual.isEmpty();
        for (const QString& expected : test_case.expected) {
            if (!actual.contains(expected, Qt::CaseInsensitive)) {
                case_ok = false;
                printf("  не найдено ожидаемое слово: %s\n", qPrintable(expected));
            }
        }
        if (case_ok) {
            printf("  PASS (%d симв.)\n", static_cast<int>(result.text.size()));
        } else {
            printf("  FAIL, распознано:\n---\n%s\n---\n", qPrintable(result.text));
            ++failures;
        }
    }
    return failures;
}

int RunWorkerTest(const OcrSettings& settings) {
    printf("[рабочий поток] OcrWorker в отдельном QThread\n");

    QThread thread;
    OcrWorker worker(settings);
    worker.moveToThread(&thread);

    OcrResult captured;
    bool got_result = false;
    QObject::connect(&worker, &OcrWorker::finished, [&](const OcrResult& result) {
        captured = result;
        got_result = true;
    });

    thread.start();
    const QImage image = RenderTextImage(
        {QStringLiteral("Тестирование рабочего потока OCR"), QStringLiteral("Worker thread test")},
        28);
    QMetaObject::invokeMethod(&worker, "recognize", Qt::QueuedConnection, Q_ARG(QImage, image));

    QElapsedTimer timer;
    timer.start();
    while (!got_result && timer.elapsed() < 30000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        QThread::msleep(10);
    }

    thread.quit();
    thread.wait(5000);

    if (!got_result) {
        printf("  FAIL: результат не получен за 30 с\n");
        return 1;
    }
    if (!captured.success || !SquashSpaces(captured.text).contains(QStringLiteral("потока"))) {
        printf("  FAIL: ошибка или пустой результат: %s\n", qPrintable(captured.error));
        printf("  текст: %s\n", qPrintable(captured.text));
        return 1;
    }
    printf("  PASS (%d симв.)\n", static_cast<int>(captured.text.size()));
    return 0;
}

int RunSelectorSelfTest() {
    printf("[окно выделения] синтетический снимок, QTest-мышь\n");

    // Снимок «из портала»: не живой стол, окно с картинкой.
    QImage synthetic = RenderTextImage(
        {QStringLiteral("OCR SELECTION TEST REGION"),
         QStringLiteral("Область для проверки выделения"),
         QStringLiteral("0123456789 ABCDEFG")},
        30);
    if (synthetic.isNull()) {
        printf("  FAIL: не удалось создать синтетический снимок\n");
        return 1;
    }

    ScreenCaptureResult capture;
    capture.success = true;
    capture.is_live_desktop = false;
    capture.image = synthetic;

    QImage selected;
    bool cancelled = false;
    auto* selector = new ScreenSelector(nullptr);
    QObject::connect(selector, &ScreenSelector::Selected,
                     [&](const QImage& region) { selected = region; });
    QObject::connect(selector, &ScreenSelector::Cancelled, [&]() { cancelled = true; });

    selector->Start(capture);
    QTest::qWait(200);

    QWidget* window = nullptr;
    for (QWidget* widget : QApplication::topLevelWidgets()) {
        if (widget->objectName() == QLatin1String("ocr_image_window")) {
            window = widget;
            break;
        }
    }
    if (!window) {
        printf("  FAIL: окно выделения не открылось\n");
        return 1;
    }

    // Трансформация «пиксель снимка -> точка окна» (см. ImageWindowWidget:
    // поля 12 px, строка подсказки 26 px, вписывание с сохранением пропорций).
    const int margin = 12;
    const int hint = 26;
    const qreal scale = qMin<qreal>((window->width() - 2.0 * margin) / synthetic.width(),
                                    (window->height() - 2.0 * margin - hint) / synthetic.height());
    const QPointF offset((window->width() - synthetic.width() * scale) / 2.0,
                         hint + (window->height() - hint - synthetic.height() * scale) / 2.0);
    const QPointF top_left(offset.x() + 2, offset.y() + 2);
    const QPointF bottom_right(offset.x() + synthetic.width() * scale - 2,
                               offset.y() + synthetic.height() * scale - 2);
    printf("  окно %dx%d, scale %.3f, offset (%.1f, %.1f)\n", window->width(), window->height(),
           scale, offset.x(), offset.y());

    // События мыши шлём напрямую: QTest на Qt6 проходит через window-system
    // слой с native-координатами (DPR-искажения); sendEvent детерминирован.
    const auto sendMouse = [&window](QEvent::Type type, const QPointF& local,
                                     Qt::MouseButton button, Qt::MouseButtons buttons) {
        QMouseEvent event(type, local, QPointF(window->mapToGlobal(local.toPoint())),
                          button, buttons, Qt::NoModifier);
        QCoreApplication::sendEvent(window, &event);
    };
    sendMouse(QEvent::MouseButtonPress, top_left, Qt::LeftButton, Qt::LeftButton);
    sendMouse(QEvent::MouseMove, bottom_right, Qt::NoButton, Qt::LeftButton);
    sendMouse(QEvent::MouseButtonRelease, bottom_right, Qt::LeftButton, Qt::NoButton);
    QTest::qWait(200);

    if (cancelled) {
        printf("  FAIL: выделение отменено вместо завершения\n");
        return 1;
    }
    if (selected.isNull()) {
        printf("  FAIL: фрагмент не получен\n");
        return 1;
    }
    // Ожидаем почти весь снимок (клик на 2 px внутрь, плюс округления).
    const bool size_ok = selected.width() >= synthetic.width() - 6
                         && selected.height() >= synthetic.height() - 6
                         && selected.width() <= synthetic.width()
                         && selected.height() <= synthetic.height();
    if (!size_ok) {
        printf("  FAIL: размер фрагмента %dx%d при снимке %dx%d\n", selected.width(),
               selected.height(), synthetic.width(), synthetic.height());
        return 1;
    }
    printf("  PASS: фрагмент %dx%d из %dx%d\n", selected.width(), selected.height(),
           synthetic.width(), synthetic.height());
    return 0;
}

int RunDialogSelfTest() {
    printf("[окно результата] закрытие кнопкой и Esc\n");

    // Ждём, пока распознавание в рабочем потоке окончится и текст появится
    // в поле (в рабочем потоке, не трогая приватные поля диалога).
    const auto wait_for_result = [](QWidget* dialog, int timeout_ms) {
        auto* text_edit = dialog->findChild<QPlainTextEdit*>(QStringLiteral("TextEdit"));
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < timeout_ms) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
            QThread::msleep(10);
            if (text_edit && !text_edit->toPlainText().isEmpty()) {
                return true;
            }
        }
        return false;
    };

    const QImage image = RenderTextImage(
        {QStringLiteral("Проверка закрытия окна OCR")}, 28);

    // 1. Кнопка «Закрыть».
    {
        QPointer<OcrResultDialog> dialog = new OcrResultDialog(image);
        dialog->show();
        if (!wait_for_result(dialog, 20000)) {
            printf("  FAIL: распознавание не завершилось\n");
            dialog->close();
            return 1;
        }
        QPushButton* close_button =
            dialog->findChild<QPushButton*>(QStringLiteral("CloseButton"));
        if (!close_button) {
            printf("  FAIL: кнопка CloseButton не найдена\n");
            return 1;
        }
        close_button->click();
        QTest::qWait(300);
        if (!dialog.isNull()) {
            printf("  FAIL: окно не закрылось по кнопке\n");
            return 1;
        }
        printf("  PASS: закрытие кнопкой «Закрыть»\n");
    }

    // 2. Esc.
    {
        QPointer<OcrResultDialog> dialog = new OcrResultDialog(image);
        dialog->show();
        if (!wait_for_result(dialog, 20000)) {
            printf("  FAIL: распознавание не завершилось (Esc)\n");
            dialog->close();
            return 1;
        }
        QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
        QCoreApplication::sendEvent(dialog, &escape);
        QTest::qWait(300);
        if (!dialog.isNull()) {
            printf("  FAIL: окно не закрылось по Esc\n");
            return 1;
        }
        printf("  PASS: закрытие по Esc\n");
    }
    return 0;
}

int RunPluginsSelfTest() {
    printf("[плагины Qt] загрузка QPSQL (plugins/sqldrivers + libpq в lib/)\n");
    const bool listed = QSqlDatabase::drivers().contains(QStringLiteral("QPSQL"));
    // addDatabase реально загружает плагин и его зависимости (libpq.dll).
    QSqlDatabase db =
        QSqlDatabase::addDatabase(QStringLiteral("QPSQL"), QStringLiteral("ocr_selftest"));
    const bool valid = db.isValid() && db.driver() != nullptr;
    QSqlDatabase::removeDatabase(QStringLiteral("ocr_selftest"));
    printf("  QPSQL в списке: %d, драйвер загружен: %d\n", listed ? 1 : 0, valid ? 1 : 0);
    if (!listed || !valid) {
        printf("  FAIL: SQL-драйвер недоступен (проверьте plugins/sqldrivers и libpq в lib/)\n");
        return 1;
    }
    printf("  PASS\n");
    return 0;
}

int RunCountdownSelfTest() {
    printf("[окно отсчёта] таймер, Esc, досрочный клик (kCountdownMs=%d)\n",
           CaptureCountdown::kCountdownMs);

    // 1. Истечение таймера.
    {
        bool triggered = false;
        bool cancelled = false;
        auto* countdown = new CaptureCountdown(300);
        QObject::connect(countdown, &CaptureCountdown::Triggered, [&]() { triggered = true; });
        QObject::connect(countdown, &CaptureCountdown::Cancelled, [&]() { cancelled = true; });
        QTest::qWait(800);  // 300 мс отсчёт + обработка deleteLater
        if (!triggered || cancelled) {
            printf("  FAIL: таймер не сработал (triggered=%d, cancelled=%d)\n",
                   triggered ? 1 : 0, cancelled ? 1 : 0);
            return 1;
        }
        printf("  PASS: срабатывание по таймеру\n");
    }

    // 2. Esc через фильтр на уровне приложения (как реальное нажатие).
    {
        bool triggered = false;
        bool cancelled = false;
        auto* countdown = new CaptureCountdown(60000);
        QObject::connect(countdown, &CaptureCountdown::Triggered, [&]() { triggered = true; });
        QObject::connect(countdown, &CaptureCountdown::Cancelled, [&]() { cancelled = true; });
        QTest::qWait(200);
        QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
        QCoreApplication::sendEvent(countdown, &escape);
        QTest::qWait(200);
        if (triggered || !cancelled) {
            printf("  FAIL: Esc не отменил (triggered=%d, cancelled=%d)\n",
                   triggered ? 1 : 0, cancelled ? 1 : 0);
            return 1;
        }
        printf("  PASS: отмена по Esc\n");
    }

    // 3. Клик по окну = «снять сейчас».
    {
        bool triggered = false;
        bool cancelled = false;
        auto* countdown = new CaptureCountdown(60000);
        QObject::connect(countdown, &CaptureCountdown::Triggered, [&]() { triggered = true; });
        QObject::connect(countdown, &CaptureCountdown::Cancelled, [&]() { cancelled = true; });
        QTest::qWait(200);
        QMouseEvent press(QEvent::MouseButtonPress, QPointF(20, 20), QPointF(20, 20),
                          Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(countdown, &press);
        QTest::qWait(200);
        if (!triggered || cancelled) {
            printf("  FAIL: клик не снял (triggered=%d, cancelled=%d)\n",
                   triggered ? 1 : 0, cancelled ? 1 : 0);
            return 1;
        }
        printf("  PASS: досрочный съём по клику\n");
    }
    return 0;
}

int RunCaptureSelfTest() {
    printf("[захват экрана] фактическая среда: %s\n",
           qPrintable(ScreenCapture::PlatformDescription()));

    QString capture_error;
    auto backend = ScreenCapture::CreateBackend(&capture_error);
    if (!backend) {
        printf("  FAIL: механизм захвата недоступен: %s\n", qPrintable(capture_error));
        return 1;
    }
    printf("  backend: %s\n", qPrintable(backend->name()));

    const ScreenCaptureResult capture = backend->CaptureDesktop();
    if (!capture.success) {
        printf("  FAIL: %s\n", qPrintable(capture.error));
        return 1;
    }

    printf("  снимок %dx%d, мониторов: %d\n", capture.image.width(), capture.image.height(),
           static_cast<int>(capture.blocks.size()));
    for (const ScreenCaptureBlock& block : capture.blocks) {
        printf("    лог. %dx%d+(%d,%d), DPI %.2f -> блок %.0fx%.0f+(%d,%d)\n",
               block.logical_geometry.width(), block.logical_geometry.height(),
               block.logical_geometry.x(), block.logical_geometry.y(), block.dpr,
               block.image_size.width(), block.image_size.height(),
               block.image_offset.x(), block.image_offset.y());
    }

    // Согласованность: логическая точка центра каждого блока обязана
    // отображаться внутрь фактического блока снимка.
    for (const ScreenCaptureBlock& block : capture.blocks) {
        const QPointF center(block.logical_geometry.center());
        const QPointF mapped = block.MapToImage(center);
        if (mapped.x() < block.image_offset.x()
            || mapped.y() < block.image_offset.y()
            || mapped.x() > block.image_offset.x() + block.image_size.width()
            || mapped.y() > block.image_offset.y() + block.image_size.height()) {
            printf("  FAIL: отображение центра монитора вне блока: %.1f, %.1f\n",
                   mapped.x(), mapped.y());
            return 1;
        }
    }
    printf("  PASS\n");
    return 0;
}

int RunSelectMode(const OcrSettings& settings) {
    // Ручной режим: реальный захват экрана -> выделение мышью -> OCR.
    QString capture_error;
    auto backend = ScreenCapture::CreateBackend(&capture_error);
    if (!backend) {
        printf("Захват экрана недоступен: %s\n", qPrintable(capture_error));
        return 1;
    }
    const ScreenCaptureResult capture = backend->CaptureDesktop();
    if (!capture.success) {
        printf("Не удалось получить снимок: %s\n", qPrintable(capture.error));
        return 1;
    }
    printf("Снимок %dx%d (%s). Выделите область с текстом, Esc/ПКМ - отмена.\n",
           capture.image.width(), capture.image.height(),
           qPrintable(backend->name()));

    OcrProcessor processor(settings);
    QEventLoop loop;
    auto* selector = new ScreenSelector(nullptr);
    QObject::connect(selector, &ScreenSelector::Selected, [&](const QImage& region) {
        printf("Выделено %dx%d, распознавание...\n", region.width(), region.height());
        const OcrResult result = processor.ProcessImage(ImageProcessor::Prepare(region));
        if (result.success) {
            printf("---\n%s\n---\n", qPrintable(result.text));
        } else {
            printf("Ошибка: %s\n", qPrintable(result.error));
        }
        loop.quit();
    });
    QObject::connect(selector, &ScreenSelector::Cancelled, [&]() {
        printf("Отменено пользователем.\n");
        loop.quit();
    });
    selector->Start(capture);
    loop.exec();
    return 0;
}

int RunImageFile(const QString& file_path, const OcrSettings& settings) {
    QImage image(file_path);
    if (image.isNull()) {
        printf("Не удалось открыть изображение: %s\n", qPrintable(file_path));
        return 1;
    }
    OcrProcessor processor(settings);
    const OcrResult result = processor.ProcessImage(ImageProcessor::Prepare(image));
    if (!result.success) {
        printf("Ошибка: %s\n", qPrintable(result.error));
        return 1;
    }
    printf("%s", qPrintable(result.text));
    return 0;
}

}  // namespace

int main(int argc, char* argv[]) {
    QApplication app(argc, argv);  // QApplication: нужны QScreen/QPainter/виджеты

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("Проверка OCR-конвейера PatientBase"));
    parser.addHelpOption();
    parser.addOption({QStringLiteral("tessdata"),
                      QStringLiteral("Каталог с *.traineddata (иначе поиск как в приложении)."),
                      QStringLiteral("каталог")});
    parser.addOption({QStringLiteral("image"),
                      QStringLiteral("Распознать указанный файл изображения."),
                      QStringLiteral("файл")});
    parser.addOption({QStringLiteral("select"),
                      QStringLiteral("Интерактивно: захват экрана, выделение, OCR.")});
    parser.addOption({QStringLiteral("selftest-worker"), QStringLiteral("Автотест рабочего потока.")});
    parser.addOption({QStringLiteral("selftest-selector"), QStringLiteral("Автотест окна выделения.")});
    parser.addOption({QStringLiteral("selftest-capture"), QStringLiteral("Автотест захвата экрана.")});
    parser.addOption({QStringLiteral("selftest-countdown"), QStringLiteral("Автотест окна отсчёта.")});
    parser.addOption({QStringLiteral("selftest-dialog"), QStringLiteral("Автотест закрытия окна результата.")});
    parser.addOption({QStringLiteral("selftest-plugins"), QStringLiteral("Автотест загрузки SQL-плагина.")});
    parser.process(app);

    OcrSettings settings = OcrSettings::Load();
    if (parser.isSet(QStringLiteral("tessdata"))) {
        settings.tessdata_path = parser.value(QStringLiteral("tessdata"));
    }
    printf("tessdata: %s\nязыки: %s\n\n",
           qPrintable(settings.tessdata_path), qPrintable(settings.languages));

    if (parser.isSet(QStringLiteral("image"))) {
        return RunImageFile(parser.value(QStringLiteral("image")), settings);
    }
    if (parser.isSet(QStringLiteral("select"))) {
        return RunSelectMode(settings);
    }

    int failures = RunEngineTests(settings);
    if (parser.isSet(QStringLiteral("selftest-worker"))) {
        failures += RunWorkerTest(settings);
    }
    if (parser.isSet(QStringLiteral("selftest-selector"))) {
        failures += RunSelectorSelfTest();
    }
    if (parser.isSet(QStringLiteral("selftest-capture"))) {
        failures += RunCaptureSelfTest();
    }
    if (parser.isSet(QStringLiteral("selftest-countdown"))) {
        failures += RunCountdownSelfTest();
    }
    if (parser.isSet(QStringLiteral("selftest-dialog"))) {
        failures += RunDialogSelfTest();
    }
    if (parser.isSet(QStringLiteral("selftest-plugins"))) {
        failures += RunPluginsSelfTest();
    }

    printf("\n%s: %d ошибок\n", failures == 0 ? "ИТОГ OK" : "ИТОГ ЕСТЬ ОШИБКИ", failures);
    return failures == 0 ? 0 : 1;
}
