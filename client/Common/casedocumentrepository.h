#ifndef CASEDOCUMENTREPOSITORY_H
#define CASEDOCUMENTREPOSITORY_H

#include <QByteArray>
#include <QDate>
#include <QDateTime>
#include <QSqlDatabase>
#include <QString>

#include <optional>
#include <vector>

// Хранит актуальную версию DOCX в отдельной таблице case_documents.
// Использует собственное именованное соединение с PostgreSQL, чтобы транзакции
// и запросы документов не мешали основной таблице database.
class CaseDocumentRepository
{
public:
    struct Document {
        QString file_name;
        QByteArray content;
        QString sha256;
        QDateTime updated_at;
        // Отметки исходного локального файла. Используются фоновой
        // синхронизацией, чтобы не пересчитывать хеш неизменённых DOCX
        // и понимать, какая из копий новее без сравнения часов с сервером.
        QDateTime source_mtime;
        qint64 source_size = -1;
    };

    struct CaseMatch {
        int id = -1;
    };

    // Строка из database для сопоставления имени локального файла
    // "<ФИО> <дата>" с конкретным случаем.
    struct CaseIndexEntry {
        int id = -1;
        QString fio;
        QDate income_date;
    };

    // Минимальная информация о версии документа, загруженной в базу.
    struct DocumentInfo {
        int case_id = -1;
        QString sha256;
        QDateTime source_mtime;
        qint64 source_size = -1;
    };

    CaseDocumentRepository();
    ~CaseDocumentRepository();

    // source_mtime/source_size — отметки локального файла, который загружается.
    // Если их не передали (старые вызовы), в базу пишется NULL.
    bool SaveFile(int case_id,
                  const QString& kind,
                  const QString& file_path,
                  const QDateTime& source_mtime = QDateTime(),
                  qint64 source_size = -1,
                  QString* error = nullptr);

    std::optional<Document> Load(int case_id,
                                 const QString& kind,
                                 QString* error = nullptr) const;

    // Пакетные выборки: фоновой синхронизации достаточно двух запросов
    // на всю папку вместо двух запросов на каждый файл.
    std::vector<CaseIndexEntry> LoadCaseIndex(QString* error = nullptr) const;
    std::vector<DocumentInfo> LoadDocumentInfos(const QString& kind,
                                                QString* error = nullptr) const;

    std::vector<CaseMatch> FindCases(const QString& patient_fio,
                                     const QDate& income_date,
                                     QString* error = nullptr) const;

private:
    bool EnsureConnection(QString* error) const;
    bool EnsureTable(QString* error) const;

    QString connection_name_;
    mutable QSqlDatabase db_;
    mutable bool table_checked_ = false;
};

#endif // CASEDOCUMENTREPOSITORY_H
