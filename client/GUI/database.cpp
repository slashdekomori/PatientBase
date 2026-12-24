#include "database.h"
#include "qevent.h"
#include "ui_addanaliseswindow.h"
#include "ui_database.h"

#include "Common/departmentinforepository.h"
#include "Common/documentsync.h"

#include "GUI/capturecountdown.h"
#include "GUI/ocrresultdialog.h"
#include "GUI/screenselector.h"
#include "OCR/screencapture.h"

#include <QAction>
#include <QCompleter>
#include <QCoreApplication>
#include <QDate>
#include <QDesktopServices>
#include <QDir>
#include <QMessageBox>
#include <QSignalBlocker>
#include <QThread>
#include <QTimer>
#include <QUrl>


namespace {

QDate DateFromVariant(const QVariant& value)
{
    QDate date = value.toDate();
    if (date.isValid()) {
        return date;
    }

    const QString text = value.toString().trimmed();
    date = QDate::fromString(text, "yyyy-MM-dd");
    if (date.isValid()) {
        return date;
    }
    return QDate::fromString(text, "dd.MM.yyyy");
}

QVector<DopObservationRow> BuildDopObservationRows(const std::unordered_map<QString, QVariant>& data)
{
    QVector<DopObservationRow> rows;

    auto append_unique = [&rows](const DopObservationRow& row) {
        if (row.isEmpty()) {
            return;
        }
        const QString date_key = row.date.toString("dd.MM.yyyy");
        for (const auto& existing : rows) {
            if (existing.date.toString("dd.MM.yyyy") == date_key &&
                existing.variant.trimmed() == row.variant.trimmed() &&
                existing.text.trimmed() == row.text.trimmed()) {
                return;
            }
        }
        rows.push_back(row);
    };

    for (int i = 1; i <= Constants::NUMBER_OF_DOP_OBSLEDOVANIYA; ++i) {
        const QString suffix = QString::number(i);
        const auto variant_it = data.find("DopObsledovanieVariant" + suffix);
        const auto text_it = data.find("DopObsledovanieText" + suffix);
        const auto date_it = data.find("DopObsledovanieDate" + suffix);
        if (variant_it == data.end() && text_it == data.end() && date_it == data.end()) {
            continue;
        }

        DopObservationRow row;
        row.variant = variant_it == data.end() ? QString() : variant_it->second.toString().trimmed();
        row.text = text_it == data.end() ? QString() : text_it->second.toString().trimmed();
        row.date = date_it == data.end() ? QDate::currentDate() : DateFromVariant(date_it->second);
        if (!row.date.isValid()) {
            row.date = QDate::currentDate();
        }
        append_unique(row);
    }

    const auto json_it = data.find("DopObsledovaniyaJson");
    if (json_it != data.end()) {
        for (const auto& row : AddAnalisesWindow::ParseRowsJson(json_it->second.toString())) {
            append_unique(row);
        }
    }

    return rows;
}

} // namespace


DataBase::DataBase(QWidget *parent)
    : QMainWindow(parent)
    , ui(new Ui::DataBase)
    , data_base_(this)
    , case_documents_()
    , diaries_parser_(widget_handler_)
    , print_window(new PrintWindow(this, widget_handler_, &case_documents_))
    , search_window(new SearchWindow(this, data_base_, mkb_map_, &case_documents_))

{
    ui->setupUi(this);

    // Для queued-сигнала из фонового потока синхронизации DOCX.
    qRegisterMetaType<DocumentSyncResult>("DocumentSyncResult");

    autosave_timer_ = new QTimer(this);
    autosave_timer_->setSingleShot(true);
    autosave_timer_->setInterval(kAutosaveDelayMs);
    connect(autosave_timer_, &QTimer::timeout, this, &DataBase::AutosaveTimeout);

    ui->TabWidget->setCurrentIndex(0);
    widget_handler_.CollectWidgetFromTab(ui->TabWidget);
    // После появления QScrollArea штатные поля допобследований и дополнительные
    // колонки ОАК/ОАМ/БХ живут внутри scrollAreaWidgetContents. CollectWidgets()
    // не заходит в обычный QWidget, поэтому собираем их отдельно.
    widget_handler_.AddWidgetsFromWindow(dop_analises_window.ui->scrollAreaWidgetContents,
                                         "Дополнительные анализы");
    // groupBox нужен для скрытого поля DopObsledovaniyaJson, которое лежит
    // непосредственно в groupBoxLayout.
    widget_handler_.AddWidgetsFromWindow(dop_analises_window.ui->groupBox, "Дополнительные анализы");
    ConnectAll();
    SetSettings();

    QStringList observation_items;
    if (auto combo = dop_analises_window.ui->groupBox->findChild<QComboBox*>("DopObsledovanieVariant1")) {
        for (int i = 0; i < combo->count(); ++i) {
            const QString item = combo->itemText(i).trimmed();
            if (!item.isEmpty() && !observation_items.contains(item)) {
                observation_items.push_back(item);
            }
        }
    }
    dop_analises_window.SetVariantItems(observation_items);
    // если вносились изменения в графические интерфейс - получаем все значения полей и их тип для формирования таблицы
    // widget_handler_.Foo();

    // Заполнение комбобоксов значениями настроек меняет currentIndex — это ещё
    // не правка пользователя. Сбрасываем флаг и отменяем автосохранение, чтобы
    // при первом запуске не предлагалось сохранить пустой случай.
    is_changed_from_last_print = false;
    if (autosave_timer_) {
        autosave_timer_->stop();
    }

    // Проверка локальных историй после запуска: не блокирует UI.
    StartDocxSync();
}




void DataBase::closeEvent(QCloseEvent *event){
    if (autosave_timer_) {
        autosave_timer_->stop();
    }
    // Спрашиваем только когда данные действительно менялись. Один флаг
    // is_saved не подходит: он false и при первом запуске, и после открытия
    // случая без правок.
    if (is_changed_from_last_print) {
        QMessageBox::StandardButton reply;
        reply = QMessageBox::question(this, "Внимание", "Вы не сохранили случай, сохранить перед завершение программы?",
                                      QMessageBox::Yes | QMessageBox::No);
        if (reply == QMessageBox::Yes) {
            SaveButtonClicked();
            if (patient_id_ == std::nullopt) {
                event->ignore();
                return;
            }
        }
    }
    if (docx_sync_thread_ && docx_sync_thread_->isRunning()) {
        docx_sync_thread_->requestInterruption();
        docx_sync_thread_->quit();
        if (!docx_sync_thread_->wait(5000)) {
            docx_sync_thread_->wait(1000);
        }
    }
    if (print_window->DocParser && print_window->DocParser->state() == QProcess::Running) {
        print_window->DocParser->write("exit\n");
        print_window->DocParser->terminate(); // Попробовать корректно завершить процесс
        print_window->DocParser->waitForFinished(); // Дождаться завершения
    }
    event->accept();
}

void DataBase::ConnectAll() {
    SetCompletters();
    ConnectQObjectToCheckbox();
    connect(ui->BirthdayDate, &QDateEdit::editingFinished, this, &DataBase::FillVitalIfKnownDateofBirth);
    ConnectMedicines();
    ConnectButtons();
    ConnectWidgetsToCheckIfDataChanged();
    connect(ui->PatientFIO, &QLineEdit::editingFinished, this, &DataBase::ChangeNameToCorrect);
    ConnectDopAnalisesWidgetsToDopAnalisesButton();
    ConnectDopAnalisesComboBoxesToDescriptionParser();

    for (int i = 1; i <= 5; ++i) {
        if (auto* combo = findChild<QComboBox*>("ManipulationVariant" + QString::number(i))) {
            connect(combo, &QComboBox::currentTextChanged, this, [this]() {
                ParseDictionaryDescription("манипуляции после поступления",
                                           "ManipulationVariant", "ManipulationText");
            });
        }
    }
    for (int i = 1; i <= 4; ++i) {
        if (auto* combo = findChild<QComboBox*>("ConsultationVariant" + QString::number(i))) {
            connect(combo, &QComboBox::currentTextChanged, this, [this]() {
                ParseDictionaryDescription("консультации",
                                           "ConsultationVariant", "ConsultationText");
            });
        }
    }
    connect(ui->make_copy_action, &QAction::triggered, this, &DataBase::on_copy_triggered);
    connect(ui->import_local_histories_action, &QAction::triggered, this, &DataBase::ImportLocalHistories);
    connect(ui->open_sync_log_action, &QAction::triggered, this, &DataBase::OpenDocxSyncLog);
}

void DataBase::ConnectMedicines(){
    for (int i = 1; i <= 9; i++) {
        QString index = "MedicineVariant" + QString::number(i);
        auto medicine = ui->Medicines_and_fisio_tab->findChild<QComboBox*>(index);
        connect(medicine, &QComboBox::currentTextChanged, this, &DataBase::TryToParseMedicineAdministrationMethod);

    }
    connect(ui->OutComeDate, &QDateTimeEdit::editingFinished, this, &DataBase::OutComeDateEditingFinished);
}



void DataBase::ConnectButtons() {
    connect(ui->PrintButton, &QPushButton::clicked, this, &DataBase::PrintButtonClicked);
    connect(ui->SaveButton, &QPushButton::clicked, this, &DataBase::SaveButtonClicked);
    connect(ui->SearchButton, &QPushButton::clicked, this, &DataBase::SearchButtonClicked);
    connect(ui->AddAnalisesButton, &QPushButton::clicked, this, &DataBase::AddAnalisesButtonClicked);
    connect(ui->settings_action, &QAction::triggered, this, &DataBase::OpenSettingsWindow);
    connect(ui->ocr_action, &QAction::triggered, this, &DataBase::OcrActionTriggered);
}

void DataBase::SetSettings() {
    settings_setter_.SetSettings({
                                  {ui->DoctorName, "доктора"},
                                  {ui->Operator, "доктора"},
                                  {ui->Operator2, "доктора"},
                                  {ui->Asistent, "доктора"},
                                  {ui->Asistent2, "доктора"},
                                  {ui->Anesteziolog, "анестезиологи"},
                                  {ui->Anesteziolog2, "анестезиологи"},
                                  {ui->AnestesisticNurse, "медицинские анестезиологические сестры"},
                                  {ui->AnestesisticNurse2, "медицинские анестезиологические сестры"},
                                  {ui->OperationNurse, "медицинские операционные сестры"},
                                  {ui->Sanitar, "медицинские операционные сестры"},
                                  {ui->Sanitar2, "медицинские операционные сестры"},
                                  {ui->OperationNurse2, "медицинские операционные сестры"},
                                  {ui->ImplantsAfterOperation1, "импланты"},
                                  {ui->ImplantsAfterOperation2, "импланты"},
                                  {ui->OborudovanieInOperation1, "медицинское оборудование"},
                                  {ui->OborudovanieInOperation2, "медицинское оборудование"}
    });
    for (int i = 1; i <= Constants::NUMBER_OF_MEDICINES; i++) {
        QString index = "MedicineVariant" + QString::number(i);
        settings_setter_.SetSettings({{ui->Medicines_and_fisio_tab->findChild<QComboBox*>(index), "лекарственные препараты"}});
        settings_setter_.SetSettings({{ui->Medicines_and_fisio_tab->findChild<QComboBox*>(index), "лекарственные препараты дополнительно"}});

    }
    for (int i = 1; i <= Constants::NUMBER_OF_FISIOPROCEDURES; i++) {
        QString index = "FisioVariant" + QString::number(i);
        settings_setter_.SetSettings({{ui->Medicines_and_fisio_tab->findChild<QComboBox*>(index), "физиопроцедуры"}});
    }
    for (int i = 1; i <= Constants::NUMBER_OF_DOP_OBSLEDOVANIYA; i++) {
        QString index = "DopObsledovanieVariant" + QString::number(i);
        settings_setter_.SetSettings({{dop_analises_window.ui->groupBox->findChild<QComboBox*>(index), "обследования"}});
    }
    for (int i = 1; i <= 5; ++i) {
        QString index = "ManipulationVariant" + QString::number(i);
        auto* combo = findChild<QComboBox*>(index);
        QSignalBlocker blocker(combo);
        settings_setter_.SetSettings({{combo, "манипуляции после поступления"}});
    }
    for (int i = 1; i <= 4; ++i) {
        QString index = "ConsultationVariant" + QString::number(i);
        auto* combo = findChild<QComboBox*>(index);
        QSignalBlocker blocker(combo);
        settings_setter_.SetSettings({{combo, "консультации"}});
    }
}

void DataBase::FillForms(std::unordered_map<QString, QVariant>&& widgets_data) {

    widget_handler_.FillForms(std::move(widgets_data));
    last_income_date_ = ui->IncomeDate->dateTime();

    const auto dop_rows = BuildDopObservationRows(widgets_data);
    // Не помечаем открытый случай как изменённый только потому, что заполнили формы.
    QSignalBlocker dop_window_blocker(&dop_analises_window);
    QSignalBlocker json_blocker(dop_analises_window.ui->DopObsledovaniyaJson);
    dop_analises_window.SetRows(dop_rows);

    auto pos_id = widgets_data.find("id");
    if (pos_id != widgets_data.end()) {
        patient_id_ = widgets_data.at("id").toInt();
        dates_is_filled = true;
        ui->statusbar->showMessage("открыт случай для редактирования");
    } else {
        patient_id_.reset();
        dates_is_filled = false;
        ui->statusbar->showMessage("открыта копия случая");
    }

    // обозначим что данные поменялись
    is_changed_from_last_print = false;
    is_saved = false;
    if (autosave_timer_) {
        autosave_timer_->stop();
    }

    CheckDopAnalises();

    ui->TabWidget->setCurrentIndex(0);
    // for (const auto& child : ui->diaries_scroll_area->children()) {
    //     if (QLabel* label = qobject_cast<QLabel*>(child)) {
    //         delete child;
    //     }
    // }

}


DataBase::~DataBase()
{
    delete ui;
}


void DataBase::SearchButtonClicked(){

    if (is_changed_from_last_print) {
        QMessageBox::StandardButton reply;
        reply = QMessageBox::question(this, "Внимание", "Вы хотите сохранить текущий случай?",
                                      QMessageBox::Yes | QMessageBox::No);
        if (reply == QMessageBox::Yes) {
            SaveButtonClicked();
        }
    }
    // При каждом открытии обновляем таблицу так же, как по Enter в строке поиска.
    search_window->RefreshData();
    search_window->show();

}


void DataBase::SaveButtonClicked() {
    if (autosave_timer_) {
        autosave_timer_->stop();
    }

    if (patient_id_ == std::nullopt) {

        patient_id_ = data_base_.AddNewPatient(widget_handler_.GetAllWidgets());
        if (patient_id_ == std::nullopt) {
            QMessageBox::warning(this, "Ошибка сохранения", "Попробуйте еще раз");
        } else {
            ui->statusbar->showMessage("Случай успешно сохранен");
            is_saved = true;
            is_changed_from_last_print = false;
        }

    } else {
        if(data_base_.UpdateRowById(patient_id_.value(), widget_handler_.GetAllWidgets())) {
            ui->statusbar->showMessage("Случай успешно обновлен");
            is_saved = true;
            is_changed_from_last_print = false;
        } else {
            QMessageBox::warning(this, "Ошибка сохранения", "Попробуйте еще раз");
        }
    }
}



void DataBase::on_IncomeDate_editingFinished() {
    // Реагируем только на реальное изменение значения: правый клик/копирование
    // не должны открывать модальный диалог и перезаписывать даты.
    if (handling_income_date_edit_ || !ui || !ui->IncomeDate) {
        return;
    }

    const QDateTime new_value = ui->IncomeDate->dateTime();
    if (last_income_date_.isValid() && last_income_date_ == new_value) {
        return;
    }
    last_income_date_ = new_value;

    handling_income_date_edit_ = true;
    // Модальный диалог не должен переоткрываться из повторного editingFinished.
    QObject::disconnect(ui->IncomeDate, &QDateTimeEdit::editingFinished,
                        this, &DataBase::on_IncomeDate_editingFinished);

    auto dates_widgets = widget_handler_.GetAllDates();
    QSignalBlocker income_date_blocker(ui->IncomeDate);

    if (dates_is_filled) {
        QMessageBox::StandardButton reply;
        reply = QMessageBox::question(this, "Вы уже вводили дату поступления",
                                      "Вы хотите перезаписать все остальные даты?",
                                      QMessageBox::Yes | QMessageBox::No);
        if (reply == QMessageBox::No) {
            handling_income_date_edit_ = false;
            QObject::connect(ui->IncomeDate, &QDateTimeEdit::editingFinished,
                             this, &DataBase::on_IncomeDate_editingFinished);
            return;
        }
    }

    for (auto& widget : dates_widgets) {
        widget->blockSignals(true);
        if (const auto& date_edit = qobject_cast<QDateEdit*>(widget)) {
            if (date_edit != ui->BirthdayDate &&
                date_edit != ui->AIGDate &&
                date_edit != ui->KokavDate) {
                date_edit->setDate(ui->IncomeDate->date());
            }
        } else if (const auto& date_time_edit = qobject_cast<QDateTimeEdit*>(widget)) {
            if (date_time_edit != ui->IncomeDate) {
                date_time_edit->setDateTime(ui->IncomeDate->dateTime());
            }
        }
        widget->blockSignals(false);
    }
    dates_is_filled = true;

    handling_income_date_edit_ = false;
    QObject::connect(ui->IncomeDate, &QDateTimeEdit::editingFinished,
                     this, &DataBase::on_IncomeDate_editingFinished);
}

void DataBase::OutComeDateEditingFinished() {
    auto tab = ui->Medicines_and_fisio_tab;
    for (int i = 1; i <= 9; i++) {
        QString medicine_index = "MedicineCancelDate" + QString::number(i);
        auto date = tab->findChild<QDateEdit*>(medicine_index);
        if (date->date() == ui->IncomeDate->date()) {
            date->setDate(ui->OutComeDate->date());
        }
    }
    for (int i = 1; i <= 5; i++) {
        QString fisio_index = "FisioCancelDate" + QString::number(i);
        auto date = tab->findChild<QDateEdit*>(fisio_index);
        if (date->date() == ui->IncomeDate->date()) {
            date->setDate(ui->OutComeDate->date());
        }
    }

}

void DataBase::TryToParseBaseDiagnosisAndMKB() {
    QString current_text = ui->BaseDisease->toPlainText();
    if (!current_text.isEmpty() && current_text.size() <= 5) {
        current_text[0] = current_text[0].toUpper();
        if (mkb_map_.GetMKBMap().find(current_text) != mkb_map_.GetMKBMap().end()) {
            for (int i = 0; i < 10; i++) {
                if (mkb_map_.GetMKBMap().find(current_text + '.' + QString::number(i)) != mkb_map_.GetMKBMap().end()) {
                    return;
                }
            }
            // Если код диагноза найден, заполняем поля
            ChangeText(ui->BaseDisease, mkb_map_.GetMKBMap().at(current_text) + ' ');
            ChangeLine(ui->MKBText, std::move(current_text));
        }
    }
    if (!ui->MKBText->text().isEmpty()) {
        SetGystology();
    }
}

// если завершили редактирование мкб заполняем гистологию, если диагноз d16 или m67
void DataBase::SetGystology() {
    QString mkb_diagnosis = ui->MKBText->text().trimmed();
    if (mkb_diagnosis == "D16.2" || mkb_diagnosis == "M67.4") {
        ui->Histology->setText(ui->BaseDisease->toPlainText() + " направлен(а) на гистологическое исследование");
        ui->HistologyCheck->setChecked(true);
    }
}

void DataBase::ChangeDiagnosisText(QTextEdit* diagnosis_text) {
    QString current_text = diagnosis_text->toPlainText();
    if (!current_text.isEmpty()){
        current_text[0] = current_text[0].toUpper();
        if (mkb_map_.GetMKBMap().find(current_text) != mkb_map_.GetMKBMap().end()) {
            for (int i = 0; i < 10; i++) {
                if (mkb_map_.GetMKBMap().find(current_text + '.' + QString::number(i)) != mkb_map_.GetMKBMap().end()) {
                    return;
                }
            }
            // Если код диагноза найден, заполняем поля
            ChangeText(diagnosis_text, mkb_map_.GetMKBMap().at(current_text) + ' ' +  current_text);
        }
    }
}

void DataBase::CheckDopAnalises()
{
    if (!dop_analises_window.GetRows().isEmpty()) {
        ui->AddAnalisesButton->setStyleSheet("border-bottom: 3px solid orange;");
        ui->AddAnalisesButton->setText("Есть доп. обследования");
        return;
    }

    for(const auto& widget : widget_handler_.GetWidgetsFromTabName("Дополнительные анализы")){
        if (auto check_box = qobject_cast<QCheckBox*>(widget)) {
            if (check_box->isChecked()) {
                ui->AddAnalisesButton->setStyleSheet("border-bottom: 3px solid orange;");
                ui->AddAnalisesButton->setText("Есть доп. обследования");
                return;
            }
        } else if (auto combo_box = qobject_cast<QComboBox*>(widget)) {
            if (!combo_box->currentText().trimmed().isEmpty()) {
                ui->AddAnalisesButton->setStyleSheet("border-bottom: 3px solid orange;");
                ui->AddAnalisesButton->setText("Есть доп. обследования");
                return;
            }
        }
    }
    ui->AddAnalisesButton->setStyleSheet("border-bottom: 1px solid #2baaff;");
    ui->AddAnalisesButton->setText("Добавить обследования");

}

void DataBase::TryToParseVnesnyaPrichinaTravmi() {
    ChangeDiagnosisText(ui->VneshnyaPrichina);
}

void DataBase::TryToParseSoputstvyushieZabolevanie() {
    ChangeDiagnosisText(ui->SoputstvuyushieZabolevaniya);
}

void DataBase::TryToParseOsloznenie() {
    ChangeDiagnosisText(ui->Oslojneniya);
}

void DataBase::SetCompletters() {
    operation_list_completer_ = new QCompleter(mkb_map_.GetOperationsList(), this);
    operation_list_completer_->setCaseSensitivity(Qt::CaseInsensitive);
    ui->OperationName->setCompleter(operation_list_completer_);
    ui->OperationName2->setCompleter(operation_list_completer_);

    connect(ui->BaseDisease, &QTextEdit::textChanged, this, &DataBase::TryToParseBaseDiagnosisAndMKB);
    connect(ui->VneshnyaPrichina, &QTextEdit::textChanged, this, &DataBase::TryToParseVnesnyaPrichinaTravmi);
    connect(ui->SoputstvuyushieZabolevaniya, &QTextEdit::textChanged, this, &DataBase::TryToParseSoputstvyushieZabolevanie);
    connect(ui->Oslojneniya, &QTextEdit::textChanged, this, &DataBase::TryToParseOsloznenie);
}

//Заполнение витальных показателей в зависимости от возраста
void DataBase::FillVitalIfKnownDateofBirth() {
    int age = GetAge();
    ui->Age->setText(QString::number(age));

    if (age < 18) {
        ui->Puls->setText(QString::number(static_cast<int>((135 - 4.0 * age - rand() % 7 - 3))));
        ui->SistolicAD->setText(QString::number(static_cast<int>(92 + 2.2 * age / 1.5 + rand() % 7 - 3)));
        ui->DiastolicAD->setText(QString::number(static_cast<int>((58 + 0.9 * age + rand() % 7 - 3))));
        ui->BreathRate->setText(QString::number(static_cast<int>((30 - age * 0.8 - rand() % 3 - 1))));
    }
}


void DataBase::UpdateCheckboxIfEditingText() {
    QCheckBox* check_box = widget_handler_.GetWidgetsAndCheckboxes()[sender()];
    if (auto line_edit = qobject_cast<QLineEdit*>(sender())) {
        if (IsAllLinesEmpty(check_box)) {
            check_box->setChecked(false);
        } else {
            check_box->setChecked(true);
        }
    } else if (auto text_edit = qobject_cast<QTextEdit*>(sender())) {
        if (text_edit->toPlainText().trimmed().isEmpty()) {
            check_box->setChecked(false);
        } else {
            check_box->setChecked(true);
        }
    }
}

bool DataBase::IsAllLinesEmpty(QCheckBox* check_box) {
    auto check_box_and_widgets = widget_handler_.GetCheckboxesAndWidgets();
    auto widgets = check_box_and_widgets[check_box];
    for (const auto& widget : widgets) {
        if (auto line_edit = qobject_cast<QLineEdit*>(widget)) {
            if(!line_edit->text().isEmpty()) {
                return false;
            }
        }
    }
    return true;
}

void DataBase::ConnectQObjectToCheckbox() {
    auto widgets_and_checkboxes = widget_handler_.GetWidgetsAndCheckboxes();
    for (auto& [widget, check_box] : widgets_and_checkboxes) {
        if (auto line_edit = qobject_cast<QLineEdit*>(widget)) {
            connect(line_edit, &QLineEdit::textChanged, this, &DataBase::UpdateCheckboxIfEditingText);
        } else if (auto text_edit = qobject_cast<QTextEdit*>(widget)) {
            connect(text_edit, &QTextEdit::textChanged, this, &DataBase::UpdateCheckboxIfEditingText);
        }
    }

}

void DataBase::ConnectDopAnalisesWidgetsToDopAnalisesButton()
{
    for(const auto& widget : widget_handler_.GetWidgetsFromTabName("Дополнительные анализы")){
        if (auto check_box = qobject_cast<QCheckBox*>(widget)) {
            // connect(check_box, &QCheckBox::checkStateChanged, this, &DataBase::ChangeDopAnalisesBotton);
            connect(check_box, &QCheckBox::stateChanged, this, &DataBase::ChangeDopAnalisesBotton);
        } else if (auto combo_box = qobject_cast<QComboBox*>(widget)) {
            connect(combo_box, &QComboBox::editTextChanged, this, &DataBase::ChangeDopAnalisesBotton);
        }
    }

    connect(&dop_analises_window, &AddAnalisesWindow::RowsChanged,
            this, &DataBase::CheckDopAnalises);
    // Динамически добавленные строки не попали в WidgetHandler, поэтому их
    // изменения приходят через RowsChanged.
    connect(&dop_analises_window, &AddAnalisesWindow::RowsChanged,
            this, &DataBase::IsDataChangedFromLastPrint);
    // Любой выход из окна допобследований сохраняет карточку так же,
    // как основная кнопка "Сохранить".
    connect(&dop_analises_window, &AddAnalisesWindow::ClientSaveRequested,
            this, &DataBase::SaveButtonClicked);
}

const QString DataBase::GetDiagnosisContext(const QString& context) const {
    QString base_disease = ui->BaseDisease->toPlainText().toLower();
    auto index = base_disease.indexOf(context);
    if (index != -1) {
        index += context.size();
        //удаляем пробелы после слова перелом
        while (index < base_disease.size() && base_disease[index].isSpace()) {
            index++;
        }
        return base_disease.mid(index);
    }
    return "";
}


// double DataBase::CalculateDosage(double weight, std::pair<int, int> range){
//     // Пример расчета дозировки: берем среднее значение из диапазона
//     double result = (range.first + range.second) / 2.0 * weight / 1000.0;
//     if (result > 0.25) {
//         result = std::round(result / 0.25) * 0.25;
//     }
//     return result; // в граммах
// }

int DataBase::GetAge() {
    QDate currentDate = QDate::currentDate();
    int age = currentDate.year() - ui->BirthdayDate->date().year();
    // Если день рождения еще не наступил в текущем году, вычитаем 1 год
    if (currentDate < ui->BirthdayDate->date().addYears(age)) {
        age--;
    }
    return age;
}

void DataBase::TryToParseMedicineAdministrationMethod() {
    auto combobox = qobject_cast<QComboBox*>(sender());
    QString index = combobox->objectName()[combobox->objectName().length() - 1];

    if (ui->Age->text().isEmpty()) {
        QMessageBox::warning(this, "Внимание", "Вы не ввели возраст, введите чтобы продолжить");
        ChangeCombobox(combobox, "");
        // combobox->clear();
        return;
    }
    if (ui->Weight->text().isEmpty()) {
        QMessageBox::warning(this, "Внимание", "Вы не ввели вес, введите чтобы продолжить");
        ChangeCombobox(combobox, "");
        return;
    }
    double weight = ui->Weight->text().toDouble();
    if (weight == 0.) {
        QMessageBox::warning(this, "Внимание", "Вы ввели некорректный вес, введите чтобы продолжить");
        ChangeCombobox(combobox, "");
        return;
    }
    int age = GetAge();
    QString medicine_name = combobox->currentText().toLower();
    QString result = medicines_handler_.TryToParseDescription(medicine_name, weight, age);

    auto change_date = [&](){
        auto begin_date = ui->Medicines_and_fisio_tab->findChild<QDateEdit*>("MedicinePurposeDate" + index);
        auto date_end = ui->Medicines_and_fisio_tab->findChild<QDateEdit*>("MedicineCancelDate" + index);
        begin_date->setDate(ui->IncomeDate->date());
        date_end->setDate(ui->IncomeDate->date().addDays(3));
    };

    if (!result.isEmpty()) {
        auto line_edit = ui->Medicines_and_fisio_tab->findChild<QLineEdit*>("MethodOfAdministrationMedicine" + index);
        line_edit->setText(result);
        if (medicine_name == "аспаркам" || medicine_name == "ацетазоламид" || medicine_name == "этамзилат натрия") {
            change_date();
        }
    }

}



void DataBase::IsDataChangedFromLastPrint() {
    if (is_changed_from_last_print == false) {
        is_changed_from_last_print = true;
        ui->statusbar->showMessage("начальные данные изменены");
    }
    ScheduleAutosave();
}

void DataBase::ChangeNameToCorrect() {
    auto patient_name = ui->PatientFIO->text().trimmed();
    if (patient_name.isEmpty()) {
        return;
    }
    QString new_name;
    for (auto& name : patient_name.split(' ')) {
        if (!name.isEmpty()) {
            name = name.toLower();
            name[0] = name[0].toUpper();
            new_name.append(name + " ");
        }
    }
    ChangeLine(ui->PatientFIO, std::move(new_name));

}

void DataBase::ChangeDopAnalisesBotton() {
    if (QComboBox* combobox = qobject_cast<QComboBox*>(sender())) {
        if (combobox->currentText().trimmed().isEmpty()) {
            ui->AddAnalisesButton->setStyleSheet("border-bottom: 1px solid #2baaff;");
            ui->AddAnalisesButton->setText("Добавить обследования");
            return;
        }
    } else if (QCheckBox* checkbox = qobject_cast<QCheckBox*>(sender())){
        if (!checkbox->isChecked()) {
            ui->AddAnalisesButton->setStyleSheet("border-bottom: 1px solid #2baaff;");
            ui->AddAnalisesButton->setText("Добавить обследования");
            return;
        }
    }
    ui->AddAnalisesButton->setStyleSheet("border-bottom: 3px solid orange;");
    ui->AddAnalisesButton->setText("Есть доп. обследования");

}

void DataBase::ParseDescriptionToDopAnalises()
{
    QComboBox* combo_box = qobject_cast<QComboBox*>(sender());
    if (!combo_box) {
        return;
    }

    const QString object_name = combo_box->objectName();
    QString suffix;
    for (int i = object_name.length() - 1; i >= 0 && object_name[i].isDigit(); --i) {
        suffix.prepend(object_name[i]);
    }
    if (suffix.isEmpty()) {
        return;
    }

    QTextEdit* text_edit = dop_analises_window.findChild<QTextEdit*>("DopObsledovanieText" + suffix);
    if (!text_edit) {
        return;
    }

    const QString description = settings_setter_.GetDictionaryValue("обследования",
                                                                     combo_box->currentText().trimmed());
    if (!description.isEmpty()) {
        text_edit->setText(description);
    }
}

void DataBase::ConnectWidgetsToCheckIfDataChanged(){
    auto widgets = widget_handler_.GetAllWidgets();
    for (auto widget : widgets) {
        if (QDateEdit* dateEdit = qobject_cast<QDateEdit*>(widget)) {
            connect(dateEdit, &QDateEdit::dateChanged, this, &DataBase::IsDataChangedFromLastPrint);
        } else if (QDateTimeEdit* dateTimeEdit = qobject_cast<QDateTimeEdit*>(widget)) {
            connect(dateTimeEdit, &QDateTimeEdit::dateTimeChanged, this, &DataBase::IsDataChangedFromLastPrint);
        } else if (QTextEdit* textEdit = qobject_cast<QTextEdit*>(widget)) {
            connect(textEdit, &QTextEdit::textChanged, this, &DataBase::IsDataChangedFromLastPrint);
        } else if (QLineEdit* lineEdit = qobject_cast<QLineEdit*>(widget)) {
            connect(lineEdit, &QLineEdit::textChanged, this, &DataBase::IsDataChangedFromLastPrint);
        } else if (QComboBox* comboBox = qobject_cast<QComboBox*>(widget)) {
            connect(comboBox, &QComboBox::currentIndexChanged, this, &DataBase::IsDataChangedFromLastPrint);
        } else if (QCheckBox* checkBox = qobject_cast<QCheckBox*>(widget)) {
            connect(checkBox, &QCheckBox::stateChanged, this, &DataBase::IsDataChangedFromLastPrint);
        }
    }
}

void DataBase::ConnectDopAnalisesComboBoxesToDescriptionParser()
{
    for (int i = 1; i <= Constants::NUMBER_OF_DOP_OBSLEDOVANIYA; i++) {
        auto combo_box = dop_analises_window.findChild<QComboBox*>("DopObsledovanieVariant" + QString::number(i));
        connect(combo_box, &QComboBox::currentTextChanged, this, &DataBase::ParseDescriptionToDopAnalises);
    }
    // Динамические строки создаются уже после запуска приложения.
    connect(&dop_analises_window, &AddAnalisesWindow::VariantComboCreated,
            this, &DataBase::ParseDescriptionToDopAnalises);
}


void DataBase::on_OperationBegin_editingFinished() {
    ui->OperationEnd->setDateTime(ui->OperationBegin->dateTime());
}


void DataBase::on_OperationBegin2_editingFinished() {
    ui->OperationEnd2->setDateTime(ui->OperationBegin2->dateTime());
}


void DataBase::ParseDictionaryDescription(const QString& setting_name,
                                          const QString& variant_prefix,
                                          const QString& text_prefix)
{
    QComboBox* combo_box = qobject_cast<QComboBox*>(sender());
    if (!combo_box) {
        return;
    }

    const QString object_name = combo_box->objectName();
    QString suffix;
    for (int i = object_name.length() - 1; i >= 0 && object_name[i].isDigit(); --i) {
        suffix.prepend(object_name[i]);
    }
    if (suffix.isEmpty()) {
        return;
    }

    QTextEdit* text_edit = findChild<QTextEdit*>(text_prefix + suffix);
    if (!text_edit) {
        return;
    }

    QString description = settings_setter_.GetDictionaryValue(setting_name,
                                                               combo_box->currentText().trimmed());
    if (description.isEmpty()) {
        return;
    }

    description.replace("{перелом}", GetDiagnosisContext("перелом"));
    description.replace("{вывих}", GetDiagnosisContext("вывих"));

    if (description.contains("Под местной анестезией")) {
        if (QComboBox* anesthesia = findChild<QComboBox*>("ManipulationAnestesiya" + suffix)) {
            const int index = anesthesia->findText("под местной анестезией");
            if (index >= 0) {
                anesthesia->setCurrentIndex(index);
            }
        }
    }

    text_edit->setText(description);
}


void DataBase::AddAnalisesButtonClicked() {
    dop_analises_window.show();
    dop_analises_window.raise();
    dop_analises_window.activateWindow();
}


void DataBase::OpenSettingsWindow() {
    DepartmentInfoLock lock;
    QString details;
    QString error;
    const DepartmentInfoLock::Result lock_result = lock.Acquire(&details, &error);
    if (lock_result == DepartmentInfoLock::Result::Busy) {
        QMessageBox::warning(this, QStringLiteral("Настройки отделения"),
                             QStringLiteral("Файл настроек сейчас редактируется: %1.\n"
                                            "Попробуйте позже.")
                                 .arg(details));
        return;
    }
    if (lock_result == DepartmentInfoLock::Result::Error) {
        QMessageBox::warning(this, QStringLiteral("Настройки отделения"),
                             QStringLiteral("Не удалось заблокировать настройки: %1")
                                 .arg(error));
        return;
    }

    // Создаём окно заново при каждом открытии, чтобы отмена не оставляла
    // несохранённые изменения в повторно открытом диалоге.
    SettingsWindow window(this);
    window.exec();
    lock.Release();
}

void DataBase::OcrActionTriggered() {
    // Одно окно результата одновременно: поднимаем уже открытое.
    if (ocr_dialog_) {
        ocr_dialog_->raise();
        ocr_dialog_->activateWindow();
        return;
    }
    // Отсчёт перед снимком уже идёт: второй захват не запускаем.
    if (ocr_countdown_) {
        ocr_countdown_->raise();
        ocr_countdown_->activateWindow();
        return;
    }

    // Механизм захвата проверяем заранее, чтобы не сворачивать окно зря.
    QString capture_error;
    if (!ScreenCapture::CreateBackend(&capture_error)) {
        QMessageBox::warning(this, QStringLiteral("OCR"),
                             QStringLiteral("Захват экрана недоступен.\n\n%1\n\n%2")
                                 .arg(capture_error, ScreenCapture::PlatformDescription()));
        return;
    }

    // Сворачиваем окно и даём пользователю время переключиться на нужное
    // приложение: снимок «по клику» содержал бы наше окно на переднем плане.
    showMinimized();

    ocr_countdown_ = new CaptureCountdown(CaptureCountdown::kCountdownMs, this);
    connect(ocr_countdown_, &QObject::destroyed, this, [this]() { ocr_countdown_ = nullptr; });
    connect(ocr_countdown_, &CaptureCountdown::Triggered, this, &DataBase::OcrCaptureRequested);
    connect(ocr_countdown_, &CaptureCountdown::Cancelled, this, [this]() { RestoreWindow(); });
}

void DataBase::OcrCaptureRequested() {
    // Пауза на анимацию сворачивания и перерисовку чужих окон: если
    // пользователь кликнул по окну отсчёта сразу, захват мог бы поймать
    // ещё анимирующееся окно PatientBase.
    QTimer::singleShot(300, this, [this]() {
        if (ocr_dialog_ || ocr_countdown_) {
            return;  // за паузу что-то изменилось: захват не нужен
        }
        QString capture_error;
        auto backend = ScreenCapture::CreateBackend(&capture_error);
        if (!backend) {
            RestoreWindow();
            QMessageBox::warning(this, QStringLiteral("OCR"),
                                 QStringLiteral("Захват экрана недоступен.\n\n%1\n\n%2")
                                     .arg(capture_error, ScreenCapture::PlatformDescription()));
            return;
        }

        const ScreenCaptureResult capture = backend->CaptureDesktop();
        if (!capture.success) {
            RestoreWindow();
            QMessageBox::warning(this, QStringLiteral("OCR"),
                                 QStringLiteral("Не удалось получить снимок экрана:\n%1")
                                     .arg(capture.error));
            return;
        }

        StartOcrSelection(capture);
    });
}

void DataBase::StartOcrSelection(const ScreenCaptureResult& capture) {
    // Информация о разрешении для статус-строки окна результата: видно,
    // что в OCR ушли физические пиксели, а не логические координаты.
    qreal max_dpr = 1.0;
    for (const ScreenCaptureBlock& block : capture.blocks) {
        max_dpr = qMax(max_dpr, block.dpr);
    }
    const QString dpr_suffix = capture.is_live_desktop
        ? QStringLiteral(" (экран %1%)").arg(qRound(max_dpr * 100))
        : QString();

    // Режим выделения области. ScreenSelector сам удаляет себя после
    // Selected/Cancelled; вырезанный фрагмент уходит в окно результата.
    auto* selector = new ScreenSelector(this, this);
    connect(selector, &ScreenSelector::Selected, this,
            [this, dpr_suffix](QImage region) {
        RestoreWindow();
        ocr_dialog_ = new OcrResultDialog(region, this);
        connect(ocr_dialog_, &QObject::destroyed, this, [this]() { ocr_dialog_ = nullptr; });
        ocr_dialog_->SetSourceInfo(QStringLiteral("Фрагмент %1x%2 px%3")
                                        .arg(region.width())
                                        .arg(region.height())
                                        .arg(dpr_suffix));
        ocr_dialog_->show();
        ocr_dialog_->activateWindow();
    });
    connect(selector, &ScreenSelector::Cancelled, this, [this]() { RestoreWindow(); });
    selector->Start(capture);
}

void DataBase::RestoreWindow() {
    // Возврат из свёрнутого состояния с сохранением maximized (showNormal()
    // развернул бы развёрнутое окно в обычный размер).
    setWindowState((windowState() & ~Qt::WindowMinimized) | Qt::WindowActive);
    show();
    raise();
    activateWindow();
}


void DataBase::on_GepatitiText1_textChanged(const QString &arg1) {
    if (arg1.startsWith(' ')) {
        ChangeLine(ui->GepatitiText1, "Вектоген B-HBs-антиген(-); Милалаб-ИФА-АНТИ-HCV(-);RW(-)");
    }
}

void DataBase::on_KalText1_textChanged(const QString &arg1) {
    if (arg1.startsWith(' ')) {
        ChangeLine(ui->KalText1, "энтеробиоз(-), яйца гельминтов(-)");
    }
}


void DataBase::on_EKGText_textChanged(const QString &arg1) {
    if (arg1.startsWith(' ')){
        ChangeLine(ui->EKGText, "Синусовый ритм, нормограмма");
    }
}

void DataBase::ChangeLine(QLineEdit* line_to_change, QString&& text) {
    line_to_change->blockSignals(true);
    line_to_change->setText(std::move(text));
    line_to_change->blockSignals(false);
}

void DataBase::ChangeText(QTextEdit* text_to_change, QString&& text) {
    text_to_change->blockSignals(true);
    text_to_change->setPlainText(std::move(text));
    text_to_change->blockSignals(false);
}

void DataBase::ChangeCombobox(QComboBox* combobox_to_change, QString&& text) {
    combobox_to_change->blockSignals(true);
    combobox_to_change->setCurrentText(std::move(text));
    combobox_to_change->blockSignals(false);
}



void DataBase::on_Weight_editingFinished() {
    ui->Weight->blockSignals(true);
    ui->Weight->setText(ui->Weight->text().replace(',','.'));
    ui->Weight->blockSignals(false);
}


void DataBase::PrintButtonClicked(){
    if (ui->DoctorName->currentText() == "не выбрано") {
        QMessageBox::warning(this, "Внимание", "Вы не выбрали лечащего доктора");
        return;
    }
    if (ui->Adress->text().trimmed().isEmpty()) {
        QMessageBox::warning(this, "Внимание", "Вы не ввели адрес");
        return;
    }
    if (ui->Weight->text().trimmed().isEmpty()) {
        QMessageBox::warning(this, "Внимание", "Вы не ввели вес");
        return;
    }
    if (ui->Height->text().trimmed().isEmpty()) {
        QMessageBox::warning(this, "Внимание", "Вы не ввели рост");
        return;
    }
    if (is_changed_from_last_print) {
        QMessageBox::StandardButton reply;
        reply = QMessageBox::question(this, "Внимание", "Вы хотите сохранить текущий случай?",
                                      QMessageBox::Yes | QMessageBox::No);
        if (reply == QMessageBox::Yes) {
            SaveButtonClicked();
        }
    }
    is_changed_from_last_print = false;
    print_window->SetCaseContext(patient_id_.value_or(-1));
    print_window->show();
}


void DataBase::on_action_triggered()
{
    QMessageBox::information(this, "Информация об изготовителе", "Данная программа является собственностью Иванова Ильи Сергеевича, контактный email: firefrog48@yandex.ru\nконтактный телефон Whatsapp 8-980-547-19-58");
}

void DataBase::ApplyCaseCopyDefaults() {
    // Общая подготовка копии: и меню, и кнопка поиска очищают одно и то же.
    // Дата поступления остаётся как в исходных данных и не подставляется заново.
    patient_id_.reset();
    ui->ListNetrudosposobnosti->setText("не нуждается");
    ui->Height->setText("");
    ui->Weight->setText("");
    ui->Adress->setText("");
    ui->Allergies->setText("отрицает");
    ui->Age->setText("");
    ui->AnamnesVitae->setText("ребенок от нормально протекавшей беременности и родов. "
                               "Растёт и развивается соответственно возрасту. Болезнью Боткина не болел. "
                               "Активного туберкулеза в семье нет. Прививки по календарю. Внутривенные гемотрансфузии не производились. На диспансерном учете не состоит.");
    ui->HystoryNumber->setText("");
    ui->PatientFIO->setText("");
    ui->BloudGroup->setCurrentText("не определялась");
    ui->KelFactor->setCurrentText("не определялся");
    ui->OperationNumber->setText("");
    ui->OperationNumber2->setText("");

    if (autosave_timer_) {
        autosave_timer_->stop();
    }
    is_changed_from_last_print = false;
    is_saved = false;
}

void DataBase::on_copy_triggered() {
    ApplyCaseCopyDefaults();
}


// void DataBase::on_ParseDiaries_button_clicked()
// {
//     auto diaries = diaries_parser_.ParseDiearies();
//     int diary_counter = 1;
//     for (const auto& diary : diaries) {
//         QComboBox *combobox = new QComboBox(this);
//         combobox->setObjectName("Diary" + QString::number(diary_counter++));
//         ui->diaries_scroll_area.set
//         QDateTimeEdit* diary_date = new QDateTimeEdit(diary.date_);
//         QLabel* diary_date_lable = new QLabel("Дата");
//         layout->addWidget(diary_date_lable);
//         layout->addWidget(diary_date);
//     }

// }


void DataBase::ScheduleAutosave()
{
    if (!autosave_timer_) {
        return;
    }
    // start() на уже работающем таймере перезапускает отсчёт,
    // поэтому сохраняемся через минуту после ПОСЛЕДНЕГО изменения.
    autosave_timer_->start(kAutosaveDelayMs);
}

void DataBase::AutosaveTimeout()
{
    if (!is_changed_from_last_print) {
        return;
    }

    SaveButtonClicked();
    if (!is_changed_from_last_print) {
        ui->statusbar->showMessage("Автосохранение в PostgreSQL выполнено");
    }
}

void DataBase::ImportLocalHistories()
{
    LocalHistoryImportDialog dialog(this, &case_documents_);
    dialog.exec();
}

void DataBase::OpenDocxSyncLog()
{
    const QString log_path = QDir(QCoreApplication::applicationDirPath()).filePath("Logs/docx_sync.log");
    if (QFileInfo::exists(log_path)) {
        QDesktopServices::openUrl(QUrl::fromLocalFile(log_path));
    } else {
        QDesktopServices::openUrl(QUrl::fromLocalFile(QDir(QCoreApplication::applicationDirPath()).filePath("Logs")));
    }
}

void DataBase::StartDocxSync()
{
    if (docx_sync_thread_ && docx_sync_thread_->isRunning()) {
        return;
    }

    auto* thread = new QThread(this);
    auto* worker = new DocumentSyncWorker(QCoreApplication::applicationDirPath());
    worker->moveToThread(thread);

    connect(thread, &QThread::started, worker, &DocumentSyncWorker::run);
    connect(worker, &DocumentSyncWorker::finished, this, &DataBase::HandleDocxSyncFinished);
    connect(worker, &DocumentSyncWorker::finished, thread, &QThread::quit);
    connect(worker, &DocumentSyncWorker::finished, worker, &QObject::deleteLater);
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    connect(thread, &QThread::finished, this, [this, thread]() {
        if (docx_sync_thread_ == thread) {
            docx_sync_thread_ = nullptr;
        }
    });

    docx_sync_thread_ = thread;
    ui->statusbar->showMessage(QStringLiteral("Проверка локальных DOCX-историй..."));
    thread->start();
}

void DataBase::HandleDocxSyncFinished(DocumentSyncResult result)
{
    if (result.lock_busy) {
        ui->statusbar->showMessage(QStringLiteral("Синхронизация DOCX уже выполняется"), 5000);
        return;
    }

    if (!result.fatal_error.isEmpty()) {
        ui->statusbar->showMessage(QStringLiteral("Ошибка синхронизации DOCX (см. журнал)"), 10000);
        return;
    }

    const int problems = result.conflicts + result.moved_not_found + result.ambiguous +
                         result.unreadable + result.invalid + result.errors;
    if (result.uploaded == 0 && result.deferred == 0 && problems == 0) {
        ui->statusbar->showMessage(QStringLiteral("Синхронизация DOCX: изменений нет"), 5000);
        return;
    }

    QString msg = QStringLiteral("Синхронизация DOCX: загружено %1").arg(result.uploaded);
    if (result.deferred > 0) {
        msg += QStringLiteral(", отложено %1").arg(result.deferred);
    }
    if (result.moved_not_found > 0) {
        msg += QStringLiteral(", в not_founded %1").arg(result.moved_not_found);
    }
    if (result.conflicts > 0) {
        msg += QStringLiteral(", конфликтов %1").arg(result.conflicts);
    }
    if (result.ambiguous > 0) {
        msg += QStringLiteral(", неоднозначных %1").arg(result.ambiguous);
    }
    if (result.unreadable + result.invalid + result.errors > 0) {
        msg += QStringLiteral(", ошибок %1").arg(result.unreadable + result.invalid + result.errors);
    }
    ui->statusbar->showMessage(msg, 15000);
}
