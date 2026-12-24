import json
import random
import common
import subprocess
import sys
import os
from pathlib import Path
import locale
from datetime import datetime
from docxtpl import DocxTemplate
from plyer import notification
import self_test

import ParsPervichniyOsmotr
import ParsOBhodsZaveduyushim
import ParsOperation
import ParsVipisnoyEpicris
import ParseDiaries
import ParseListNaznacheniy
import ParseVaccinationDocs


def load_info_about_department(data):
    department_info_path = Path("Sources_files") / "DepartmentInfo.json"
    if not department_info_path.is_file():
        return
    with open(department_info_path, "r", encoding="utf-8") as file:
        department_info = json.load(file)
    # Backward compatible: settings may miss some keys.
    doctor_prefix = department_info.get("лечащий врач", "")
    head = department_info.get("заведующий отделения", "")
    department = department_info.get("отделение", "")
    doctor_name = str(data.get("DoctorName", "") or "")
    if doctor_prefix:
        data["DoctorName"] = (str(doctor_prefix) + " " + doctor_name).strip()
    if head:
        data["HeadOfDepartment"] = head
    if department:
        data["DepartmentName"] = department
    # Optional diary local-status rules (new feature). Missing key => old behavior.
    rules = department_info.get("local_status_rules")
    if isinstance(rules, list):
        data["LocalStatusRules"] = rules


def show_error(error):
    notification.notify(title="Ошибка", message=str(error), app_name="PatientBase")


try:
    if sys.platform == "win32":
        locale.setlocale(locale.LC_TIME, "Russian_Russia.1251")
    else:
        locale.setlocale(locale.LC_TIME, "ru_RU.UTF-8")
except locale.Error:
    print("Не удалось установить локаль. Продолжаем выполнение.")
    locale.setlocale(locale.LC_TIME, "")


def finalize_document(entry, data, template):
    """Дописать оставшиеся текстовые поля документа перед рендером.

    Это временный слой совместимости: порядок документов, шаблон и случайные
    показатели уже приходят из клиента в documents[], но часть текстовых полей
    ещё вычисляется старыми парсерами. Сид из C++ делает остаточный рандом
    воспроизводимым. Шаблон передаётся внутрь парсеров, чтобы вставки
    манипуляций через new_subdoc() попадали в итоговый DOCX.
    """
    kind = entry.get("kind", "")

    if kind == "FirstExamination":
        ParsPervichniyOsmotr.ParsePervichniyOsmotr(data, template)
    elif kind == "RoundExamination":
        ParsOBhodsZaveduyushim.ParseObhodSZaveduyushim(data, template)
    elif kind == "Operation1":
        ParsOperation.ParseOperationProtocol(data, "", template)
    elif kind == "Operation2":
        ParsOperation.ParseOperationProtocol(data, 2, template)
    elif kind == "Epicrisis":
        ParsVipisnoyEpicris.ParseVipisnoyEpicris(data, template)
    elif kind in ("ConservativeDiary", "PostOperationDiary"):
        random.seed(int(entry.get("diary_seed") or 0))
        diary_date = datetime.strptime(entry["diary_date"], "%d.%m.%Y")
        diary_args = (
            data,
            diary_date,
            int(entry.get("diary_index") or 0),
            int(entry.get("max_diary_index") or 0),
        )
        if kind == "ConservativeDiary":
            ParseDiaries.parse_conservative_diary(*diary_args)
        else:
            ParseDiaries.parse_postoperation_diary(*diary_args)

        # Этапный эпикриз задаётся расписанием от даты поступления в C++.
        # Он может попадать в дополнительный дневник, которого не было в
        # обычной сетке. Старый счётчик (index+1)%9/%10 здесь не используем,
        # иначе возможны дубли на соседних датах.
        # Единственный источник решения об этапном эпикризе - флаг из C++
        # (расписание от IncomeDate: +9 дней, далее каждые 10). Внутри
        # ParseDiaries старые формулы % 9/% 10 больше не используются.
        if entry.get("has_etap_epicrisis"):
            ParseDiaries.parse_etap_epicrisis(data, diary_date)
        else:
            data["EtapEpicrisis"] = ""
            data["EtapEpicrisisText"] = ""
    elif kind == "AppointmentList":
        ParseListNaznacheniy.ParseAppointmentList(data, template)
    elif kind == "Form045":
        ParseVaccinationDocs.ParseForm045(data, template)


def render_documents(data, output_file):
    """Рендер готового списка документов из C++.

    DocParser больше не выбирает шаблоны и не решает порядок документов:
    он только дописывает оставшиеся поля, связывает NextDiary и сохраняет DOCX.
    """
    documents = data.get("documents", [])
    if not documents:
        common.print_hystory(data, output_file)
        return

    # Общие *_rus и сведения об отделении считаются один раз на весь случай.
    enriched_base = {
        key: value
        for key, value in data.items()
        if key not in ("documents", "print_settings")
    }

    def is_diary_entry(entry):
        return entry.get("kind") in ("ConservativeDiary", "PostOperationDiary")

    def has_etap(entry):
        return bool(entry.get("has_etap_epicrisis"))

    def appointment_date_key(entry):
        # Назначения привязаны к календарной дате. Для дневников дата уже есть в
        # entry; для операций берём дату начала операции из данных документа/case.
        kind = entry.get("kind")
        if is_diary_entry(entry):
            return entry.get("diary_date")
        if kind == "Operation1":
            raw = entry.get("data", {}).get("OperationBegin") or data.get("OperationBegin")
        elif kind == "Operation2":
            raw = entry.get("data", {}).get("OperationBegin2") or data.get("OperationBegin2")
        else:
            return None
        if not raw:
            return None
        try:
            dt = common.str_to_date_time(raw) if isinstance(raw, str) else raw
            return dt.date().strftime("%d.%m.%Y")
        except Exception:
            return None

    # Дедупликация назначений: на одну календарную дату назначения должны
    # печататься один раз. Приоритет у протокола операции; если операции нет —
    # у первого документа этой даты в хронологическом порядке.
    appointment_owner = {}
    for i, entry in enumerate(documents):
        if entry.get("kind") not in ("ConservativeDiary", "PostOperationDiary", "Operation1", "Operation2"):
            continue
        date_key = appointment_date_key(entry)
        if not date_key:
            continue
        prev_owner = appointment_owner.get(date_key)
        if prev_owner is None:
            appointment_owner[date_key] = i
            continue
        prev_kind = documents[prev_owner].get("kind")
        cur_kind = entry.get("kind")
        if prev_kind not in ("Operation1", "Operation2") and cur_kind in ("Operation1", "Operation2"):
            appointment_owner[date_key] = i

    # Разрывы страниц считаем заранее, чтобы чётность "2 дневника на страницу"
    # не зависела от реверсного обхода и границ диапазонов. Дневник с этапным
    # эпикризом всегда занимает отдельную страницу и не участвует в парах.
    page_breaks = [False] * (len(documents) - 1)
    diary_start = None
    for i, entry in enumerate(documents):
        is_diary = is_diary_entry(entry)
        same_group = (
            is_diary
            and diary_start is not None
            and entry.get("pagination_group") == documents[diary_start].get("pagination_group")
            and not has_etap(entry)
            and not has_etap(documents[diary_start])
        )
        # Группу обычных дневников прерываем этапным эпикризом, сменой группы
        # или началом новой обычной группы после не-дневника/этапного.
        if not is_diary or has_etap(entry):
            diary_start = None
        elif diary_start is None or not same_group:
            diary_start = i

        if i == 0:
            continue
        prev = documents[i - 1]
        if not (is_diary_entry(prev) and is_diary_entry(entry)):
            page_breaks[i - 1] = True
            continue
        if has_etap(prev) or has_etap(entry):
            page_breaks[i - 1] = True
            continue
        if prev.get("pagination_group") != entry.get("pagination_group"):
            page_breaks[i - 1] = True
            continue
        # Внутри непрерывной группы обычных дневников: разрыв после 2-го, 4-го...
        page_breaks[i - 1] = ((i - 1 - diary_start) % 2) == 1

    patient_fio = data.get("PatientFIO", "Пациент").replace(" ", "")
    doc_to_delete = []
    previous_diary_path = Path("Output")
    is_last_document = True

    for index in reversed(range(len(documents))):
        entry = documents[index]
        document_data = dict(entry.get("data", {}))
        for key, value in enriched_base.items():
            # Сведения об отделении и *_rus добавляются на уровне case,
            # их нужно забрать даже если C++ уже положил исходное поле.
            if key.endswith("_rus"):
                document_data[key] = value
                # *_rus и исходная дата должны быть согласованы. После
                # parse_all_dates_in_rus() верхний case хранит datetime,
                # а document_data может хранить исходную строку из C++.
                source_key = key[:-4]
                if source_key in enriched_base:
                    document_data[source_key] = enriched_base[source_key]
                continue
            if (key not in document_data
                    or key in ("DoctorName", "HeadOfDepartment", "DepartmentName")):
                document_data[key] = value

        # Шаблон создаётся до парсера: парсеры FirstExamination и
        # RoundExamination вставляют манипуляции через new_subdoc() именно в
        # этот объект, а не в свой временный.
        template = DocxTemplate(entry["template"])
        finalize_document(entry, document_data, template)

        # В истории жалобы должны сохранять динамику, но "не предъявляет"
        # показывается только в последнем дневнике перед выписным эпикризом.
        # Делаем это на уровне всего списка documents[], иначе каждая
        # промежуточная группа дневников завершалась бы "не предъявляет".
        if entry.get("kind") in ("ConservativeDiary", "PostOperationDiary"):
            next_kind = documents[index + 1].get("kind") if index + 1 < len(documents) else None
            if next_kind == "Epicrisis":
                document_data["CurrentJalobi"] = "не предъявляет"

        # Назначения на одну календарную дату печатаются один раз. Это убирает
        # дубли: дооперационный дневник + протокол операции + послеоперационный
        # дневник в один и тот же день.
        if entry.get("kind") in ("ConservativeDiary", "PostOperationDiary", "Operation1", "Operation2"):
            date_key = appointment_date_key(entry)
            owner = appointment_owner.get(date_key)
            if date_key and owner is not None and owner != index:
                document_data["CurrentNaznacheniya"] = "без дополнений"

        if document_data.get("CurrentManipulation"):
            template.render(document_data, autoescape=True)
            manipulation_path = f"Output/Diary_with_manipulation{index}{patient_fio}.docx"
            template.save(manipulation_path)
            doc_to_delete.append(manipulation_path)
            template = DocxTemplate(manipulation_path)

        if is_last_document:
            is_last_document = False
        else:
            document_data["NextDiary"] = template.new_subdoc(previous_diary_path)
            document_data["NextPage"] = "\f" if page_breaks[index] else ""

        template.render(document_data, autoescape=True)

        if index == 0:
            template.save(output_file)
            break

        previous_diary_path = Path("Output") / f"{index}{patient_fio}.docx"
        template.save(previous_diary_path)
        doc_to_delete.append(previous_diary_path)

    common.delete_docx_files(doc_to_delete)


def process_json_data(data):
    print("output hystory")
    load_info_about_department(data)
    common.parse_birthday_date(data)
    common.parse_treatment_in_stacionare(data)
    common.parse_all_dates_in_rus(data)
    patientFIO = data.get("PatientFIO", "Пациент")
    income_date = data.get("IncomeDate").strftime("%d.%m.%Y")
    if "ALL_HYSTORY" in data["print_settings"]:
        output_file_path = (
            Path("Output/ALL_HYSTORY") / f"{patientFIO} {income_date}.docx"
        )
        os.makedirs("Output/ALL_HYSTORY", exist_ok=True)
    else:
        output_file_path = Path("Output") / f"{patientFIO} {income_date}.docx"

    render_documents(data, output_file_path)
    print(f"file complite")
    # Открытие файла
    try:
        if sys.platform == "win32":  # Windows
            os.startfile(output_file_path)
        elif sys.platform == "darwin":  # macOS
            subprocess.run(["open", output_file_path])
        else:  # Linux
            subprocess.run(["xdg-open", output_file_path])
    except Exception as e:
        show_error(f"Ошибка при открытии файла: {e}")


def main():
    if len(sys.argv) > 1 and sys.argv[1].lower() == "/test":
        self_test.run()
        return

    print("Ожидание ввода JSON данных (команды: exit, read_json, /test):")
    while True:
        input_data = input().strip()
        command = input_data.lower()
        if command == "exit":
            print("Завершение программы.")
            break
        elif command == "/test":
            self_test.run()
        elif command == "read_json":
            if not Path("patient_data.json").is_file():
                print("Файл 'patient_data.json' не найден.")
                continue
            try:
                with open("patient_data.json", "r", encoding="utf-8") as file:
                    data = json.load(file)
                    process_json_data(data)
            except json.JSONDecodeError:
                show_error("Ошибка при декодировании JSON данных.")
            except Exception as e:
                show_error(f"Ошибка при обработке данных.  {e}")


if __name__ == "__main__":
    main()
