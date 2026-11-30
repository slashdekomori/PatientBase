import Constants
from docx import Document
from docxtpl import DocxTemplate


def ParseForm045(data, template=None):
    if template is not None:
        # render_documents() уже выбрал шаблон по AIGHumanOrAnimal.
        return template
    if data["AIGHumanOrAnimal"] == "лошадиный":
        return DocxTemplate(Constants.PATH_TO_FORM045_HORSE)
    elif data["AIGHumanOrAnimal"] == "человеческий":
        return DocxTemplate(Constants.PATH_TO_FORM045_HUMAN)
    else:
        return False
