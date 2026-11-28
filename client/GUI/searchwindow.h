#ifndef SEARCHWINDOW_H
#define SEARCHWINDOW_H

#include <QDialog>
#include <QHash>
#include <QSqlQueryModel>
#include <QSqlTableModel>

#include "SQLTable/sqltable.h"
#include "Common/common.h"

namespace Ui {
class SearchWindow;
}

class CaseDocumentRepository;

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
    Ui::SearchWindow *ui;

    std::optional<QModelIndex> GetCurrentIndex();
    std::unordered_map<QString, QVariant> GetDataMapFromIndex(const QModelIndex& index);
    void ConnectButtons();
    void SetTableViewSettings();
    // Общий фильтр: текстовый поиск И выбранный врач.
    QString BuildFilter() const;
    void SelectWithLimit(const QString& filter);

    SQLTable& sql_table_;
    const MKBMap& mkb_map_;
    CaseDocumentRepository* documents_ = nullptr;
    // QSqlTableModel* model_;
    QSqlQueryModel* model_;
    QHash<QString, int> column_indexes_;
};

#endif // SEARCHWINDOW_H
