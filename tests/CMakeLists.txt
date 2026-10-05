# Тесты собираются в один exe и запускаются через wine при кросс-компиляции.

add_executable(zor_tests
  test_main.cpp
  test_paths.cpp
  test_prop.cpp
  test_path_security.cpp
)

target_link_libraries(zor_tests PRIVATE zor_core)

add_test(NAME zor_tests COMMAND zor_tests)

# При сборке из Linux тесты — обычные Windows-программы, их запускает wine.
if(CMAKE_CROSSCOMPILING AND CMAKE_CROSSCOMPILING_EMULATOR)
  set_tests_properties(zor_tests PROPERTIES
    ENVIRONMENT "WINEDEBUG=-all")
endif()
