cmake_minimum_required(VERSION 3.20)

project(zorcrate
  VERSION 0.2.0
  DESCRIPTION "Простой бесплатный архиватор для Windows"
  LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

# Ядро Zorcrate платформенно-независимо, и это сделано сознательно: парсеры
# форматов и кодеки собираются и проверяются нативно на машине разработчика,
# а не только через кросс-компиляцию и эмулятор. Цикл правка-тест становится
# секундным. Программа целиком собирается под Windows.
if(WIN32)
  message(STATUS "Сборка: Windows — ядро, платформенный слой и zorcrate.exe")
else()
  message(STATUS "Сборка: ${CMAKE_SYSTEM_NAME} — только ядро и его тесты")
  message(STATUS "  Полная сборка под Windows:")
  message(STATUS "    cmake -B build-win -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64-x86_64.cmake")
endif()

# Номер версии — в код, а не только в сведения о файле: его показывает
# окно «О программе», его пишет установщик в список установленных
# программ, им названы файлы поставки.
configure_file(src/zorcrate_version.h.in "${CMAKE_CURRENT_BINARY_DIR}/zorcrate_version.h"
               @ONLY)

# --------------------------------------------------------------------------
# Общие настройки компиляции
# --------------------------------------------------------------------------

add_library(zorcrate_options INTERFACE)

if(MSVC)
  target_compile_options(zorcrate_options INTERFACE /W4 /permissive- /utf-8)
else()
  target_compile_options(zorcrate_options INTERFACE
    -Wall -Wextra -Wpedantic
    -Wconversion -Wsign-conversion   # разбор форматов полон приведений типов
    -Wshadow
  )
  target_compile_options(zorcrate_options INTERFACE -ffunction-sections -fdata-sections)
  target_link_options(zorcrate_options INTERFACE -Wl,--gc-sections)

  # Размер важен: малый exe без зависимостей — заметное преимущество в этой
  # нише. Отладочные данные в поставке не нужны, а символы занимают больше,
  # чем весь остальной код.
  target_link_options(zorcrate_options INTERFACE $<$<CONFIG:Release>:-s>)
endif()

# Предохранители времени исполнения в отладочной сборке: разбор недоверенных
# данных — лучшее место для выхода за границы массива.
option(ZORCRATE_SANITIZERS "Включить проверки адресов и неопределённого поведения" OFF)
if(ZORCRATE_SANITIZERS AND NOT MSVC AND NOT WIN32)
  target_compile_options(zorcrate_options INTERFACE -fsanitize=address,undefined -g)
  target_link_options(zorcrate_options INTERFACE -fsanitize=address,undefined)
endif()

# --------------------------------------------------------------------------
# Кодеки из LZMA SDK
# --------------------------------------------------------------------------
#
# В репозитории их нет: это чужой код с собственной историей выпусков, он
# подтягивается scripts/fetch-lzma-sdk.sh. Отношение то же, что и к
# кросс-компилятору — внешняя часть, которую ставят одной командой.
#
# Собираются только распаковщики: сжимать в 7z мы пока не умеем, а лишний
# код — это лишняя поверхность для ошибок.
set(ZORCRATE_LZMA_SDK "${CMAKE_CURRENT_SOURCE_DIR}/third_party/lzma-sdk/C")

if(EXISTS "${ZORCRATE_LZMA_SDK}/LzmaDec.c")
  enable_language(C)
  add_library(zorcrate_lzma STATIC
    "${ZORCRATE_LZMA_SDK}/LzmaDec.c"
    "${ZORCRATE_LZMA_SDK}/Lzma2Dec.c"
    "${ZORCRATE_LZMA_SDK}/Bcj2.c"
    "${ZORCRATE_LZMA_SDK}/Bra.c"
    "${ZORCRATE_LZMA_SDK}/Bra86.c"
    "${ZORCRATE_LZMA_SDK}/BraIA64.c"
    "${ZORCRATE_LZMA_SDK}/LzmaEnc.c"
    "${ZORCRATE_LZMA_SDK}/Lzma2Enc.c"
    "${ZORCRATE_LZMA_SDK}/LzFind.c"
    "${ZORCRATE_LZMA_SDK}/Delta.c"
    "${ZORCRATE_LZMA_SDK}/Ppmd7.c"
    "${ZORCRATE_LZMA_SDK}/Ppmd7Dec.c"
    "${ZORCRATE_LZMA_SDK}/CpuArch.c"
  )
  target_include_directories(zorcrate_lzma PUBLIC "${ZORCRATE_LZMA_SDK}")
  # Сборка без потоков исполнения. Сжиматель LZMA2 умеет работать в
  # несколько потоков, но тогда к сборке добавляются Threads.c и MtCoder.c,
  # а с ними зависимость от pthread. Выигрыш во времени сжатия нам пока
  # не нужен настолько, а предсказуемость сборки нужна.
  target_compile_definitions(zorcrate_lzma PUBLIC Z7_ST=1)
  # Предупреждения чужого кода чинить нечем: он берётся как есть, а их поток
  # заглушил бы предупреждения в нашем.
  if(NOT MSVC)
    target_compile_options(zorcrate_lzma PRIVATE -w)
  endif()
  set(ZORCRATE_HAVE_LZMA ON)
else()
  set(ZORCRATE_HAVE_LZMA OFF)
  message(WARNING
    "LZMA SDK не найден — 7z собран не будет.\n"
    "  Поставить: scripts/fetch-lzma-sdk.sh")
endif()

# --------------------------------------------------------------------------
# Распаковщик RAR
# --------------------------------------------------------------------------
#
# RAR — закрытый формат, и распаковщик к нему существует ровно один:
# исходники RARLAB. Их лицензия разрешает читать архивы в любой программе,
# но запрещает использовать этот код для создания RAR-совместимого
# архиватора. Поэтому Zorcrate архивы RAR только читает.
#
# Код подтягивается scripts/fetch-unrar.sh и в репозитории не хранится.
set(ZORCRATE_UNRAR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/unrar")

# Чтение RAR можно выключить одним ключом, и это не прихоть. Свой код —
# MIT, кодеки LZMA SDK — общественное достояние; обе лицензии свободные,
# и разрешения ни у кого спрашивать не нужно. Лицензия unRAR бесплатна и
# распространять собранное разрешает, но она чужая и с запретом: её кодом
# нельзя делать архиватор, создающий RAR. Кому такая зависимость не
# нужна, собирает с -DZORCRATE_WITH_UNRAR=OFF и получает программу, целиком
# состоящую из свободного кода, — без чтения RAR.
option(ZORCRATE_WITH_UNRAR "Читать архивы RAR (исходники RARLAB)" ON)

if(ZORCRATE_WITH_UNRAR AND EXISTS "${ZORCRATE_UNRAR}/dll.cpp")
  set(ZORCRATE_UNRAR_SOURCES
    rar.cpp strlist.cpp strfn.cpp pathfn.cpp smallfn.cpp global.cpp file.cpp
    filefn.cpp filcreat.cpp archive.cpp arcread.cpp unicode.cpp system.cpp
    crypt.cpp crc.cpp rawread.cpp encname.cpp resource.cpp match.cpp
    timefn.cpp rdwrfn.cpp consio.cpp options.cpp errhnd.cpp rarvm.cpp
    secpassword.cpp rijndael.cpp getbits.cpp sha1.cpp sha256.cpp blake2s.cpp
    hash.cpp extinfo.cpp extract.cpp volume.cpp list.cpp find.cpp unpack.cpp
    headers.cpp threadpool.cpp rs16.cpp cmddata.cpp ui.cpp largepage.cpp
    filestr.cpp scantree.cpp dll.cpp qopen.cpp
  )
  if(WIN32)
    # Файлы только для Windows: опознание версии системы и «метка
    # происхождения» (Zone.Identifier) — в makefile для Unix их нет.
    list(APPEND ZORCRATE_UNRAR_SOURCES isnt.cpp motw.cpp)
  endif()
  list(TRANSFORM ZORCRATE_UNRAR_SOURCES PREPEND "${ZORCRATE_UNRAR}/")

  add_library(zorcrate_unrar STATIC ${ZORCRATE_UNRAR_SOURCES})
  target_include_directories(zorcrate_unrar PUBLIC "${ZORCRATE_UNRAR}")
  if(MINGW)
    # Переходник для заголовка, который в mingw-w64 назван в другом регистре.
    target_include_directories(zorcrate_unrar PRIVATE
      "${CMAKE_CURRENT_SOURCE_DIR}/cmake/mingw-compat")
  endif()
  target_compile_definitions(zorcrate_unrar PUBLIC RARDLL)
  target_compile_definitions(zorcrate_unrar PRIVATE
    _FILE_OFFSET_BITS=64 _LARGEFILE_SOURCE)
  # Чужой код берётся как есть: его предупреждения чинить нечем, а их поток
  # заглушил бы предупреждения в нашем.
  if(NOT MSVC)
    target_compile_options(zorcrate_unrar PRIVATE -w)
  endif()
  set_target_properties(zorcrate_unrar PROPERTIES CXX_STANDARD 14)
  if(WIN32)
    target_link_libraries(zorcrate_unrar PUBLIC powrprof shlwapi ole32 oleaut32)
  endif()
  set(ZORCRATE_HAVE_UNRAR ON)
elseif(NOT ZORCRATE_WITH_UNRAR)
  set(ZORCRATE_HAVE_UNRAR OFF)
  message(STATUS "Чтение RAR выключено: сборка только из свободного кода")
else()
  set(ZORCRATE_HAVE_UNRAR OFF)
  message(WARNING
    "Исходники unRAR не найдены — rar собран не будет.\n"
    "  Поставить: scripts/fetch-unrar.sh")
endif()

# --------------------------------------------------------------------------
# libzorcrate — ядро: форматы архивов, кодеки, безопасность
# --------------------------------------------------------------------------

add_library(zorcrate_core STATIC
  src/zorcrate/zorcrate_status.cpp
  src/zorcrate/io/stream.cpp
  src/zorcrate/archive/path.cpp
  src/zorcrate/archive/dos_time.cpp
  src/zorcrate/codec/charset.cpp
  src/zorcrate/crypto/sha1.cpp
  src/zorcrate/crypto/sha256.cpp
  src/zorcrate/crypto/aes.cpp
  src/zorcrate/codec/crc32.cpp
  src/zorcrate/codec/bit_reader.cpp
  src/zorcrate/codec/bit_writer.cpp
  src/zorcrate/codec/huffman_encoder.cpp
  src/zorcrate/codec/inflate.cpp
  src/zorcrate/codec/lzx.cpp
  src/zorcrate/codec/bzip2.cpp
  src/zorcrate/codec/deflate.cpp
  src/zorcrate/io/file_stream.cpp
  src/zorcrate/archive/limits.cpp
  src/zorcrate/archive/reader.cpp
  src/zorcrate/format/tar/tar_reader.cpp
  src/zorcrate/format/tar/tar_writer.cpp
  src/zorcrate/format/packed/packed_reader.cpp
  src/zorcrate/format/cab/cab_reader.cpp
  src/zorcrate/format/iso/iso_reader.cpp
  src/zorcrate/format/zip/zip_reader.cpp
  src/zorcrate/format/zip/zip_writer.cpp
  src/zorcrate/format/zip/zip_crypto.cpp
)

target_include_directories(zorcrate_core PUBLIC src "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(zorcrate_core PUBLIC zorcrate_options)

if(ZORCRATE_HAVE_UNRAR)
  target_sources(zorcrate_core PRIVATE
    src/zorcrate/format/rar/rar_reader.cpp
  )
  target_link_libraries(zorcrate_core PRIVATE zorcrate_unrar)
  target_compile_definitions(zorcrate_core PUBLIC ZORCRATE_HAVE_UNRAR=1)
endif()

if(ZORCRATE_HAVE_LZMA)
  target_sources(zorcrate_core PRIVATE
    src/zorcrate/codec/bcj2.cpp
    src/zorcrate/codec/lzma.cpp
    src/zorcrate/codec/lzma_encoder.cpp
    src/zorcrate/codec/ppmd.cpp
    src/zorcrate/codec/filter.cpp
    src/zorcrate/format/sevenzip/sevenzip_crypto.cpp
    src/zorcrate/format/sevenzip/sevenzip_reader.cpp
    src/zorcrate/format/sevenzip/sevenzip_writer.cpp
  )
  target_link_libraries(zorcrate_core PRIVATE zorcrate_lzma)
  target_compile_definitions(zorcrate_core PUBLIC ZORCRATE_HAVE_LZMA=1)
endif()

if(WIN32)
  # Системный источник случайных чисел: от его качества зависит стойкость
  # шифрования, поэтому берётся штатный механизм системы, а не свой.
  target_link_libraries(zorcrate_core PUBLIC bcrypt)
endif()

# --------------------------------------------------------------------------
# Ресурсы Windows: значок, манифест, сведения о версии
# --------------------------------------------------------------------------
#
# Манифест нужен не для красоты. Без него система считает программу
# написанной до 2006 года: рисует элементы управления в старом оформлении
# и растягивает окно на экранах с масштабом больше 100%, отчего оно
# выглядит мутным. Значок без ресурса тоже не появится — Проводник
# показывает стандартный.

if(WIN32)
  # Кодовая страница файлов ресурсов. Без неё русские строки в свойствах
  # файла искажаются: сборщик читает UTF-8 как однобайтовую кодировку.
  # Задать её внутри .rc не получается — ни #pragma code_page, ни метка
  # порядка байтов на llvm-windres не действуют, только этот параметр.
  if(MSVC)
    string(APPEND CMAKE_RC_FLAGS " /c65001")
  else()
    string(APPEND CMAKE_RC_FLAGS " --codepage=65001")
  endif()

  string(REPLACE "." "," ZORCRATE_VERSION_COMMAS "${PROJECT_VERSION},0")
  set(ZORCRATE_VERSION "${PROJECT_VERSION}")
  # Значки: zorcrate.ico — сама программа, остальные — форматы архивов.
  # Рисует их scripts/make-icons.py, см. README.
  set(ZORCRATE_ICON_DIR "${CMAKE_CURRENT_SOURCE_DIR}/src/gui/icons")
  set(ZORCRATE_ICON_FILES)
  foreach(name IN ITEMS zorcrate zip 7z rar tar iso cab gz tgz bz2)
    list(APPEND ZORCRATE_ICON_FILES "${ZORCRATE_ICON_DIR}/${name}.ico")
  endforeach()

  # Значок и манифест упомянуты внутри .rc, а их CMake не видит: он
  # разбирает #include, но не ICON и не строку с манифестом. Без явной
  # зависимости изменённый значок не попадал бы в сборку — ресурс не
  # пересобирается, сборка выглядит успешной, а в файле остаётся
  # прежний рисунок.
  set(ZORCRATE_MANIFEST "${CMAKE_CURRENT_SOURCE_DIR}/src/gui/zorcrate-gui.manifest")
  configure_file(src/gui/zorcrate-gui.rc.in "${CMAKE_CURRENT_BINARY_DIR}/zorcrate-gui.rc"
                 @ONLY)
  set_property(SOURCE "${CMAKE_CURRENT_BINARY_DIR}/zorcrate-gui.rc"
               APPEND PROPERTY OBJECT_DEPENDS ${ZORCRATE_ICON_FILES} "${ZORCRATE_MANIFEST}"
               "${CMAKE_CURRENT_SOURCE_DIR}/src/gui/resource.h"
               "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/win/icon_ids.h")

  set(ZORCRATE_MANIFEST "${CMAKE_CURRENT_SOURCE_DIR}/src/cli/zorcrate-cli.manifest")
  configure_file(src/cli/zorcrate-cli.rc.in "${CMAKE_CURRENT_BINARY_DIR}/zorcrate-cli.rc"
                 @ONLY)
  set_property(SOURCE "${CMAKE_CURRENT_BINARY_DIR}/zorcrate-cli.rc"
               APPEND PROPERTY OBJECT_DEPENDS "${ZORCRATE_ICON_DIR}/zorcrate.ico"
               "${ZORCRATE_MANIFEST}")

  configure_file(src/shell/zorcrate-shell.rc.in
                 "${CMAKE_CURRENT_BINARY_DIR}/zorcrate-shell.rc" @ONLY)

  # Груз установщика: поставляемые файлы одним архивом zip. Собирает его
  # scripts/package.py — сначала программы, потом архив из них, потом
  # установщик с этим архивом внутри. Без груза установщик тоже
  # собирается: так его код проверяется компилятором в обычной сборке,
  # а не раз в выпуск.
  set(ZORCRATE_SETUP_PAYLOAD "" CACHE FILEPATH
      "Архив с поставляемыми файлами, встраиваемый в установщик")
  set(ZORCRATE_SETUP_MANIFEST "${CMAKE_CURRENT_SOURCE_DIR}/src/setup/zorcrate-setup.manifest")
  if(ZORCRATE_SETUP_PAYLOAD)
    if(NOT EXISTS "${ZORCRATE_SETUP_PAYLOAD}")
      message(FATAL_ERROR "ZORCRATE_SETUP_PAYLOAD указывает на несуществующий файл: ${ZORCRATE_SETUP_PAYLOAD}")
    endif()
    set(ZORCRATE_SETUP_PAYLOAD_LINE "1 RCDATA \"${ZORCRATE_SETUP_PAYLOAD}\"")
  else()
    set(ZORCRATE_SETUP_PAYLOAD_LINE "// груза нет: установщик собран без поставляемых файлов")
  endif()

  configure_file(src/setup/zorcrate-setup.rc.in
                 "${CMAKE_CURRENT_BINARY_DIR}/zorcrate-setup.rc" @ONLY)
  set_property(SOURCE "${CMAKE_CURRENT_BINARY_DIR}/zorcrate-setup.rc"
               APPEND PROPERTY OBJECT_DEPENDS "${ZORCRATE_ICON_DIR}/zorcrate.ico"
               "${ZORCRATE_SETUP_MANIFEST}" ${ZORCRATE_SETUP_PAYLOAD})

  configure_file(src/setup/zorcrate-uninstall.rc.in
                 "${CMAKE_CURRENT_BINARY_DIR}/zorcrate-uninstall.rc" @ONLY)
  set_property(SOURCE "${CMAKE_CURRENT_BINARY_DIR}/zorcrate-uninstall.rc"
               APPEND PROPERTY OBJECT_DEPENDS "${ZORCRATE_ICON_DIR}/zorcrate.ico"
               "${ZORCRATE_SETUP_MANIFEST}")
endif()

# --------------------------------------------------------------------------
# Платформенный слой и программа — только Windows
# --------------------------------------------------------------------------

if(WIN32)
  add_library(zorcrate_platform STATIC
    src/platform/win/fs.cpp
    src/platform/win/console.cpp
    src/platform/win/disk_sink.cpp
    src/platform/win/assoc.cpp
    src/platform/win/registry.cpp
    src/platform/win/install.cpp
    src/shell/registration.cpp
  )

  target_compile_definitions(zorcrate_platform PUBLIC
    UNICODE
    _UNICODE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    _WIN32_WINNT=0x0601   # минимальная поддерживаемая система — Windows 7
  )

  # shell32 — оповещение Проводника о смене значков и выбор папки,
  # shlwapi — опрос того, чем файл открывается сейчас, ole32 и uuid —
  # ярлык в меню «Пуск»: формат .lnk нигде не описан, и записать его
  # можно только через IShellLink.
  target_link_libraries(zorcrate_platform PUBLIC zorcrate_core shell32 shlwapi ole32 uuid)

  # ----------------------------------------------------------------------
  # Графическая программа
  # ----------------------------------------------------------------------
  add_executable(zorcrate_gui WIN32
    src/gui/main.cpp
    src/gui/window.cpp
    src/gui/dpi.cpp
    src/gui/theme.cpp
    src/gui/dialog_builder.cpp
    src/gui/create_dialog.cpp
    src/gui/assoc_dialog.cpp
    src/gui/progress_dialog.cpp
    src/gui/password_dialog.cpp
    "${CMAKE_CURRENT_BINARY_DIR}/zorcrate-gui.rc"
  )
  set_target_properties(zorcrate_gui PROPERTIES OUTPUT_NAME "zorcrate-gui")
  # dwmapi — тёмный заголовок окна, uxtheme — тёмное оформление
  # стандартных элементов: полос прокрутки, рамок, кнопок.
  target_link_libraries(zorcrate_gui PRIVATE zorcrate_platform comctl32 shell32 ole32
                        comdlg32 dwmapi uxtheme)

  if(NOT MSVC)
    target_compile_options(zorcrate_gui PRIVATE -municode)
    target_link_options(zorcrate_gui PRIVATE -municode)
  endif()

  # ----------------------------------------------------------------------
  # Расширение оболочки: команды Zorcrate в контекстном меню Проводника
  #
  # Отдельная библиотека потому, что иначе нельзя: Проводник загружает
  # обработчик меню внутрь себя. Поэтому она не зависит ни от ядра, ни от
  # платформенного слоя — всю работу делает zorcrate-gui.exe, которую она
  # запускает.
  # ----------------------------------------------------------------------
  add_library(zorcrate_shell SHARED
    src/shell/dll.cpp
    src/shell/commands.cpp
    src/shell/zorcrate-shell.def
    "${CMAKE_CURRENT_BINARY_DIR}/zorcrate-shell.rc"
  )
  set_target_properties(zorcrate_shell PROPERTIES OUTPUT_NAME "zorcrate-shell" PREFIX "")
  target_include_directories(zorcrate_shell PRIVATE src)
  target_link_libraries(zorcrate_shell PRIVATE zorcrate_options shlwapi ole32 uuid)
  target_compile_definitions(zorcrate_shell PRIVATE
    UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0601)

  add_executable(zorcrate_cli
    src/cli/main.cpp
    "${CMAKE_CURRENT_BINARY_DIR}/zorcrate-cli.rc"
  )
  set_target_properties(zorcrate_cli PROPERTIES OUTPUT_NAME "zorcrate")
  target_link_libraries(zorcrate_cli PRIVATE zorcrate_platform)

  # Точка входа wmain вместо main: аргументы командной строки приходят в
  # UTF-16, и преобразование через кодовую страницу исказило бы имена
  # файлов на любом языке, кроме английского.
  if(NOT MSVC)
    target_compile_options(zorcrate_cli PRIVATE -municode)
    target_link_options(zorcrate_cli PRIVATE -municode)
  endif()

  # ----------------------------------------------------------------------
  # Установщик и программа удаления
  #
  # Установщик свой, а не собранный чужим средством: чужое пришлось бы
  # либо нести в поставке, либо требовать от сборщика, а объяснять,
  # почему в установщике архиватора оказался ещё чей-то код, нечем.
  # Поставляемые файлы лежат внутри него архивом zip и распаковываются
  # тем же кодом, которым Zorcrate распаковывает любой другой архив.
  # ----------------------------------------------------------------------
  add_executable(zorcrate_setup WIN32
    src/setup/setup_main.cpp
    src/setup/payload.cpp
    src/gui/dialog_builder.cpp
    src/gui/theme.cpp
    "${CMAKE_CURRENT_BINARY_DIR}/zorcrate-setup.rc"
  )
  set_target_properties(zorcrate_setup PROPERTIES OUTPUT_NAME "zorcrate-setup")
  target_include_directories(zorcrate_setup PRIVATE src/gui)
  target_link_libraries(zorcrate_setup PRIVATE zorcrate_platform dwmapi uxtheme)

  add_executable(zorcrate_uninstall WIN32
    src/setup/uninstall_main.cpp
    "${CMAKE_CURRENT_BINARY_DIR}/zorcrate-uninstall.rc"
  )
  set_target_properties(zorcrate_uninstall PROPERTIES OUTPUT_NAME "zorcrate-uninstall")
  target_link_libraries(zorcrate_uninstall PRIVATE zorcrate_platform)

  if(NOT MSVC)
    foreach(target IN ITEMS zorcrate_setup zorcrate_uninstall)
      target_compile_options(${target} PRIVATE -municode)
      target_link_options(${target} PRIVATE -municode)
    endforeach()
  endif()

  # ------------------------------------------------------------------------
  # Средство проверки расширения оболочки
  #
  # Собирает контекстное меню теми же вызовами, что и Проводник, но в
  # своём процессе: так расширение проверяется, не занимая файл в
  # Проводнике и не требуя его перезапуска после каждой пересборки.
  # ------------------------------------------------------------------------
  if(ZORCRATE_BUILD_TOOLS)
    add_executable(zorcrate_shell_menu tools/shell_menu.cpp)
    target_link_libraries(zorcrate_shell_menu PRIVATE zorcrate_platform ole32 shlwapi uuid)
    if(NOT MSVC)
      target_compile_options(zorcrate_shell_menu PRIVATE -municode)
      target_link_options(zorcrate_shell_menu PRIVATE -municode)
    endif()
  endif()

  # ------------------------------------------------------------------------
  # Эталонный стенд на 7z.dll
  #
  # Не входит в поставку. Нужен, чтобы сверять свои парсеры с заведомо
  # правильной реализацией: список файлов, размеры и CRC на большом наборе
  # архивов. Это самый дешёвый способ поймать ошибку в своём разборе.
  # ------------------------------------------------------------------------
  option(ZORCRATE_REFERENCE_ENGINE "Собрать эталонный стенд на 7z.dll" ON)

  if(ZORCRATE_REFERENCE_ENGINE)
    add_library(zorcrate_reference STATIC
      src/reference/sz_prop.cpp
      src/reference/sz_library.cpp
    )
    target_link_libraries(zorcrate_reference
      PUBLIC zorcrate_platform
      PRIVATE ole32 oleaut32 uuid version
    )
    target_compile_definitions(zorcrate_reference PUBLIC ZORCRATE_HAS_REFERENCE_ENGINE=1)
    target_link_libraries(zorcrate_cli PRIVATE zorcrate_reference)
  endif()
endif()

# --------------------------------------------------------------------------
# Средства разработки: сверка своих парсеров с эталонными архиваторами.
# В поставку не входят.
# --------------------------------------------------------------------------

option(ZORCRATE_BUILD_TOOLS "Собирать средства разработки" ON)

if(ZORCRATE_BUILD_TOOLS)
  add_executable(zorcrate_probe tools/probe.cpp)
  target_link_libraries(zorcrate_probe PRIVATE zorcrate_core)

  add_executable(zorcrate_inflate_tool tools/inflate_tool.cpp)
  target_link_libraries(zorcrate_inflate_tool PRIVATE zorcrate_core)

  add_executable(zorcrate_bzip2_tool tools/bzip2_tool.cpp)
  target_link_libraries(zorcrate_bzip2_tool PRIVATE zorcrate_core)

  if(ZORCRATE_HAVE_LZMA)
    add_executable(zorcrate_lzma_tool tools/lzma_tool.cpp)
    target_link_libraries(zorcrate_lzma_tool PRIVATE zorcrate_core)
  endif()

  add_executable(zorcrate_deflate_tool tools/deflate_tool.cpp)
  target_link_libraries(zorcrate_deflate_tool PRIVATE zorcrate_core)

  # Обход каталогов опирается на функции POSIX, поэтому утилита собирается
  # только там, где они есть.
  if(NOT WIN32)
    add_executable(zorcrate_archive_tool tools/archive_tool.cpp)
    target_link_libraries(zorcrate_archive_tool PRIVATE zorcrate_core)
  endif()
endif()

# --------------------------------------------------------------------------
# Тесты
# --------------------------------------------------------------------------

option(ZORCRATE_BUILD_TESTS "Собирать тесты" ON)

if(ZORCRATE_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
