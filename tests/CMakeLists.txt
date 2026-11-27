# Тесты ядра. Собираются и выполняются на любой платформе, в том числе
# нативно на машине разработчика — там они и запускаются чаще всего.

add_executable(zorcrate_tests
  native/main.cpp
  native/test_path.cpp
  native/test_stream.cpp
  native/test_tar.cpp
  native/test_packed.cpp
  native/test_tar_writer.cpp
  native/test_crc32.cpp
  native/test_inflate.cpp
  native/test_bzip2.cpp
  native/test_bcj2.cpp
  native/test_filter.cpp
  native/test_zip.cpp
  native/test_zip_writer.cpp
  native/test_sevenzip_writer.cpp
  native/test_crypto.cpp
  native/test_zip_crypto.cpp
  native/test_deflate.cpp
  native/test_charset.cpp
  native/test_dos_time.cpp
)

target_link_libraries(zorcrate_tests PRIVATE zorcrate_core)
target_include_directories(zorcrate_tests PRIVATE native)

add_test(NAME zorcrate_tests COMMAND zorcrate_tests)

# Под Windows-сборкой на Linux тесты — обычные exe, их запускает wine.
if(CMAKE_CROSSCOMPILING AND WIN32)
  find_program(WINE_EXECUTABLE wine)
  if(WINE_EXECUTABLE)
    set_property(TEST zorcrate_tests PROPERTY
      ENVIRONMENT "WINEDEBUG=-all")
  endif()
endif()
