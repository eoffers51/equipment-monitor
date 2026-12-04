# Host tests: run the hardware-free logic components on the PC (no board needed).
# Uses Unity, the same test framework ESP-IDF uses on the chip. Pattern from Lesson_1_3_Blink.
# Run with ./host_test/run_tests.sh on Linux, .\host_test\run_tests.ps1 on Windows (or /host-test).
cmake_minimum_required(VERSION 3.16)
project(host_test C)

# Where ESP-IDF is (only Unity is taken from it): pass -DIDF_PATH=... or set the IDF_PATH variable
set(IDF_PATH "$ENV{IDF_PATH}" CACHE PATH "ESP-IDF directory")
if(NOT EXISTS "${IDF_PATH}/components/unity")
    message(FATAL_ERROR "ESP-IDF not found: pass -DIDF_PATH=<esp-idf directory> (run_tests.sh / run_tests.ps1 do this)")
endif()

set(UNITY_DIR "${IDF_PATH}/components/unity/unity/src")
set(COMPONENTS_DIR "${CMAKE_CURRENT_LIST_DIR}/../components")

# One test_<name>.c per logic module (ADR-006).
add_executable(host_test
    test_main.c
    test_bmp280_calc.c
    test_analysis.c
    test_threshold.c
    test_ambient.c
    test_button_decoder.c
    test_monitor_fsm.c
    test_indicator.c
    test_blackbox.c
    "${UNITY_DIR}/unity.c"
    "${COMPONENTS_DIR}/bmp280_calc/bmp280_calc.c"
    "${COMPONENTS_DIR}/analysis/analysis.c"
    "${COMPONENTS_DIR}/analysis/threshold.c"
    "${COMPONENTS_DIR}/analysis/ambient.c"
    "${COMPONENTS_DIR}/button_decoder/button_decoder.c"
    "${COMPONENTS_DIR}/monitor_fsm/monitor_fsm.c"
    "${COMPONENTS_DIR}/indicator/indicator.c"
    "${COMPONENTS_DIR}/blackbox/blackbox.c")

# No fakes/ folder: the logic components include only standard C headers, so there is nothing
# from ESP-IDF to fake. If one ever needs a fake, that is a sign it broke the ADR-006 rule.
target_include_directories(host_test PRIVATE
    "${UNITY_DIR}"
    "${COMPONENTS_DIR}/bmp280_calc/include"
    "${COMPONENTS_DIR}/analysis/include"
    "${COMPONENTS_DIR}/button_decoder/include"
    "${COMPONENTS_DIR}/monitor_fsm/include"
    "${COMPONENTS_DIR}/indicator/include"
    "${COMPONENTS_DIR}/blackbox/include")

# libm: analysis uses sqrtf (ESP-IDF links it automatically, plain gcc does not)
target_link_libraries(host_test PRIVATE m)

# -std=c11 (not gnu11): the logic must compile with any C11 compiler, so GNU extensions are off.
# -Werror turns every warning into a failed build, the same bar as the zero-warning ESP build.
target_compile_options(host_test PRIVATE -std=c11 -Wall -Wextra -Werror)

enable_testing()
add_test(NAME host_test COMMAND host_test)
