# Автономная проверка OCR-конвейера PatientBase (этапы 2-5 ТЗ).
#
# Запуск:
#   qmake ../../..?? (см. README в каталоге)
#   ocr_test                                  -- все автотесты движка
#   ocr_test --tessdata <каталог>             -- модели из указанного каталога
#   ocr_test --image <файл>                   -- распознать файл
#   ocr_test --select                         -- интерактивно: выделить область
#                                               экрана и распознать (ручная
#                                               проверка Windows/X11)
#   ocr_test --selftest-selector              -- автотест окна выделения
#   ocr_test --selftest-worker                -- автотест рабочего потока
QT += core gui widgets testlib sql
CONFIG += c++17 console
CONFIG -= app_bundle
TEMPLATE = app
TARGET = ocr_test

INCLUDEPATH += ../../client

include(../../client/ocr.pri)

# Ссылки на исходники OCR-модуля клиента (без дублирования кода).
SOURCES += \
    main.cpp \
    ../../client/GUI/capturecountdown.cpp \
    ../../client/GUI/ocrresultdialog.cpp \
    ../../client/OCR/imageprocessor.cpp \
    ../../client/OCR/ocrprocessor.cpp \
    ../../client/OCR/ocrworker.cpp \
    ../../client/OCR/screencapture.cpp \
    ../../client/GUI/screenselector.cpp

HEADERS += \
    ../../client/GUI/capturecountdown.h \
    ../../client/GUI/ocrresultdialog.h \
    ../../client/OCR/imageprocessor.h \
    ../../client/OCR/ocrprocessor.h \
    ../../client/OCR/ocrworker.h \
    ../../client/OCR/screencapture.h \
    ../../client/GUI/screenselector.h

FORMS += \
    ../../client/GUI/ocrresultdialog.ui
