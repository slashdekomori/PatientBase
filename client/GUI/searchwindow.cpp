#include "searchwindow.h"
#include "database.h"
#include "qsqlerror.h"
#include "ui_searchwindow.h"

#include "Common/casedocumentrepository.h"

#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QFileInfo>
#include <QHelpEvent>
#include <QLabel>
#include <QMessageBox>
#include <QMetaType>
#include <QSqlQuery>
#include <QSqlRecord>
#include <QToolTip>
#include <QUrl>
#include <QVariantList>

namespace {

constexpr char kAllHistoryKind[] = "ALL_HYSTORY";

QString SafeFileName(QString name)
{
    for (const QChar forbidden : QStringLiteral("/\\:*?\"<>|")) {
        name.remove(forbidden);
    }
    return name.trimmed();
}

QString FormatIncomeDate(const QVariant& value)
{
    if (value.metaType().id() == QMetaType::QString) {
        const QString text = value.toString().trimmed();
        const int space = text.indexOf(' ');
        return space > 0 ? text.left(space) : text;
    }
    const QDateTime date_time = value.toDateTime();
    return date_time.isValid() ? date_time.toString(QStringLiteral("dd.MM.yyyy")) : QString();
}

QString AllHistoryBaseName(const std::unordered_map<QString, QVariant>& data)
{
    const auto fio_it = data.find(QStringLiteral("PatientFIO"));
    const auto date_it = data.find(QStringLiteral("IncomeDate"));

    QString name = fio_it != data.end() ? fio_it->second.toString().trimmed() : QString();
    if (date_it != data.end()) {
        const QString date = FormatIncomeDate(date_it->second);
        if (!date.isEmpty()) {
            if (!name.isEmpty()) {
                name += " ";
            }
            name += date;
        }
    }
    return SafeFileName(name);
}

QString ExportDocumentPath(const CaseDocumentRepository::Document& document,
                           const std::unordered_map<QString, QVariant>& data)
{
    QString base = AllHistoryBaseName(data);
    if (base.isEmpty()) {
        base = SafeFileName(QFileInfo(document.file_name).completeBaseName());
    }
    if (base.isEmpty()) {
        base = QStringLiteral("История болезни");
    }

    const QDir dir(QStringLiteral("Output/ALL_HYSTORY"));
    const QString suffix = QStringLiteral(" (из БД)");
    QString candidate = dir.filePath(base + suffix + QStringLiteral(".docx"));
    for (int number = 2; QFileInfo::exists(candidate); ++number) {
        candidate = dir.filePath(QString("%1%2 %3.docx").arg(base, suffix, QString::number(number)));
    }
    return candidate;
}

bool WriteDocumentToFile(const QByteArray& content,
                         const QString& file_path,
                         QString* error)
{
    const QFileInfo info(file_path);
    QDir dir = info.absoluteDir();
    if (!dir.exists() && !dir.mkpath(".")) {
        if (error) {
            *error = QString("Не удалось создать каталог: %1").arg(dir.absolutePath());
        }
        return false;
    }

    QFile file(file_path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (error) {
            *error = file.errorString();
        }
        return false;
    }
    if (file.write(content) != content.size()) {
        if (error) {
            *error = QStringLiteral("Не удалось записать документ из базы");
        }
        return false;
    }
    file.close();
    return true;
}

// Фраза в кавычках ищется целиком, остальные слова — по отдельности.
QStringList ParseSearchWords(const QString& text)
{
    QStringList words;
    QString current;
    bool in_quotes = false;
    for (int i = 0; i < text.size(); ++i) {
        const QChar ch = text.at(i);
        if (ch == '"') {
            if (in_quotes && !current.isEmpty()) {
                words << current;
                current.clear();
            }
            in_quotes = !in_quotes;
            continue;
        }
        if (!in_quotes && ch.isSpace()) {
            if (!current.isEmpty()) {
                words << current;
                current.clear();
            }
            continue;
        }
        current.append(ch);
    }
    if (!current.isEmpty()) {
        words << current;
    }
    return words;
}

// Символы ILIKE-шаблона в пользовательском тексте должны искаться буквально.
QString EscapeLikePattern(const QString& word)
{
    QString escaped = word;
    escaped.replace('\\', QStringLiteral("\\\\"));
    escaped.replace('%', QStringLiteral("\\%"));
    escaped.replace('_', QStringLiteral("\\_"));
    return escaped;
}

void OpenDocument(const QString& file_path)
{
    QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(file_path).absoluteFilePath()));
}

constexpr int kVisibleColumnCount = 32;
constexpr int kTooltipCacheLimit = 250;

// Все поля, из которых собирается подсказка. Используются и для узкого
// SELECT по id, чтобы не загружать их для каждой строки поиска.
QStringList TooltipFields()
{
    QStringList fields = {
        QStringLiteral("PatientFIO"), QStringLiteral("Age"),
        QStringLiteral("BaseDisease"), QStringLiteral("Oslojneniya"),
        QStringLiteral("SoputstvuyushieZabolevaniya"), QStringLiteral("MKBText"),
        QStringLiteral("IncomeDate"), QStringLiteral("OutComeDate"),
        QStringLiteral("Jalobi"), QStringLiteral("AnamnesDisease"),
        QStringLiteral("AnamnesVitae"), QStringLiteral("DopolnitelnieSvedeniya"),
        QStringLiteral("LocalStatusAtExamination"),
        QStringLiteral("MRTBeforeIncome"), QStringLiteral("RKTBeforeIncome"),
        QStringLiteral("RgrBeforeIncome"), QStringLiteral("TextBeforeIncome"),
        QStringLiteral("TextAfterIncome"),
        QStringLiteral("OperationNumber"), QStringLiteral("OperationName"),
        QStringLiteral("OperationBegin"), QStringLiteral("OperationEnd"),
        QStringLiteral("OperationProtocol"),
        QStringLiteral("OperationNumber2"), QStringLiteral("OperationName2"),
        QStringLiteral("OperationBegin2"), QStringLiteral("OperationEnd2"),
        QStringLiteral("OperationProtocol2")};

    for (int i = 1; i <= 4; ++i) {
        const QString suffix = QString::number(i);
        fields << QStringLiteral("ConsultationVariant") + suffix
               << QStringLiteral("ConsultationDate") + suffix
               << QStringLiteral("ConsultationText") + suffix;
    }
    for (int i = 1; i <= 8; ++i) {
        const QString suffix = QString::number(i);
        fields << QStringLiteral("DopObsledovanieVariant") + suffix
               << QStringLiteral("DopObsledovanieDate") + suffix
               << QStringLiteral("DopObsledovanieText") + suffix;
    }
    for (int i = 1; i <= 5; ++i) {
        const QString suffix = QString::number(i);
        fields << QStringLiteral("ManipulationVariant") + suffix
               << QStringLiteral("ManipulationText") + suffix
               << QStringLiteral("ManipulationAnestesiya") + suffix
               << QStringLiteral("ManipulationDate") + suffix;
    }
    for (int i = 1; i <= 9; ++i) {
        const QString suffix = QString::number(i);
        fields << QStringLiteral("MedicineVariant") + suffix
               << QStringLiteral("MethodOfAdministrationMedicine") + suffix
               << QStringLiteral("MedicinePurposeDate") + suffix
               << QStringLiteral("MedicineCancelDate") + suffix;
    }
    return fields;
}

QString FormatTooltipDate(const QVariant& value, bool with_time)
{
    if (value.metaType().id() == QMetaType::QDate) {
        return value.toDate().toString(QStringLiteral("dd.MM.yyyy"));
    }
    if (value.metaType().id() == QMetaType::QDateTime) {
        return value.toDateTime().toString(
            with_time ? QStringLiteral("dd.MM.yyyy hh:mm") : QStringLiteral("dd.MM.yyyy"));
    }

    const QString text = value.toString().trimmed();
    if (text.isEmpty()) {
        return {};
    }
    const QDateTime date_time = QDateTime::fromString(text, Qt::ISODate);
    if (date_time.isValid()) {
        return date_time.toString(
            with_time ? QStringLiteral("dd.MM.yyyy hh:mm") : QStringLiteral("dd.MM.yyyy"));
    }
    const QDate date = QDate::fromString(text, QStringLiteral("yyyy-MM-dd"));
    return date.isValid() ? date.toString(QStringLiteral("dd.MM.yyyy")) : text;
}

QString TooltipValue(const QHash<QString, QVariant>& values, const QString& field)
{
    return values.value(field).toString().trimmed();
}

void AppendTooltipField(QStringList& lines, const QString& label, const QString& value)
{
    if (!value.trimmed().isEmpty()) {
        lines << QStringLiteral("%1: %2").arg(label, value.trimmed());
    }
}

QString JoinTooltipParts(const QStringList& parts)
{
    QStringList non_empty;
    for (const QString& part : parts) {
        if (!part.trimmed().isEmpty()) {
            non_empty << part.trimmed();
        }
    }
    return non_empty.join(QStringLiteral("; "));
}

// Подсказка строится по всем непустым полям строки: это те же данные,
// что видны в карточке случая, но собранные в один компактный текст.
// Значения приходят из отдельного запроса по id, а не из модели поиска.
QString BuildHistoryTooltip(const QHash<QString, QVariant>& values)
{
    QStringList lines;
    const auto value = [&](const QString& field) -> QString {
        return TooltipValue(values, field);
    };
    const auto date = [&](const QString& field, bool with_time = false) -> QString {
        return FormatTooltipDate(values.value(field), with_time);
    };

    AppendTooltipField(lines, QStringLiteral("ФИО"), value(QStringLiteral("PatientFIO")));
    AppendTooltipField(lines, QStringLiteral("Возраст"), value(QStringLiteral("Age")));
    AppendTooltipField(lines, QStringLiteral("Диагноз"), value(QStringLiteral("BaseDisease")));
    AppendTooltipField(lines, QStringLiteral("Осложнения"), value(QStringLiteral("Oslojneniya")));
    AppendTooltipField(lines, QStringLiteral("Сопутствующие заболевания"),
                       value(QStringLiteral("SoputstvuyushieZabolevaniya")));
    AppendTooltipField(lines, QStringLiteral("МКБ"), value(QStringLiteral("MKBText")));
    AppendTooltipField(lines, QStringLiteral("Дата поступления"), date(QStringLiteral("IncomeDate"), true));
    AppendTooltipField(lines, QStringLiteral("Дата выписки"), date(QStringLiteral("OutComeDate"), true));
    AppendTooltipField(lines, QStringLiteral("Жалобы"), value(QStringLiteral("Jalobi")));
    AppendTooltipField(lines, QStringLiteral("Анамнез заболевания"), value(QStringLiteral("AnamnesDisease")));
    AppendTooltipField(lines, QStringLiteral("Анамнез жизни"), value(QStringLiteral("AnamnesVitae")));
    AppendTooltipField(lines, QStringLiteral("Дополнительные сведения"),
                       value(QStringLiteral("DopolnitelnieSvedeniya")));
    AppendTooltipField(lines, QStringLiteral("Локальный статус при поступлении"),
                       value(QStringLiteral("LocalStatusAtExamination")));

    // Пустые консультации и обследования не попадают в подсказку: строка
    // добавляется только если заполнено название или описание, а не одна дата.
    QStringList observations;
    const QStringList observation_fields{
        QStringLiteral("MRTBeforeIncome"), QStringLiteral("RKTBeforeIncome"),
        QStringLiteral("RgrBeforeIncome"), QStringLiteral("TextBeforeIncome"),
        QStringLiteral("TextAfterIncome")};
    for (const QString& field : observation_fields) {
        observations << value(field);
    }
    for (int i = 1; i <= 4; ++i) {
        const QString suffix = QString::number(i);
        const QString name = value(QStringLiteral("ConsultationVariant") + suffix);
        const QString description = value(QStringLiteral("ConsultationText") + suffix);
        if (name.isEmpty() && description.isEmpty()) {
            continue;
        }
        const QString text = JoinTooltipParts({
            name,
            date(QStringLiteral("ConsultationDate") + suffix),
            description});
        observations << QStringLiteral("Консультация %1: %2").arg(i).arg(text);
    }
    for (int i = 1; i <= 8; ++i) {
        const QString suffix = QString::number(i);
        const QString name = value(QStringLiteral("DopObsledovanieVariant") + suffix);
        const QString description = value(QStringLiteral("DopObsledovanieText") + suffix);
        if (name.isEmpty() && description.isEmpty()) {
            continue;
        }
        const QString text = JoinTooltipParts({
            name,
            date(QStringLiteral("DopObsledovanieDate") + suffix),
            description});
        observations << QStringLiteral("Обследование %1: %2").arg(i).arg(text);
    }
    AppendTooltipField(lines, QStringLiteral("Обследования"), JoinTooltipParts(observations));

    // Операции, манипуляции и назначения показываем только если заполнено
    // название или описание; одни даты, номера и анестезия данными не считаются.
    QStringList operations;
    for (int i = 1; i <= 2; ++i) {
        const QString suffix = i == 1 ? QString() : QStringLiteral("2");
        const QString name = value(QStringLiteral("OperationName") + suffix);
        const QString description = value(QStringLiteral("OperationProtocol") + suffix);
        if (name.isEmpty() && description.isEmpty()) {
            continue;
        }
        const QString text = JoinTooltipParts({
            value(QStringLiteral("OperationNumber") + suffix),
            name,
            date(QStringLiteral("OperationBegin") + suffix, true),
            date(QStringLiteral("OperationEnd") + suffix, true),
            description});
        operations << QStringLiteral("Операция %1: %2").arg(i).arg(text);
    }
    AppendTooltipField(lines, QStringLiteral("Операции"), operations.join(QStringLiteral("\n")));

    for (int i = 1; i <= 5; ++i) {
        const QString suffix = QString::number(i);
        const QString name = value(QStringLiteral("ManipulationVariant") + suffix);
        const QString description = value(QStringLiteral("ManipulationText") + suffix);
        if (name.isEmpty() && description.isEmpty()) {
            continue;
        }
        const QString text = JoinTooltipParts({
            name,
            description,
            value(QStringLiteral("ManipulationAnestesiya") + suffix),
            date(QStringLiteral("ManipulationDate") + suffix, true)});
        lines << QStringLiteral("Манипуляция %1: %2").arg(i).arg(text);
    }

    for (int i = 1; i <= 9; ++i) {
        const QString suffix = QString::number(i);
        const QString name = value(QStringLiteral("MedicineVariant") + suffix);
        const QString description = value(QStringLiteral("MethodOfAdministrationMedicine") + suffix);
        if (name.isEmpty() && description.isEmpty()) {
            continue;
        }
        const QString text = JoinTooltipParts({
            name,
            description,
            date(QStringLiteral("MedicinePurposeDate") + suffix),
            date(QStringLiteral("MedicineCancelDate") + suffix)});
        lines << QStringLiteral("Назначенный препарат %1: %2").arg(i).arg(text);
    }

    return lines.join(QStringLiteral("\n"));
}

} // namespace



SearchWindow::SearchWindow(QWidget *parent,
                           SQLTable &sql_table,
                           const MKBMap &mkb_map,
                           CaseDocumentRepository* documents)
    : QDialog(parent)
    , ui(new Ui::SearchWindow)
    , sql_table_(sql_table)
    , mkb_map_(mkb_map)
    , documents_(documents)
{
    ui->setupUi(this);

    // Подсказка по строке строится на стороне клиента через eventFilter таблицы.
    ui->tableView->viewport()->installEventFilter(this);

    // Задержка перед запросом: при быстром движении мыши БД не дёргается.
    tooltip_timer_ = new QTimer(this);
    tooltip_timer_->setSingleShot(true);
    tooltip_timer_->setInterval(250);
    connect(tooltip_timer_, &QTimer::timeout, this, &SearchWindow::ShowPendingTooltip);

    // Фильтр врачей заполняется из настроек отделения; "Все врачи" уже есть в UI.
    // В конструкторе имя parent занимает параметр QWidget*, поэтому берём
    // родителя напрямую из параметра, а не через QObject::parent().
    if (auto* main_window = qobject_cast<DataBase*>(parent)) {
        for (const QString& doctor : main_window->settings_setter_.Doctors()) {
            const QString name = doctor.trimmed();
            if (!name.isEmpty() && ui->DoctorFilter->findText(name) < 0) {
                ui->DoctorFilter->addItem(name);
            }
        }
    }

    // Счётчик создаём в коде: рядом со строкой поиска, без правки .ui.
    found_label_ = new QLabel(this);
    found_label_->setObjectName(QStringLiteral("FoundLabel"));
    ui->horizontalLayout->addWidget(found_label_);

    SetTableViewSettings();
    connect(ui->SearchLine, &QLineEdit::returnPressed, this, &SearchWindow::FilterData);
    connect(ui->SearchLine, &QLineEdit::textChanged, this, &SearchWindow::IfEmptySelectAll);
    // Чекбокс должен перезапрашивать таблицу и при непустом поиске.
    connect(ui->ShowAll, &QCheckBox::stateChanged, this, &SearchWindow::RefreshData);
    // Смена врача сразу перезапрашивает таблицу с учётом текущего поискового текста.
    connect(ui->DoctorFilter, &QComboBox::currentTextChanged,
            this, &SearchWindow::DoctorFilterChanged);
    // Двойной клик по строке открывает случай так же, как кнопка «открыть».
    connect(ui->tableView, &QTableView::doubleClicked,
            this, &SearchWindow::OpenCaseButtonClicked);
    ConnectButtons();
}

SearchWindow::~SearchWindow() {
    delete ui;
}

void SearchWindow::RefreshData() {
    // При открытии окна повторяем то же действие, что делает Enter в строке поиска.
    FilterData();
}

void SearchWindow::ClearTooltipCache()
{
    tooltip_cache_.clear();
    pending_case_id_ = -1;
    if (tooltip_timer_) {
        tooltip_timer_->stop();
    }
    QToolTip::hideText();
}

QString SearchWindow::LoadTooltip(int case_id)
{
    const auto cached = tooltip_cache_.constFind(case_id);
    if (cached != tooltip_cache_.cend()) {
        return cached.value();
    }

    // Узкий SELECT по id: только поля подсказки и только одна строка.
    // Псевдонимы с кавычками сохраняют имена полей в регистре, как в коде.
    const QStringList fields = TooltipFields();
    QStringList select_parts;
    select_parts.reserve(fields.size());
    QHash<QString, QString> names_by_lower;
    for (const QString& field : fields) {
        select_parts << QStringLiteral("%1 AS \"%2\"").arg(field.toLower(), field);
        names_by_lower.insert(field.toLower(), field);
    }

    QSqlQuery query(sql_table_.GetDataBase());
    query.prepare(QStringLiteral("SELECT %1 FROM DataBase WHERE id = ?")
                      .arg(select_parts.join(QStringLiteral(", "))));
    query.addBindValue(case_id);
    if (!query.exec() || !query.next()) {
        return {};
    }

    QHash<QString, QVariant> values;
    const QSqlRecord record = query.record();
    for (int i = 0; i < record.count(); ++i) {
        const QString name = record.fieldName(i);
        values.insert(names_by_lower.value(name.toLower(), name), query.value(i));
    }

    const QString tooltip = BuildHistoryTooltip(values);
    // Ограничиваем кэш, чтобы долгое использование не съедало память.
    if (tooltip_cache_.size() >= kTooltipCacheLimit) {
        tooltip_cache_.clear();
    }
    tooltip_cache_.insert(case_id, tooltip);
    return tooltip;
}

void SearchWindow::ShowPendingTooltip()
{
    if (pending_case_id_ < 0) {
        return;
    }
    const QString tooltip = LoadTooltip(pending_case_id_);
    if (tooltip.isEmpty()) {
        QToolTip::hideText();
        return;
    }

    // Расширяем подсказку по горизонтали: HTML-таблица задаёт фиксированную
    // ширину, чтобы длинные строки карточки не сжимались в узкий столбец.
    QString escaped_tooltip = tooltip.toHtmlEscaped();
    escaped_tooltip.replace(QStringLiteral("\n"), QStringLiteral("<br>"));
    const QString rich_tooltip = QStringLiteral(
        "<table width=\"850\"><tr><td>%1</td></tr></table>")
        .arg(escaped_tooltip);
    QToolTip::showText(tooltip_pos_, rich_tooltip,
                       ui->tableView->viewport(), tooltip_rect_);
}

void SearchWindow::SetTableViewSettings() {

    model_ = new QSqlQueryModel(this);
    SelectWithLimit(SearchFilter{});
    ui->tableView->setModel(model_);

    // Запрет редактирования ячеек
    ui->tableView->setEditTriggers(QAbstractItemView::NoEditTriggers);

    // установка имен таблицы
    model_->setHeaderData(1, Qt::Horizontal, "№ ИБ");
    model_->setHeaderData(2, Qt::Horizontal, "Основной диагноз");
    model_->setHeaderData(3, Qt::Horizontal, "МКБ");
    model_->setHeaderData(4, Qt::Horizontal, "ФИО пациента");
    model_->setHeaderData(5, Qt::Horizontal, "Дата рождения");
    model_->setHeaderData(6, Qt::Horizontal, "Возраст");
    model_->setHeaderData(7, Qt::Horizontal, "ФИО доктора");
    model_->setHeaderData(8, Qt::Horizontal, "Внешняя причина");
    model_->setHeaderData(9, Qt::Horizontal, "Форма оказания помощи");
    model_->setHeaderData(10, Qt::Horizontal, "ЛН");
    model_->setHeaderData(11, Qt::Horizontal, "Осложнения");
    model_->setHeaderData(12, Qt::Horizontal, "Сопутствующие");
    model_->setHeaderData(13, Qt::Horizontal, "Дополнительные сведения");
    model_->setHeaderData(14, Qt::Horizontal, "Жалобы");
    model_->setHeaderData(15, Qt::Horizontal, "Анамнез заболевания");
    model_->setHeaderData(16, Qt::Horizontal, "Анамнез жизни");
    model_->setHeaderData(17, Qt::Horizontal, "Аллергии");
    model_->setHeaderData(18, Qt::Horizontal, "Импланты");
    model_->setHeaderData(19, Qt::Horizontal, "Адресс");
    model_->setHeaderData(20, Qt::Horizontal, "Дата поступления");
    model_->setHeaderData(21, Qt::Horizontal, "Дата выписки");
    model_->setHeaderData(22, Qt::Horizontal, "Манипуляция");
    model_->setHeaderData(23, Qt::Horizontal, "Описание манипуляции");
    model_->setHeaderData(24, Qt::Horizontal, "Операция название");
    model_->setHeaderData(25, Qt::Horizontal, "Операция протокол");
    model_->setHeaderData(26, Qt::Horizontal, "Операция 2 название");
    model_->setHeaderData(27, Qt::Horizontal, "Операция 2 протокол");
    model_->setHeaderData(28, Qt::Horizontal, "МРТ до поступления");
    model_->setHeaderData(29, Qt::Horizontal, "РКТ до поступления");
    model_->setHeaderData(30, Qt::Horizontal, "Рентген до поступления");
    model_->setHeaderData(31, Qt::Horizontal, "Текст до поступления");



    // Установка ширины столбцов по умолчанию
    ui->tableView->setColumnHidden(0, true);
    ui->tableView->setColumnWidth(1, 65);
    ui->tableView->setColumnWidth(2, 700);
    ui->tableView->setColumnWidth(3, 70);
    ui->tableView->setColumnWidth(4, 240);
    ui->tableView->setColumnWidth(5, 140);
    ui->tableView->setColumnWidth(6, 80);
    ui->tableView->setColumnWidth(7, 150);
    ui->tableView->setColumnWidth(8, 150);
    ui->tableView->setColumnWidth(9, 150);
    ui->tableView->setColumnWidth(10, 150);
    ui->tableView->setColumnWidth(14, 200);
    ui->tableView->setColumnWidth(15, 200);
    ui->tableView->setColumnWidth(19, 400);
    ui->tableView->setColumnWidth(20, 150);
    ui->tableView->setColumnWidth(21, 150);
    ui->tableView->setColumnWidth(22, 400);
    ui->tableView->setColumnWidth(23, 400);
    ui->tableView->setColumnWidth(24, 400);
    ui->tableView->setColumnWidth(25, 400);
    ui->tableView->setColumnWidth(26, 400);
    ui->tableView->setColumnWidth(27, 400);
    ui->tableView->setColumnWidth(28, 400);
    ui->tableView->setColumnWidth(29, 400);
    ui->tableView->setColumnWidth(30, 400);
    ui->tableView->setColumnWidth(31, 400);


    // Изменение размера шрифта содержимого tableView
    QFont font = ui->tableView->font(); // Получаем текущий шрифт
    font.setPointSize(14); // Устанавливаем размер шрифта (например, 14 пунктов)
    ui->tableView->setFont(font); // Применяем шрифт к tableView

}

void SearchWindow::SelectWithLimit(const SearchFilter& filter) {
    // Таблица перезапрошена — старые тексты подсказок больше не актуальны.
    ClearTooltipCache();

    QVector<QString> columns = {{"id"},
                                { "HystoryNumber"},
                                { "BaseDisease" },
                                { "MKBText" },
                                { "PatientFIO" },
                                { "BirthdayDate" },
                                { "Age" },
                                { "DoctorName" },
                                { "VneshnyaPrichina" },
                                { "AsisstanForm" },
                                { "ListNetrudosposobnosti"},
                                { "Oslojneniya" },
                                { "SoputstvuyushieZabolevaniya" },
                                { "DopolnitelnieSvedeniya" },
                                { "Jalobi" },
                                { "AnamnesDisease" },
                                { "AnamnesVitae" },
                                { "Allergies" },
                                { "ImplantsBeforeOperation" },
                                { "Adress" },
                                { "IncomeDate" },
                                { "OutComeDate" },
                                {"ManipulationVariant1"},
                                {"ManipulationText1"},
                                {"OperationName"},
                                {"OperationProtocol"},
                                {"OperationName2"},
                                {"OperationProtocol2"},
                                {"MRTBeforeIncome"},
                                {"RKTBeforeIncome"},
                                {"RgrBeforeIncome"},
                                {"TextBeforeIncome"}};

    // Раньше сюда добавлялись ~90 скрытых колонок для подсказки. Теперь они
    // запрашиваются отдельным узким SELECT только для строки под курсором.
    QString query("SELECT ");
    for (const auto& word : columns) {
        query.append(word + ",");
    }
    query.chop(1);


    query.append(QStringLiteral(" FROM DataBase"));
    if (!filter.sql.isEmpty()) {
        query.append(QStringLiteral(" WHERE ") + filter.sql);
    }
    query.append(QStringLiteral(" ORDER BY id DESC "));
    if (!ui->ShowAll->isChecked()) {
        query.append(QStringLiteral("LIMIT 100"));
    }

    QSqlQuery sql_query(sql_table_.GetDataBase());
    sql_query.prepare(std::move(query));
    for (const QVariant& value : filter.values) {
        sql_query.addBindValue(value);
    }
    if (!sql_query.exec()) {
        QMessageBox::warning(this, "Ошибка", sql_query.lastError().text());
        return;
    }

    // Передаём уже выполненный запрос в модель: повторно SQL не выполняется.
    // Перегрузка с QSqlQuery&& доступна с Qt 6.2 и не помечена устаревшей.
    model_->setQuery(std::move(sql_query));
    if (model_->lastError().isValid()) {
        QMessageBox::warning(this, "Ошибка", model_->lastError().text());
        return;
    }

    // Скрываем служебные колонки после установки модели, иначе заголовок
    // сбросит флаги скрытых секций при первом запросе.
    ui->tableView->setColumnHidden(0, true);
    for (int column = kVisibleColumnCount; column < columns.size(); ++column) {
        ui->tableView->setColumnHidden(column, true);
    }

    // Счётчик отражает строк, реально загруженных в таблицу.
    if (found_label_) {
        const QString limit_note = ui->ShowAll->isChecked()
            ? QString() : QStringLiteral(" (первые 100)");
        found_label_->setText(QStringLiteral("Найдено: %1%2")
                                  .arg(model_->rowCount()).arg(limit_note));
    }
}

void SearchWindow::IfEmptySelectAll() {
    if (ui->SearchLine->text().isEmpty()) {
        // Даже при пустом поиске сохраняем выбранный фильтр по врачу.
        SelectWithLimit(BuildFilter());
    }

}

void SearchWindow::FilterData() {
    // Enter в строке поиска: текстовый поиск и выбор врача работают вместе.
    SelectWithLimit(BuildFilter());
}

SearchWindow::SearchFilter SearchWindow::BuildFilter() const
{
    SearchFilter filter;
    QStringList conditions;
    const QString searchTerm = ui->SearchLine->text().trimmed();

    // Каждое слово должно найтись хотя бы в одной из колонок; слова
    // объединяются через И. Фраза в кавычках ищется как одно слово.
    const QStringList words = ParseSearchWords(searchTerm);
    if (!words.isEmpty()) {
        const QStringList columns = {
            QStringLiteral("PatientFIO"), QStringLiteral("BaseDisease"),
            QStringLiteral("MKBText"), QStringLiteral("OperationProtocol"),
            QStringLiteral("OperationName"), QStringLiteral("OperationProtocol2"),
            QStringLiteral("OperationName2")
        };

        for (const QString& word : words) {
            QStringList word_conditions;
            for (const QString& column : columns) {
                word_conditions << QStringLiteral("%1 ILIKE ? ESCAPE '\\'").arg(column);
                filter.values << QStringLiteral("%%1%").arg(EscapeLikePattern(word));
            }
            conditions << QStringLiteral("(%1)").arg(word_conditions.join(QStringLiteral(" OR ")));
        }
    }

    const QString doctor = ui->DoctorFilter->currentText().trimmed();
    if (!doctor.isEmpty() && doctor != QStringLiteral("Все врачи")) {
        // Врач добавляется через И. Регистр и краевые пробелы не важны.
        conditions << QStringLiteral("lower(trim(DoctorName)) = lower(trim(?))");
        filter.values << doctor;
    }

    filter.sql = conditions.join(QStringLiteral(" AND "));
    return filter;
}

void SearchWindow::DoctorFilterChanged() {
    // Смена врача сразу обновляет таблицу, в том числе при пустом поиске.
    SelectWithLimit(BuildFilter());
}

void SearchWindow::OpenCaseButtonClicked() {
    auto index = GetCurrentIndex();
    if(!index) {
        return;
    }
    auto data_map = GetDataMapFromIndex(index.value());
    auto main_window = qobject_cast<DataBase*>(parent());
    main_window->FillForms(std::move(data_map));
    // hide();
    close();
}

void SearchWindow::MakeCopyButtonClicked() {
    auto index = GetCurrentIndex();
    if(!index) {
        return;
    }
    auto data_map = GetDataMapFromIndex(index.value());
    // Удалим айди из мапы, чтобы создался новый случай.
    data_map.erase("id");

    auto main_window = qobject_cast<DataBase*>(parent());
    main_window->FillForms(std::move(data_map));
    // Сначала загрузили исходные данные, затем применяем общие правила копии:
    // очистка полей без подстановки новой даты поступления.
    main_window->ApplyCaseCopyDefaults();
    // hide();
    close();
}

void SearchWindow::DeleteCaseButtonClicked() {
    auto index = GetCurrentIndex();
    if(!index) {
        return;
    }

    const int case_id = model_->data(model_->index(index.value().row(), 0)).toInt();
    if (case_id <= 0) {
        return;
    }

    auto case_data = GetDataMapFromIndex(index.value());

    CaseDocumentRepository::Document history;
    bool has_history = false;
    if (documents_) {
        QString db_error;
        const auto document = documents_->Load(case_id, QString::fromLatin1(kAllHistoryKind), &db_error);
        if (!db_error.isEmpty()) {
            QMessageBox::warning(this, "Ошибка базы данных", db_error);
            return;
        }
        if (document.has_value() && !document->content.isEmpty()) {
            history = *document;
            has_history = true;
        }
    }

    if (has_history) {
        QMessageBox ask(this);
        ask.setIcon(QMessageBox::Question);
        ask.setWindowTitle("Удаление случая");
        ask.setText(QStringLiteral("У случая есть сохранённая история в базе. "
                                   "Просмотреть и сохранить её перед удалением?"));
        QAbstractButton* save_and_open = ask.addButton("Просмотреть и сохранить", QMessageBox::AcceptRole);
        QAbstractButton* delete_with_doc = ask.addButton("Удалить вместе с DOCX", QMessageBox::DestructiveRole);
        ask.addButton("Отмена", QMessageBox::RejectRole);
        ask.exec();

        QAbstractButton* clicked = ask.clickedButton();
        if (clicked != save_and_open && clicked != delete_with_doc) {
            return;
        }

        if (clicked == save_and_open) {
            const QString file_path = ExportDocumentPath(history, case_data);
            QString file_error;
            if (!WriteDocumentToFile(history.content, file_path, &file_error)) {
                QMessageBox::warning(this, "Ошибка",
                                     QString("Не удалось сохранить историю перед удалением:\n%1").arg(file_error));
                return;
            }
            OpenDocument(file_path);
        }
    } else {
        QMessageBox::StandardButton reply;
        reply = QMessageBox::warning(this, "Внимание", "Вы точно хотите удалить случай без возможности востановления?",
                                     QMessageBox::Yes | QMessageBox::No);
        if (reply == QMessageBox::No) {
            return;
        }
    }

    if (!sql_table_.DeleteRowById(case_id)) {
        return;
    }
    // После удаления сохраняем текущий поиск и выбранного врача.
    RefreshData();
}


std::unordered_map<QString, QVariant> SearchWindow::GetDataMapFromIndex(const QModelIndex& index) {
    // Получаем идентификатор строки (или другой уникальный идентификатор)
    int id = model_->data(model_->index(index.row(), 0)).toInt();
    return sql_table_.GetDataMapById(id);

}

std::optional<QModelIndex> SearchWindow::GetCurrentIndex() {
    std::optional<QModelIndex> index;
    if(!ui->tableView->currentIndex().isValid()){
        return index;
    }
    return ui->tableView->currentIndex();
}


void SearchWindow::ConnectButtons() {
    connect(ui->OpenCase, &QPushButton::clicked, this, &SearchWindow::OpenCaseButtonClicked);
    connect(ui->MakeCopyCase, &QPushButton::clicked, this, &SearchWindow::MakeCopyButtonClicked);
    connect(ui->DeleteCaseButton, &QPushButton::clicked, this, &SearchWindow::DeleteCaseButtonClicked);
}

bool SearchWindow::eventFilter(QObject* watched, QEvent* event)
{
    if (watched != ui->tableView->viewport()) {
        return QDialog::eventFilter(watched, event);
    }

    if (event->type() == QEvent::ToolTip) {
        auto* help_event = static_cast<QHelpEvent*>(event);
        const QModelIndex index = ui->tableView->indexAt(help_event->pos());
        if (!index.isValid()) {
            QToolTip::hideText();
            return true;
        }

        // id скрыт в колонке 0; по нему подсказка загружается отдельным запросом.
        const int case_id = model_->data(model_->index(index.row(), 0)).toInt();
        if (case_id <= 0) {
            QToolTip::hideText();
            return true;
        }

        // Повторные tooltip-события на той же строке не перезапускают задержку.
        if (case_id != pending_case_id_ || !tooltip_timer_->isActive()) {
            pending_case_id_ = case_id;
            tooltip_pos_ = help_event->globalPos();
            tooltip_rect_ = ui->tableView->visualRect(index);
            tooltip_timer_->start();
        }
        return true;
    }

    if (event->type() == QEvent::Leave) {
        // Курсор ушёл из таблицы — отменяем отложенный запрос.
        pending_case_id_ = -1;
        tooltip_timer_->stop();
        QToolTip::hideText();
    }
    return QDialog::eventFilter(watched, event);
}
