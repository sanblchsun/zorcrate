cmake_minimum_required(VERSION 3.20)

project(zor
  VERSION 0.1.0
  DESCRIPTION "Простой бесплатный архиватор для Windows"
  LANGUAGES CXX)

if(NOT WIN32)
  message(FATAL_ERROR
    "Zor собирается только под Windows.\n"
    "Для кросс-компиляции из Linux укажите toolchain:\n"
    "  cmake -B build -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64-x86_64.cmake")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

# --------------------------------------------------------------------------
# Общие настройки компиляции
# --------------------------------------------------------------------------

add_library(zor_options INTERFACE)

target_compile_definitions(zor_options INTERFACE
  UNICODE
  _UNICODE
  WIN32_LEAN_AND_MEAN
  NOMINMAX
  # Минимальная поддерживаемая система — Windows 7.
  _WIN32_WINNT=0x0601
)

if(MSVC)
  target_compile_options(zor_options INTERFACE /W4 /permissive- /utf-8)
else()
  target_compile_options(zor_options INTERFACE
    -Wall -Wextra -Wpedantic
    -Wno-unknown-pragmas
    # Интерфейсы COM объявлены как структуры с виртуальными методами и без
    # виртуального деструктора — так устроен ABI, предупреждение не по делу.
    -Wno-non-virtual-dtor
  )
  # Размер важен: Zor должен оставаться маленьким, как 7-Zip.
  target_link_options(zor_options INTERFACE -Wl,--gc-sections)
  target_compile_options(zor_options INTERFACE -ffunction-sections -fdata-sections)
endif()

# --------------------------------------------------------------------------
# libzor — ядро: работа с архивами через движок 7-Zip
# --------------------------------------------------------------------------

add_library(zor_core STATIC
  src/core/zor_prop.cpp
  src/core/zor_library.cpp
  src/core/zor_console.cpp
  src/core/zor_path.cpp
)

target_include_directories(zor_core PUBLIC src)

target_link_libraries(zor_core
  PUBLIC zor_options
  PRIVATE
    ole32      # PropVariantClear
    oleaut32   # SysAllocString / SysStringByteLen
    uuid
    version    # GetFileVersionInfo — версия движка
)

# --------------------------------------------------------------------------
# zor — консольная программа
# --------------------------------------------------------------------------

add_executable(zor_cli src/cli/main.cpp)
set_target_properties(zor_cli PROPERTIES OUTPUT_NAME "zor")
target_link_libraries(zor_cli PRIVATE zor_core)

# --------------------------------------------------------------------------
# Тесты
# --------------------------------------------------------------------------

option(ZOR_BUILD_TESTS "Собирать тесты" ON)

if(ZOR_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
