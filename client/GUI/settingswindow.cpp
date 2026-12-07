#include "settingswindow.h"
#include "ui_settingswindow.h"

#include <QAbstractItemView>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QListWidgetItem>
#include <QMessageBox>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTableWidgetItem>
#include <QJsonParseError>
#include <QPlainTextEdit>

SettingsWindow::SettingsWindow(QWidget* parent)
    : QDialog(parent)
    , ui(new Ui::SettingsWindow)
{
    ui->setupUi(this);
    ConnectAll();

    QString error;
    if (!LoadSettings(&error)) {
        SetStatus(error, true);
        ui->SaveButton->setEnabled(false);
    }
}

SettingsWindow::~SettingsWindow()
{
    delete ui;
}

void SettingsWindow::ConnectAll()
{
    connect(ui->SaveButton, &QPushButton::clicked, this, &SettingsWindow::SaveButtonClicked);
    connect(ui->CancelButton, &QPushButton::clicked, this, &SettingsWindow::CancelButtonClicked);

    connect(ui->listKeyCombo, &QComboBox::currentTextChanged,
            this, &SettingsWindow::CurrentListKeyChanged);
    connect(ui->AddListButton, &QPushButton::clicked, this, &SettingsWindow::AddListValue);
    connect(ui->RemoveListButton, &QPushButton::clicked, this, &SettingsWindow::RemoveListValue);
    connect(ui->MoveUpButton, &QPushButton::clicked, this, &SettingsWindow::MoveListValueUp);
    connect(ui->MoveDownButton, &QPushButton::clicked, this, &SettingsWindow::MoveListValueDown);

    connect(ui->AddMedicineButton, &QPushButton::clicked, this, &SettingsWindow::AddMedicine);
    connect(ui->RemoveMedicineButton, &QPushButton::clicked, this, &SettingsWindow::RemoveMedicine);
    connect(ui->AddExaminationButton, &QPushButton::clicked, this, &SettingsWindow::AddExamination);
    connect(ui->RemoveExaminationButton, &QPushButton::clicked, this, &SettingsWindow::RemoveExamination);
    connect(ui->AddConsultationButton, &QPushButton::clicked, this, &SettingsWindow::AddConsultation);
    connect(ui->RemoveConsultationButton, &QPushButton::clicked, this, &SettingsWindow::RemoveConsultation);
    connect(ui->AddManipulationButton, &QPushButton::clicked, this, &SettingsWindow::AddManipulation);
    connect(ui->RemoveManipulationButton, &QPushButton::clicked, this, &SettingsWindow::RemoveManipulation);

    connect(ui->AddLocalStatusRuleTemplateButton, &QPushButton::clicked, this, &SettingsWindow::AddLocalStatusRuleTemplate);
    connect(ui->FormatLocalStatusRulesButton, &QPushButton::clicked, this, &SettingsWindow::FormatLocalStatusRulesJson);
    connect(ui->ValidateLocalStatusRulesButton, &QPushButton::clicked, this, &SettingsWindow::ValidateLocalStatusRulesJson);

    for (QTableWidget* table : {ui->medicineTable, ui->examinationTable,
                                ui->consultationTable, ui->manipulationTable}) {
        table->setSelectionBehavior(QAbstractItemView::SelectRows);
        table->setSelectionMode(QAbstractItemView::SingleSelection);
    }
}

bool SettingsWindow::LoadSettings(QString* error)
{
    if (!storage_.Load(error)) {
        source_data_ = QJsonObject();
        return false;
    }

    source_data_ = storage_.Data();

    string_editors_.clear();
    list_values_.clear();
    current_list_key_.clear();

    BuildStringEditors();
    BuildListEditors();
    BuildDictionaryTable(DepartmentInfoStorage::AdditionalMedicinesKey(), ui->medicineTable);
    BuildDictionaryTable(DepartmentInfoStorage::ExaminationsKey(), ui->examinationTable);
    BuildDictionaryTable(DepartmentInfoStorage::ConsultationsKey(), ui->consultationTable);
    BuildDictionaryTable(DepartmentInfoStorage::ManipulationsKey(), ui->manipulationTable);
    BuildLocalStatusRulesEditor();

    loaded_ = true;
    SetStatus(QString::fromUtf8(u8"\u0424\u0430\u0439\u043B \u043D\u0430\u0441\u0442\u0440\u043E\u0435\u043A \u0437\u0430\u0433\u0440\u0443\u0436\u0435\u043D: %1").arg(DepartmentInfoStorage::DefaultFilePath()));
    return true;
}

void SettingsWindow::BuildStringEditors()
{
    auto add_editor = [this](const QString& key) {
        auto* label = new QLabel(key, ui->commonTab);
        auto* editor = new QLineEdit(ui->commonTab);
        editor->setText(source_data_.value(key).toString());
        ui->commonLayout->addRow(label, editor);
        string_editors_.insert(key, editor);
    };

    for (const QString& key : DepartmentInfoStorage::KnownStringKeys()) {
        add_editor(key);
    }

    QStringList handled = DepartmentInfoStorage::KnownStringKeys();
    handled.append(DepartmentInfoStorage::KnownArrayKeys());
    handled.append(DepartmentInfoStorage::KnownDictionaryKeys());

    for (const QString& key : source_data_.keys()) {
        if (handled.contains(key)) {
            continue;
        }
        if (source_data_.value(key).isString()) {
            add_editor(key);
        }
    }
}

void SettingsWindow::BuildListEditors()
{
    QStringList keys = DepartmentInfoStorage::KnownArrayKeys();
    for (const QString& key : source_data_.keys()) {
        if (key == QStringLiteral("local_status_rules")) {
            continue; // handled by dedicated JSON editor (array of rule objects)
        }
        if (!keys.contains(key) && source_data_.value(key).isArray()) {
            const QJsonArray arr = source_data_.value(key).toArray();
            bool all_strings = true;
            for (const QJsonValue& v : arr) {
                if (!v.isString()) {
                    all_strings = false;
                    break;
                }
            }
            if (all_strings) {
                keys.append(key);
            }
        }
    }

    for (const QString& key : keys) {
        QStringList values;
        if (source_data_.value(key).isArray()) {
            const QJsonArray array = source_data_.value(key).toArray();
            for (const QJsonValue& value : array) {
                values.append(value.toString());
            }
        }
        list_values_.insert(key, values);
    }

    QSignalBlocker blocker(ui->listKeyCombo);
    ui->listKeyCombo->clear();
    ui->listKeyCombo->addItems(keys);

    if (!keys.isEmpty()) {
        current_list_key_ = keys.first();
    }
    ShowCurrentList();
}

void SettingsWindow::BuildDictionaryTable(const QString& key, QTableWidget* table)
{
    table->setRowCount(0);

    if (!source_data_.value(key).isObject()) {
        return;
    }

    const QJsonObject dictionary = source_data_.value(key).toObject();
    for (const QString& name : dictionary.keys()) {
        const int row = table->rowCount();
        table->insertRow(row);
        table->setItem(row, 0, new QTableWidgetItem(name));
        table->setItem(row, 1, new QTableWidgetItem(dictionary.value(name).toString()));
    }

    table->resizeColumnsToContents();
}

void SettingsWindow::ShowCurrentList()
{
    ui->listWidget->clear();

    const QStringList values = list_values_.value(current_list_key_);
    for (const QString& value : values) {
        auto* item = new QListWidgetItem(value);
        item->setFlags(item->flags() | Qt::ItemIsEditable);
        ui->listWidget->addItem(item);
    }
}

void SettingsWindow::StoreCurrentList()
{
    if (current_list_key_.isEmpty()) {
        return;
    }

    QStringList values;
    for (int i = 0; i < ui->listWidget->count(); ++i) {
        const QString value = ui->listWidget->item(i)->text().trimmed();
        if (!value.isEmpty()) {
            values.append(value);
        }
    }
    list_values_[current_list_key_] = values;
}

void SettingsWindow::CurrentListKeyChanged(const QString& key)
{
    if (key == current_list_key_) {
        return;
    }

    StoreCurrentList();
    current_list_key_ = key;
    ShowCurrentList();
}

void SettingsWindow::AddListValue()
{
    bool ok = false;
    const QString value = QInputDialog::getText(this, "Добавить значение",
                                                "Значение:", QLineEdit::Normal,
                                                QString(), &ok);
    if (!ok || value.trimmed().isEmpty()) {
        return;
    }

    auto* item = new QListWidgetItem(value.trimmed());
    item->setFlags(item->flags() | Qt::ItemIsEditable);
    ui->listWidget->addItem(item);
}

void SettingsWindow::RemoveListValue()
{
    const int row = ui->listWidget->currentRow();
    if (row >= 0) {
        delete ui->listWidget->takeItem(row);
    }
}

void SettingsWindow::MoveListValueUp()
{
    const int row = ui->listWidget->currentRow();
    if (row <= 0) {
        return;
    }

    QListWidgetItem* item = ui->listWidget->takeItem(row);
    ui->listWidget->insertItem(row - 1, item);
    ui->listWidget->setCurrentRow(row - 1);
}

void SettingsWindow::MoveListValueDown()
{
    const int row = ui->listWidget->currentRow();
    if (row < 0 || row >= ui->listWidget->count() - 1) {
        return;
    }

    QListWidgetItem* item = ui->listWidget->takeItem(row);
    ui->listWidget->insertItem(row + 1, item);
    ui->listWidget->setCurrentRow(row + 1);
}

void SettingsWindow::AddDictionaryItem(const QString& key, QTableWidget* table, const QString& title)
{
    bool ok = false;
    const QString name = QInputDialog::getText(this, title,
                                               "Название:", QLineEdit::Normal,
                                               QString(), &ok);
    if (!ok || name.trimmed().isEmpty()) {
        return;
    }

    const auto name_matches = table->findItems(name.trimmed(), Qt::MatchExactly);
    for (QTableWidgetItem* match : name_matches) {
        if (match->column() == 0) {
            QMessageBox::warning(this, title, QString("\"%1\" уже есть в словаре \"%2\".")
                                                   .arg(name.trimmed(), key));
            return;
        }
    }

    const QString description = QInputDialog::getText(this, title,
                                                      "Типичное описание:",
                                                      QLineEdit::Normal, QString(), &ok);
    if (!ok) {
        return;
    }

    const int row = table->rowCount();
    table->insertRow(row);
    table->setItem(row, 0, new QTableWidgetItem(name.trimmed()));
    table->setItem(row, 1, new QTableWidgetItem(description.trimmed()));
}

void SettingsWindow::RemoveDictionaryItem(QTableWidget* table)
{
    const int row = table->currentRow();
    if (row >= 0) {
        table->removeRow(row);
    }
}

void SettingsWindow::AddMedicine()
{
    AddDictionaryItem(DepartmentInfoStorage::AdditionalMedicinesKey(),
                      ui->medicineTable, "Добавить препарат");
}

void SettingsWindow::RemoveMedicine()
{
    RemoveDictionaryItem(ui->medicineTable);
}

void SettingsWindow::AddExamination()
{
    AddDictionaryItem(DepartmentInfoStorage::ExaminationsKey(),
                      ui->examinationTable, "Добавить обследование");
}

void SettingsWindow::RemoveExamination()
{
    RemoveDictionaryItem(ui->examinationTable);
}

void SettingsWindow::AddConsultation()
{
    AddDictionaryItem(DepartmentInfoStorage::ConsultationsKey(),
                      ui->consultationTable, "Добавить консультацию");
}

void SettingsWindow::RemoveConsultation()
{
    RemoveDictionaryItem(ui->consultationTable);
}

void SettingsWindow::AddManipulation()
{
    AddDictionaryItem(DepartmentInfoStorage::ManipulationsKey(),
                      ui->manipulationTable, "Добавить манипуляцию");
}

void SettingsWindow::RemoveManipulation()
{
    RemoveDictionaryItem(ui->manipulationTable);
}



void SettingsWindow::BuildLocalStatusRulesEditor()
{
    const QJsonValue rules_value = source_data_.value(QStringLiteral("local_status_rules"));
    if (!rules_value.isArray() && !rules_value.isObject()) {
        ui->localStatusRulesEdit->clear();
        return;
    }

    QJsonArray rules;
    if (rules_value.isArray()) {
        rules = rules_value.toArray();
    } else {
        rules.append(rules_value.toObject());
    }
    ui->localStatusRulesEdit->setPlainText(
        QString::fromUtf8(QJsonDocument(rules).toJson(QJsonDocument::Indented)));
}

QJsonObject SettingsWindow::MakeLocalStatusRuleTemplate() const
{
    QJsonObject rule;
    rule.insert(QStringLiteral("name"), QStringLiteral("Шаблон: диагноз/врач"));
    rule.insert(QStringLiteral("enabled"), true);

    QJsonArray doctor;
    doctor.append(QStringLiteral("Иванов"));
    rule.insert(QStringLiteral("doctor_contains"), doctor);

    QJsonArray diagnosis;
    diagnosis.append(QStringLiteral("аденоид"));
    // Можно указать несколько слов: ["аденоид", "аденоидит"]
    rule.insert(QStringLiteral("diagnosis_text_contains"), diagnosis);

    // При необходимости добавить:
    // "diagnosis_code_contains": ["J35.2"], "operation_text_contains": ["аденотом"], "local_status_contains": ["отек"]

    QJsonObject conservative;
    QJsonObject cons_day1;
    cons_day1.insert(QStringLiteral("complaints"), QStringLiteral("Жалобы на ..."));
    cons_day1.insert(QStringLiteral("local_status"), QStringLiteral("Локальный статус (консервативный, день 1)..."));
    conservative.insert(QStringLiteral("day1"), cons_day1);

    QJsonObject cons_default;
    cons_default.insert(QStringLiteral("complaints"), QStringLiteral("Жалобы в динамике ..."));
    cons_default.insert(QStringLiteral("local_status"), QStringLiteral("Локальный статус в динамике ..."));
    conservative.insert(QStringLiteral("default"), cons_default);

    QJsonObject cons_last;
    cons_last.insert(QStringLiteral("complaints"), QStringLiteral("Заключительные жалобы ..."));
    cons_last.insert(QStringLiteral("local_status"), QStringLiteral("Локальный статус перед выпиской ..."));
    conservative.insert(QStringLiteral("lastday"), cons_last);
    rule.insert(QStringLiteral("conservative"), conservative);

    QJsonObject postoperative;
    QJsonObject post_day1;
    post_day1.insert(QStringLiteral("complaints"), QStringLiteral("Жалобы после операции ..."));
    post_day1.insert(QStringLiteral("local_status"), QStringLiteral("Локальный статус после операции (день 1)..."));
    postoperative.insert(QStringLiteral("day1"), post_day1);

    QJsonObject post_default;
    post_default.insert(QStringLiteral("complaints"), QStringLiteral("Жалобы в послеоперационной динамике ..."));
    post_default.insert(QStringLiteral("local_status"), QStringLiteral("Локальный статус в послеоперационной динамике ..."));
    postoperative.insert(QStringLiteral("default"), post_default);

    QJsonObject post_last;
    post_last.insert(QStringLiteral("complaints"), QStringLiteral("Заключительные жалобы после операции ..."));
    post_last.insert(QStringLiteral("local_status"), QStringLiteral("Локальный статус перед выпиской ..."));
    postoperative.insert(QStringLiteral("lastday"), post_last);
    rule.insert(QStringLiteral("postoperative"), postoperative);

    return rule;
}

void SettingsWindow::AddLocalStatusRuleTemplate()
{
    QJsonArray rules;
    QString error;
    const QString text = ui->localStatusRulesEdit->toPlainText().trimmed();
    if (!text.isEmpty()) {
        if (!ParseLocalStatusRulesJson(&error, &rules)) {
            SetStatus(QStringLiteral("Нельзя добавить шаблон: %1").arg(error), true);
            QMessageBox::warning(this, QStringLiteral("Правила локального статуса"), error);
            return;
        }
    }
    rules.append(MakeLocalStatusRuleTemplate());
    ui->localStatusRulesEdit->setPlainText(
        QString::fromUtf8(QJsonDocument(rules).toJson(QJsonDocument::Indented)));
    SetStatus(QStringLiteral("Шаблон правила добавлен. Заполните условия и тексты дней."));
}

void SettingsWindow::ValidateLocalStatusRulesJson()
{
    QJsonArray rules;
    QString error;
    if (!ParseLocalStatusRulesJson(&error, &rules)) {
        SetStatus(error, true);
        QMessageBox::warning(this, QStringLiteral("Правила локального статуса"), error);
        return;
    }
    SetStatus(QStringLiteral("JSON правил локального статуса корректен. Правил: %1").arg(rules.size()));
}

void SettingsWindow::FormatLocalStatusRulesJson()
{
    QJsonArray rules;
    QString error;
    if (!ParseLocalStatusRulesJson(&error, &rules)) {
        SetStatus(error, true);
        QMessageBox::warning(this, QStringLiteral("Правила локального статуса"), error);
        return;
    }
    if (rules.isEmpty() && ui->localStatusRulesEdit->toPlainText().trimmed().isEmpty()) {
        SetStatus(QStringLiteral("Поле правил пустое — будет использована старая логика."));
        return;
    }
    ui->localStatusRulesEdit->setPlainText(
        QString::fromUtf8(QJsonDocument(rules).toJson(QJsonDocument::Indented)));
    SetStatus(QStringLiteral("JSON правил отформатирован."));
}

bool SettingsWindow::ParseLocalStatusRulesJson(QString* error, QJsonArray* rules) const
{
    const QString text = ui->localStatusRulesEdit->toPlainText().trimmed();
    if (text.isEmpty()) {
        if (rules) {
            *rules = QJsonArray();
        }
        return true;
    }

    QJsonParseError parse_error;
    const QJsonDocument doc = QJsonDocument::fromJson(text.toUtf8(), &parse_error);
    if (parse_error.error != QJsonParseError::NoError) {
        if (error) {
            *error = QStringLiteral("Ошибка JSON в правилах локального статуса: %1").arg(parse_error.errorString());
        }
        return false;
    }

    QJsonArray parsed;
    if (doc.isArray()) {
        parsed = doc.array();
    } else if (doc.isObject()) {
        parsed.append(doc.object());
    } else {
        if (error) {
            *error = QStringLiteral("Правила локального статуса должны быть JSON-массивом правил (или одним объектом правила).");
        }
        return false;
    }

    for (int i = 0; i < parsed.size(); ++i) {
        if (!parsed.at(i).isObject()) {
            if (error) {
                *error = QStringLiteral("Правило #%1 должно быть JSON-объектом.").arg(i + 1);
            }
            return false;
        }
        const QJsonObject obj = parsed.at(i).toObject();

        auto checkStringOrArray = [&](const QString& key) -> bool {
            if (!obj.contains(key)) return true;
            const QJsonValue v = obj.value(key);
            if (v.isString()) return true;
            if (!v.isArray()) return false;
            for (const QJsonValue& it : v.toArray()) {
                if (!it.isString()) return false;
            }
            return true;
        };

        const QStringList condKeys = {
            QStringLiteral("doctor_contains"), QStringLiteral("doctor"), QStringLiteral("врач_содержит"),
            QStringLiteral("diagnosis_code_contains"), QStringLiteral("mkb_contains"), QStringLiteral("код_диагноза_содержит"),
            QStringLiteral("diagnosis_text_contains"), QStringLiteral("diagnosis_contains"), QStringLiteral("диагноз_содержит"),
            QStringLiteral("operation_text_contains"), QStringLiteral("operation_contains"), QStringLiteral("операция_содержит"),
            QStringLiteral("local_status_contains"), QStringLiteral("local_status_text_contains"), QStringLiteral("локальный_статус_содержит")
        };
        for (const QString& key : condKeys) {
            if (!checkStringOrArray(key)) {
                if (error) {
                    *error = QStringLiteral("Правило #%1: поле \"%2\" должно быть строкой или массивом строк.").arg(i + 1).arg(key);
                }
                return false;
            }
        }

        auto checkDayMap = [&](const QString& key) -> bool {
            if (!obj.contains(key)) return true;
            const QJsonValue v = obj.value(key);
            if (!v.isObject()) return false;
            const QJsonObject m = v.toObject();
            for (const QString& mk : m.keys()) {
                const QJsonValue mv = m.value(mk);
                if (mv.isString()) continue;
                if (!mv.isObject()) return false;
                const QJsonObject mo = mv.toObject();
                for (const QString& k : mo.keys()) {
                    if (!mo.value(k).isString()) return false;
                }
            }
            return true;
        };

        const QStringList mapKeys = {
            QStringLiteral("conservative"), QStringLiteral("postoperative"), QStringLiteral("after_operation"),
            QStringLiteral("days"), QStringLiteral("консервативный"), QStringLiteral("послеоперационный"), QStringLiteral("дни")
        };
        for (const QString& key : mapKeys) {
            if (!checkDayMap(key)) {
                if (error) {
                    *error = QStringLiteral("Правило #%1: поле \"%2\" должно быть объектом вида {\"day1\": \"...\"} или {\"day1\": {\"complaints\":\"...\",\"local_status\":\"...\"}}.").arg(i + 1).arg(key);
                }
                return false;
            }
        }
    }

    if (rules) {
        *rules = parsed;
    }
    return true;
}
QJsonObject SettingsWindow::CollectDictionary(const QString& key, QTableWidget* table, QString* error) const
{
    QJsonObject result;

    for (int row = 0; row < table->rowCount(); ++row) {
        QTableWidgetItem* name_item = table->item(row, 0);
        QTableWidgetItem* description_item = table->item(row, 1);
        const QString name = name_item ? name_item->text().trimmed() : QString();
        const QString description = description_item ? description_item->text().trimmed() : QString();

        if (name.isEmpty()) {
            if (!description.isEmpty()) {
                if (error) {
                    *error = QString("В словаре \"%1\" строка %2 без названия.").arg(key).arg(row + 1);
                }
            }
            continue;
        }
        if (result.contains(name)) {
            if (error) {
                *error = QString("\"%1\" добавлен дважды в словаре \"%2\".").arg(name, key);
            }
            return QJsonObject();
        }
        result.insert(name, description);
    }

    return result;
}

bool SettingsWindow::CollectSettings(QJsonObject* data, QString* error) const
{
    QJsonObject result = source_data_;

    for (auto it = string_editors_.constBegin(); it != string_editors_.constEnd(); ++it) {
        if (it.value()) {
            result.insert(it.key(), it.value()->text().trimmed());
        }
    }

    QJsonArray local_status_rules;
    QString rules_error;
    if (!ParseLocalStatusRulesJson(&rules_error, &local_status_rules)) {
        if (error) {
            *error = rules_error;
        }
        return false;
    }
    if (local_status_rules.isEmpty()) {
        // Backward compatible: no new key when user didn't configure rules.
        result.remove(QStringLiteral("local_status_rules"));
    } else {
        result.insert(QStringLiteral("local_status_rules"), local_status_rules);
    }

    for (auto it = list_values_.constBegin(); it != list_values_.constEnd(); ++it) {
        QJsonArray array;
        for (const QString& value : it.value()) {
            const QString trimmed = value.trimmed();
            if (!trimmed.isEmpty()) {
                array.append(trimmed);
            }
        }
        result.insert(it.key(), array);
    }

    QString dictionary_error;
    QJsonObject medicines = CollectDictionary(DepartmentInfoStorage::AdditionalMedicinesKey(),
                                               ui->medicineTable, &dictionary_error);
    if (!dictionary_error.isEmpty()) {
        if (error) {
            *error = dictionary_error;
        }
        return false;
    }
    QJsonObject examinations = CollectDictionary(DepartmentInfoStorage::ExaminationsKey(),
                                                  ui->examinationTable, &dictionary_error);
    if (!dictionary_error.isEmpty()) {
        if (error) {
            *error = dictionary_error;
        }
        return false;
    }
    QJsonObject consultations = CollectDictionary(DepartmentInfoStorage::ConsultationsKey(),
                                                   ui->consultationTable, &dictionary_error);
    if (!dictionary_error.isEmpty()) {
        if (error) {
            *error = dictionary_error;
        }
        return false;
    }
    QJsonObject manipulations = CollectDictionary(DepartmentInfoStorage::ManipulationsKey(),
                                                   ui->manipulationTable, &dictionary_error);
    if (!dictionary_error.isEmpty()) {
        if (error) {
            *error = dictionary_error;
        }
        return false;
    }
    result.insert(DepartmentInfoStorage::AdditionalMedicinesKey(), medicines);
    result.insert(DepartmentInfoStorage::ExaminationsKey(), examinations);
    result.insert(DepartmentInfoStorage::ConsultationsKey(), consultations);
    result.insert(DepartmentInfoStorage::ManipulationsKey(), manipulations);

    *data = result;
    return DepartmentInfoStorage::Validate(result, error);
}

void SettingsWindow::SetStatus(const QString& message, bool is_error)
{
    ui->statusLabel->setText(message);
    ui->statusLabel->setStyleSheet(is_error ? QStringLiteral("color: #b00020;")
                                            : QStringLiteral("color: #2e7d32;"));
}

void SettingsWindow::SaveButtonClicked()
{
    if (!loaded_) {
        return;
    }

    StoreCurrentList();

    QJsonObject data;
    QString error;
    if (!CollectSettings(&data, &error)) {
        SetStatus(error, true);
        QMessageBox::warning(this, "Настройки", error);
        return;
    }

    // Сервер — источник истины; локальный файл нужен DocParser и текущим виджетам.
    const bool saved_to_db = repository_.Save(data, &error);
    QString local_error;
    if (!storage_.Save(data, &local_error)) {
        SetStatus(local_error, true);
        QMessageBox::warning(this, "Настройки", local_error);
        return;
    }

    source_data_ = data;
    if (saved_to_db) {
        // Локальная копия теперь совпадает с сервером — помечаем как синхронизированную.
        const QByteArray bytes = QJsonDocument(data).toJson(QJsonDocument::Indented);
        QString hash_error;
        if (!storage_.WriteHash(DepartmentInfoStorage::Hash(bytes), &hash_error)) {
            SetStatus(hash_error, true);
        } else {
            SetStatus("Настройки сохранены в базе данных и локально.");
        }
    } else {
        // Метку не обновляем: при следующем запуске локальные изменения уйдут на сервер.
        SetStatus(QString("Не удалось записать настройки в базу: %1\n"
                          "Изменения сохранены локально и будут загружены на сервер "
                          "при следующем запуске.")
                      .arg(error), true);
    }

    QMessageBox::information(this, "Настройки",
                             "Настройки сохранены.\n\n"
                             "Перезапустите программу, чтобы изменения списков "
                             "появились в полях ввода.");
    accept();
}

void SettingsWindow::CancelButtonClicked()
{
    reject();
}
