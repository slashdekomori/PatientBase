import Constants
from docx import Document
from docxtpl import DocxTemplate


def ParseAppointmentList(data, template=None):
    # Старый конвейер создаёт шаблон сам; новый получает его от render_documents().
    ShablonAppointmentsList = (
        template
        if template is not None
        else DocxTemplate(Constants.PATH_TO_APPOINTMENTS_LIST)
    )

    return ShablonAppointmentsList
