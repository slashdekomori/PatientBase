#include "json_printer.h"


#include <fstream>
#include <string>
#include <algorithm>
#include <cctype>

#include <QDateTime>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QSet>
#include <QString>
#include <QStringList>

namespace {

// Добавляем готовый JSON-объект в Builder. Node копируем, потому что Builder
// забирает значение по семантике перемещения.
void AddDictToBuilder(JSON::Builder& builder, const JSON::Dict& dict)
{
    for (const auto& [key, value] : dict) {
        JSON::Node copy = value;
        builder.Key(std::string(key)).Value(std::move(copy));
    }
}

std::string ValueFromData(const JSONPrinter::widgets_data& data,
                          const std::string& key)
{
    const auto it = data.find(key);
    return it == data.end() ? std::string{} : it->second;
}

// Не-дневниковые документы тоже используют Current* в шаблонах. Сид выводится
// из случая, вида документа и базовых показателей: это воспроизводимо и не
// требует отдельного in-memory кэша на каждый протокол/эпикриз.
int StableSeed(int case_id,
               const std::string& kind,
               int document_index,
               const JSONPrinter::widgets_data& data)
{
    QString signature = QString::fromStdString(kind);
    signature += QStringLiteral("|");
    signature += QString::number(document_index);
    for (const char* key : {"Puls", "SistolicAD", "DiastolicAD", "BreathRate",
                            "Saturation", "Termometria"}) {
        signature += QStringLiteral("|");
        signature += QString::fromStdString(ValueFromData(data, key));
    }
    const uint seed = case_id > 0 ? static_cast<uint>(case_id) : 0u;
    return static_cast<int>(qHash(signature, seed) & 0x7fffffffu);
}

bool BoolFromBase(const JSON::Dict& base_data, const std::string& key)
{
    const auto it = base_data.find(key);
    return it != base_data.end() && it->second.IsBool() && it->second.AsBool();
}

QDateTime ParseDateTime(const std::string& value)
{
    const QString text = QString::fromStdString(value).trimmed();
    if (text.isEmpty()) {
        return {};
    }
    QDateTime date_time = QDateTime::fromString(text, QStringLiteral("dd.MM.yyyy hh:mm"));
    if (date_time.isValid()) {
        return date_time;
    }
    const QDate date = QDate::fromString(text, QStringLiteral("dd.MM.yyyy"));
    return date.isValid() ? QDateTime(date, QTime(0, 0)) : QDateTime{};
}

QDateTime RoundMinutesToTen(const QDateTime& value)
{
    const int minute = value.time().minute();
    QDateTime result = value;
    result.setTime(QTime(value.time().hour(), (minute / 10) * 10, 0));
    if (minute % 10 >= 5) {
        result = result.addSecs(10 * 60);
    }
    return result;
}

QDateTime ComputeRoundExaminationDate(const QDateTime& income_date,
                                      const QDateTime& outcome_date,
                                      bool refusal,
                                      const QDateTime& first_examination)
{
    const int days = income_date.date().daysTo(outcome_date.date());
    QDateTime result;

    if (refusal && days == 0) {
        if (outcome_date <= first_examination) {
            result = outcome_date;
        } else {
            result = RoundMinutesToTen(
                first_examination.addMSecs(first_examination.msecsTo(outcome_date) / 2));
            if (result <= first_examination) {
                result = first_examination.addSecs(60);
            }
            if (result >= outcome_date) {
                result = outcome_date.addSecs(-60);
            }
        }
    } else if (refusal && days == 1) {
        result = income_date.addDays(1);
        result.setTime(QTime(8, 30));
        if (outcome_date < result) {
            QDateTime lower_bound = income_date.addDays(1);
            lower_bound.setTime(QTime(0, 0));
            result = std::max(outcome_date.addSecs(-10 * 60), lower_bound);
        }
    } else {
        QDateTime start_time = income_date;
        start_time.setTime(QTime(0, 0));
        QDateTime end_time = income_date;
        end_time.setTime(QTime(8, 0));
        result = (start_time <= income_date && income_date <= end_time)
            ? end_time
            : end_time.addDays(1);
        result.setTime(QTime(result.time().hour(), 30));
    }
    return result;
}

struct OperationInfo {
    QDateTime begin;
    QDateTime end;
    bool exist = false;
};

OperationInfo GetOperation(const JSONPrinter::widgets_data& data, const QString& suffix)
{
    OperationInfo result;
    // Как и в docparser.is_operation_exist(), операция существует только если
    // заполнены и название, и протокол. Даты без названия и протокола не должны
    // включать операцию в историю и ломать интервалы дневников.
    result.exist = !ValueFromData(data, "OperationName" + suffix.toStdString()).empty()
        && !ValueFromData(data, "OperationProtocol" + suffix.toStdString()).empty();
    if (result.exist) {
        result.begin = ParseDateTime(ValueFromData(data, "OperationBegin" + suffix.toStdString()));
        result.end = ParseDateTime(ValueFromData(data, "OperationEnd" + suffix.toStdString()));
        if (!result.begin.isValid() || !result.end.isValid() || result.end < result.begin) {
            result.exist = false;
        }
    }
    return result;
}

// Из кэша берём только случайные/вычисленные поля дневника. Остальной текст
// каждый раз собирается заново из текущих значений форм.
void ApplyDiaryOverride(const JSONPrinter::PrintDocument& source,
                        JSONPrinter::PrintDocument& target)
{
    static const char* diary_keys[] = {
        "CurrentDiaryDate_rus",
        "IsOperationDate",
        "CurrentPatientCondition",
        "CurrentNevrologicStatus",
        "CurrentMeningialStatus",
        "CurrentPuls",
        "CurrentSistolicAD",
        "CurrentDiastolicAD",
        "CurrentBreathRate",
        "CurrentSaturation",
        "CurrentTermometria",
    };

    target.diary_date = source.diary_date;
    target.diary_index = source.diary_index;
    target.max_diary_index = source.max_diary_index;
    target.diary_seed = source.diary_seed;
    target.vital_seed = source.vital_seed;
    target.pagination_group = source.pagination_group;
    target.has_etap_epicrisis = source.has_etap_epicrisis;
    for (const char* key : diary_keys) {
        const auto it = source.data.find(key);
        if (it != source.data.end()) {
            target.data[key] = it->second;
        }
    }
}

} // namespace

JSONPrinter::JSONPrinter(WidgetHandler& widget_handler) : widget_handler_(widget_handler) {

}

void JSONPrinter::SetCaseContext(int case_id)
{
    if (current_case_id_ == case_id) {
        return;
    }
    current_case_id_ = case_id;
    diary_cache_.clear();
}

void JSONPrinter::MakeJSONFromData(const std::vector<std::string>& doc_to_print) {

    // Сначала собираем все значения форм в общий объект. Он используется и для
    // старых плоских ключей, и как основа для documents[].
    JSON::Dict base_data;
    for (const auto& widget : widget_handler_.GetAllWidgets()) {
        const std::string key = widget->objectName().toStdString();
        if (auto lineEdit = qobject_cast<QLineEdit*>(widget)) {
            base_data[key] = JSON::Node(lineEdit->text().toStdString());
        } else if (auto textEdit = qobject_cast<QTextEdit*>(widget)) {
            base_data[key] = JSON::Node(textEdit->toPlainText().toStdString());
        } else if (auto dateEdit = qobject_cast<QDateEdit*>(widget)) {
            base_data[key] = JSON::Node(dateEdit->date().toString("dd.MM.yyyy").toStdString());
        } else if (auto dateTimeEdit = qobject_cast<QDateTimeEdit*>(widget)) {
            base_data[key] = JSON::Node(dateTimeEdit->dateTime().toString("dd.MM.yyyy hh:mm").toStdString());
        } else if (auto checkBox = qobject_cast<QCheckBox*>(widget)) {
            base_data[key] = JSON::Node(checkBox->isChecked());
        } else if (auto comboBox = qobject_cast<QComboBox*>(widget)) {
            base_data[key] = JSON::Node(comboBox->currentText().toStdString());
        }
    }

    widget_handler_.FillWidgetsMap();

    JSON::Builder builder;
    builder.StartDict();

    widgets_data data;
    // Планировщик ALL_HYSTORY читает даты, операции и названия из data.
    // Раньше туда попадали только вычисленные поля лечения, поэтому
    // IncomeDate/OutComeDate/OperationName* отсутствовали и дневники не
    // создавались. Подмешиваем сырые значения виджетов; вычисленные поля
    // ниже переопределят их при необходимости.
    for (const auto& [key, node] : base_data) {
        if (node.IsString()) {
            data[key] = node.AsString();
        }
    }
    ParseAllTreatmentInStacionare(data, builder);

    if (std::count(doc_to_print.begin(), doc_to_print.end(), "AppointmentList")) {
        ParseAppointmentListData(data);
    }

    if (std::count(doc_to_print.begin(), doc_to_print.end(), "Form045")) {
        ParseForm045(data);
    }

    const std::vector<PrintDocument> documents = BuildDocuments(data, base_data, doc_to_print);

    // Старый контракт оставляем: текущий DocParser.exe ещё не пересобран.
    AddDictToBuilder(builder, base_data);

    builder.Key("print_settings").StartArray();
    for (const auto& doc_name : doc_to_print) {
        builder.Value(doc_name);
    }
    builder.EndArray();

    for (auto&& [key, value] : data) {
        std::string key_ = key;
        builder.Key(std::move(key_)).Value(JSON::Node(std::move(value)));
    }

    // Новый контракт: DocParser больше не решает, какие документы печатать.
    builder.Key("documents").StartArray();
    for (const PrintDocument& document : documents) {
        builder.StartDict();
        builder.Key("kind").Value(JSON::Node(document.kind));
        builder.Key("template").Value(JSON::Node(document.template_path));
        builder.Key("vital_seed").Value(JSON::Node(document.vital_seed));
        builder.Key("data").StartDict();
        AddDictToBuilder(builder, document.data);
        builder.EndDict();
        if (!document.diary_date.empty()) {
            builder.Key("diary_date").Value(JSON::Node(document.diary_date));
            builder.Key("diary_index").Value(JSON::Node(document.diary_index));
            builder.Key("max_diary_index").Value(JSON::Node(document.max_diary_index));
            builder.Key("diary_seed").Value(JSON::Node(document.diary_seed));
            builder.Key("has_etap_epicrisis").Value(JSON::Node(document.has_etap_epicrisis));
        }
        if (!document.pagination_group.empty()) {
            builder.Key("pagination_group").Value(JSON::Node(document.pagination_group));
        }
        builder.EndDict();
    }
    builder.EndArray();

    JSON::Document document(std::move(builder.EndDict().Build()));
    std::ofstream out_file ("patient_data.json");
    JSON::Print(document, out_file);
    out_file.close();
}

bool JSONPrinter::IsNeedToParseDiariesEveryDay() {
    std::string age_s = widget_handler_.GetWidgetValue("Age");
    int age_i = 0;
    try {
        age_i = std::stoi(age_s);
    } catch (...) {

    }
    if (widget_handler_.GetWidgetValue("AnamnesDisease").find("ВМП") != std::string::npos || age_i < 4){
        return true;
    }
    auto patient_condition = widget_handler_.GetWidgetValue("PatientCondition");
    std::transform(patient_condition.begin(), patient_condition.end(), patient_condition.begin(), tolower);
    if (patient_condition.find("тяжелое") != std::string::npos){
        return true;
    }
    return false;
}

void JSONPrinter::ParseAllTreatmentInStacionare(widgets_data& data, JSON::Builder &builder) {
    for (int i = 1; i <= Constants::NUMBER_OF_ANALISES; i++) {
        QString index = QString::number(i);
        ParseOAKAnalises(index, data);
        ParseBHAnalises(index, data);
        ParseOAMAnalises(index, data);
    }
    if (!ParseDopObservationsJson(data)) {
        for (int i = 1; i <= Constants::NUMBER_OF_DOP_OBSLEDOVANIYA; i++) {
            ParseDopObservations(QString::number(i), data);
        }
    }

    for (int i = 1; i <= Constants::NUMBER_OF_CONSULTATIONS_AND_MANIPULATIONS; i++) {
        QString index = QString::number(i);
        ParseConsultations(index, data);
        ParseManipulations(index, data);
    }

    ParseMedicines(data);
    ParseFisioProcedures(data);
    ParseVaccinations(data);

    ParseEKG(data);
    ParseKalAnalises(data);

    if (data["MedicinesText"].empty()) {
        data["MedicinesText"] = "Лекарственные препараты: нет";
    }
    {
        auto& medicines_text = data["MedicinesText"];
        while (!medicines_text.empty() &&
               (medicines_text.back() == '\n' || medicines_text.back() == '\r')) {
            medicines_text.pop_back();
        }
    }
    if (IsNeedToParseDiariesEveryDay()) {
        builder.Key("Diaries_every_day").Value(true);
    } else {
        builder.Key("Diaries_every_day").Value(false);
    }
    builder.Key("TreatmentInStacionare").Value(true);
}

void JSONPrinter::ParseMedicines(widgets_data &data) {
    std::string medicines_text;
    for (int i = 1; i <= Constants::NUMBER_OF_MEDICINES; i++) {
        QString index = QString::number(i);
        std::string medicines_variant = widget_handler_.GetWidgetValue("MedicineVariant" + index);
        if (!medicines_variant.empty()) {
            std::string medicine_purpose_date = widget_handler_.GetWidgetValue("MedicinePurposeDate" + index);
            std::string medicine_cancel_date = widget_handler_.GetWidgetValue("MedicineCancelDate" + index);
            std::string medicine_administation_method =  widget_handler_.GetWidgetValue("MethodOfAdministrationMedicine" + index);
            std::string outcome_date = widget_handler_.GetWidgetValue("OutComeDate");
            std::string income_date = widget_handler_.GetWidgetValue("IncomeDate");
            auto result = (medicines_variant + ' ' + medicine_administation_method);
            if (medicine_purpose_date != medicine_cancel_date) {
                result.append(", дата назначения " + medicine_purpose_date +
                              ", дата отмены " + medicine_cancel_date + '\n');
            } else if (medicine_purpose_date == medicine_cancel_date && income_date != outcome_date) {
                result.append(", однократно, дата назначения " + medicine_purpose_date + '\n');
                medicine_administation_method.append(", однократно");
            } else {
                result.append(", дата назначения " + medicine_purpose_date);
            }

            medicines_text.append(result);
            data["MedicinesPurposeOnDate" + medicine_purpose_date].append(medicines_variant+ ' ' + std::move(medicine_administation_method) + '\n');
            // data["MedicinesCancelOnDate" + medicine_cancel_date].append(std::move(medicines_variant) + ";");

            std::string& cancel_on_date = data["MedicinesCancelOnDate" + medicine_cancel_date];
            if (medicine_purpose_date != medicine_cancel_date) {
                if (cancel_on_date.empty()) {
                    cancel_on_date.append("отменено: " + std::move(medicines_variant));
                } else {
                    cancel_on_date.append(", " + std::move(medicines_variant));
                }
            }

        }
    }
    if (!medicines_text.empty()) {
        data["MedicinesText"].append("Лекарственные препараты: " + std::move(medicines_text));
    }
}
void JSONPrinter::ParseFisioProcedures(widgets_data &data) {
    std::string medicines_text;
    for (int i = 1; i <= Constants::NUMBER_OF_FISIOPROCEDURES; i++) {
        QString index = QString::number(i);
        std::string fisio_variant = widget_handler_.GetWidgetValue("FisioVariant" + index);
        if (!fisio_variant.empty()) {
            std::string fisio_purpose_date = widget_handler_.GetWidgetValue("FisioAdministationDate" + index);
            std::string fisio_cancel_date = widget_handler_.GetWidgetValue("FisioCancelDate" + index);
            std::string fisio_text =  widget_handler_.GetWidgetValue("FisioText" + index);
            auto result = fisio_variant + ' ' + fisio_text;
            if (fisio_purpose_date != fisio_cancel_date) {
                result.append(", дата назначения " + fisio_purpose_date +
                              ", дата отмены " + fisio_cancel_date + '\n');
            } else {
                result.append(", дата назначения " + fisio_purpose_date + '\n');
            }

            medicines_text.append(result);
            data["MedicinesPurposeOnDate" + fisio_purpose_date].append(fisio_variant + ' ' + std::move(fisio_text) + '\n');

            std::string& cancel_on_date = data["MedicinesCancelOnDate" + fisio_cancel_date];

            if (fisio_purpose_date != fisio_cancel_date) {
                if (cancel_on_date.empty()) {
                    cancel_on_date.append("отменено: " + std::move(fisio_variant));
                } else {
                    cancel_on_date.append(", " + std::move(fisio_variant));
                }
            }


        }
    }
    if (!medicines_text.empty()) {
        data["MedicinesText"].append("Физиопроцедуры: " + std::move(medicines_text));
    }

}

template <typename Data>
void AddVaccineToData(Data& data, std::string&& vaccine_text,
                      std::string&& vaccination_purpose_date,
                      std::string&& vaccination_cancel_date) {
    data["MedicinesPurposeOnDate" + vaccination_purpose_date].append(vaccine_text + '\n');
    if (vaccine_text.find("КОКАВ 1.0") != std::string::npos) {
        auto vaccination_purpose_qstring = QString::fromStdString(vaccination_purpose_date);
        QDate purpose_date = QDate::fromString(vaccination_purpose_qstring, "dd.MM.yyyy");
        auto purpose_date_sdt_string = purpose_date.addDays(3).toString("dd.MM.yyyy").toStdString();
        auto new_vaccine_text = vaccine_text.substr(0, vaccine_text.length() - 15);
        data["MedicinesPurposeOnDate" + purpose_date_sdt_string].append(new_vaccine_text + '\n');
        purpose_date_sdt_string = purpose_date.addDays(7).toString("dd.MM.yyyy").toStdString();
        data["MedicinesPurposeOnDate" + purpose_date_sdt_string].append(new_vaccine_text + '\n');
    }
    // data["MedicinesCancelOnDate" + vaccination_cancel_date].append(vaccine_text);
    data["MedicinesText"].append(std::move(vaccine_text) + ", дата назначения " + std::move(vaccination_purpose_date) +
                                 ", дата отмены " + std::move(vaccination_cancel_date) + '\n');
}

void JSONPrinter::ParseVaccinations(widgets_data &data) {
    auto pgs = widget_handler_.GetWidgetValue("PGS");
    auto pss = widget_handler_.GetWidgetValue("PSSCheck");
    auto anatoxine = widget_handler_.GetWidgetValue("AnatoxinStolb");
    auto aig = widget_handler_.GetWidgetValue("AIGcheck");
    auto kokav = widget_handler_.GetWidgetValue("Kokav");
    if (pgs == "true" || pss == "true" || anatoxine == "true" || aig == "true" || kokav == "true") {
        data["MedicinesText"].append("Вакцины: ");
    } else {
        return;
    }

    if (pgs == "true") {
        AddVaccineToData(data, "ПГС " + widget_handler_.GetWidgetValue("PGSText"),
                         widget_handler_.GetWidgetValue("VaccineAdministationDate1"),
                         widget_handler_.GetWidgetValue("VaccineCancelDate1"));
    }

    if (pss == "true") {
        AddVaccineToData(data, "ПСС " + widget_handler_.GetWidgetValue("PSSText"),
                         widget_handler_.GetWidgetValue("VaccineAdministationDate2"),
                         widget_handler_.GetWidgetValue("VaccineCancelDate2"));
    }

    if (anatoxine == "true") {
        AddVaccineToData(data, "АС " + widget_handler_.GetWidgetValue("AnatoxinStolText"),
                         widget_handler_.GetWidgetValue("VaccineAdministationDate3"),
                         widget_handler_.GetWidgetValue("VaccineCancelDate3"));
    }

    if (aig == "true") {
        std::string aig_text = "АИГ";
        std::string aig_type = widget_handler_.GetWidgetValue("AIGHumanOrAnimal") == "человеческий" ? "человеческий" : "лошадиный";
        std::string aig_titr = widget_handler_.GetWidgetValue("AIGtitr");

        double aig_dosage = GetAigDosage();
        aig_text.append(' ' + aig_type +
                        ", титр: " + aig_titr +
                        ", серия: " + widget_handler_.GetWidgetValue("AIGSerion") +
                        ", годен до " + widget_handler_.GetWidgetValue("AIGDate") + ", " +
                        QString::number(aig_dosage, 'f', 2).toStdString() + " внутримышечно по схеме ");
        AddVaccineToData(data, std::move(aig_text),
                         widget_handler_.GetWidgetValue("VaccineAdministationDate4"),
                         widget_handler_.GetWidgetValue("VaccineCancelDate4"));
    }

    if (kokav == "true") {
        std::string kokav_text = "КОКАВ 1.0 ";
        std::string kokav_serion = widget_handler_.GetWidgetValue("KokavSerion");
        std::string kokav_purpose_date = widget_handler_.GetWidgetValue("VaccineAdministationDate5");
        std::string kokav_cancel_date = widget_handler_.GetWidgetValue("VaccineCancelDate5");
        std::string kokav_srok_godnosti = widget_handler_.GetWidgetValue("KokavDate");
        kokav_text.append(", серия " + kokav_serion + ", годен до " + kokav_srok_godnosti +
                          ", внутримышечно по схеме");
        AddVaccineToData(data, std::move(kokav_text),
                         std::move(kokav_purpose_date),
                         std::move(kokav_cancel_date));
    }

}

void JSONPrinter::ParseAppointmentListData(widgets_data& data) {
    int counter = 1;

    auto AddMedicine = [&](std::string&& medicine_text
                           ,std::string&& administration_date
                           ,std::string&& cancel_date){
        std::string index = std::to_string(counter++);
        data["_MedicineVariant" + index] = std::move(medicine_text);
        if (administration_date != cancel_date) {
            data["_MedicineCancelDate" + index] = std::move(cancel_date);
        } /*else {
            data["_MedicineVariant" + index] += ", однократно";
        }*/
        data["_MedicineAdministrationDate" + index] = std::move(administration_date);

    };

    for (int i = 1; i <= Constants::NUMBER_OF_MEDICINES; i++) {
        std::string medicine_variant = widget_handler_.GetWidgetValue(QString("MedicineVariant%1").arg(i));
        if (!medicine_variant.empty()) {
            auto administration_date = widget_handler_.GetWidgetValue(QString("MedicinePurposeDate%1").arg(i));
            auto cancel_date = widget_handler_.GetWidgetValue(QString("MedicineCancelDate%1").arg(i));
            AddMedicine(std::move(medicine_variant) + ' ' + widget_handler_.GetWidgetValue(QString("MethodOfAdministrationMedicine%1").arg(i)),
                        std::move(administration_date),
                        std::move(cancel_date));
        }
    }

    for (int i = 1; i <= Constants::NUMBER_OF_FISIOPROCEDURES; i++) {
        std::string fisio_variant = widget_handler_.GetWidgetValue(QString("FisioVariant%1").arg(i));
        if (!fisio_variant.empty()) {
            AddMedicine(std::move(fisio_variant) + ' ' + widget_handler_.GetWidgetValue(QString("FisioText%1").arg(i)),
                        widget_handler_.GetWidgetValue(QString("FisioAdministationDate%1").arg(i)),
                        widget_handler_.GetWidgetValue(QString("FisioCancelDate%1").arg(i)));
        }
    }

    if (widget_handler_.GetWidgetValue("PGS") == "true") {
        AddMedicine("ПГС " + widget_handler_.GetWidgetValue("PGSText"),
                    widget_handler_.GetWidgetValue("VaccineAdministationDate1"),
                    widget_handler_.GetWidgetValue("VaccineCancelDate1"));
    }

    if (widget_handler_.GetWidgetValue("PSSCheck") == "true") {
        AddMedicine("ПСС " + widget_handler_.GetWidgetValue("PSSText"),
                    widget_handler_.GetWidgetValue("VaccineAdministationDate2"),
                    widget_handler_.GetWidgetValue("VaccineCancelDate2"));
    }

    if (widget_handler_.GetWidgetValue("AnatoxinStolb") == "true") {
        AddMedicine("АС " + widget_handler_.GetWidgetValue("AnatoxinStolText"),
                    widget_handler_.GetWidgetValue("VaccineAdministationDate3"),
                    widget_handler_.GetWidgetValue("VaccineCancelDate3"));
    }

    if (widget_handler_.GetWidgetValue("AIGcheck") == "true") {
        std::string aig_text = "АИГ";
        std::string aig_type = widget_handler_.GetWidgetValue("AIGHumanOrAnimal") == "человеческий" ? "человеческий" : "лошадиный";
        std::string aig_titr = widget_handler_.GetWidgetValue("AIGtitr");

        double aig_dosage = GetAigDosage();
        aig_text.append(' ' + aig_type +
                        ", титр: " + aig_titr +
                        ", серия: " + widget_handler_.GetWidgetValue("AIGSerion") +
                        ", годен до " + widget_handler_.GetWidgetValue("AIGDate") + ", " +
                        QString::number(aig_dosage, 'f', 2).toStdString() + " внутримышечно по схеме ");

        AddMedicine(std::move(aig_text),
                    widget_handler_.GetWidgetValue("VaccineAdministationDate4"),
                    widget_handler_.GetWidgetValue("VaccineCancelDate4"));
    }

    if (widget_handler_.GetWidgetValue("Kokav") == "true") {
        std::string kokav_text = "КОКАВ 1.0 ";
        std::string kokav_serion = widget_handler_.GetWidgetValue("KokavSerion");
        std::string kokav_purpose_date = widget_handler_.GetWidgetValue("VaccineAdministationDate5");
        std::string kokav_cancel_date = widget_handler_.GetWidgetValue("VaccineCancelDate5");
        std::string kokav_srok_godnosti = widget_handler_.GetWidgetValue("KokavDate");
        kokav_text.append(", серия " + kokav_serion + ", годен до " + kokav_srok_godnosti +
                          ", внутримышечно по схеме");
        AddMedicine(std::move(kokav_text),
                    widget_handler_.GetWidgetValue("VaccineAdministationDate5"),
                    widget_handler_.GetWidgetValue("VaccineCancelDate5"));
    }


    auto obsledovaniya_text = widget_handler_.GetWidgetValue("RecomendationsExaminationPerv");
    if (!obsledovaniya_text.empty()) {
        data["_ObsledovaniaIncome"] = std::move(obsledovaniya_text);
    }

    auto date_string = QString::fromStdString(widget_handler_.GetWidgetValue("IncomeDate"));
    QString format = "dd.MM.yyyy hh:mm";
    QDate date = QDateTime::fromString(date_string, format).date();
    data["_IncomeDate"] = date.toString("dd.MM.yyyy").toStdString();
    for (int i = 1; i <= Constants::NUMBER_OF_DATES_IN_APPOINTMENT_LIST; i++) {
        data["_Date" + std::to_string(i)] = date.toString("dd/MM").toStdString();
        date = date.addDays(1);
    }
}

void JSONPrinter::ParseForm045(widgets_data &data) {
    double aig_dosage = GetAigDosage();
    double aig_dosage_ = aig_dosage / 3;
    data["AIGDose"] = QString::number(aig_dosage, 'f', 2).toStdString();
    data["AIGDose_"] = QString::number(aig_dosage_, 'f', 2).toStdString();

    auto date_string = QString::fromStdString(widget_handler_.GetWidgetValue("VaccineAdministationDate5"));
    QString format = "dd.MM.yyyy";
    QDate date = QDate::fromString(date_string, format);
    std::vector<int> add_days({0, 3, 7, 14, 30, 90});
    for (int i = 0; i < Constants::NUMBER_OF_KOKAV_DATES; i++) {
        auto kokav_date = date.addDays(add_days[i]);
        data["KokavDate" + std::to_string(i)] = kokav_date.toString("dd.MM.yyyy").toStdString();
    }

    date_string = QString::fromStdString(widget_handler_.GetWidgetValue("IncomeDate"));
    format = "dd.MM.yyyy hh:mm";
    date = QDateTime::fromString(date_string, format).date();
    data["_IncomeDate"] = date.toString("dd.MM.yyyy").toStdString();
}

double JSONPrinter::GetAigDosage() {
    std::string aig_type = widget_handler_.GetWidgetValue("AIGHumanOrAnimal") == "человеческий" ? "человеческий" : "лошадиный";
    std::string aig_titr = widget_handler_.GetWidgetValue("AIGtitr");
    const double HUMAN_AIG_MULTIPLIER = 20.;
    const double HORSE_AIG_MULTIPLIER = 40.;
    double weight = 0.;
    double titr = 0.;
    try {
        weight = std::stod(widget_handler_.GetWidgetValue("Weight"));
        titr = std::stod(aig_titr);
    } catch (...) {

    }
    return aig_type == "человеческий" ? weight * HUMAN_AIG_MULTIPLIER / titr : weight * HORSE_AIG_MULTIPLIER / titr;

}

void JSONPrinter::ParseOAKAnalises(const QString& index, widgets_data &data) {
    std::string result;
    if (widget_handler_.GetWidgetValue("OAKCheck" + index) != "true") {
        return;
    }
    std::vector<std::string> result_oak;

    if (!widget_handler_.GetWidgetValue("hemoglobin" + index).empty()) {
        result_oak.push_back("Гемоглобин: " + widget_handler_.GetWidgetValue("hemoglobin" + index) + " г/л");
    }
    if (!widget_handler_.GetWidgetValue("eritrocit" + index).empty()) {
        result_oak.push_back("Эритроциты: " + widget_handler_.GetWidgetValue("eritrocit" + index) + " млн/мкл");
    }
    if (!widget_handler_.GetWidgetValue("leykocit" + index).empty()) {
        result_oak.push_back("Лейкоциты: " + widget_handler_.GetWidgetValue("leykocit" + index) + " тыс/мкл");
    }
    if (!widget_handler_.GetWidgetValue("trombocit" + index).empty()) {
        result_oak.push_back("Тромбоциты: " + widget_handler_.GetWidgetValue("trombocit" + index) + " тыс/мкл");
    }
    if (!widget_handler_.GetWidgetValue("gematocrit" + index).empty()) {
        result_oak.push_back("Гематокрит: " + widget_handler_.GetWidgetValue("gematocrit" + index) + " %");
    }
    if (!widget_handler_.GetWidgetValue("SOE" + index).empty()) {
        result_oak.push_back("СОЭ: " + widget_handler_.GetWidgetValue("SOE" + index) + " мм/ч");
    }

    std::string OAK_date = widget_handler_.GetWidgetValue("OAKDate" + index);

    if (!result_oak.empty()) {
        result.append("ОАК: ");
        for (auto&& analis : result_oak) {
            result.append(std::move(analis) + ", ");
        }
        result.resize(result.size() - 2);
        result.append("; ");
    }
    AddObservationResultToDate(data, OAK_date, std::move(result));
    AddObservationToDate(data, OAK_date, "ОАК");
    AddPlainObservationToDate(data, std::move(OAK_date), "ОАК");

}

void JSONPrinter::ParseDopObservations(const QString& index, widgets_data& data) {
    if (widget_handler_.GetWidgetValue("DopObsledovanieText" + index).empty()) {
        return; // Если текст обследования пустой, выходим из функции
    }

    std::string variant = widget_handler_.GetWidgetValue("DopObsledovanieVariant" + index);
    std::string text = widget_handler_.GetWidgetValue("DopObsledovanieText" + index);
    std::string dop_obsledovanie_date = widget_handler_.GetWidgetValue("DopObsledovanieDate" + index);

    // Добавляем обследование в дату
    AddObservationResultToDate(data, dop_obsledovanie_date, variant + " " + std::move(text) + "; ");
    AddObservationToDate(data, dop_obsledovanie_date, variant);
    AddPlainObservationToDate(data, std::move(dop_obsledovanie_date), variant);
}

bool JSONPrinter::ParseDopObservationsJson(widgets_data& data) {
    if (!widget_handler_.HasWidget("DopObsledovaniyaJson")) {
        return false;
    }

    const QString raw_json = QString::fromStdString(
        widget_handler_.GetWidgetValue("DopObsledovaniyaJson")).trimmed();
    if (raw_json.isEmpty()) {
        return false;
    }

    QJsonParseError parse_error;
    const QJsonDocument document = QJsonDocument::fromJson(raw_json.toUtf8(), &parse_error);
    if (parse_error.error != QJsonParseError::NoError || !document.isArray()) {
        return false;
    }

    const QJsonArray rows = document.array();
    for (const auto& value : rows) {
        if (!value.isObject()) {
            continue;
        }

        const QJsonObject object = value.toObject();
        std::string variant = object.value("variant").toString().trimmed().toStdString();
        std::string text = object.value("text").toString().trimmed().toStdString();
        std::string dop_obsledovanie_date = object.value("date").toString().trimmed().toStdString();

        if (variant.empty() && text.empty()) {
            continue;
        }
        if (dop_obsledovanie_date.empty()) {
            dop_obsledovanie_date = widget_handler_.GetWidgetValue("IncomeDate");
        }

        AddObservationResultToDate(data, dop_obsledovanie_date, variant + " " + text + "; ");
        AddObservationToDate(data, dop_obsledovanie_date, variant);
        AddPlainObservationToDate(data, std::move(dop_obsledovanie_date), variant);
    }

    return true;
}

void JSONPrinter::ParseEKG(widgets_data& data) {
    if (widget_handler_.GetWidgetValue("EKGCheck") != "true") {
        return; // Если проверка ЭКГ не пройдена, выходим из функции
    }

    std::string ekg_text = widget_handler_.GetWidgetValue("EKGText");
    std::string ekg_date = widget_handler_.GetWidgetValue("EKGDate");

    // Формируем результат
    std::string result = "ЭКГ: " + ekg_text + ';';

    // Добавляем результат анализа в дату
    AddObservationResultToDate(data, ekg_date, std::move(result));
    AddObservationToDate(data, ekg_date, "ЭКГ");
    AddPlainObservationToDate(data, std::move(ekg_date), "ЭКГ");
}

void JSONPrinter::ParseOAMAnalises(const QString& index, widgets_data &data) {
    std::string result;
    if (widget_handler_.GetWidgetValue("OAMCheck" + index) != "true") {
        return;
    }

    std::vector<std::string> result_oam;

    if (!widget_handler_.GetWidgetValue("BelokMochi" + index).empty()) {
        result_oam.push_back("Белок: " + widget_handler_.GetWidgetValue("BelokMochi" + index) + " г/л");
    }
    if (!widget_handler_.GetWidgetValue("PlotnostMochi" + index).empty()) {
        result_oam.push_back("Удельный вес: " + widget_handler_.GetWidgetValue("PlotnostMochi" + index));
    }
    if (!widget_handler_.GetWidgetValue("EritrocityMochi" + index).empty()) {
        result_oam.push_back("Эритроциты: " + widget_handler_.GetWidgetValue("EritrocityMochi" + index) + " /в поле зрения");
    }
    if (!widget_handler_.GetWidgetValue("LeycocityMochi" + index).empty()) {
        result_oam.push_back("Лейкоциты: " + widget_handler_.GetWidgetValue("LeycocityMochi" + index) + " /в поле зрения");
    }

    std::string OAM_date = widget_handler_.GetWidgetValue("OAMDate" + index);

    if (!result_oam.empty()) {
        result.append("ОАМ: ");
        for (const auto& analis : result_oam) {
            result.append(analis + ", ");
        }
        result.resize(result.size() - 2); // Удаляем последнюю запятую и пробел
        result.append("; ");
    }

    AddObservationResultToDate(data, OAM_date, std::move(result));
    AddObservationToDate(data, OAM_date, "ОАМ");
    AddPlainObservationToDate(data, std::move(OAM_date), "ОАМ");
}

void JSONPrinter::ParseBHAnalises(const QString& index, widgets_data &data) {
    std::string result;
    if (widget_handler_.GetWidgetValue("BHCheck" + index) != "true") {
        return;
    }

    std::vector<std::string> result_bh;

    if (!widget_handler_.GetWidgetValue("Kreatinin" + index).empty()) {
        result_bh.push_back("Креатинин: " + widget_handler_.GetWidgetValue("Kreatinin" + index) + " мкмоль/л");
    }
    if (!widget_handler_.GetWidgetValue("Glyukosa" + index).empty()) {
        result_bh.push_back("Глюкоза: " + widget_handler_.GetWidgetValue("Glyukosa" + index) + " ммоль/л");
    }
    if (!widget_handler_.GetWidgetValue("AST" + index).empty()) {
        result_bh.push_back("АСТ: " + widget_handler_.GetWidgetValue("AST" + index) + " Ед/л");
    }
    if (!widget_handler_.GetWidgetValue("ALT" + index).empty()) {
        result_bh.push_back("АЛТ: " + widget_handler_.GetWidgetValue("ALT" + index) + " Ед/л");
    }
    if (!widget_handler_.GetWidgetValue("Mochevina" + index).empty()) {
        result_bh.push_back("Мочевина: " + widget_handler_.GetWidgetValue("Mochevina" + index) + " ммоль/л");
    }
    if (!widget_handler_.GetWidgetValue("ShelochnayaFosf" + index).empty()) {
        result_bh.push_back("Щелочная фосфотаза: " + widget_handler_.GetWidgetValue("ShelochnayaFosf" + index) + " Ед/л");
    }
    if (!widget_handler_.GetWidgetValue("ObshiyBillir" + index).empty()) {
        result_bh.push_back("Общий биллирубин: " + widget_handler_.GetWidgetValue("ObshiyBillir" + index) + " мкмоль/л");
    }
    if (!widget_handler_.GetWidgetValue("ObshiyBelok" + index).empty()) {
        result_bh.push_back("Общий белок: " + widget_handler_.GetWidgetValue("ObshiyBelok" + index) + " г/л");
    }
    if (!widget_handler_.GetWidgetValue("PTI" + index).empty()) {
        result_bh.push_back("ПТИ: " + widget_handler_.GetWidgetValue("PTI" + index) + " %");
    }

    std::string BH_date = widget_handler_.GetWidgetValue("BHDate" + index);

    if (!result_bh.empty()) {
        result.append("БХ анализ крови: ");
        for (const auto& analis : result_bh) {
            result.append(analis + ", ");
        }
        result.resize(result.size() - 2); // Удаляем последнюю запятую и пробел
        result.append("; ");
    }

    AddObservationResultToDate(data, BH_date, std::move(result));
    AddObservationToDate(data, BH_date, "БХ анализ крови");
    AddPlainObservationToDate(data, std::move(BH_date), "БХ анализ крови");
}

void JSONPrinter::ParseKalAnalises(widgets_data &data) {
    if (widget_handler_.GetWidgetValue("KalCheck1") != "true") {
        return;
    }

    std::string kal_text = widget_handler_.GetWidgetValue("KalText1");
    std::string kal_date_str = widget_handler_.GetWidgetValue("KalDate1");

    std::string result = "анализы кала: " + kal_text + ';';
    AddObservationResultToDate(data, kal_date_str, std::move(result));
    AddObservationToDate(data, kal_date_str, "анализы кала на энтеробиоз, яйца глистов");
    AddPlainObservationToDate(data, kal_date_str, "анализы кала на энтеробиоз, яйца глистов");

}

void JSONPrinter::ParseConsultations(const QString& index, widgets_data &data) {
    std::string variant = widget_handler_.GetWidgetValue("ConsultationVariant" + index);
    std::string text = widget_handler_.GetWidgetValue("ConsultationText" + index);

    // Проверяем, что вариант и текст не пустые
    if (variant.empty() || text.empty()) {
        return;
    }
    std::string consultation_date = widget_handler_.GetWidgetValue("ConsultationDate" + index);

    // Формируем результат консультации
    std::string consultation_result = variant + ": " + text + "; ";

    AddConsultationResultToDate(data, consultation_date, std::move(consultation_result));
    AddConsultationsToDate(data, consultation_date, variant);
    AddPlainObservationToDate(data, consultation_date, variant);

}
void JSONPrinter::ParseManipulations(const QString& index, widgets_data &data) {
    std::string variant = widget_handler_.GetWidgetValue("ManipulationVariant" + index);
    std::string text = widget_handler_.GetWidgetValue("ManipulationText" + index);

    // Проверяем, что вариант и текст не пустые
    if (variant.empty() || text.empty()) {
        return;
    }

    std::transform(text.begin(), text.end(), text.begin(), tolower);
    std::string manipulation_date = widget_handler_.GetWidgetValue("ManipulationDate" + index);
    std::string manipulation_date_without_time = manipulation_date.substr(0, manipulation_date.find(' '));
    std::string anestesiya = widget_handler_.GetWidgetValue("ManipulationAnestesiya" + index);

    data["ManipulationDate" + manipulation_date_without_time] = manipulation_date;
    data["ManipulationHeading" + manipulation_date_without_time] = variant + " " + anestesiya;
    data["ManipulationText" + manipulation_date_without_time] = "\t" + text;
    AddManipulationResultToDate(data, manipulation_date_without_time, ' ' +
                                data["ManipulationHeading" + manipulation_date_without_time]);
}


void JSONPrinter::AddManipulationResultToDate(widgets_data& data,
                                 const std::string& manipulation_date,
                                 const std::string& manipulation_variant) {
    auto key = "Manipulation" + manipulation_date;
    if (data.count(key)) {
        data[key].append(manipulation_variant + ';');
    } else {
        data[key] = "Манипуляции от " + manipulation_date + ": " + manipulation_variant;
    }
}

void JSONPrinter::AddObservationToDate(widgets_data &data,
                                       const std::string& observation_date,
                                       const std::string& observation_variant) {
    auto key = "Analises" + observation_date;
    if (data.count(key)) {
        data[key].append(", " + observation_variant);
    } else {
        data[key] = "Лабораторные и инструментальные обследования от "
                    + observation_date + ": " + observation_variant;
    }

}

void JSONPrinter::AddObservationResultToDate(widgets_data& data,
                                             const std::string& observation_date,
                                             std::string &&observation_result) {
    auto key = "AnalisesResult" + observation_date;
    if (data.count(key)) {
        data[key].append(" " + std::move(observation_result));
    } else {
        data[key] = "Лабораторные и инструментальные обследования от "
                    + observation_date + ": " + std::move(observation_result);
    }

}

void JSONPrinter::AddPlainObservationToDate(widgets_data& data,
                                            const std::string& observation_date,
                                            const std::string& observation_variant) {
    auto key = "ObservationToCurrentDay" + observation_date;
    if (data.count(key)) {
        data[key].append(", " + observation_variant);
    } else {
        data[key] = observation_variant;
    }

}

void JSONPrinter::AddConsultationsToDate(widgets_data& data,
                            const std::string& consultation_date,
                            const std::string& consultation_variant) {
    auto key = "Consultations" + consultation_date;
    if (data.count(key)) {
        data[key].append(", " + consultation_variant);
    } else {
        data[key] =  "Консультации от " + consultation_date + ": " + consultation_variant;
    }

}
void JSONPrinter::AddConsultationResultToDate(widgets_data& data,
                                 const std::string& consultation_date,
                                 std::string&& consultation_result) {
    auto key = "ConsultationsResult" + consultation_date;
    if (data.count(key)) {
        data[key].append(consultation_result);
    } else {
        data[key] = "Консультации от " + consultation_date + ": " + consultation_result;
    }
}

JSONPrinter::PrintDocument JSONPrinter::MakeDocument(const std::string& kind,
                                                     const std::string& template_path,
                                                     const widgets_data& data,
                                                     const JSON::Dict& base_data,
                                                     int vital_seed)
{
    PrintDocument document;
    document.kind = kind;
    document.template_path = template_path;
    document.vital_seed = vital_seed;
    document.data = base_data;

    for (const auto& [key, value] : data) {
        document.data[key] = JSON::Node(value);
    }

    // Current* генерируется один раз на документ и с фиксированным сидом.
    // Флаг говорит DocParser не вызывать старую common.parse_random_vital(),
    // поэтому повторная печать не меняет показатели ни в дневнике, ни в
    // протоколе/эпикризе.
    const QHash<QString, QString> vitals =
        DiariesParser::GenerateCurrentVitals(widget_handler_,
                                             static_cast<quint32>(vital_seed));
    for (auto it = vitals.cbegin(); it != vitals.cend(); ++it) {
        document.data[it.key().toStdString()] = JSON::Node(it.value().toStdString());
    }
    document.data["RandomizedInClient"] = JSON::Node(true);
    document.data["Diaries_every_day"] = JSON::Node(IsNeedToParseDiariesEveryDay());
    document.data["TreatmentInStacionare"] = JSON::Node(true);
    return document;
}

void JSONPrinter::AppendDiaryRange(std::vector<PrintDocument>& documents,
                                   const QDateTime& begin,
                                   const QDateTime& end,
                                   bool every_day,
                                   int daily_tail,
                                   bool post_operation,
                                   const widgets_data& data,
                                   const JSON::Dict& base_data)
{
    // Некорректный интервал (например, вторая операция раньше первой) не должен
    // приводить к пустому или вывернутому списку дневников.
    if (!begin.isValid() || !end.isValid() || begin > end) {
        return;
    }

    QVector<QDate> manipulation_dates;
    const std::string manipulation_prefix = "ManipulationDate";
    for (const auto& [key, value] : data) {
        if (key.compare(0, manipulation_prefix.size(), manipulation_prefix) != 0
            || key.size() <= manipulation_prefix.size()) {
            continue;
        }
        // Игнорируем indexed-ключи вроде ManipulationDate1: это сырые поля
        // форм, а не сгенерированные даты ManipulationDateДД.ММ.ГГГГ.
        if (key.substr(manipulation_prefix.size()).find('.') == std::string::npos) {
            continue;
        }
        (void)value;
        const QDate date = QDate::fromString(
            QString::fromStdString(key.substr(manipulation_prefix.size())),
            QStringLiteral("dd.MM.yyyy"));
        if (date.isValid()) {
            manipulation_dates.push_back(date);
        }
    }
    std::sort(manipulation_dates.begin(), manipulation_dates.end());

    // Этапный эпикриз считается от даты поступления: первый на 10-й день
    // (IncomeDate + 9 дней), дальше каждые 10 дней. Эти даты обязаны иметь
    // дневник, даже если обычная сетка дневников их пропускает.
    QVector<QDate> etap_epicrisis_dates;
    const QDate income_date = ParseDateTime(ValueFromData(data, "IncomeDate")).date();
    const QDate outcome_date = ParseDateTime(ValueFromData(data, "OutComeDate")).date();
    if (income_date.isValid() && outcome_date.isValid()) {
        for (QDate etap = income_date.addDays(9); etap.isValid() && etap <= outcome_date; etap = etap.addDays(10)) {
            if (etap >= begin.date() && etap <= end.date()) {
                etap_epicrisis_dates.push_back(etap);
            }
        }
    }

    // Подпись нужна, чтобы кэш не пережил изменение дат или базовых показателей.
    // Если пользователь правит только тексты форм, сгенерированный рандом
    // остаётся прежним, а тексты попадают в документ свежими.
    QStringList signature_parts;
    signature_parts << begin.toString(Qt::ISODate)
                    << end.toString(Qt::ISODate)
                    << QString::number(every_day)
                    << QString::number(daily_tail)
                    << QString::number(post_operation);
    for (const char* key : {"Puls", "SistolicAD", "DiastolicAD", "BreathRate",
                            "Saturation", "Termometria", "PatientCondition",
                            "NevrologicStatus", "MeningialStatus",
                            "OperationBegin", "OperationEnd",
                            "OperationBegin2", "OperationEnd2"}) {
        signature_parts << QString::fromStdString(ValueFromData(data, key));
    }
    for (const QDate& date : manipulation_dates) {
        signature_parts << date.toString(QStringLiteral("dd.MM.yyyy"));
    }
    for (const QDate& date : etap_epicrisis_dates) {
        signature_parts << QStringLiteral("etap:") + date.toString(QStringLiteral("dd.MM.yyyy"));
    }
    const std::string cache_key =
        QString("%1|%2").arg(current_case_id_).arg(signature_parts.join('|')).toStdString();

    const std::vector<PrintDocument>* cached_source = nullptr;
    if (current_case_id_ > 0) {
        const auto cache_it = diary_cache_.find(cache_key);
        if (cache_it != diary_cache_.end()) {
            cached_source = &cache_it->second;
        }
    }

    std::vector<PrintDocument> generated;
    if (!cached_source) {
        DiariesParser parser(widget_handler_);
        const QVector<Diarie> diaries = parser.ParseDiearies(begin,
                                                             end,
                                                             every_day,
                                                             daily_tail,
                                                             post_operation,
                                                             manipulation_dates,
                                                             etap_epicrisis_dates);
        const std::string kind = post_operation ? "PostOperationDiary" : "ConservativeDiary";
        // Одна группа = один диапазон дневников. Так DocParser может вернуть
        // прежнюю пагинацию «2 дневника на страницу» и не склеивать соседние
        // диапазоны одного типа в одну ленту.
        const std::string pagination_group =
            kind + "|" + begin.toString(Qt::ISODate).toStdString() + "|"
            + end.toString(Qt::ISODate).toStdString() + "|"
            + (every_day ? "1" : "0") + "|"
            + std::to_string(daily_tail);
        for (const Diarie& diary : diaries) {
            PrintDocument document = MakeDocument(kind,
                                                  diary.template_path_.toStdString(),
                                                  data,
                                                  base_data,
                                                  diary.seed_);
            document.diary_date = diary.date_.date().toString(QStringLiteral("dd.MM.yyyy")).toStdString();
            document.diary_index = diary.index_;
            document.max_diary_index = diary.max_index_;
            document.diary_seed = diary.seed_;
            document.pagination_group = pagination_group;
            document.has_etap_epicrisis = diary.has_etap_epicrisis_;

            document.data["CurrentDiaryDate_rus"] =
                JSON::Node(diary.current_diary_date_rus_.toStdString());
            document.data["IsOperationDate"] = JSON::Node(diary.is_operation_date_.toStdString());
            document.data["CurrentPatientCondition"] =
                JSON::Node(diary.current_patient_condition_.toStdString());
            document.data["CurrentNevrologicStatus"] =
                JSON::Node(diary.nevrologic_status_.toStdString());
            document.data["CurrentMeningialStatus"] =
                JSON::Node(diary.meningeal_status_.toStdString());
            document.data["CurrentPuls"] = JSON::Node(std::to_string(diary.current_heart_rate_));
            document.data["CurrentSistolicAD"] =
                JSON::Node(std::to_string(diary.current_sistolic_ad_));
            document.data["CurrentDiastolicAD"] =
                JSON::Node(std::to_string(diary.current_diastolic_ad_));
            document.data["CurrentBreathRate"] =
                JSON::Node(std::to_string(diary.current_breath_rate_));
            document.data["CurrentSaturation"] =
                JSON::Node(std::to_string(diary.current_saturation_));
            document.data["CurrentTermometria"] =
                JSON::Node(diary.current_temperature_.toStdString());

            generated.push_back(std::move(document));
        }

        if (current_case_id_ > 0) {
            diary_cache_[cache_key] = generated;
            cached_source = &diary_cache_[cache_key];
        } else {
            cached_source = &generated;
        }
    }

    const std::string kind = post_operation ? "PostOperationDiary" : "ConservativeDiary";
    for (const PrintDocument& source : *cached_source) {
        PrintDocument document = MakeDocument(kind,
                                              source.template_path,
                                              data,
                                              base_data,
                                              source.vital_seed);
        ApplyDiaryOverride(source, document);
        documents.push_back(std::move(document));
    }
}

void JSONPrinter::AppendAllHistoryDocuments(std::vector<PrintDocument>& documents,
                                            const widgets_data& data,
                                            const JSON::Dict& base_data)
{
    const bool every_day = IsNeedToParseDiariesEveryDay();
    OperationInfo operation1 = GetOperation(data, "");
    OperationInfo operation2 = GetOperation(data, "2");
    // Если даты второй операции идут раньше окончания первой, историю нельзя
    // разложить в хронологическом порядке. В таком случае вторую операцию
    // не учитываем: без корректных дат она не планируется.
    if (operation1.exist && operation2.exist && operation2.begin < operation1.end) {
        operation2.exist = false;
    }
    const QDateTime income_date = ParseDateTime(ValueFromData(data, "IncomeDate"));
    const QDateTime outcome_date = ParseDateTime(ValueFromData(data, "OutComeDate"));
    const QDateTime first_examination = income_date.addSecs(10 * 60);
    const QDateTime round_examination = ComputeRoundExaminationDate(
        income_date,
        outcome_date,
        BoolFromBase(base_data, "OtkazOtGospitalizacii"),
        first_examination);

    const auto add_document = [&](const std::string& kind, const std::string& path) {
        const int document_index = static_cast<int>(documents.size());
        documents.push_back(MakeDocument(
            kind,
            path,
            data,
            base_data,
            StableSeed(current_case_id_, kind, document_index, data)));
    };

    const std::string first_path = "шаблоны_основных_документов/ПервичныйОсмотр.docx";
    const std::string round_path = "шаблоны_основных_документов/ОбходЗаведующего.docx";
    const std::string operation1_path = "шаблоны_основных_документов/Операция.docx";
    const std::string operation2_path = "шаблоны_основных_документов/Операция2.docx";
    const std::string epicrisis_path = "шаблоны_основных_документов/ВыписнойЭпикриз.docx";

    add_document("FirstExamination", first_path);

    if (operation1.exist && operation1.begin < round_examination) {
        add_document("Operation1", operation1_path);
        AppendDiaryRange(documents,
                         operation1.end,
                         operation1.end,
                         every_day,
                         4,
                         true,
                         data,
                         base_data);
        add_document("RoundExamination", round_path);
        if (operation2.exist) {
            AppendDiaryRange(documents,
                             round_examination.addDays(1),
                             operation2.begin,
                             every_day,
                             2,
                             false,
                             data,
                             base_data);
            add_document("Operation2", operation2_path);
            AppendDiaryRange(documents,
                             operation2.end,
                             outcome_date,
                             every_day,
                             4,
                             true,
                             data,
                             base_data);
        } else {
            AppendDiaryRange(documents,
                             round_examination.addDays(1),
                             outcome_date,
                             every_day,
                             4,
                             true,
                             data,
                             base_data);
        }
    } else if (operation1.exist) {
        add_document("RoundExamination", round_path);
        AppendDiaryRange(documents,
                         round_examination.addDays(1),
                         operation1.begin,
                         every_day,
                         2,
                         false,
                         data,
                         base_data);
        add_document("Operation1", operation1_path);
        if (operation2.exist) {
            AppendDiaryRange(documents,
                             operation1.end,
                             operation2.begin,
                             every_day,
                             4,
                             true,
                             data,
                             base_data);
            add_document("Operation2", operation2_path);
            AppendDiaryRange(documents,
                             operation2.end,
                             outcome_date,
                             every_day,
                             4,
                             true,
                             data,
                             base_data);
        } else {
            AppendDiaryRange(documents,
                             operation1.end,
                             outcome_date,
                             every_day,
                             4,
                             true,
                             data,
                             base_data);
        }
    } else {
        add_document("RoundExamination", round_path);
        AppendDiaryRange(documents,
                         round_examination.addDays(1),
                         outcome_date,
                         every_day,
                         2,
                         false,
                         data,
                         base_data);
    }

    add_document("Epicrisis", epicrisis_path);
}

std::vector<JSONPrinter::PrintDocument> JSONPrinter::BuildDocuments(
    const widgets_data& data,
    const JSON::Dict& base_data,
    const std::vector<std::string>& doc_to_print)
{
    std::vector<PrintDocument> documents;
    if (!doc_to_print.empty() && doc_to_print.front() == "ALL_HYSTORY") {
        AppendAllHistoryDocuments(documents, data, base_data);
        return documents;
    }

    for (const std::string& doc_name : doc_to_print) {
        std::string path;
        if (doc_name == "FirstExamination") {
            path = "шаблоны_основных_документов/ПервичныйОсмотр.docx";
        } else if (doc_name == "RoundExamination") {
            path = "шаблоны_основных_документов/ОбходЗаведующего.docx";
        } else if (doc_name == "Operation1") {
            path = "шаблоны_основных_документов/Операция.docx";
        } else if (doc_name == "Operation2") {
            path = "шаблоны_основных_документов/Операция2.docx";
        } else if (doc_name == "Epicrisis") {
            path = "шаблоны_основных_документов/ВыписнойЭпикриз.docx";
        } else if (doc_name == "AppointmentList") {
            path = "шаблоны_основных_документов/ЛистНазначений.docx";
        } else if (doc_name == "Form045") {
            path = QString::fromStdString(ValueFromData(data, "AIGHumanOrAnimal")) == "человеческий"
                ? "шаблоны_основных_документов/Форма_045_АИГ_Человеческий.docx"
                : "шаблоны_основных_документов/Форма_045_АИГ_Лошадиный.docx";
        } else {
            continue;
        }
        const int document_index = static_cast<int>(documents.size());
        documents.push_back(MakeDocument(
            doc_name,
            path,
            data,
            base_data,
            StableSeed(current_case_id_, doc_name, document_index, data)));
    }
    return documents;
}
