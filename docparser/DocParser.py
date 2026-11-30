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
    with open(department_info_path, "r", encoding="utf-8") as file:
        department_info = json.load(file)
        data["DoctorName"] = department_info["лечащий врач"] + " " + data["DoctorName"]
        data["HeadOfDepartment"] = department_info["заведующий отделения"]
        data["DepartmentName"] = department_info["отделение"]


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
        random.seed(int(entry.get("diary_seed", 0)))
        diary_date = datetime.strptime(entry["diary_date"], "%d.%m.%Y")
        diary_args = (
            data,
            diary_date,
            int(entry.get("diary_index", 0)),
            int(entry.get("max_diary_index", 0)),
        )
        if kind == "ConservativeDiary":
            ParseDiaries.parse_conservative_diary(*diary_args)
        else:
            ParseDiaries.parse_postoperation_diary(*diary_args)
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
            if (key not in document_data
                    or key.endswith("_rus")
                    or key in ("DoctorName", "HeadOfDepartment", "DepartmentName")):
                document_data[key] = value

        # Шаблон создаётся до парсера: парсеры FirstExamination и
        # RoundExamination вставляют манипуляции через new_subdoc() именно в
        # этот объект, а не в свой временный.
        template = DocxTemplate(entry["template"])
        finalize_document(entry, document_data, template)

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
            document_data["NextPage"] = "\f"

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
