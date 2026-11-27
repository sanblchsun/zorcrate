# Сборка под 64-битную Windows компилятором из каталога проекта.
#
#   scripts/fetch-toolchain.sh
#   cmake -B build-win -DCMAKE_TOOLCHAIN_FILE=cmake/windows-x86_64.cmake
#   cmake --build build-win -j

set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR x86_64)

# Каталог с компилятором: сначала смотрим в проекте, затем в системе.
get_filename_component(ZORCRATE_REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
set(ZORCRATE_TOOLCHAIN_BIN "${ZORCRATE_REPO_ROOT}/toolchain/bin")

if(EXISTS "${ZORCRATE_TOOLCHAIN_BIN}/x86_64-w64-mingw32-clang++")
  set(ZORCRATE_TRIPLE_PREFIX "${ZORCRATE_TOOLCHAIN_BIN}/x86_64-w64-mingw32")
  set(CMAKE_AR     "${ZORCRATE_TOOLCHAIN_BIN}/llvm-ar")
  set(CMAKE_RANLIB "${ZORCRATE_TOOLCHAIN_BIN}/llvm-ranlib")
else()
  # Запасной вариант: компилятор, установленный в системе.
  set(ZORCRATE_TRIPLE_PREFIX "x86_64-w64-mingw32")
endif()

set(CMAKE_C_COMPILER   "${ZORCRATE_TRIPLE_PREFIX}-clang")
set(CMAKE_CXX_COMPILER "${ZORCRATE_TRIPLE_PREFIX}-clang++")
set(CMAKE_RC_COMPILER  "${ZORCRATE_TRIPLE_PREFIX}-windres")

set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)

# Время сборки в заголовок не записывать. Иначе каждая пересборка того
# же кода даёт другой файл, и пересчитать контрольные суммы поставки
# независимо нельзя: совпадение сумм — единственный способ показать, что
# в выпуске лежит именно этот исходный код, а не что-то ещё.
#
# Статическая линковка стандартной библиотеки: иначе рядом с zorcrate.exe
# пришлось бы носить библиотеки времени выполнения, а переносимость —
# одна из причин выбора этого стека.
set(CMAKE_EXE_LINKER_FLAGS_INIT "-static -Wl,--no-insert-timestamp")
# То же и для библиотек: zorcrate-shell.dll иначе тянет за собой libc++.dll и
# libunwind.dll, которых на машине пользователя нет. Проводник такую
# библиотеку просто не загрузит, и команды в меню не появятся — ни
# ошибки, ни пустого пункта, ничего.
set(CMAKE_SHARED_LINKER_FLAGS_INIT "-static -Wl,--no-insert-timestamp")
# Запуск собранного под wine, чтобы тесты шли обычной командой ctest.
find_program(ZORCRATE_WINE wine)
if(ZORCRATE_WINE)
  set(CMAKE_CROSSCOMPILING_EMULATOR "${ZORCRATE_WINE}")
endif()
