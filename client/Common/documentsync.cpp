#include "documentsync.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QLockFile>
#include <QRegularExpression>
#include <QStringList>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QTextStream>
#include <QThread>

#include <algorithm>

namespace {

constexpr int kUploadLimit = 20;
constexpr qint64 kLogRotateBytes = 2 * 1024 * 1024;
constexpr qint64 kMtimeToleranceSecs = 10 * 60;
const QString kKindAllHistory = QStringLiteral("ALL_HYSTORY");

bool IsSkippedName(const QString& base_name)
{
    return base_name.contains(QStringLiteral("(из БД)")) ||
           base_name.contains(QStringLiteral("(загружено в БД")) ||
           base_name.contains(QStringLiteral("(not valid"));
}

QString FioDateKey(const QString& fio, const QDate& date)
{
    return fio.simplified().toLower() + "|" + date.toString(QStringLiteral("yyyy-MM-dd"));
}

QByteArray HashFile(const QString& file_path, QString* error)
{
    QFile file(file_path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) {
            *error = file.errorString();
        }
        return QByteArray();
    }
    QCryptographicHash hash(QCryptographicHash::Sha256);
    char buf[65536];
    while (!file.atEnd()) {
        const qint64 n = file.read(buf, sizeof(buf));
        if (n < 0) {
            if (error) {
                *error = file.errorString();
            }
            return QByteArray();
        }
        hash.addData(QByteArrayView(buf, static_cast<qsizetype>(n)));
    }
    return hash.result().toHex();
}

bool LooksLikeDocx(const QString& file_path, QString* error)
{
    QFile file(file_path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) {
            *error = file.errorString();
        }
        return false;
    }
    const QByteArray header = file.read(4);
    if (header != QByteArray::fromHex("504b0304")) {
        if (error) {
            *error = QStringLiteral("файл не похож на DOCX/ZIP");
        }
        return false;
    }
    return true;
}

void RotateLogIfNeeded(const QString& log_path)
{
    QFileInfo info(log_path);
    if (!info.exists() || info.size() < kLogRotateBytes) {
        return;
    }
    const QString old_path = log_path + QStringLiteral(".1");
    QFile::remove(old_path);
    QFile::rename(log_path, old_path);
}

void AppendLog(const QString& log_path, const QString& status,
               const QString& case_text, const QString& file_name,
               const QString& detail)
{
    RotateLogIfNeeded(log_path);
    QFile log(log_path);
    if (!log.open(QIODevice::Append | QIODevice::Text)) {
        return;
    }
    QTextStream out(&log);
    out.setEncoding(QStringConverter::Utf8);
    out << QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd hh:mm:ss"))
        << " | " << status.leftJustified(16)
        << " | " << case_text
        << " | " << file_name
        << " | " << detail
        << "\n";
}

QString CaseText(int case_id)
{
    return case_id > 0 ? QStringLiteral("case=%1").arg(case_id) : QStringLiteral("case=?");
}

} // namespace

DocumentSyncWorker::DocumentSyncWorker(QString work_dir, QObject* parent)
    : QObject(parent)
    , work_dir_(std::move(work_dir))
{
}

void DocumentSyncWorker::requestStop()
{
    stop_requested_.store(true);
}

void DocumentSyncWorker::run()
{
    DocumentSyncResult result;
    const QString logs_dir = QDir(work_dir_).filePath(QStringLiteral("Logs"));
    QDir().mkpath(logs_dir);
    result.log_path = QDir(logs_dir).filePath(QStringLiteral("docx_sync.log"));

    QLockFile lock(QDir(logs_dir).filePath(QStringLiteral("docx_sync.lock")));
    lock.setStaleLockTime(0);
    if (!lock.tryLock(0)) {
        result.lock_busy = true;
        emit finished(result);
        return;
    }

    CaseDocumentRepository repo;

    QString error;
    const auto cases = repo.LoadCaseIndex(&error);
    if (!error.isEmpty()) {
        result.fatal_error = error;
        AppendLog(result.log_path, "error", "case=?", "-", error);
        emit finished(result);
        return;
    }

    QHash<QString, QVector<int>> case_ids_by_key;
    case_ids_by_key.reserve(cases.size());
    for (const auto& c : cases) {
        case_ids_by_key[FioDateKey(c.fio, c.income_date)].push_back(c.id);
    }

    error.clear();
    const auto docs = repo.LoadDocumentInfos(kKindAllHistory, &error);
    if (!error.isEmpty()) {
        result.fatal_error = error;
        AppendLog(result.log_path, "error", "case=?", "-", error);
        emit finished(result);
        return;
    }

    QHash<int, CaseDocumentRepository::DocumentInfo> doc_by_case;
    doc_by_case.reserve(docs.size());
    for (const auto& d : docs) {
        doc_by_case.insert(d.case_id, d);
    }

    const QDir history_dir(QDir(work_dir_).filePath(QStringLiteral("Output/ALL_HYSTORY")));
    if (!history_dir.exists()) {
        emit finished(result);
        return;
    }

    const QRegularExpression name_pattern(
        QStringLiteral("^(.+) (\\d{2}\\.\\d{2}\\.\\d{4})$"));
    const QFileInfoList files = history_dir.entryInfoList(
        QStringList() << QStringLiteral("*.docx"),
        QDir::Files, QDir::Name);

    QVector<PlannedUpload> uploads;
    uploads.reserve(files.size());

    for (const QFileInfo& file_info : files) {
        if (stop_requested_.load() || QThread::currentThread()->isInterruptionRequested()) {
            break;
        }

        const QString base_name = file_info.completeBaseName();
        const QString file_name = file_info.fileName();
        if (file_info.fileName().startsWith(QStringLiteral("~$"))) {
            continue;
        }
        if (IsSkippedName(base_name)) {
            continue;
        }

        const QRegularExpressionMatch match = name_pattern.match(base_name);
        if (!match.hasMatch()) {
            continue;
        }

        const QString fio = match.captured(1).simplified();
        const QDate income_date = QDate::fromString(match.captured(2), QStringLiteral("dd.MM.yyyy"));
        if (fio.isEmpty() || !income_date.isValid()) {
            continue;
        }

        ++result.scanned;

        const QString key = FioDateKey(fio, income_date);
        const auto ids_it = case_ids_by_key.constFind(key);
        if (ids_it == case_ids_by_key.constEnd() || ids_it->isEmpty()) {
            // Случай не найден в текущей базе: переносим в not_founded.
            QDir not_found_dir(history_dir.filePath(QStringLiteral("not_founded")));
            if (!not_found_dir.exists() && !not_found_dir.mkpath(".")) {
                ++result.errors;
                AppendLog(result.log_path, "error", "case=?", file_name,
                          QStringLiteral("не удалось создать not_founded"));
                continue;
            }
            QString target = not_found_dir.filePath(file_name);
            if (QFileInfo::exists(target)) {
                const QString unique = QStringLiteral("%1_%2.%3")
                                           .arg(file_info.completeBaseName(),
                                                QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMddHHmmss")),
                                                file_info.suffix());
                target = not_found_dir.filePath(unique);
            }
            if (!QFile::rename(file_info.absoluteFilePath(), target)) {
                ++result.unreadable;
                AppendLog(result.log_path, "unreadable", "case=?", file_name,
                          QStringLiteral("случай не найден, не удалось переместить в not_founded"));
                continue;
            }
            ++result.moved_not_found;
            AppendLog(result.log_path, "moved", "case=?", file_name, QStringLiteral("not_founded"));
            continue;
        }

        if (ids_it->size() > 1) {
            ++result.ambiguous;
            QStringList ids;
            for (int id : *ids_it) {
                ids.push_back(QString::number(id));
            }
            AppendLog(result.log_path, "conflict", "case=?", file_name,
                      QStringLiteral("несколько случаев: %1").arg(ids.join(", ")));
            continue;
        }

        const int case_id = ids_it->front();
        const QFileInfo before(file_info.absoluteFilePath());
        if (!before.exists() || !before.isFile() || before.size() <= 0) {
            ++result.unreadable;
            AppendLog(result.log_path, "unreadable", CaseText(case_id), file_name,
                      QStringLiteral("файл недоступен или пуст"));
            continue;
        }

        const QDateTime file_mtime = before.lastModified();
        const qint64 file_size = before.size();
        const auto doc_it = doc_by_case.constFind(case_id);

        bool need_hash = (doc_it == doc_by_case.constEnd());
        if (!need_hash) {
            const auto& d = doc_it.value();
            const bool meta_known = d.source_mtime.isValid() && d.source_size >= 0;
            if (meta_known && d.source_size == file_size &&
                d.source_mtime.toSecsSinceEpoch() == file_mtime.toSecsSinceEpoch()) {
                ++result.skipped_same;
                continue;
            }
            // Если локальный файл явно старее записи из базы — не трогаем.
            if (meta_known &&
                file_mtime.toSecsSinceEpoch() <= d.source_mtime.toSecsSinceEpoch() - kMtimeToleranceSecs) {
                ++result.conflicts;
                AppendLog(result.log_path, "conflict_older", CaseText(case_id), file_name,
                          QStringLiteral("локальный файл старее базы"));
                continue;
            }
            need_hash = true;
        }

        if (!need_hash) {
            continue;
        }

        QString local_error;
        if (!LooksLikeDocx(before.absoluteFilePath(), &local_error)) {
            ++result.invalid;
            AppendLog(result.log_path, "invalid", CaseText(case_id), file_name, local_error);
            continue;
        }

        const QByteArray file_hash = HashFile(before.absoluteFilePath(), &local_error);
        const QFileInfo after(before.absoluteFilePath());
        if (!local_error.isEmpty() || file_hash.isEmpty()) {
            ++result.unreadable;
            AppendLog(result.log_path, "unreadable", CaseText(case_id), file_name,
                      local_error.isEmpty() ? QStringLiteral("не удалось прочитать файл") : local_error);
            continue;
        }
        if (!after.exists() || after.size() != file_size ||
            after.lastModified().toSecsSinceEpoch() != file_mtime.toSecsSinceEpoch()) {
            ++result.unreadable;
            AppendLog(result.log_path, "unreadable", CaseText(case_id), file_name,
                      QStringLiteral("файл изменился во время чтения"));
            continue;
        }

        const QString file_hash_str = QString::fromLatin1(file_hash);
        if (doc_it != doc_by_case.constEnd()) {
            const auto& d = doc_it.value();
            if (d.sha256.compare(file_hash_str, Qt::CaseInsensitive) == 0) {
                ++result.skipped_same;
                continue;
            }
            // Хеши разные. Если отметки нет (старая запись) — загружаем.
            // Если локальный старее базы с учётом допуска — конфликт.
            if (d.source_mtime.isValid() &&
                file_mtime.toSecsSinceEpoch() <= d.source_mtime.toSecsSinceEpoch() + kMtimeToleranceSecs) {
                ++result.conflicts;
                AppendLog(result.log_path, "conflict", CaseText(case_id), file_name,
                          QStringLiteral("хеши различаются, но локальный файл не новее базы"));
                continue;
            }
        }

        PlannedUpload upload;
        upload.file_info = after;
        upload.case_id = case_id;
        upload.old_sha256 = (doc_it != doc_by_case.constEnd()) ? doc_it->sha256 : QString();
        upload.new_sha256 = file_hash_str;
        upload.file_mtime = file_mtime;
        upload.file_size = file_size;
        uploads.push_back(upload);
    }

    std::sort(uploads.begin(), uploads.end(),
              [](const PlannedUpload& a, const PlannedUpload& b) {
                  return a.file_mtime > b.file_mtime;
              });

    for (int i = 0; i < uploads.size(); ++i) {
        if (stop_requested_.load() || QThread::currentThread()->isInterruptionRequested()) {
            result.deferred += uploads.size() - i;
            break;
        }
        if (result.uploaded >= kUploadLimit) {
            result.deferred += uploads.size() - i;
            break;
        }

        const auto& u = uploads[i];
        QString save_error;
        const QFileInfo current_info(u.file_info.absoluteFilePath());
        if (!current_info.exists() || current_info.size() != u.file_size ||
            current_info.lastModified().toSecsSinceEpoch() != u.file_mtime.toSecsSinceEpoch()) {
            ++result.unreadable;
            AppendLog(result.log_path, "unreadable", CaseText(u.case_id),
                      u.file_info.fileName(), QStringLiteral("файл изменился перед загрузкой"));
            continue;
        }

        if (!repo.SaveFile(u.case_id, kKindAllHistory, u.file_info.absoluteFilePath(),
                           u.file_mtime, u.file_size, &save_error)) {
            ++result.errors;
            AppendLog(result.log_path, "error", CaseText(u.case_id),
                      u.file_info.fileName(), save_error);
            continue;
        }

        ++result.uploaded;
        const QString detail = u.old_sha256.isEmpty()
                                   ? QStringLiteral("%1 (новый в базе)").arg(u.new_sha256.left(12))
                                   : QStringLiteral("%1 → %2")
                                         .arg(u.old_sha256.left(12), u.new_sha256.left(12));
        AppendLog(result.log_path, "uploaded", CaseText(u.case_id),
                  u.file_info.fileName(), detail);
    }

    AppendLog(result.log_path, "summary", "case=?",
              QStringLiteral("scanned=%1").arg(result.scanned),
              QStringLiteral("uploaded=%1 deferred=%2 conflicts=%3 moved=%4 ambiguous=%5 errors=%6")
                  .arg(result.uploaded)
                  .arg(result.deferred)
                  .arg(result.conflicts)
                  .arg(result.moved_not_found)
                  .arg(result.ambiguous)
                  .arg(result.errors + result.unreadable + result.invalid));

    emit finished(result);
}
