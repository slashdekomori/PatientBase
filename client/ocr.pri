# Подключение Tesseract OCR 5 + Leptonica к проектам PatientBase.
# Включается из client/PatientBase.pro и tests/ocr_test/ocr_test.pro.
#
# Linux / RED OS: системные пакеты tesseract-devel + leptonica-devel,
# подключение через pkg-config (CONFIG += link_pkgconfig).
#
# Windows: сборка Tesseract/Leptonica из MSYS2 CLANG64 (совместима по ABI с
# китом Qt win64_llvm_mingw: clang + libc++). Каталог передаётся переменной
# TESSERACT_PREFIX - аргументом qmake (qmake TESSERACT_PREFIX=C:/msys64/clang64)
# или через переменную окружения. Жёстких абсолютных путей здесь нет;
# vcpkg-сборки подключаются так же (TESSERACT_PREFIX=<vcpkg_installed>/<triplet>).
#
# Языковые модели (tessdata) ищутся в рантайме (см. OCR/ocrprocessor.cpp):
# settings.ini [ocr] tessdata -> tessdata рядом с exe -> $TESSDATA_PREFIX ->
# системные каталоги Linux / %TESSERACT_PREFIX%\share\tessdata.

unix:!macx {
    CONFIG += link_pkgconfig
    PKGCONFIG += tesseract lept
    # XDG Desktop Portal (Wayland) - запасной механизм захвата экрана.
    QT += dbus
    DEFINES += PB_HAVE_QTDBUS
}

win32 {
    isEmpty(TESSERACT_PREFIX): TESSERACT_PREFIX = $$(TESSERACT_PREFIX)
    isEmpty(TESSERACT_PREFIX) {
        error(PatientBase требует Tesseract OCR для функции OCR. \
Укажите каталог сборки Tesseract: qmake TESSERACT_PREFIX=C:/msys64/clang64 \
(или переменная окружения TESSERACT_PREFIX). См. AGENTS.md, раздел OCR.)
    }
    INCLUDEPATH += $${TESSERACT_PREFIX}/include
    # MSYS2/vcpkg: import-библиотеки libtesseract.dll.a / libleptonica.dll.a
    # (на Linux имя подставляет pkg-config: -ltesseract -llept).
    LIBS += -L$${TESSERACT_PREFIX}/lib -ltesseract -lleptonica
}
