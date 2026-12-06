import common
from datetime import timedelta
import datetime
import Constants

from docxtpl import DocxTemplate


def ParseObhodSZaveduyushim(data, template=None):
    # render_documents() передаёт уже созданный шаблон для new_subdoc().
    ShablonObhoda = (
        template
        if template is not None
        else DocxTemplate(Constants.PATH_TO_ROUND_EXAMINATION_TEMPLATE)
    )

    common.parse_random_vital(data)
    common.parse_obsledovaniya_do_postupleniya(data)
    common.parse_date_of_obhod_szaveduyusim_examination(data)

    round_examination_with_time = common.parse_date_of_obhod_szaveduyusim_examination(
        data
    )
    round_examination = round_examination_with_time.date()

    common.parse_manipulation_to_current_date(
        data, round_examination_with_time, ShablonObhoda
    )

    common.parse_analises_to_current_date(data, round_examination)
    days = common.days_to_outcome(data)
    is_early_refusal = data.get("OtkazOtGospitalizacii") and 0 <= days <= 1
    if is_early_refusal:
        # При раннем отказе (день поступления / следующий день) используем ту же
        # границу round_examination + 1 день, чтобы включить записи даты
        # поступления/обхода. Назначения/рекомендации при отказе остаются "нет".
        common.parse_all_obsledovaniya_vstacionare_to_current_day(
            data, round_examination + timedelta(days=1)
        )
        common.parse_all_medical_inveroments_to_current_day(
            data, round_examination + timedelta(days=1)
        )
        common.parse_all_consultations_to_current_day(
            data, round_examination + timedelta(days=1)
        )
        data["RecomendationsExaminationSec"] = "нет"
        data["RecomendationsTreatmentSec"] = (
            "Стационарное лечение прекращено по инициативе пациента. "
            "Отказ от дальнейшего стационарного лечения оформлен в письменном виде, "
            "последствия отказа разъяснены."
        )
        data["CurrentNaznacheniya"] = "нет"
    else:
        common.parse_all_obsledovaniya_vstacionare_to_current_day(
            data, round_examination
        )
        common.parse_all_medical_inveroments_to_current_day(data, round_examination)
        common.parse_all_consultations_to_current_day(data, round_examination)
        common.parse_current_naznacheniya(data, round_examination_with_time)

    # 	return True
    return ShablonObhoda


# parse_random_vital(data)
# parse_current_naznacheniya(data, current_diary_day)
