# Сборка под Windows на ARM64. Устройства уже есть, а компилятор
# умеет для них собирать, так что нативная версия ничего не стоит.

set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR ARM64)

get_filename_component(ZORCRATE_REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
set(ZORCRATE_TOOLCHAIN_BIN "${ZORCRATE_REPO_ROOT}/toolchain/bin")

if(EXISTS "${ZORCRATE_TOOLCHAIN_BIN}/aarch64-w64-mingw32-clang++")
  set(ZORCRATE_TRIPLE_PREFIX "${ZORCRATE_TOOLCHAIN_BIN}/aarch64-w64-mingw32")
  set(CMAKE_AR     "${ZORCRATE_TOOLCHAIN_BIN}/llvm-ar")
  set(CMAKE_RANLIB "${ZORCRATE_TOOLCHAIN_BIN}/llvm-ranlib")
else()
  set(ZORCRATE_TRIPLE_PREFIX "aarch64-w64-mingw32")
endif()

set(CMAKE_C_COMPILER   "${ZORCRATE_TRIPLE_PREFIX}-clang")
set(CMAKE_CXX_COMPILER "${ZORCRATE_TRIPLE_PREFIX}-clang++")
set(CMAKE_RC_COMPILER  "${ZORCRATE_TRIPLE_PREFIX}-windres")

set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_EXE_LINKER_FLAGS_INIT "-static -Wl,--no-insert-timestamp")
# То же и для библиотек: zorcrate-shell.dll иначе тянет за собой libc++.dll и
# libunwind.dll, которых на машине пользователя нет. Проводник такую
# библиотеку просто не загрузит, и команды в меню не появятся — ни
# ошибки, ни пустого пункта, ничего.
set(CMAKE_SHARED_LINKER_FLAGS_INIT "-static -Wl,--no-insert-timestamp")
# Исполнять собранное на машине x86 нечем, поэтому запуск не настраивается.
