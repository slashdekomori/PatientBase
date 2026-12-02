#include "diariesparser.h"

#include "Common/common.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDateTimeEdit>
#include <QLineEdit>
#include <QRandomGenerator>
#include <QSet>
#include <QStringList>
#include <QTextEdit>

#include <algorithm>
#include <cmath>
#include <limits>
#include <string>

namespace {

// WidgetHandler uncommonly throws when a key is absent. All diary keys exist in
// the working forms, but the prototype slot can be called before they are filled.
std::string WidgetValue(WidgetHandler& widget_handler, const QString& key)
{
    if (!widget_handler.HasWidget(key)) {
        return {};
    }
    return widget_handler.GetWidgetValue(key);
}

int WidgetInt(WidgetHandler& widget_handler, const QString& key)
{
    try {
        return std::stoi(WidgetValue(widget_handler, key));
    } catch (...) {
        return 0;
    }
}

double WidgetDouble(WidgetHandler& widget_handler, const QString& key)
{
    QString value = QString::fromStdString(WidgetValue(widget_handler, key));
    value.replace(',', '.');
    bool ok = false;
    const double result = value.toDouble(&ok);
    return ok ? result : 0.0;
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

// Mirrors the inclusive random ranges used by DocParser's common.parse_random_vital().
// Форма bounded(count) совместима и с Qt 5, где нет перегрузки bounded(from, to).
int RandomAround(int base, int range, QRandomGenerator& generator)
{
    return base - range + generator.bounded(2 * range + 1);
}

QHash<QString, QString> GenerateVitals(WidgetHandler& widget_handler,
                                       QRandomGenerator& generator)
{
    const int puls = WidgetInt(widget_handler, "Puls");
    const int sistolic_ad = WidgetInt(widget_handler, "SistolicAD");
    const int diastolic_ad = WidgetInt(widget_handler, "DiastolicAD");
    const int breath_rate = WidgetInt(widget_handler, "BreathRate");
    const int saturation = WidgetInt(widget_handler, "Saturation");

    // DocParser historically reduces saturation 100 to 99 before randomizing.
    const int saturation_base = saturation == 100 ? 99 : saturation;
    const double temperature = WidgetDouble(widget_handler, "Termometria");
    const double temperature_delta = generator.generateDouble() * 0.4 - 0.2;
    const double current_temperature = std::round((temperature + temperature_delta) * 10.0) / 10.0;

    QHash<QString, QString> result;
    result["CurrentPuls"] = QString::number(RandomAround(puls, 4, generator));
    result["CurrentSistolicAD"] = QString::number(RandomAround(sistolic_ad, 3, generator));
    result["CurrentDiastolicAD"] = QString::number(RandomAround(diastolic_ad, 3, generator));
    result["CurrentBreathRate"] = QString::number(RandomAround(breath_rate, 2, generator));
    result["CurrentSaturation"] = QString::number(RandomAround(saturation_base, 1, generator));
    result["CurrentTermometria"] = QString::number(current_temperature, 'f', 1);
    return result;
}

} // namespace

DiariesParser::DiariesParser(WidgetHandler& widget_handler)
    : widget_handler_(widget_handler)
{
}

QHash<QString, QString> DiariesParser::GenerateCurrentVitals(WidgetHandler& widget_handler,
                                                             quint32 seed)
{
    widget_handler.FillWidgetsMap();

    // Сид хранится в documents[], поэтому один и тот же документ всегда даёт
    // одинаковые Current*, а разные документы — разные значения.
    QRandomGenerator generator(seed);
    return GenerateVitals(widget_handler, generator);
}

QVector<QDate> DiariesParser::BuildDiaryDates(const QDate& begin,
                                              const QDate& end,
                                              bool every_day,
                                              int daily_tail,
                                              const QVector<QDate>& manipulation_dates,
                                              const QVector<QDate>& etap_epicrisis_dates) const
{
    QSet<QDate> diary_dates;
    if (!begin.isValid() || !end.isValid() || begin > end) {
        return {};
    }

    QDate current = end;
    int index = begin.daysTo(current);
    while (index >= 0) {
        diary_dates.insert(current);
        const int step = (every_day || index <= daily_tail) ? 1 : 2;
        current = current.addDays(-step);
        index -= step;
    }

    // Manipulations always create a diary, even on an "empty" day.
    for (const QDate& manipulation_date : manipulation_dates) {
        if (manipulation_date >= begin && manipulation_date <= end) {
            diary_dates.insert(manipulation_date);
        }
    }

    // Этапный эпикриз обязан иметь дневник в запланированный день. Если обычный
    // шаг расписания его пропустил, добавляем дополнительный дневник, чтобы
    // эпикриз не терялся и не зависел от случайного попадания в сетку.
    for (const QDate& etap_date : etap_epicrisis_dates) {
        if (etap_date >= begin && etap_date <= end) {
            diary_dates.insert(etap_date);
        }
    }

    QVector<QDate> result;
    result.reserve(diary_dates.size());
    for (auto it = diary_dates.cbegin(); it != diary_dates.cend(); ++it) {
        result.push_back(*it);
    }
    std::sort(result.begin(), result.end());
    return result;
}

QStringList DiariesParser::BuildConditionStages(const QString& patient_condition) const
{
    const QStringList base = {QStringLiteral("средней степени тяжести"),
                              QStringLiteral("удовлетворительное")};
    if (patient_condition.contains(QStringLiteral("крайне тяжелое"), Qt::CaseInsensitive)) {
        return QStringList{QStringLiteral("крайне тяжелое"), QStringLiteral("тяжелое")} << base;
    }
    if (patient_condition.contains(QStringLiteral("тяжелое"), Qt::CaseInsensitive)) {
        return QStringList{patient_condition} << base;
    }
    return base;
}

QString DiariesParser::BuildCurrentPatientCondition(const QString& patient_condition,
                                                    int index,
                                                    int max_index) const
{
    const bool need_to_change =
        patient_condition.contains(QStringLiteral("тяжелое"), Qt::CaseInsensitive)
        || patient_condition.contains(QStringLiteral("средней"), Qt::CaseInsensitive);
    if (!need_to_change) {
        return patient_condition;
    }

    const QStringList stages = BuildConditionStages(patient_condition);
    if (stages.isEmpty()) {
        return patient_condition;
    }
    if (max_index <= 0) {
        return stages.front();
    }

    if (stages.front() == QStringLiteral("крайне тяжелое") && stages.size() > 3) {
        if (index == 0) {
            return stages.front();
        }
        const QStringList rest = stages.mid(1);
        const int stage = 1 + std::min(rest.size() - 1,
                                       (index - 1) * rest.size() / max_index);
        return stages[stage];
    }

    const int stage = std::min(stages.size() - 1,
                               index * stages.size() / (max_index + 1));
    return stages[stage];
}

QDateTime DiariesParser::BuildDiaryDateTime(const QDate& date,
                                            const QDateTime& operation_begin,
                                            const QDateTime& operation_end,
                                            const QDateTime& operation2_begin,
                                            const QDateTime& operation2_end,
                                            bool post_operation,
                                            quint32 seed,
                                            int index) const
{
    const QList<int> valid_minutes = {15, 20, 25, 30, 35, 40, 45};
    QRandomGenerator generator(seed);
    const int minute = valid_minutes[generator.bounded(valid_minutes.size())];
    QDateTime result(date, QTime(8, minute));

    const auto take_operation_time = [&](const QDateTime& begin, const QDateTime& end) {
        if (post_operation) {
            if (index == 0 && end.isValid() && date == end.date()) {
                return end.addSecs(2 * 60 * 60);
            }
            if (index > 0 && begin.isValid() && date == begin.date()) {
                return begin.addSecs(-30 * 60);
            }
        } else if (begin.isValid() && date == begin.date()) {
            return begin.addSecs(-30 * 60);
        }
        return QDateTime{};
    };

    QDateTime from_operation = take_operation_time(operation_begin, operation_end);
    if (!from_operation.isValid()) {
        from_operation = take_operation_time(operation2_begin, operation2_end);
    }
    if (from_operation.isValid()) {
        result = from_operation;
    }
    return result;
}

QVector<Diarie> DiariesParser::ParseDiearies()
{
    widget_handler_.FillWidgetsMap();
    const QDateTime income_date = ParseDateTime(WidgetValue(widget_handler_, "IncomeDate"));
    const QDateTime outcome_date = ParseDateTime(WidgetValue(widget_handler_, "OutComeDate"));
    return ParseDiearies(income_date, outcome_date, true, 2, false, {}, {});
}

QVector<Diarie> DiariesParser::ParseDiearies(const QDateTime& begin,
                                             const QDateTime& end,
                                             bool every_day,
                                             int daily_tail,
                                             bool post_operation,
                                             const QVector<QDate>& manipulation_dates,
                                             const QVector<QDate>& etap_epicrisis_dates)
{
    widget_handler_.FillWidgetsMap();

    const QVector<QDate> diary_dates =
        BuildDiaryDates(begin.date(), end.date(), every_day, daily_tail,
                        manipulation_dates, etap_epicrisis_dates);
    const QSet<QDate> etap_dates(etap_epicrisis_dates.cbegin(), etap_epicrisis_dates.cend());
    if (diary_dates.isEmpty()) {
        return {};
    }

    const QDateTime operation_begin = ParseDateTime(WidgetValue(widget_handler_, "OperationBegin"));
    const QDateTime operation_end = ParseDateTime(WidgetValue(widget_handler_, "OperationEnd"));
    const QDateTime operation2_begin = ParseDateTime(WidgetValue(widget_handler_, "OperationBegin2"));
    const QDateTime operation2_end = ParseDateTime(WidgetValue(widget_handler_, "OperationEnd2"));
    const QString patient_condition = QString::fromStdString(WidgetValue(widget_handler_, "PatientCondition"));
    const int max_index = begin.date().daysTo(end.date());

    QVector<Diarie> result;
    result.reserve(diary_dates.size());
    for (const QDate& diary_date : diary_dates) {
        const int index = begin.date().daysTo(diary_date);
        Diarie diary;
        diary.index_ = index;
        diary.max_index_ = max_index;
        diary.seed_ = QRandomGenerator::global()->bounded(std::numeric_limits<int>::max());
        diary.date_ = BuildDiaryDateTime(diary_date,
                                         operation_begin,
                                         operation_end,
                                         operation2_begin,
                                         operation2_end,
                                         post_operation,
                                         static_cast<quint32>(diary.seed_),
                                         index);
        diary.current_diary_date_rus_ = diary.date_.toString("dd.MM.yyyy hh:mm");
        const bool before_operation =
            post_operation
                ? ((index > 0 && operation_begin.isValid()
                    && diary_date == operation_begin.date())
                   || (index > 0 && operation2_begin.isValid()
                       && diary_date == operation2_begin.date()))
                : (operation_begin.isValid() && diary_date == operation_begin.date());
        diary.is_operation_date_ = before_operation
            ? QString::fromUtf8("Пациент взят на оперативное вмешательство, согласия получены")
            : QString();
        diary.template_path_ = post_operation
            ? QString::fromUtf8("шаблоны_основных_документов/шаблоны_дневников/Послеоперационный.docx")
            : QString::fromUtf8("шаблоны_основных_документов/шаблоны_дневников/Консервативно.docx");
        diary.has_etap_epicrisis_ = etap_dates.contains(diary_date);
        diary.patient_condition_ = patient_condition;
        diary.current_patient_condition_ =
            BuildCurrentPatientCondition(patient_condition, index, max_index);
        diary.nevrologic_status_ =
            QString::fromStdString(WidgetValue(widget_handler_, "NevrologicStatus"));
        diary.meningeal_status_ =
            QString::fromStdString(WidgetValue(widget_handler_, "MeningialStatus"));

        const QHash<QString, QString> vitals =
            GenerateCurrentVitals(widget_handler_, static_cast<quint32>(diary.seed_));
        diary.current_heart_rate_ = vitals.value("CurrentPuls").toInt();
        diary.current_sistolic_ad_ = vitals.value("CurrentSistolicAD").toInt();
        diary.current_diastolic_ad_ = vitals.value("CurrentDiastolicAD").toInt();
        diary.current_breath_rate_ = vitals.value("CurrentBreathRate").toInt();
        diary.current_saturation_ = vitals.value("CurrentSaturation").toInt();
        diary.current_temperature_ = vitals.value("CurrentTermometria");

        diary.heart_rate_ = WidgetInt(widget_handler_, "Puls");
        diary.sistolic_ad_ = WidgetInt(widget_handler_, "SistolicAD");
        diary.diastolic_ad_ = WidgetInt(widget_handler_, "DiastolicAD");
        diary.breath_rate_ = WidgetInt(widget_handler_, "BreathRate");
        diary.saturation_ = WidgetInt(widget_handler_, "Saturation");
        diary.temperature_ = QString::number(WidgetDouble(widget_handler_, "Termometria"), 'f', 1);

        result.push_back(std::move(diary));
    }
    return result;
}
