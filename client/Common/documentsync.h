#ifndef DOCUMENTSYNC_H
#define DOCUMENTSYNC_H

#include "casedocumentrepository.h"

#include <QObject>
#include <QDate>
#include <QDateTime>
#include <QFileInfo>
#include <QString>
#include <QVector>

#include <QMetaType>
#include <atomic>

// Результат фоновой синхронизации локальных DOCX с таблицей case_documents.
struct DocumentSyncResult {
    int scanned = 0;
    int uploaded = 0;
    int deferred = 0;
    int skipped_same = 0;
    int conflicts = 0;
    int moved_not_found = 0;
    int ambiguous = 0;
    int unreadable = 0;
    int invalid = 0;
    int errors = 0;
    QString fatal_error;
    QString log_path;
    bool lock_busy = false;
};

Q_DECLARE_METATYPE(DocumentSyncResult)

// Воркер запускается в отдельном QThread. Он создаёт собственный
// CaseDocumentRepository, чтобы не использовать QSqlDatabase из GUI-потока.
class DocumentSyncWorker : public QObject
{
    Q_OBJECT

public:
    explicit DocumentSyncWorker(QString work_dir, QObject* parent = nullptr);

    void requestStop();

public slots:
    void run();

signals:
    void finished(DocumentSyncResult result);

private:
    struct PlannedUpload {
        QFileInfo file_info;
        int case_id = -1;
        QString old_sha256;
        QString new_sha256;
        QDateTime file_mtime;
        qint64 file_size = -1;
    };

    QString work_dir_;
    std::atomic_bool stop_requested_{false};
};

#endif // DOCUMENTSYNC_H
