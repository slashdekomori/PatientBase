#ifndef JSON_PRINTER_H
#define JSON_PRINTER_H

#include "json_builder.h"
#include <Common/common.h>
#include <Common/diariesparser.h>
// #include "json_builder.h"

#include <unordered_map>

class JSONPrinter
{
public:
    // Свободные хелперы в json_printer.cpp работают с тем же типом.
    using widgets_data = std::unordered_map<std::string, std::string>;

    // Описание одного документа для нового контракта documents[].
    // data уже содержит все поля шаблона; DocParser только рендерит документ.
    struct PrintDocument {
        std::string kind;
        std::string template_path;
        JSON::Dict data;

        // Только для дневников: нужно существующим парсерам DocParser,
        // пока текстовые поля дневника ещё не перенесены полностью.
        std::string diary_date;
        int diary_index = -1;
        int max_diary_index = 0;
        // Сид для случайных текстовых полей, которые пока считает DocParser.
        int diary_seed = 0;
        // Сид генерации Current* для этого документа. Один сид на документ
        // исключает перерандомление при повторной печати.
        int vital_seed = 0;
        // Группа пагинации для дневников в ALL_HYSTORY. Старый DocParser
        // внутри диапазона ставил разрыв страницы через один дневник (2 на
        // страницу). Новый путь делает по документу на дневник, поэтому группа
        // нужна, чтобы render_documents() восстановил прежний ритм.
        std::string pagination_group;
        // Этапный эпикриз создаётся по фиксированному расписанию от даты
        // поступления. Такой дневник должен рендериться отдельно и не ломать
        // пагинацию соседних обычных дневников.
        bool has_etap_epicrisis = false;
    };

    explicit JSONPrinter(WidgetHandler& widget_handler);

    // Случай меняется в окне поиска. При смене case_id кэш дневников
    // сбрасывается, чтобы не перенести рандом из другой истории.
    void SetCaseContext(int case_id);

    void MakeJSONFromData(const std::vector<std::string> &doc_to_print);

private:

    //Здесь находится часть функционала перенесенная из docparser
    //Планируется перенести оттуда всю практически всю логику и оставить только парсинг документов

    void ParseAllTreatmentInStacionare(widgets_data& data, JSON::Builder& builder);
    void ParseOAKAnalises(const QString& index, widgets_data& data);
    void ParseOAMAnalises(const QString& index, widgets_data& data);
    void ParseBHAnalises(const QString& index, widgets_data &data);
    void ParseKalAnalises(widgets_data& data);
    void ParseDopObservations(const QString& index, widgets_data &data);
    bool ParseDopObservationsJson(widgets_data &data);
    void ParseEKG(widgets_data& data);
    bool IsNeedToParseDiariesEveryDay();

    void AddObservationToDate(widgets_data& data,
                              const std::string& observation_date,
                              const std::string& observation_variant);
    void AddObservationResultToDate(widgets_data& data,
                                 const std::string& observation_date,
                                 std::string&& observation_result);
    void AddPlainObservationToDate(widgets_data& data,
                                    const std::string& observation_date,
                                    const std::string& observation_variant);

    void ParseConsultations(const QString& index, widgets_data &data);
    void ParseManipulations(const QString& index, widgets_data &data);

    void AddConsultationsToDate(widgets_data& data,
                                const std::string& consultation_date,
                                const std::string& consultation_variant);
    void AddConsultationResultToDate(widgets_data& data,
                                    const std::string& consultation_date,
                                    std::string&& consultation_result);

    void AddManipulationResultToDate(widgets_data& data,
                                    const std::string& manipulation_date,
                                    const std::string& manipulation_variant);

    void ParseMedicines(widgets_data &data);
    void ParseFisioProcedures(widgets_data &data);
    void ParseVaccinations(widgets_data &data);
    void ParseAppointmentListData(widgets_data& data);
    void ParseForm045(widgets_data& data);

    double GetAigDosage();

    // Новый контракт печати. Старые плоские ключи продолжаем писать для
    // ещё не пересобранного DocParser.exe, а documents[] читает новая версия.
    std::vector<PrintDocument> BuildDocuments(const widgets_data& data,
                                              const JSON::Dict& base_data,
                                              const std::vector<std::string>& doc_to_print);
    void AppendAllHistoryDocuments(std::vector<PrintDocument>& documents,
                                   const widgets_data& data,
                                   const JSON::Dict& base_data);
    void AppendDiaryRange(std::vector<PrintDocument>& documents,
                          const QDateTime& begin,
                          const QDateTime& end,
                          bool every_day,
                          int daily_tail,
                          bool post_operation,
                          const widgets_data& data,
                          const JSON::Dict& base_data);
    PrintDocument MakeDocument(const std::string& kind,
                               const std::string& template_path,
                               const widgets_data& data,
                               const JSON::Dict& base_data,
                               int vital_seed);

    WidgetHandler& widget_handler_;

    // Пока нет таблицы case_diaries, сгенерированные дневники живут только в
    // памяти. Ключ включает case_id и подпись дат/показателей: если пользователь
    // изменил даты или базовые показатели, дневники пересобираются.
    int current_case_id_ = -1;
    std::unordered_map<std::string, std::vector<PrintDocument>> diary_cache_;

};

#endif // JSON_PRINTER_H
