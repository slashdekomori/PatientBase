#ifndef DATABASE_H
#define DATABASE_H

#include <QMainWindow>
#include <QMessageBox>
#include <QDate>

#include <SQLTable/sqltable.h>
#include "Common/casedocumentrepository.h"
#include "Common/common.h"
#include "Common/diariesparser.h"
#include "Common/documentsync.h"
#include "GUI/addanaliseswindow.h"
#include "GUI/localhistoryimportdialog.h"
#include "GUI/settingswindow.h"
#include "qevent.h"
#include "searchwindow.h"
#include "printwindow.h"
#include "ui_database.h"


namespace Ui {
class DataBase;
}

class QThread;
class QTimer;
class CaptureCountdown;
class OcrResultDialog;
struct ScreenCaptureResult;

class DataBase : public QMainWindow
{
    Q_OBJECT

public:
    explicit DataBase(QWidget *parent = nullptr);
    friend class SearchWindow;
    friend class PrintWindow;
    ~DataBase();

protected:
    void closeEvent(QCloseEvent *event) override;

private slots:
    //кнопки===========================================================
    void PrintButtonClicked();
    void SaveButtonClicked();
    void SearchButtonClicked();
    void AddAnalisesButtonClicked();

    //слоты для коннекта===============================================
    void SetGystology();
    void TryToParseBaseDiagnosisAndMKB();
    void TryToParseVnesnyaPrichinaTravmi();
    void TryToParseSoputstvyushieZabolevanie();
    void TryToParseOsloznenie();
    void FillVitalIfKnownDateofBirth();
    void on_OperationBegin_editingFinished();
    void on_OperationBegin2_editingFinished();
    void ParseDictionaryDescription(const QString& setting_name,
                                    const QString& variant_prefix,
                                    const QString& text_prefix);
    void UpdateCheckboxIfEditingText();
    void IsDataChangedFromLastPrint();
    void ChangeNameToCorrect();
    void ChangeDopAnalisesBotton();
    void ParseDescriptionToDopAnalises();
    // Функция для расчета дозировки и заполнения препаратов===========
    void TryToParseMedicineAdministrationMethod();
    void on_IncomeDate_editingFinished();
    void on_GepatitiText1_textChanged(const QString &arg1);
    void on_KalText1_textChanged(const QString &arg1);
    void on_EKGText_textChanged(const QString &arg1);
    void OutComeDateEditingFinished();
    void on_Weight_editingFinished();
    void on_action_triggered();
    void on_copy_triggered();
    void OpenSettingsWindow();
    void OcrActionTriggered();
    void ImportLocalHistories();
    void OpenDocxSyncLog();
    void AutosaveTimeout();
    void HandleDocxSyncFinished(DocumentSyncResult result);

private:
    Ui::DataBase *ui;

    //Функции===========================================================
    void FillForms(std::unordered_map<QString, QVariant>&& widgets_data);
    void ApplyCaseCopyDefaults();
    void SetCompletters();
    void ConnectAll();
    void ConnectButtons();
    void ConnectMedicines();
    void ConnectQObjectToCheckbox();
    void ConnectDopAnalisesWidgetsToDopAnalisesButton();
    void ConnectWidgetsToCheckIfDataChanged();
    void ConnectDopAnalisesComboBoxesToDescriptionParser();
    bool IsAllLinesEmpty(QCheckBox *check_box);
    void ChangeLine(QLineEdit* line_to_change, QString&& text);
    void ChangeText(QTextEdit* line_to_change, QString&& text);
    void ChangeCombobox(QComboBox* combobox_to_change, QString&& text);
    void ChangeDiagnosisText(QTextEdit* diagnosis_text);
    void CheckDopAnalises();

    const QString GetDiagnosisContext(const QString& context) const;

    int GetAge();

    //Структуры для доп функций==========================================
    SQLTable data_base_;
    CaseDocumentRepository case_documents_;
    MKBMap mkb_map_;
    WidgetHandler widget_handler_;
    QCompleter* operation_list_completer_ = nullptr;
    SettingsSetter settings_setter_;
    MedicinesHandler medicines_handler_;
    DiariesParser diaries_parser_;

    //Дополнительные окна================================================
    // SearchWindow search_window_;
    AddAnalisesWindow dop_analises_window;
    PrintWindow* print_window = nullptr;
    SearchWindow* search_window = nullptr;
    // Окно результата OCR (одно одновременно; самоудаляется через
    // WA_DeleteOnClose, поле обнуляется по destroyed).
    OcrResultDialog* ocr_dialog_ = nullptr;
    // Окно отсчёта перед снимком экрана (одно одновременно; самоудаляется,
    // поле обнуляется по destroyed).
    CaptureCountdown* ocr_countdown_ = nullptr;

    // OCR: сворачивание окна -> отсчёт -> снимок -> выделение -> диалог.
    // После отсчёта даём окнам перерисоваться, затем снимаем рабочий стол
    // (снимок по клику по меню содержал бы наше же окно на переднем плане).
    void OcrCaptureRequested();
    void StartOcrSelection(const ScreenCaptureResult& capture);
    // Возврат из свёрнутого состояния с сохранением maximized, если был.
    void RestoreWindow();

    //дополнительные переменные==========================================
    std::optional<int> patient_id_ = std::nullopt;
    bool is_saved = false;
    bool dates_is_filled = false;
    bool is_changed_from_last_print = false;
    bool handling_income_date_edit_ = false;
    QDateTime last_income_date_;

    //настройка базы
    void SetSettings();

    // автосохранение в PostgreSQL через минуту после последнего изменения
    void ScheduleAutosave();
    QTimer* autosave_timer_ = nullptr;
    static constexpr int kAutosaveDelayMs = 60 * 1000;

    // Фоновая синхронизация локальных DOCX-историй с case_documents.
    void StartDocxSync();
    QThread* docx_sync_thread_ = nullptr;

};

#endif // DATABASE_H
