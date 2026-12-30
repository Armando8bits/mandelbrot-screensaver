# Pruebas del generador (opción FRACTAL_BUILD_TESTS). Correr con:
#   ctest --test-dir build -C Release --output-on-failure

add_executable(stability_tests stability_tests.cpp)
target_link_libraries(stability_tests PRIVATE fractal_core)

add_test(NAME stability COMMAND stability_tests)
