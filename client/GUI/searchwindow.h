#ifndef SEARCHWINDOW_H
#define SEARCHWINDOW_H

#include <QDialog>
#include <QHash>
#include <QPoint>
#include <QRect>
#include <QSqlQueryModel>
#include <QSqlTableModel>
#include <QTimer>
#include <QVariantList>

#include "SQLTable/sqltable.h"
#include "Common/common.h"

namespace Ui {
class SearchWindow;
}

class CaseDocumentRepository;
class QLabel;

class SearchWindow : public QDialog
{
    Q_OBJECT

public:
    SearchWindow(QWidget *parent,
                 SQLTable &sql_table,
                 const MKBMap& mkb_map,
                 CaseDocumentRepository* documents);
    friend class DataBase;
    ~SearchWindow();

    // Повторяет действие Enter в строке поиска; вызывается при открытии окна.
    void RefreshData();

private slots:
    void FilterData();
    void IfEmptySelectAll();
    void DoctorFilterChanged();
    // void on_OpenCase_clicked();
    // void on_MakeCopyCase_clicked();
    // void on_pushButton_clicked();

    void OpenCaseButtonClicked();
    void MakeCopyButtonClicked();
    void DeleteCaseButtonClicked();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    // Фильтр поиска хранится вместе со значениями для bindValue:
    // так пользовательский текст никогда не попадает в SQL как код.
    struct SearchFilter {
        QString sql;
        QVariantList values;
    };

    Ui::SearchWindow *ui;

    std::optional<QModelIndex> GetCurrentIndex();
    std::unordered_map<QString, QVariant> GetDataMapFromIndex(const QModelIndex& index);
    void ConnectButtons();
    void SetTableViewSettings();
    // Общий фильтр: текстовый поиск И выбранный врач, значения — через bindValue.
    SearchFilter BuildFilter() const;
    void SelectWithLimit(const SearchFilter& filter);
    // Подсказка загружается отдельным узким запросом и кэшируется по id.
    QString LoadTooltip(int case_id);
    void ShowPendingTooltip();
    void ClearTooltipCache();

    SQLTable& sql_table_;
    const MKBMap& mkb_map_;
    CaseDocumentRepository* documents_ = nullptr;
    // QSqlTableModel* model_;
    QSqlQueryModel* model_;
    QLabel* found_label_ = nullptr;

    // Ленивая подсказка: задержка, позиция и кэш готовых текстов по id случая.
    QTimer* tooltip_timer_ = nullptr;
    QPoint tooltip_pos_;
    QRect tooltip_rect_;
    int pending_case_id_ = -1;
    QHash<qlonglong, QString> tooltip_cache_;
};

#endif // SEARCHWINDOW_H
