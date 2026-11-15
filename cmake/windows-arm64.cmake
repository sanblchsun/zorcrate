# Сборка под Windows на ARM64. Устройства уже есть, а компилятор
# умеет для них собирать, так что нативная версия ничего не стоит.

set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR ARM64)

get_filename_component(ZOR_REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
set(ZOR_TOOLCHAIN_BIN "${ZOR_REPO_ROOT}/toolchain/bin")

if(EXISTS "${ZOR_TOOLCHAIN_BIN}/aarch64-w64-mingw32-clang++")
  set(ZOR_TRIPLE_PREFIX "${ZOR_TOOLCHAIN_BIN}/aarch64-w64-mingw32")
  set(CMAKE_AR     "${ZOR_TOOLCHAIN_BIN}/llvm-ar")
  set(CMAKE_RANLIB "${ZOR_TOOLCHAIN_BIN}/llvm-ranlib")
else()
  set(ZOR_TRIPLE_PREFIX "aarch64-w64-mingw32")
endif()

set(CMAKE_C_COMPILER   "${ZOR_TRIPLE_PREFIX}-clang")
set(CMAKE_CXX_COMPILER "${ZOR_TRIPLE_PREFIX}-clang++")
set(CMAKE_RC_COMPILER  "${ZOR_TRIPLE_PREFIX}-windres")

set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_EXE_LINKER_FLAGS_INIT "-static -Wl,--no-insert-timestamp")
# То же и для библиотек: zor-shell.dll иначе тянет за собой libc++.dll и
# libunwind.dll, которых на машине пользователя нет. Проводник такую
# библиотеку просто не загрузит, и команды в меню не появятся — ни
# ошибки, ни пустого пункта, ничего.
set(CMAKE_SHARED_LINKER_FLAGS_INIT "-static -Wl,--no-insert-timestamp")
# Исполнять собранное на машине x86 нечем, поэтому запуск не настраивается.
