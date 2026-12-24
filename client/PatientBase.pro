QT       += core gui sql

greaterThan(QT_MAJOR_VERSION, 4): QT += widgets

CONFIG += c++17

# Windows: embed the icon into PatientBase.exe
win32: RC_ICONS = icon.ico

# You can make your code fail to compile if it uses deprecated APIs.
# In order to do so, uncomment the following line.
#DEFINES += QT_DISABLE_DEPRECATED_BEFORE=0x060000    # disables all the APIs deprecated before Qt 6.0.0

SOURCES += \
    Common/casedocumentrepository.cpp \
    Common/common.cpp \
    Common/departmentinfostorage.cpp \
    Common/departmentinforepository.cpp \
    Common/diariesparser.cpp \
    Common/documentsync.cpp \
    GUI/addanaliseswindow.cpp \
    GUI/capturecountdown.cpp \
    GUI/database.cpp \
    GUI/localhistoryimportdialog.cpp \
    GUI/ocrresultdialog.cpp \
    GUI/printwindow.cpp \
    GUI/screenselector.cpp \
    GUI/searchwindow.cpp \
    GUI/settingswindow.cpp \
    JSON/json.cpp \
    JSON/json_builder.cpp \
    JSON/json_printer.cpp \
    OCR/imageprocessor.cpp \
    OCR/ocrprocessor.cpp \
    OCR/ocrworker.cpp \
    OCR/screencapture.cpp \
    SQLTable/sqltable.cpp \
    main.cpp

HEADERS += \
    Common/casedocumentrepository.h \
    Common/common.h \
    Common/departmentinfostorage.h \
    Common/departmentinforepository.h \
    Common/diariesparser.h \
    Common/documentsync.h \
    GUI/addanaliseswindow.h \
    GUI/capturecountdown.h \
    GUI/database.h \
    GUI/localhistoryimportdialog.h \
    GUI/ocrresultdialog.h \
    GUI/printwindow.h \
    GUI/screenselector.h \
    GUI/searchwindow.h \
    GUI/settingswindow.h \
    JSON/json.h \
    JSON/json_builder.h \
    JSON/json_printer.h \
    OCR/imageprocessor.h \
    OCR/ocrprocessor.h \
    OCR/ocrworker.h \
    OCR/screencapture.h \
    SQLTable/sqltable.h

FORMS += \
    GUI/addanaliseswindow.ui \
    GUI/database.ui \
    GUI/localhistoryimportdialog.ui \
    GUI/ocrresultdialog.ui \
    GUI/printwindow.ui \
    GUI/searchwindow.ui \
    GUI/settingswindow.ui

# Tesseract OCR 5 + Leptonica (см. ocr.pri; пути задаются TESSERACT_PREFIX /
# pkg-config, абсолютных путей нет).
include(ocr.pri)

RESOURCES += \
    resources.qrc


# Default rules for deployment.
qnx: target.path = /tmp/$${TARGET}/bin
else: unix:!android: target.path = /opt/$${TARGET}/bin
!isEmpty(target.path): INSTALLS += target

DISTFILES += \
    Sources_files/DepartmentInfo.json \
    Sources_files/DiagnosesMKB.txt \
    Sources_files/DiagnosesMKB_travma.txt \
    Sources_files/OperationsMKB.txt \
    Sources_files/app.qss \
    Sources_files/fonts/NotoSans-Bold.ttf \
    Sources_files/fonts/NotoSans-Regular.ttf
