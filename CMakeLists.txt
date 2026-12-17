cmake_minimum_required(VERSION 3.10)
project(rest_c_server VERSION 1.0)

# ----------------------------------------------------------------------------
# Стандарт C++17 (нужен для inline-переменных и structured bindings)
# ----------------------------------------------------------------------------
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# ----------------------------------------------------------------------------
# Собираем все .cpp и .hpp файлы проекта
# ----------------------------------------------------------------------------
file(GLOB_RECURSE SOURCES "main.cpp" "src/**/*.hpp" "src/**/*.cpp")
add_executable(rest_server ${SOURCES})

# ----------------------------------------------------------------------------
# Многопоточность (используется httplib.h)
# ----------------------------------------------------------------------------
find_package(Threads REQUIRED)
target_link_libraries(rest_server PRIVATE Threads::Threads)

# ----------------------------------------------------------------------------
# Платформенные зависимости
# ----------------------------------------------------------------------------
if(WIN32)
    # Windows: сокеты линкуются отдельно
    target_link_libraries(rest_server PRIVATE ws2_32)
else()
    # Linux / macOS: системная SQLite
    find_package(SQLite3 REQUIRED)
    target_link_libraries(rest_server PRIVATE SQLite3::SQLite3)
endif()

# ----------------------------------------------------------------------------
# Проверки курьерского модуля (ctest):
#   courier_unit        — расчётная логика, разбор и валидация (без HTTP/БД);
#   courier_integration — настоящий rest_server во временном каталоге со своей
#                         тестовой базой, HTTP + SQLite.
# Отключить: cmake -DREST_BUILD_TESTS=OFF
# ----------------------------------------------------------------------------
option(REST_BUILD_TESTS "Build courier module checks" ON)
if(REST_BUILD_TESTS)
    enable_testing()

    add_executable(courier_unit_tests tests/courier_unit_tests.cpp)
    add_test(NAME courier_unit COMMAND courier_unit_tests)

    add_executable(courier_integration_tests tests/courier_integration_tests.cpp)
    target_link_libraries(courier_integration_tests PRIVATE Threads::Threads)
    if(WIN32)
        target_link_libraries(courier_integration_tests PRIVATE ws2_32)
    else()
        target_link_libraries(courier_integration_tests PRIVATE SQLite3::SQLite3)
    endif()
    add_dependencies(courier_integration_tests rest_server)
    add_test(NAME courier_integration
             COMMAND courier_integration_tests $<TARGET_FILE:rest_server>)
endif()