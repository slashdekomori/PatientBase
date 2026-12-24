"""Генерация текстов дневников (консервативных и послеоперационных).

Контракт с C++ (client/Common/diariesparser.cpp, client/JSON/json_printer.cpp):
  - при documents[] + RandomizedInClient C++ владеет расписанием дневников
    (BuildDiaryDates), датой/временем (BuildDiaryDateTime), витальными
    (GenerateCurrentVitals), стадиями состояния (BuildCurrentPatientCondition)
    и флагом этапного эпикриза (has_etap_epicrisis); Python дописывает только
    текстовые поля (жалобы, локальный статус, наблюдение, манипуляции и т.п.).
  - функции с пометкой LEGACY используются только старым путём
    common.print_hystory (когда documents[] отсутствует) и не развиваются.
  - этапный эпикриз применяется ТОЛЬКО в DocParser.finalize_document по
    has_etap_epicrisis; старые формулы (index + 1) % 9/% 10 удалены.
"""

import random
import datetime
from datetime import timedelta
import re
from docx import Document
from docxtpl import DocxTemplate
import common
import Constants

def _ls_norm(value):
    if value is None:
        return ""
    return str(value).strip().lower()


def _ls_text(data, keys):
    parts = []
    for key in keys:
        value = data.get(key, "")
        if value is None:
            continue
        if isinstance(value, (list, tuple)):
            value = " ".join(str(v) for v in value)
        text = str(value).strip()
        if text:
            parts.append(text)
    return "\n".join(parts).lower()


def _ls_match_any(haystack, needles):
    if not needles:
        return True
    if not haystack:
        return False
    for needle in needles:
        n = _ls_norm(needle)
        if n and n in haystack:
            return True
    return False


def _ls_match_all_groups(groups):
    # groups: list of (haystack, needles). Empty needles => ignored.
    for haystack, needles in groups:
        if needles and not _ls_match_any(haystack, needles):
            return False
    return True


def _ls_as_list(value):
    if value is None:
        return []
    if isinstance(value, list):
        return [str(v) for v in value if str(v).strip()]
    if isinstance(value, str):
        parts = re.split(r"[;,]", value)
        return [p.strip() for p in parts if p.strip()]
    return [str(value)]


def _ls_pick_day_value(day_map, index, max_index=None):
    if not isinstance(day_map, dict):
        return None

    # lastday: concluding complaints/local status for the last diary in series.
    # Must be checked before dayN so it can override a matching day key on the last day.
    is_last = max_index is not None and index == max_index
    if is_last:
        for key in ("lastday", "last_day", "last", "day_last", "последний_день", "последний"):
            if key in day_map and day_map.get(key) not in (None, ""):
                value = day_map.get(key)
                if isinstance(value, str) and not value.strip():
                    continue
                return value

    # day1 = first diary (index 0). Also accept day0 and numeric keys.
    candidates = [
        f"day{index + 1}",
        f"day_{index + 1}",
        f"day{index}",
        f"day_{index}",
        str(index + 1),
        str(index),
    ]
    for key in candidates:
        if key in day_map and day_map.get(key) not in (None, ""):
            value = day_map.get(key)
            if isinstance(value, str) and not value.strip():
                continue
            return value

    for key in ("default", "any", "любой", "по_умолчанию"):
        if key in day_map and day_map.get(key) not in (None, ""):
            value = day_map.get(key)
            if isinstance(value, str) and not value.strip():
                continue
            return value
    return None


def _ls_normalize_rule_value(value):
    """Normalize a rule day value to {complaints, local_status} or None.

    Backward compatible:
    - string => local_status only
    - object => complaints/local_status (with aliases)
    """
    if value is None:
        return None
    if isinstance(value, str):
        text = value.strip()
        if not text:
            return None
        return {"complaints": "", "local_status": text}

    if not isinstance(value, dict):
        return None

    complaints = ""
    for key in ("complaints", "complaint", "jalobi", "жалобы", "жалоба"):
        raw = value.get(key)
        if raw is None:
            continue
        text = str(raw).strip()
        if text:
            complaints = text
            break

    local_status = ""
    for key in ("local_status", "status", "local", "локальный_статус", "локальный статус"):
        raw = value.get(key)
        if raw is None:
            continue
        text = str(raw).strip()
        if text:
            local_status = text
            break

    # Allow a generic "text"/"value" as local status for convenience.
    if not local_status and not complaints:
        for key in ("text", "value", "текст", "значение"):
            raw = value.get(key)
            if raw is None:
                continue
            text = str(raw).strip()
            if text:
                local_status = text
                break

    if not complaints and not local_status:
        return None
    return {"complaints": complaints, "local_status": local_status}


def apply_local_status_rule(data, diary_kind, index, max_index=None):
    """Return dict {complaints, local_status} from DepartmentInfo.json rules or None.

    Backward compatible: missing/invalid local_status_rules => None (old logic).

    Matching logic:
    - first pass: doctor-specific rules (doctor_contains matches current doctor)
      * doctor-only rule (no clinical keywords) is ignored
      * all filled clinical keyword groups must match
    - second pass: general rules (no doctor condition)
      * all filled clinical keyword groups must match
    - complaints are NOT conditions; they can be substituted by the matched rule.
    """
    rules = data.get("LocalStatusRules")
    if not isinstance(rules, list) or not rules:
        return None

    doctor = _ls_text(data, ["DoctorName", "doctor", "Врач", "Doctor"])
    diagnosis_code = _ls_text(data, ["MKBText", "DiagnosisCode", "MkbCode", "KodDiagnoza", "DsMkb"])
    diagnosis_text = _ls_text(data, ["BaseDisease", "DiagnosisText", "MKBText", "Diagnoz", "Diagnosis", "DsText", "SoputstvuyushieZabolevaniya", "DiagnosisCode", "MkbCode", "KodDiagnoza", "DsMkb"])
    operation_text = _ls_text(data, ["OperationName", "OperationProtocol", "OperationName2", "OperationProtocol2", "OperationName3", "OperationProtocol3"])
    local_status = _ls_text(data, ["LocalStatusRound", "LocalStatusAtExamination", "CurrentLocalStatus", "LocalStatus"])
    diagnosis_any = (diagnosis_text + "\n" + diagnosis_code).strip()

    for doctor_specific_pass in (True, False):
        for rule in rules:
            if not isinstance(rule, dict):
                continue
            if rule.get("enabled") is False:
                continue

            doctor_needles = _ls_as_list(rule.get("doctor_contains") or rule.get("doctor") or rule.get("врач_содержит"))
            has_doctor_condition = bool(doctor_needles)
            doctor_matches = has_doctor_condition and _ls_match_any(doctor, doctor_needles)

            if doctor_specific_pass:
                if not doctor_matches:
                    continue
            else:
                if has_doctor_condition:
                    continue

            diag_code_needles = _ls_as_list(rule.get("diagnosis_code_contains") or rule.get("mkb_contains") or rule.get("код_диагноза_содержит"))
            diag_text_needles = _ls_as_list(rule.get("diagnosis_text_contains") or rule.get("diagnosis_contains") or rule.get("диагноз_содержит"))
            op_needles = _ls_as_list(rule.get("operation_text_contains") or rule.get("operation_contains") or rule.get("операция_содержит"))
            local_needles = _ls_as_list(rule.get("local_status_contains") or rule.get("local_status_text_contains") or rule.get("локальный_статус_содержит"))

            clinical_groups = [
                (diagnosis_code, diag_code_needles),
                # diagnosis_text_contains also matches MKB/code fields (one field is enough).
                (diagnosis_any, diag_text_needles),
                (operation_text, op_needles),
                (local_status, local_needles),
            ]
            has_clinical_conditions = any(bool(needles) for _, needles in clinical_groups)

            # Doctor-only template (no clinical keywords) must not auto-apply to all diaries.
            if doctor_specific_pass and not has_clinical_conditions:
                continue
            # Avoid accidental empty catch-all general rule.
            if (not doctor_specific_pass) and not has_clinical_conditions:
                continue

            if not _ls_match_all_groups(clinical_groups):
                continue

            if diary_kind == "postoperative":
                day_map = rule.get("postoperative") or rule.get("after_operation") or rule.get("послеоперационный")
            else:
                day_map = rule.get("conservative") or rule.get("консервативный")
            if day_map is None:
                day_map = rule.get("days") or rule.get("дни")

            value = _ls_pick_day_value(day_map, index, max_index)
            normalized = _ls_normalize_rule_value(value)
            if normalized is None:
                continue
            return normalized

    return None



NEGATION_BEFORE_KEYWORD = re.compile(r"(?:без|не)(?:\s|-)?$", re.IGNORECASE)


def replace_keywords(text, keywords, replacements):
    """Менять ключевые слова только как отдельные слова и не после 'без'/'не'."""
    for keyword, replacement in zip(keywords, replacements):
        current = text
        pattern = re.compile(
            rf"(?<!\w){re.escape(keyword)}(?!\w)",
            re.IGNORECASE,
        )

        def replace(match):
            prefix = current[: match.start()]
            if NEGATION_BEFORE_KEYWORD.search(prefix):
                return match.group(0)
            if match.group(0)[0].isupper():
                return replacement[:1].upper() + replacement[1:]
            return replacement

        text = pattern.sub(replace, text)
    return text


def is_next_page(data, counter_for_new_page):
    if counter_for_new_page[0] == 0:
        data["NextPage"] = "\f"
        counter_for_new_page[0] = 2
    else:
        data["NextPage"] = ""


def _get_manipulation_dates(data, date_begin, date_end):
    manipulation_dates = set()
    key_pattern = re.compile(r"^ManipulationDate(\d{2}\.\d{2}\.\d{4})$")
    for key in data:
        match = key_pattern.match(key)
        if not match:
            continue
        try:
            manipulation_date = datetime.datetime.strptime(
                match.group(1), "%d.%m.%Y"
            ).date()
        except ValueError:
            continue
        if date_begin <= manipulation_date <= date_end:
            manipulation_dates.add(manipulation_date)
    return manipulation_dates


# LEGACY: расписание дневников для documents[] считает C++
# (DiariesParser::BuildDiaryDates в client/Common/diariesparser.cpp).
# Эта функция - фолбэк для ParseConservativeDiaries/ParsePostOperationDiaries
# (legacy print_hystory); не расширять и держать в согласии с C++.
def _build_diary_dates(data, date_begin, date_end, daily_tail):
    begin = date_begin.date()
    end = date_end.date()
    current = end
    index = (current - begin).days
    diary_dates = set()
    while index >= 0:
        diary_dates.add(current)
        step = 1 if data["Diaries_every_day"] or index <= daily_tail else 2
        current -= timedelta(days=step)
        index -= step
    diary_dates.update(_get_manipulation_dates(data, begin, end))
    return sorted(diary_dates, reverse=True)


def parse_etap_epicrisis(data, current_diary_date):
    # Этапный эпикриз формируется на дату этапа: операции, выполненные позже
    # этой даты, не должны попадать в текст (исправление старого бага).
    etap_epicrisis = []
    current_diary_date_without_time = current_diary_date.date()

    if common.parse_all_obsledovaniya_vstacionare_to_current_day(
        data, current_diary_date_without_time
    ):
        etap_epicrisis.append(
            f"Были проведены следующие обследования:\n{data['AllExaminationsToCurrentDay']}"
        )
    if common.parse_all_manipulations_to_current_date(
        data, current_diary_date_without_time
    ):
        etap_epicrisis.append(
            f"Были выполнены следующие манипуляции:\n{data['AllManipulationsToCurrentDay']}"
        )

    operations = []
    for index in ("", 2):
        if not common.is_operation_exist(data, index):
            continue
        op_begin = common.parse_operation_begin_date(data, index)
        if op_begin is None or op_begin.date() > current_diary_date_without_time:
            continue
        op_name = data.get(f"OperationName{index}", "")
        op_begin_rus = data.get(f"OperationBegin{index}_rus", "")
        operations.append(f"{op_name} от {op_begin_rus}")

    if operations:
        etap_epicrisis.append(
            "Оперативные вмешательства:\n" + "\n".join(operations)
        )

    all_consultations_to_current_date = common.parse_all_consultations_to_current_day(
        data, current_diary_date_without_time
    )
    if all_consultations_to_current_date:
        etap_epicrisis.append(
            f"Пациент проконсультирован следующими специалистами:\n{all_consultations_to_current_date}"
        )
    etap_epicrisis.append(
        "За время нахождения пациента в стационаре, наблюдается положительная динамика."
    )

    data["EtapEpicrisis"] = "\nЭтапный эпикриз:\n"
    data["EtapEpicrisisText"] = (
        f"Пациент находится на стационарном лечение в отделении {data.get('DepartmentName', '')} с {data.get('IncomeDate_rus', '')}.\n"
        + ".\n".join(etap_epicrisis)
    )


def if_round_parse_obhod_for_diary(data, date, current_diary_index):
    current_date = date.date()
    obhod_date = common.parse_date_of_obhod_szaveduyusim_examination(data).date()

    # Лямбда-функция для обновления данных
    update_data = lambda data: (
        data.update(
            {
                "RoundExamination": "совместно с заведующим отделением",
                "Zaveduyushiy": data["HeadOfDepartment"],
                "IsRoundExamination": "лечение согласовано, замечаний нет.",
            }
        )
    )

    index = (current_date - obhod_date).days
    # дневник с обходом каждые 7 или 8 дней в зависимости от ежедневности дневников
    if (
        (index % 7 == 0 or index % 8 == 0)
        and index > 0
        and not data["Diaries_every_day"]
        and current_diary_index > 4
    ):
        update_data(data)
    elif (
        index % 7 == 0
        and index > 0
        and not data["Diaries_every_day"]
        and current_diary_index <= 4
    ):
        update_data(data)
    elif index % 7 == 0 and index > 0 and data["Diaries_every_day"]:
        update_data(data)
    else:
        data["RoundExamination"] = ""
        data["Zaveduyushiy"] = ""
        data["IsRoundExamination"] = "без изменений."

    # Этапный эпикриз в documents[]-пути решается ТОЛЬКО в DocParser.finalize_document
    # по флагу has_etap_epicrisis, который расписывает C++ (DiariesParser/
    # JSONPrinter: IncomeDate + 9 дней, далее каждые 10 дней). Старая формула
    # (index + 1) % 9/%10 удалена: она дублировала решение и конфликтовала с
    # расписанием клиента. Legacy-путь print_hystory этапный эпикриз не печатает.

def parse_jalobi_for_conservative_diaries(data):
    if "JalobiForDiaries" not in data:
        jalobi = str(data.get("Jalobi", "")).strip()
        jalobi = re.sub(r"\s+", " ", jalobi)
        data["JalobiForDiaries"] = jalobi

    return data["JalobiForDiaries"]


def apply_local_status_rule_to_diary(data, diary_kind, index, max_diary_index):
    """Apply rule-driven complaints/local status for the current diary.

    Returns True if a rule matched and was applied (fully or partially).
    """
    rule = apply_local_status_rule(data, diary_kind, index, max_diary_index)
    if not rule:
        return False

    applied = False
    complaints = (rule.get("complaints") or "").strip()
    local_status = (rule.get("local_status") or "").strip()

    if complaints:
        data["CurrentJalobi"] = complaints
        applied = True
    if local_status:
        data["CurrentLocalStatus"] = local_status
        applied = True
    return applied


def parse_current_jalobi_for_conservative_diary(data, index, max_diary_index):
    jalobi = parse_jalobi_for_conservative_diaries(data)
    normalized = jalobi.strip().lower()
    if not normalized or normalized == "не предъявляет":
        data["CurrentJalobi"] = "не предъявляет"
        return

    # Динамика жалоб сохраняется по ходу госпитализации. "не предъявляет"
    # выставляется глобально в DocParser.render_documents() только для последнего
    # дневника перед выписным эпикризом, чтобы не ставить его в конце каждого
    # промежуточного диапазона.
    stages = [jalobi, "жалобы сохраняются, в меньшей степени"]
    if max_diary_index > 0:
        stage = min(
            len(stages) - 1,
            index * len(stages) // (max_diary_index + 1),
        )
    else:
        stage = 0

    data["CurrentJalobi"] = stages[stage]


def parse_current_jalobi_for_postoperative_diaries(data, index, max_diary_index):
    # Динамика послеоперационных жалоб сохраняется по ходу госпитализации.
    # "не предъявляет" выставляется глобально в DocParser.render_documents()
    # только для последнего дневника перед выписным эпикризом.
    stages = [
        "на умеренную боль в области оперативного вмешательства",
        "на незначительную боль в области оперативного вмешательства",
    ]
    if max_diary_index > 0:
        stage = min(
            len(stages) - 1,
            index * len(stages) // (max_diary_index + 1),
        )
    else:
        stage = 0

    data["CurrentJalobi"] = stages[stage]


def is_need_to_change_patient_condition(data):
    if "NeedToChangePatientCondition" not in data:
        patient_condition_income = data["PatientCondition"]
        if (
            "тяжелое" in patient_condition_income
            or "средней" in patient_condition_income
        ):
            data["NeedToChangePatientCondition"] = True
        else:
            data["NeedToChangePatientCondition"] = False
    return data["NeedToChangePatientCondition"]


def parse_current_patient_condition(data, index, max_diary_index):
    # CurrentPatientCondition уже посчитан C++ для каждого дневника.
    if data.get("RandomizedInClient") and "CurrentPatientCondition" in data:
        return
    if is_need_to_change_patient_condition(data):
        stages = Constants.get_condition_degries(data)
        stage = Constants.get_condition_stage(data, index, max_diary_index)
        data["CurrentPatientCondition"] = stages[stage]
    else:
        data["CurrentPatientCondition"] = data["PatientCondition"]


def parse_current_nevrologic_status(data):
    # возможно расширение логики работы для этого здесь эта функция
    nevrologic_status = data["NevrologicStatus"]
    meningial_status = data["MeningialStatus"]

    data["CurrentNevrologicStatus"] = nevrologic_status
    data["CurrentMeningialStatus"] = meningial_status


# LEGACY-фолбэк: дата/время дневника в актуальном пути приходят из C++
# (BuildDiaryDateTime); при RandomizedInClient функция выходит досрочно.
def parse_current_date_for_conservative_diary(data, date):
    # Дата и минуты дневника уже сгенерированы клиентом.
    if data.get("RandomizedInClient") and "CurrentDiaryDate_rus" in data:
        return

    valid_minutes = list(range(15, 46, 5))
    random_minutes = random.choice(valid_minutes)
    operation1_date = common.parse_operation_begin_date(data, "")

    if operation1_date and date.date() == operation1_date.date():
        new_date = operation1_date - timedelta(minutes=30)
        data["IsOperationDate"] = (
            "Пациент взят на оперативное вмешательство, согласия получены"
        )
    else:
        new_date = date.replace(hour=8, minute=random_minutes)
        data["IsOperationDate"] = ""

    data["CurrentDiaryDate_rus"] = new_date.strftime("%d.%m.%Y %H:%M")


# LEGACY-фолбэк: дата/время дневника в актуальном пути приходят из C++
# (BuildDiaryDateTime); при RandomizedInClient функция выходит досрочно.
def parse_current_date_for_postoperation_diary(data, date, index):
    # Дата и минуты дневника уже сгенерированы клиентом.
    if data.get("RandomizedInClient") and "CurrentDiaryDate_rus" in data:
        return

    valid_minutes = list(range(15, 46, 5))
    random_minutes = random.choice(valid_minutes)
    new_date = date.replace(hour=8, minute=random_minutes)
    date_without_time = date.date()
    operation1_end_date = common.parse_operation_end_date(data, "")
    operation2_end_date = common.parse_operation_end_date(data, 2)
    operation1_begin_date = common.parse_operation_begin_date(data, "")
    operation2_begin_date = common.parse_operation_begin_date(data, 2)

    # если есть только первая операция
    if operation1_begin_date and not operation2_begin_date:
        # первая ситуация индекс больше нуля убираем строку isoperationdate
        if index > 0:
            data["IsOperationDate"] = ""
        # вторая  ситуация послеоперационный дневник если индекс = 0 и дата первой операции равна дате дневника то это после операционный дневник
        elif date_without_time == operation1_end_date.date() and index == 0:
            new_date = operation1_end_date + timedelta(hours=2)
    # если есть первая и вторая операции
    elif operation1_end_date and operation2_end_date:
        # первая ситуация когда индекс = 0 и дата равна дате первой операции, приплюсовываем к дате первой операции 2 часа
        if index == 0 and date_without_time == operation1_end_date.date():
            new_date = operation1_end_date + timedelta(hours=2)
        # вторая ситуация когда индекс = 0 и дата равна дате второй операции, приплюсовываем к дате второй операции 2 часа
        elif index == 0 and date_without_time == operation2_end_date.date():
            new_date = operation2_end_date + timedelta(hours=2)
        # третья ситуация когда текущая дата равна дате первой операции и индекс больше нуля, предоперационный дневник первой операции
        elif index > 0 and date_without_time == operation1_begin_date.date():
            new_date = operation1_begin_date - timedelta(minutes=30)
            data["IsOperationDate"] = (
                "Пациент взят на оперативное вмешательство, согласия получены"
            )
        # четвертая ситуация когда текущая дата равна дате второй операции и индекс больше нуля, предоперационный дневник второй операции
        elif index > 0 and date_without_time == operation2_begin_date.date():
            new_date = operation2_begin_date - timedelta(minutes=30)
            data["IsOperationDate"] = (
                "Пациент взят на оперативное вмешательство, согласия получены"
            )
        # пятая ситуация - любой другой дневник
        else:
            data["IsOperationDate"] = ""
    else:
        data["IsOperationDate"] = ""

    data["CurrentDiaryDate_rus"] = new_date.strftime("%d.%m.%Y %H:%M")


def parse_local_status_for_conservative_diaries(data):
    if "LocalStatusForDiaries" not in data:
        # Убираем слова
        local_status_new = data["LocalStatusRound"]
        pattern = (
            r"\w*("
            + "|".join(Constants.WORDS_TO_REMOVE_IN_LOCAL_STATUS_FOR_DIARIES)
            + r")\w*\b"
        )
        # Удаляем однокоренные слова из строки
        cleaned_status = re.sub(pattern, "", local_status_new)

        # Удаляем лишние пробелы
        cleaned_status = re.sub(r"\s+", " ", cleaned_status).strip()
        data["LocalStatusForDiaries"] = cleaned_status
    return data["LocalStatusForDiaries"]


def parse_current_local_status_for_conservative_diary(data, index):
    if data["AsisstanForm"] == "плановая":
        data["CurrentLocalStatus"] = data["LocalStatusRound"]
        return

    max_index = Constants.get_max_index_for_words_to_insert(data)
    local_status = parse_local_status_for_conservative_diaries(data)

    # Определяем слова для подстановки в зависимости от индекса дневник (чем больше индекс тем он ближе к концу)
    if index > max_index and index <= 6:
        word_to_insert_female = "незначительная"
        word_to_insert_midle = "незначительно"
        word_to_insert_male = "незначительный"
    elif index > 6:
        word_to_insert_female = "не определяется"
        word_to_insert_midle = "без"
        word_to_insert_male = "не определяется"
    else:
        word_to_insert_midle = Constants.WORDS_TO_INSERT_IN_LOCAL_SHORT_ADJECTIVE[index]
        word_to_insert_male = Constants.WORDS_TO_INSERT_IN_LOCAL_STATUS_MALE[index]
        word_to_insert_female = Constants.WORDS_TO_INSERT_IN_LOCAL_STATUS_FEMALE[index]

    if index <= 6:
        # добавим немного рандома в дневники.
        word_to_insert_male_options = [
            [
                word_to_insert_male + " " + keyword
                for keyword in Constants.KEYWORDS_IN_LOCAL_STATUS_MALE
            ],
            [keyword for keyword in Constants.KEYWORDS_IN_LOCAL_STATUS_MALE],
            [
                keyword + " " + word_to_insert_male
                for keyword in Constants.KEYWORDS_IN_LOCAL_STATUS_MALE
            ],
        ]
        word_to_insert_male = random.choice(word_to_insert_male_options)

        word_to_insert_female_options = [
            [
                keyword + " " + word_to_insert_female
                for keyword in Constants.KEYWORDS_IN_LOCAL_STATUS_FEMALE
            ],
            [
                word_to_insert_female + " " + keyword
                for keyword in Constants.KEYWORDS_IN_LOCAL_STATUS_FEMALE
            ],
            [keyword for keyword in Constants.KEYWORDS_IN_LOCAL_STATUS_FEMALE],
        ]
        word_to_insert_female = random.choice(word_to_insert_female_options)

        word_to_insert_midle_options = [
            [
                word_to_insert_midle + " " + keyword
                for keyword in Constants.KEYWORDS_IN_LOCAL_STATUS_MIDLE
            ],
            [keyword for keyword in Constants.KEYWORDS_IN_LOCAL_STATUS_MIDLE],
        ]
        word_to_insert_midle = random.choice(word_to_insert_midle_options)

    else:
        word_to_insert_male = [
            keyword + " " + word_to_insert_male
            for keyword in Constants.KEYWORDS_IN_LOCAL_STATUS_MALE
        ]
        word_to_insert_female = [
            keyword + " " + word_to_insert_female
            for keyword in Constants.KEYWORDS_IN_LOCAL_STATUS_FEMALE
        ]
        word_to_insert_midle = [
            word_to_insert_midle + keyword
            for keyword in Constants.KEYWORDS_IN_LOCAL_STATUS_MIDLE
        ]

    local_status = replace_keywords(
        local_status,
        Constants.KEYWORDS_IN_LOCAL_STATUS_MALE,
        word_to_insert_male,
    )
    local_status = replace_keywords(
        local_status,
        Constants.KEYWORDS_IN_LOCAL_STATUS_FEMALE,
        word_to_insert_female,
    )
    local_status = replace_keywords(
        local_status,
        Constants.KEYWORDS_IN_LOCAL_STATUS_MIDLE,
        word_to_insert_midle,
    )

    data["CurrentLocalStatus"] = local_status


def parse_wound_type(data, current_diary_date, index):
    # Проверяем дату операции на наличие разрезов кожи
    skin_cut_date = is_cut_in_operation_protocol(data)
    # Проверяем дату имплантации спиц
    wires_date = is_wires_implanted(data)
    wound_type = ""  # Инициализируем переменную для типа раны

    # Если есть разрез кожи или имплантированные спицы и индекс равен 0
    # if (skin_cut_date or wires_date) and index == 0:
    #     wound_type = "послеоперационная повязка незначительно пропитана геморрагическим отделяемым, нейрососудистых нарушений нет." + add_immobilization(data['LocalStatusAtExamination'])

    # Если есть и разрез кожи, и спицы
    if skin_cut_date and wires_date:
        if skin_cut_date == wires_date and skin_cut_date < current_diary_date:
            wound_type = "послеоперационная рана, кожа в местах прохождения чрескостных элементов без признаков воспаления, швы состоятельны,"
        elif skin_cut_date < wires_date and skin_cut_date < current_diary_date:
            wound_type = (
                "послеоперационная рана без признаков воспаления, швы состоятельны,"
            )
        elif (
            skin_cut_date > wires_date
            and wires_date < current_diary_date
            and skin_cut_date > current_diary_date
        ):
            wound_type = "кожа в местах прохождения чрескостных элементов без признаков воспаления,"
        elif skin_cut_date > wires_date and skin_cut_date < current_diary_date:
            wound_type = "послеоперационная рана, кожа в местах прохождения чрескостных элементов без признаков воспаления, швы состоятельны,"

    # Если есть только разрез кожи и он произошел до текущей даты
    elif skin_cut_date and skin_cut_date < current_diary_date:
        wound_type = (
            "послеоперационная рана без признаков воспаления, швы состоятельны,"
        )

    # Если есть только спицы и они были установлены до текущей даты
    elif wires_date and wires_date < current_diary_date:
        wound_type = (
            "кожа в местах выхода чрескостных элементов без признаков воспаления,"
        )

    # Возвращаем тип раны или False, если он не определен
    return wound_type if wound_type else False


def add_immobilization(data):
    words_to_find = [
        "иммобилизация", "гипсовая", "скелетное вытяжение", "Гипсовая", "Иммобилизация", "Скелетное вытяжение"
    ]
    local_status_round = data["LocalStatusRound"]
    for word in words_to_find:
        if word in local_status_round:
            return " Иммобилизация в порядке, восстановлена."
    return ""


def create_status(data, index, wound_type):
    local_status_after_operation = (
        f"Послеоперационная повязка {Constants.WORDS_TO_INSERT_IN_LOCAL_SHORT_ADJECTIVE[index]} "
        f"пропитана {Constants.BLOUD_DEGRIES_MALE[index]} отделяемым, по снятию повязки {wound_type} "
        f"отделяемое из раны {Constants.WORDS_TO_INSERT_IN_LOCAL_STATUS_MIDLE[index]} "
        f"{Constants.BLOUD_DEGRIES_MIDLE[index]}, отек {Constants.WORDS_TO_INSERT_IN_LOCAL_STATUS_MALE[index]} "
        f"уменьшается, перевязка с растворами антисептиков, ас. повязки. "
        "Нейрососудистые нарушения отсутствуют."
    )
    return local_status_after_operation + add_immobilization(data)


def parse_current_local_status_for_postoperation_diary(data, current_diary_date, index):
    max_index = Constants.get_max_index_for_words_to_insert(data)
    # # для хирургов плановых
    # max_index = 1
    wound_type = parse_wound_type(data, current_diary_date, index)

    if index == 0:
        operation1_date = common.parse_operation_begin_date(data, "")
        operation2_date = common.parse_operation_begin_date(data, 2)
        local_status = (
            "послеоперационная повязка сухая, фиксирована, нейрососудистых нарушений нет."
            + add_immobilization(data)
        )
        if operation1_date and (current_diary_date.date() == operation1_date.date()):
            data["CurrentLocalStatus"] = local_status
            return
        elif operation2_date and (current_diary_date.date() == operation2_date.date()):
            data["CurrentLocalStatus"] = local_status
            return
    if not wound_type:
        parse_current_local_status_for_conservative_diary(data, index)
        return

    if index <= max_index:
        data["CurrentLocalStatus"] = create_status(data, index, wound_type)
    else:
        data["CurrentLocalStatus"] = (
            f"Послеоперационная повязка чистая, сухая, по снятию {wound_type} заживает, "
            "перевязка с растворами антисептиков, асептические повязки. "
            "Нейрососудистые нарушения отсутствуют."
        ) + add_immobilization(data)


def is_cut_in_operation_protocol(data):
    if "SkinCutDate" not in data:
        operation_begin1 = common.parse_operation_begin_date(data, "")
        operation_begin2 = common.parse_operation_begin_date(data, 2)

        operation_protocol_keywords = ["разрез", "доступ", "рана", "швы", "ушита"]
        operation_implants_keywords = [
            "пластина", "тэн", "ten", "титановый эластичный стержень", "биос", "стержень"
        ]

        if operation_begin1:
            if any(
                keyword in data["OperationProtocol"].lower()
                for keyword in operation_protocol_keywords
            ) or any(
                keyword in data["ImplantsAfterOperation1"].lower()
                for keyword in operation_implants_keywords
            ):
                data["SkinCutDate"] = operation_begin1
        if operation_begin2:
            if any(
                keyword in data["OperationProtocol2"].lower()
                for keyword in operation_protocol_keywords
            ) or any(
                keyword in data["ImplantsAfterOperation2"].lower()
                for keyword in operation_implants_keywords
            ):
                data["SkinCutDate"] = operation_begin2

        if "SkinCutDate" not in data:
            data["SkinCutDate"] = False
            return False
        else:
            return data["SkinCutDate"]
    else:
        return data["SkinCutDate"]


def is_wires_implanted(data):
    if "WiresDate" not in data:
        operation_begin1 = common.parse_operation_begin_date(data, "")
        operation_begin2 = common.parse_operation_begin_date(data, 2)
        operation_implants_keywords = ["спица", "киршнер"]

        if operation_begin1:
            if any(
                keyword in data["ImplantsAfterOperation1"].lower()
                for keyword in operation_implants_keywords
            ):
                data["WiresDate"] = operation_begin1
        if operation_begin2:
            if any(
                keyword in data["ImplantsAfterOperation2"].lower()
                for keyword in operation_implants_keywords
            ):
                data["WiresDate"] = operation_begin2

        if "WiresDate" not in data:
            data["WiresDate"] = False
            return False
        else:
            return data["WiresDate"]
    else:
        return data["WiresDate"]


def parse_observation_plane(data, date):
    date_without_time = date.date().strftime("%d.%m.%Y")
    if f"ObservationToCurrentDay{date_without_time}" in data:
        data["CurrentObservationPlane"] = data[
            f"ObservationToCurrentDay{date_without_time}"
        ]
    else:
        data["CurrentObservationPlane"] = "без изменений"


def parse_manipulation_to_current_day(data, date, index):
    previous_date_without_time = date.date() - timedelta(days=1)
    result = ""

    if common.is_operation_exist(data, "") and index == 0:
        if date.date() == common.parse_operation_end_date(data, "").date():
            data["CurrentMedicalInveroments"] = "не проводились"
            return
    if common.is_operation_exist(data, 2) and index == 0:
        if date.date() == common.parse_operation_end_date(data, 2).date():
            data["CurrentMedicalInveroments"] = "не проводились"
            return

    current_day = date.date().strftime("%d.%m.%Y")
    manipulation_day = (
        previous_date_without_time.strftime("%d.%m.%Y")
        if index == 999
        else current_day
    )

    if index >= 3 and data["Diaries_every_day"] == False:
        previous_diary_date = (previous_date_without_time - timedelta(days=1)).strftime(
            "%d.%m.%Y"
        )
        if f"Analises{previous_diary_date}" in data:
            result += data[f"AnalisesResult{previous_diary_date}"] + "\n"
        if f"Consultations{previous_diary_date}" in data:
            result += data[f"ConsultationsResult{previous_diary_date}"] + "\n"
        if index == 999:
            previous_diary_date = (
                previous_date_without_time - timedelta(days=2)
            ).strftime("%d.%m.%Y")
            if f"Analises{previous_diary_date}" in data:
                result += data[f"AnalisesResult{previous_diary_date}"] + "\n"
            if f"Consultations{previous_diary_date}" in data:
                result += data[f"ConsultationsResult{previous_diary_date}"] + "\n"
    if index == 999 and data["Diaries_every_day"] == True:
        previous_diary_date = (previous_date_without_time - timedelta(days=1)).strftime(
            "%d.%m.%Y"
        )
        if f"Analises{previous_diary_date}" in data:
            result += data[f"AnalisesResult{previous_diary_date}"] + "\n"
        if f"Consultations{previous_diary_date}" in data:
            result += data[f"ConsultationsResult{previous_diary_date}"] + "\n"

    previous_date_without_time = previous_date_without_time.strftime("%d.%m.%Y")
    if f"Analises{previous_date_without_time}" in data:
        result += data[f"AnalisesResult{previous_date_without_time}"] + "\n"
    if f"Manipulation{manipulation_day}" in data:
        result += data[f"ManipulationText{manipulation_day}"] + "\n"
    if f"Consultations{previous_date_without_time}" in data:
        result += data[f"ConsultationsResult{previous_date_without_time}"] + "\n"

    if result:
        data["CurrentMedicalInveroments"] = result.rstrip()
    else:
        data["CurrentMedicalInveroments"] = "не проводились"


def parse_vipisnoy_text(data, current_diary_date):
    outcome_date = None
    try:
        outcome_date = common.parse_outcome_date(data)
    except Exception:
        outcome_date = None

    if outcome_date and current_diary_date.date() == outcome_date.date():
        if data.get("OtkazOtGospitalizacii"):
            data["IsLastDay"] = (
                "Пациент выписывается на амбулаторное лечение в поликлинику по м\ж в связи с отказом от дальнейшего стационарного лечения. Рекомендации даны."
            )
        else:
            data["IsLastDay"] = (
                "Учитывая данные осмотра, динамики, клинической картины, анамнеза, инструментальных исследований показаний для дальнейшего стационарного лечения нет. Пациент выписывается на амбулаторное лечение в поликлинику по м\ж. Рекомендации даны."
            )

        list_netrudosposobnosti_text = str(data.get("ListNetrudosposobnosti", "") or "")

        if (
            "ЛН" in list_netrudosposobnosti_text
            or "№" in list_netrudosposobnosti_text
            or "выдан" in list_netrudosposobnosti_text
        ):
            data["IsLastDay"] = data["IsLastDay"] + "\nЛН: " + list_netrudosposobnosti_text

        data["IsRoundExamination"] = ""
        data["IsOperationDate"] = ""

        data["CurrentDiaryDate_rus"] = (
            outcome_date - timedelta(minutes=30)
        ).strftime("%d.%m.%Y %H:%M")
        # т.к. идет парсинг последнего дневника берем большой индекс, например 999, и меняем дату для парсинга обследований, чтобы все подтянулось
        index = 999
        last_diary_day = current_diary_date + timedelta(days=1)

        parse_manipulation_to_current_day(data, last_diary_day, index)
    else:
        data["IsLastDay"] = ""


def is_last_diary(data, is_last, new_diary, previous_diary_path, current_diary_date):
    # is_last[0] means "first rendered diary in this chain" (no previous subdoc yet).
    if is_last[0] == True:
        is_last[0] = False
        data["NextPage"] = str("\f{{p NextDiary}}")
        data["NextDiary"] = ""
    else:
        sd = new_diary.new_subdoc(previous_diary_path)
        data["NextDiary"] = sd
    # Выписной блок/время/ЛН привязываем к фактической дате выписки.
    parse_vipisnoy_text(data, current_diary_date)


def common_functions_for_parsing_diaries(
    data, index, current_diaty_date, max_diary_index
):
    common.parse_random_vital(data)
    parse_current_patient_condition(data, index, max_diary_index)
    parse_current_nevrologic_status(data)
    common.parse_current_naznacheniya(data, current_diaty_date)
    parse_observation_plane(data, current_diaty_date)
    parse_manipulation_to_current_day(data, current_diaty_date, index)
    if_round_parse_obhod_for_diary(data, current_diaty_date, index)


def _coerce_diary_index(value, default=0):
    # В документах из C++ поля должны быть int, но защищаемся от None/пустых
    # значений, чтобы парсинг не падал на арифметике индексов.
    try:
        if value is None or value == "":
            return default
        return int(value)
    except (TypeError, ValueError):
        return default


def parse_conservative_diary(data, current_diaty_date, index, max_diary_index):
    index = _coerce_diary_index(index)
    max_diary_index = _coerce_diary_index(max_diary_index)
    common_functions_for_parsing_diaries(
        data, index, current_diaty_date, max_diary_index
    )
    rule = apply_local_status_rule(data, "conservative", index, max_diary_index)
    if rule and (rule.get("complaints") or "").strip():
        data["CurrentJalobi"] = (rule.get("complaints") or "").strip()
    else:
        parse_current_jalobi_for_conservative_diary(data, index, max_diary_index)

    if rule and (rule.get("local_status") or "").strip():
        data["CurrentLocalStatus"] = (rule.get("local_status") or "").strip()
    else:
        parse_current_local_status_for_conservative_diary(data, index)

    parse_current_date_for_conservative_diary(data, current_diaty_date)
    # Выписной блок/время/ЛН привязываем к фактической дате выписки (работает и в documents[] пути).
    parse_vipisnoy_text(data, current_diaty_date)


def parse_postoperation_diary(data, current_diaty_date, index, max_diary_index):
    index = _coerce_diary_index(index)
    max_diary_index = _coerce_diary_index(max_diary_index)
    common_functions_for_parsing_diaries(
        data, index, current_diaty_date, max_diary_index
    )
    rule = apply_local_status_rule(data, "postoperative", index, max_diary_index)
    if rule and (rule.get("complaints") or "").strip():
        data["CurrentJalobi"] = (rule.get("complaints") or "").strip()
    else:
        parse_current_jalobi_for_postoperative_diaries(data, index, max_diary_index)

    if rule and (rule.get("local_status") or "").strip():
        data["CurrentLocalStatus"] = (rule.get("local_status") or "").strip()
    else:
        parse_current_local_status_for_postoperation_diary(data, current_diaty_date, index)

    parse_current_date_for_postoperation_diary(data, current_diaty_date, index)
    # Выписной блок/время/ЛН привязываем к фактической дате выписки (работает и в documents[] пути).
    parse_vipisnoy_text(data, current_diaty_date)


# LEGACY-путь (print_hystory без documents[]): не развивать. Актуальный путь -
# DocParser.render_documents + C++ DiariesParser/JSONPrinter.
# не стал объединять функции т.к. немного разная логика работы для консервативных и послеоперативных дневников.
def ParseConservativeDiaries(
    data, date_begin, date_end, doc_to_delete, output_file_path
):
    max_index = (date_end.date() - date_begin.date()).days
    diary_dates = _build_diary_dates(data, date_begin, date_end, daily_tail=2)
    is_last = [True]
    patient_fio = data["PatientFIO"].replace(" ", "")
    current_doc_to_delete = []
    previous_diary_path = ""
    counter_for_new_page = [2]
    for diary_date in diary_dates:
        current_diary_date = date_end.replace(
            year=diary_date.year, month=diary_date.month, day=diary_date.day
        )
        index = (diary_date - date_begin.date()).days
        is_next_page(data, counter_for_new_page)
        new_diary = DocxTemplate(Constants.PATH_TO_CONSERVATIVE_DIARY_TEMPLATE)
        parse_conservative_diary(data, current_diary_date, index, max_index)
        is_last_diary(data, is_last, new_diary, previous_diary_path, current_diary_date)
        new_diary.render(data, autoescape=True)
        previous_diary_path = f"Output/Diary{patient_fio}{index}.docx"
        if index > 0:
            new_diary.save(previous_diary_path)
            current_doc_to_delete.append(previous_diary_path)
        else:
            new_diary.save(output_file_path)
            current_doc_to_delete.append(output_file_path)
        counter_for_new_page[0] -= 1

    if current_doc_to_delete:
        doc_to_delete.extend(current_doc_to_delete)
        return DocxTemplate(output_file_path)
    else:
        return False


# LEGACY-путь (print_hystory без documents[]): не развивать.
def ParsePostOperationDiaries(
    data, date_begin, date_end, doc_to_delete, output_file_path
):
    max_index = (date_end.date() - date_begin.date()).days
    diary_dates = _build_diary_dates(data, date_begin, date_end, daily_tail=4)
    is_last = [True]
    patient_fio = data["PatientFIO"].replace(" ", "")
    current_doc_to_delete = []
    previous_diary_path = ""
    counter_for_new_page = [2]
    for diary_date in diary_dates:
        current_diary_date = date_end.replace(
            year=diary_date.year, month=diary_date.month, day=diary_date.day
        )
        index = (diary_date - date_begin.date()).days
        is_next_page(data, counter_for_new_page)
        new_diary = DocxTemplate(Constants.PATH_TO_POSTOPERATION_DIARY_TEMPLATE)
        parse_postoperation_diary(data, current_diary_date, index, max_index)
        is_last_diary(data, is_last, new_diary, previous_diary_path, current_diary_date)
        new_diary.render(data, autoescape=True)
        previous_diary_path = f"Output/Diary{patient_fio}{index}.docx"
        if index > 0:
            new_diary.save(previous_diary_path)
            current_doc_to_delete.append(previous_diary_path)
        else:
            new_diary.save(output_file_path)
            current_doc_to_delete.append(output_file_path)
        counter_for_new_page[0] -= 1

    if current_doc_to_delete:
        doc_to_delete.extend(current_doc_to_delete)
        return DocxTemplate(output_file_path)
    else:
        return False


# LEGACY-заглушка для словаря print_hystory (Diaries -> ParseDiaries.ParseDiaries).
# В documents[]-пути не используется (там ParseConservativeDiaries/ParsePostOperationDiaries
# тоже не вызываются: дневники рендерит render_documents).
def ParseDiaries(data):
    return False
