#include "printwindow.h"
#include "ui_printwindow.h"

#include "Common/casedocumentrepository.h"

#include <QPushButton>
#include <QCloseEvent>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QtGlobal>
#include <QMessageBox>
#include <exception>
#include <memory>
#include <QDesktopServices>
#include <QUrl>
#include <QFile>
#include <QFileInfo>
#include <QProcessEnvironment>
#include <QTimer>

namespace {

QString SafeFileName(const QString& file_name, const QString& fallback)
{
    const QString name = QFileInfo(file_name).fileName();
    if (name.isEmpty() || name == "." || name == "..") {
        return fallback;
    }
    return name;
}

void OpenDocument(const QString& file_path)
{
    QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(file_path).absoluteFilePath()));
}

bool WriteDocumentToFile(const QByteArray& content,
                         const QString& file_path,
                         QString* error)
{
    const QFileInfo info(file_path);
    QDir dir = info.absoluteDir();
    if (!dir.exists() && !dir.mkpath(".")) {
        if (error) {
            *error = QString("Не удалось создать каталог: %1").arg(dir.absolutePath());
        }
        return false;
    }

    QFile file(file_path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (error) {
            *error = file.errorString();
        }
        return false;
    }
    if (file.write(content) != content.size()) {
        file.close();
        if (error) {
            *error = "Не удалось записать документ из базы";
        }
        return false;
    }
    file.close();
    return true;
}

QByteArray HashFile(const QString& file_path, QString* error)
{
    QFile file(file_path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) {
            *error = file.errorString();
        }
        return QByteArray();
    }
    return QCryptographicHash::hash(file.readAll(), QCryptographicHash::Sha256).toHex();
}

bool IsValidDocx(const QString& file_path, QString* error)
{
    QFile file(file_path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) {
            *error = file.errorString();
        }
        return false;
    }
    const QByteArray header = file.read(4);
    if (header != QByteArray::fromHex("504b0304")) {
        if (error) {
            *error = QStringLiteral("Файл повреждён: это не DOCX/ZIP");
        }
        return false;
    }
    return true;
}

} // namespace

PrintWindow::PrintWindow(QWidget* parent,
                         WidgetHandler& widget_handler,
                         CaseDocumentRepository* documents)
    : QDialog(parent)
    , ui(new Ui::PrintWindow)
    , widget_handler_(widget_handler)
    , json_printer_(widget_handler)
    , documents_(documents)
{
    ui->setupUi(this);
    LaunchDocParser();
    ConnectAll();
}

PrintWindow::~PrintWindow()
{
    delete ui;
}

void PrintWindow::ConnectAll(){
    connect(ui->PrintButton, &QPushButton::clicked, this, &PrintWindow::print_button_clicked);
    connect(ui->CancelButton, &QPushButton::clicked, this, &PrintWindow::cancel_button_clicked);
    connect(ui->SaveToDbButton, &QPushButton::clicked, this, &PrintWindow::SaveToDatabase);
    connect(ui->Hystory, &QCheckBox::clicked, this, &PrintWindow::AllHystoryCheked);
}


void PrintWindow::AllHystoryCheked() {
    auto all_hystory_check_box = qobject_cast<QCheckBox*>(sender());
    auto SetEnabledAndCheckedToFalse = [](QCheckBox* check_box) {
        check_box->setEnabled(false);
        check_box->setChecked(false);
    };
    auto check_boxes = ui->groupBox->findChildren<QCheckBox*>();

    if (all_hystory_check_box->isChecked()) {
        for (auto& check_box : check_boxes) {
            if (check_box != all_hystory_check_box) {
                SetEnabledAndCheckedToFalse(check_box);
            }
        }
    } else if (!all_hystory_check_box->isChecked()) {
        for (auto& check_box : check_boxes) {
            if (check_box != all_hystory_check_box) {
                check_box->setEnabled(true);
            }
        }
    }
}

void PrintWindow::LaunchDocParser() {
    QString doc_parser_FilePath;
    QString basePath = QCoreApplication::applicationDirPath();

#ifdef Q_OS_WIN
    doc_parser_FilePath = basePath + "/DocParser.exe";
#elif defined(Q_OS_LINUX)
    doc_parser_FilePath = basePath + "/DocParser.bin";

    // Для Linux: убеждаемся, что файл имеет права на выполнение
    QFile::Permissions perms = QFile::permissions(doc_parser_FilePath);
    if (!(perms & QFile::ExeUser)) {
        QFile::setPermissions(doc_parser_FilePath,
                              perms | QFile::ExeUser | QFile::ExeGroup | QFile::ExeOther);
    }
#else
    doc_parser_FilePath = basePath + "/DocParser";
#endif

    // Проверяем существование файла
    if (!QFile::exists(doc_parser_FilePath)) {
        QMessageBox::warning(this, "Ошибка",
                           QString("Файл не найден: %1").arg(doc_parser_FilePath));
        return;
    }

    DocParser = std::make_unique<QProcess>(this);
    connect(DocParser.get(), &QProcess::finished, this, [this](int exitCode, QProcess::ExitStatus exitStatus) {
        // Обработка завершения процесса
        if (exitStatus == QProcess::CrashExit) {
            QMessageBox::warning(this, "Ошибка", "DocParser завершился с ошибкой.");
            QTimer::singleShot(0, this, [this] { LaunchDocParser(); }); // Перезапустить процесс
        } else if (exitCode != 0) {
            // например, не найден шаблон или не тот язык системы: не оставляем окно висеть
            ui->PrintButton->setEnabled(true);
            ui->LoadLable->setText("");
            QMessageBox::warning(this, "Ошибка", QString("DocParser завершился с ошибкой (код %1).").arg(exitCode));
            QTimer::singleShot(0, this, [this] { LaunchDocParser(); });
        }
    });
    connect(DocParser.get(), &QProcess::readyReadStandardOutput, this, &PrintWindow::HandleDocParserOutput);
    DocParser->start(doc_parser_FilePath);

    if (!DocParser->waitForStarted()) {
        QMessageBox::warning(this, "Не удалось запустить процесс: DocParser",
                           DocParser->errorString());
        // Не оставляем unique_ptr на объект, который будет удалён event loop.
        DocParser->deleteLater();
        DocParser.release();
    }
}

void PrintWindow::SetCaseContext(int case_id)
{
    current_case_id_ = case_id;
    // Кэш сгенерированных дневников привязан к случаю: новый случай должен
    // начинаться с нового раунда Current*, но не перерандомливать старый.
    json_printer_.SetCaseContext(case_id);
    SetSaveButtonVisible(false);
}

void PrintWindow::ResetDocumentContext()
{
    pending_case_id_ = current_case_id_;
    pending_file_path_.clear();
    pending_kind_.clear();
    document_saved_ = false;
    SetSaveButtonVisible(false);
}

void PrintWindow::SetSaveButtonVisible(bool visible)
{
    // Скрытая кнопка не занимает место в нижнем ряду до момента печати истории.
    ui->SaveToDbButton->setVisible(visible);
    ui->SaveToDbButton->setEnabled(visible);
}

void PrintWindow::SetClientBlocked(bool blocked)
{
    const Qt::WindowModality wanted = blocked ? Qt::ApplicationModal : Qt::NonModal;
    if (windowModality() == wanted) {
        return;
    }

    // Смена modality на уже показанном окне вступает в силу после hide/show.
    const bool was_visible = isVisible();
    if (was_visible) {
        hide();
    }
    setWindowModality(wanted);
    if (was_visible) {
        show();
        raise();
        activateWindow();
    }
}

void PrintWindow::BindDocumentFile(const QString& file_path, bool file_ready)
{
    pending_case_id_ = current_case_id_;
    pending_file_path_ = file_path;
    pending_kind_ = QStringLiteral("ALL_HYSTORY");
    document_saved_ = false;

    const bool can_save = pending_case_id_ > 0;
    // При генерации кнопка появится после "file complite"; при открытии готового файла — сразу.
    SetSaveButtonVisible(file_ready && can_save);
    ui->PrintButton->setEnabled(true);
    if (can_save) {
        ui->LoadLable->setText(file_ready
                                   ? QString("Файл истории готов: %1").arg(file_path)
                                   : QString("Файл истории: %1").arg(file_path));
    } else {
        ui->LoadLable->setText(
            QString("Открыт файл: %1. Случай не сохранён, запись в базу недоступна.")
                .arg(file_path));
    }
}

bool PrintWindow::TryUseExistingAllHystory(const QString& local_path,
                                           const DbDocumentData* db_document)
{
    const QFileInfo local_info(local_path);
    const bool local_exists = local_info.exists() && local_info.isFile() &&
                              local_info.size() > 0;

    const QString base_name = local_info.completeBaseName();
    if (base_name.contains(QStringLiteral("(из БД)")) ||
        base_name.contains(QStringLiteral("(загружено в БД")) ||
        base_name.contains(QStringLiteral("(not valid"))) {
        return false;
    }

    if (!db_document && !local_exists) {
        return false;
    }

    const auto write_db_copy = [this, &local_info, db_document](QString* out_path) -> bool {
        QString db_path = QDir(local_info.absolutePath())
                              .filePath(SafeFileName(db_document->file_name, local_info.fileName()));
        QString db_error;
        if (QFileInfo::exists(db_path) && !QFile::remove(db_path)) {
            db_error = QStringLiteral("Закройте файл в Word и повторите.");
        }
        if (!db_error.isEmpty()) {
            QMessageBox::warning(this, "Ошибка", db_error);
            return false;
        }
        if (!WriteDocumentToFile(db_document->content, db_path, &db_error)) {
            QMessageBox::warning(this, "Ошибка", db_error);
            return false;
        }
        if (out_path) {
            *out_path = db_path;
        }
        return true;
    };

    const auto ask_simple = [this](const QString& text) -> int {
        QMessageBox ask(this);
        ask.setIcon(QMessageBox::Question);
        ask.setWindowTitle(QStringLiteral("Вся история"));
        ask.setText(text);
        QAbstractButton* open_existing =
            ask.addButton(QStringLiteral("Открыть ранее редактированный случай"), QMessageBox::AcceptRole);
        QAbstractButton* regenerate =
            ask.addButton(QStringLiteral("Сгенерировать новый"), QMessageBox::DestructiveRole);
        ask.addButton(QStringLiteral("Отмена"), QMessageBox::RejectRole);
        ask.exec();
        if (ask.clickedButton() == open_existing) {
            return 1;
        }
        if (ask.clickedButton() == regenerate) {
            return 2;
        }
        return 0;
    };

    const QString open_or_generate = QStringLiteral("Открыть ранее редактированный случай ") +
                                     QStringLiteral("или сгенерировать новую историю?");

    if (db_document && !local_exists) {
        const int choice = ask_simple(QStringLiteral("В базе данных уже есть история болезни по этому случаю.\n") + open_or_generate);
        if (choice == 2) {
            return false;
        }
        if (choice != 1) {
            return true;
        }
        QString db_path;
        if (!write_db_copy(&db_path)) {
            return true;
        }
        BindDocumentFile(db_path, true);
        OpenDocument(db_path);
        return true;
    }

    if (!db_document && local_exists) {
        const int choice = ask_simple(QStringLiteral("Локальный файл истории уже существует.\n") + open_or_generate);
        if (choice == 2) {
            return false;
        }
        if (choice == 1) {
            BindDocumentFile(local_path, true);
            OpenDocument(local_path);
        }
        return true;
    }

    QString local_hash_error;
    const QByteArray local_hash = HashFile(local_path, &local_hash_error);
    const bool hashes_known = local_hash_error.isEmpty() && !local_hash.isEmpty();
    const bool same_content = hashes_known &&
                              db_document->sha256.compare(QString::fromLatin1(local_hash),
                                                          Qt::CaseInsensitive) == 0;

    if (same_content) {
        const int choice = ask_simple(QStringLiteral("Найдена ранее сохраненная история болезни.\n") + open_or_generate);
        if (choice == 2) {
            return false;
        }
        if (choice == 1) {
            BindDocumentFile(local_path, true);
            OpenDocument(local_path);
        }
        return true;
    }

    const QDateTime local_mtime = local_info.lastModified();
    const QDateTime db_source_mtime = db_document->source_mtime;
    const bool db_source_known = db_source_mtime.isValid();
    const QDateTime db_time = db_source_known ? db_source_mtime : db_document->updated_at;
    const bool db_time_known = db_time.isValid();

    QString newer_text = QStringLiteral("нельзя надёжно определить, какая версия новее");
    if (db_time_known) {
        const qint64 diff = local_mtime.toSecsSinceEpoch() - db_time.toSecsSinceEpoch();
        if (diff > 10 * 60) {
            newer_text = QStringLiteral("локальный файл");
        } else if (diff < -10 * 60) {
            newer_text = QStringLiteral("версия из базы");
        }
    }

    QString text = QStringLiteral("Найдены две версии истории, содержимое отличается.\n\nЛокальный файл: изменён %1\nВерсия в базе: %2\nНовее: %3\n\nКакую версию открыть?")
                       .arg(local_mtime.toString(QStringLiteral("dd.MM.yyyy HH:mm")),
                            db_source_known
                                ? QStringLiteral("файл от %1")
                                      .arg(db_source_mtime.toString(QStringLiteral("dd.MM.yyyy HH:mm")))
                                : QStringLiteral("время исходного файла неизвестно, сохранена в БД %1")
                                      .arg(db_document->updated_at.toString(QStringLiteral("dd.MM.yyyy HH:mm"))),
                            newer_text);

    if (!hashes_known) {
        text.prepend(QStringLiteral("Не удалось сравнить файлы по содержанию.\n\n"));
    }

    QMessageBox ask(this);
    ask.setIcon(QMessageBox::Question);
    ask.setWindowTitle(QStringLiteral("Вся история"));
    ask.setText(text);
    QAbstractButton* open_local =
        ask.addButton(QStringLiteral("Открыть локальный файл"), QMessageBox::AcceptRole);
    QAbstractButton* open_db =
        ask.addButton(QStringLiteral("Открыть версию из базы"), QMessageBox::AcceptRole);
    QAbstractButton* regenerate =
        ask.addButton(QStringLiteral("Сгенерировать новый"), QMessageBox::DestructiveRole);
    ask.addButton(QStringLiteral("Отмена"), QMessageBox::RejectRole);
    ask.exec();

    QAbstractButton* clicked = ask.clickedButton();
    if (clicked == regenerate) {
        return false;
    }
    if (clicked == open_local) {
        BindDocumentFile(local_path, true);
        OpenDocument(local_path);
        return true;
    }
    if (clicked == open_db) {
        QString db_path;
        if (!write_db_copy(&db_path)) {
            return true;
        }
        BindDocumentFile(db_path, true);
        OpenDocument(db_path);
        return true;
    }
    return true;
}

QString PrintWindow::AllHystoryFilePath() const
{
    QString name = QString::fromStdString(widget_handler_.GetWidgetValue("PatientFIO") + " " +
                                          widget_handler_.GetWidgetValue("IncomeDate"));
    // отсекаем время от даты поступления
    name = name.chopped(6);
    return QString("Output/ALL_HYSTORY/%1.docx").arg(name);
}

void PrintWindow::cancel_button_clicked(){
    for (auto& widget : ui->groupBox->children()) {
        if (auto check_box = qobject_cast<QCheckBox*>(widget)) {
            check_box->setChecked(false);
        }
    }
    ui->PrintButton->setEnabled(true);
    ui->LoadLable->setText("");
    reject();
}

void PrintWindow::print_button_clicked(){
    std::vector<std::string> doc_to_parse = CollectDocumentsToParse();
    if (doc_to_parse.empty()) { return; }

    ResetDocumentContext();
    SetClientBlocked(doc_to_parse[0] == "ALL_HYSTORY");

    try {
        widget_handler_.FillWidgetsMap();
        if (doc_to_parse[0] == "ALL_HYSTORY") {
            const QString file_path = AllHystoryFilePath();

            DbDocumentData db_document;
            const DbDocumentData* db_ptr = nullptr;
            if (current_case_id_ > 0 && documents_) {
                QString db_error;
                const auto document = documents_->Load(
                    current_case_id_, QStringLiteral("ALL_HYSTORY"), &db_error);
                if (!db_error.isEmpty()) {
                    QMessageBox::warning(this, "Ошибка базы данных", db_error);
                } else if (document.has_value() && !document->content.isEmpty()) {
                    db_document.file_name = document->file_name;
                    db_document.content = document->content;
                    db_document.sha256 = document->sha256;
                    db_document.updated_at = document->updated_at;
                    db_document.source_mtime = document->source_mtime;
                    db_document.source_size = document->source_size;
                    db_ptr = &db_document;
                }
            }

            if (TryUseExistingAllHystory(file_path, db_ptr)) {
                return;
            }

            if (current_case_id_ <= 0) {
                QMessageBox::warning(this, "Внимание",
                                     "Случай не сохранён, документ не будет привязан к базе.");
            }
            BindDocumentFile(file_path);
        }

        json_printer_.MakeJSONFromData(std::move(doc_to_parse));
    } catch (const std::exception& error) {
        QMessageBox::warning(this, "Ошибка подготовки печати",
                             QString("Не удалось сформировать patient_data.json:\n\n%1").arg(error.what()));
        ui->PrintButton->setEnabled(true);
        ui->LoadLable->setText("");
        return;
    }

    if (DocParser && DocParser->state() == QProcess::Running) {
        DocParser->write("read_json\n");
    } else {
        QMessageBox::warning(this, "Упс...", "Что-то пошло не так, попробуйте еще раз");
        LaunchDocParser();
    }
    ui->PrintButton->setEnabled(false);
    ui->LoadLable->setText("Вывод истории в docx, ожидайте...");
}

void AddToPrintIfChecked(const QCheckBox* checkbox, std::vector<std::string>& docs_to_parse) {
    if (checkbox->isChecked()) {
        docs_to_parse.push_back(checkbox->objectName().toStdString());
    }
}

std::vector<std::string> PrintWindow::CollectDocumentsToParse() {
    std::vector<std::string> doc_to_parse;
    if (ui->Hystory->isChecked()) {
        doc_to_parse.push_back("ALL_HYSTORY");
    } else {
        AddToPrintIfChecked(ui->FirstExamination, doc_to_parse);
        AddToPrintIfChecked(ui->RoundExamination, doc_to_parse);
        AddToPrintIfChecked(ui->Operation1, doc_to_parse);
        AddToPrintIfChecked(ui->Operation2, doc_to_parse);
        AddToPrintIfChecked(ui->Epicrisis, doc_to_parse);
        AddToPrintIfChecked(ui->Form045, doc_to_parse);
        AddToPrintIfChecked(ui->AppointmentList, doc_to_parse);
    }
    return doc_to_parse;
}

void PrintWindow::updateProgressBar(const QString& value){
    // Обновляем прогресс бар
    ui->LoadLable->setText(value);
    // QCoreApplication::processEvents();
}

void PrintWindow::HandleDocParserOutput()
{
    if (!DocParser) {
        return;
    }

    // Читаем все доступные данные из стандартного вывода
    while (DocParser->canReadLine()) {
        QByteArray outputLine = DocParser->readLine();
        QString outputString = QString::fromUtf8(outputLine);
        if (outputString.trimmed() == "file complite") {
            // Кнопка сохранения в БД появляется только после готовности всей истории.
            const bool is_history = pending_kind_ == QStringLiteral("ALL_HYSTORY");
            const bool can_save = is_history && pending_case_id_ > 0 &&
                                  !pending_file_path_.isEmpty();
            SetSaveButtonVisible(can_save);
            ui->PrintButton->setEnabled(true);
            if (can_save) {
                // DocParser печатает "file complite" до открытия DOCX, поэтому existence
                // проверяем только в момент нажатия кнопки. Окно оставляем открытым.
                ui->LoadLable->setText(
                    QFileInfo::exists(pending_file_path_)
                        ? QString("Документ готов. Сохраните его в базу: %1").arg(pending_file_path_)
                        : QString("Документ выводится. Сохраните его в базу после появления файла: %1")
                              .arg(pending_file_path_));
            } else {
                ui->LoadLable->setText("");
                // Для всей истории окно остаётся открытым до явного закрытия пользователем.
                if (pending_kind_ != QStringLiteral("ALL_HYSTORY")) {
                    hide();
                }
            }
        }
    }
}

bool PrintWindow::SaveToDatabase()
{
    if (!documents_ || pending_case_id_ <= 0 || pending_file_path_.isEmpty()) {
        return false;
    }

    const QFileInfo info(pending_file_path_);
    if (!info.exists() || !info.isFile()) {
        QMessageBox::warning(this, "Сохранение в базу",
                             QStringLiteral("Файл ещё не появился. Дождитесь окончания вывода DocParser."));
        return false;
    }

    QString validation_error;
    if (!IsValidDocx(pending_file_path_, &validation_error)) {
        QMessageBox::warning(this, "Сохранение в базу", validation_error);
        return false;
    }

    QString error;
    if (!documents_->SaveFile(pending_case_id_, pending_kind_, pending_file_path_,
                              info.lastModified(), info.size(), &error)) {
        ui->LoadLable->setText("Не удалось сохранить документ в базу");
        QMessageBox::warning(this, "Ошибка сохранения в базу", error);
        return false;
    }

    document_saved_ = true;
    ui->LoadLable->setText(QString("Документ сохранён в базу данных: %1").arg(pending_file_path_));
    QMessageBox::information(this, "Сохранено в базу",
                             "Актуальная версия документа сохранена в базу данных.");
    return true;
}

void PrintWindow::closeEvent(QCloseEvent* event)
{
    QDialog::closeEvent(event);
}

void PrintWindow::reject()
{
    QDialog::reject();
}
