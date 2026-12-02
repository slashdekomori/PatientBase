#ifndef DIARIESPARSER_H
#define DIARIESPARSER_H

#include <QDateTime>
#include <QDate>
#include <QHash>
#include <QtGlobal>
#include <QString>
#include <QStringList>
#include <QVector>

class WidgetHandler;

// Данные одного дневника. Сейчас генератор готовит только ту часть, которая
// должна быть случайной и единообразной для будущего окна редактирования:
// дату, показатели и динамику состояния. Остальные текстовые поля дневника
// пока дописываются существующими парсерами DocParser по kind документа.
struct Diarie {
    QDateTime date_;
    QString template_path_;
    QString current_diary_date_rus_;
    QString is_operation_date_;
    // Этапный эпикриз привязан к отдельной запланированной дате, а не к
    // случайному совпадению с обычным расписанием дневников. Если в этот день
    // обычный дневник не планируется, он всё равно создаётся дополнительно.
    bool has_etap_epicrisis_ = false;

    QString patient_condition_;
    QString current_patient_condition_;
    QString nevrologic_status_;
    QString meningeal_status_;

    int index_ = 0;
    int max_index_ = 0;
    // Сид для тех текстовых полей дневника, которые пока всё ещё считает
    // DocParser (например, порядок слов локального статуса). Один сид на
    // дневник делает повторную печать воспроизводимой.
    int seed_ = 0;

    int heart_rate_ = 0;
    int current_heart_rate_ = 0;
    int breath_rate_ = 0;
    int current_breath_rate_ = 0;
    int sistolic_ad_ = 0;
    int current_sistolic_ad_ = 0;
    int diastolic_ad_ = 0;
    int current_diastolic_ad_ = 0;
    int saturation_ = 0;
    int current_saturation_ = 0;
    QString temperature_;
    QString current_temperature_;

    QString complaints_;
    QString common_status_;
    QString local_status_;
    QString therapy_plan_;
    QString adds_;
};

class DiariesParser {
public:
    explicit DiariesParser(WidgetHandler& widget_handler);

    // Старый вызов оставлен для закомментированного прототипа окна дневников.
    QVector<Diarie> ParseDiearies();

    // Основной генератор: строит дневники на интервале [begin, end].
    // random генерируется один раз на каждый дневник и сохраняется в Diarie.
    QVector<Diarie> ParseDiearies(const QDateTime& begin,
                                  const QDateTime& end,
                                  bool every_day,
                                  int daily_tail,
                                  bool post_operation,
                                  const QVector<QDate>& manipulation_dates,
                                  const QVector<QDate>& etap_epicrisis_dates = {});

    // Готовые Current* показатели для любого документа. Один и тот же сид даёт
    // один и тот же набор значений, чтобы повторная печать не меняла числа.
    // Ключи — имена JSON-полей, значения — строки.
    static QHash<QString, QString> GenerateCurrentVitals(WidgetHandler& widget_handler,
                                                         quint32 seed);

private:
    QVector<QDate> BuildDiaryDates(const QDate& begin,
                                   const QDate& end,
                                   bool every_day,
                                   int daily_tail,
                                   const QVector<QDate>& manipulation_dates,
                                   const QVector<QDate>& etap_epicrisis_dates) const;

    QStringList BuildConditionStages(const QString& patient_condition) const;
    QString BuildCurrentPatientCondition(const QString& patient_condition,
                                         int index,
                                         int max_index) const;

    QDateTime BuildDiaryDateTime(const QDate& date,
                                 const QDateTime& operation_begin,
                                 const QDateTime& operation_end,
                                 const QDateTime& operation2_begin,
                                 const QDateTime& operation2_end,
                                 bool post_operation,
                                 quint32 seed,
                                 int index) const;

    WidgetHandler& widget_handler_;
};

#endif // DIARIESPARSER_H
