include(FetchContent)
set(INSTALL_GTEST OFF)
set(BUILD_GMOCK OFF)
FetchContent_Declare(googletest
    URL https://github.com/google/googletest/archive/refs/tags/v1.17.0.tar.gz
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    URL_HASH SHA256=65fab701d9829d38cb77c14acdc431d2108bfdbf8979e40eb8ae567edf10b27c)
FetchContent_MakeAvailable(googletest)
include(GoogleTest)

add_executable(cloverlint_tests test_safepoint_analysis.cpp)
target_link_libraries(cloverlint_tests PRIVATE cloverlint_analysis GTest::gtest_main)
gtest_discover_tests(cloverlint_tests)

# Give the driver a real database without linking the fixture into a program.
set(fixture_flag "-DFIXTURE")
configure_file(compile_commands.json.in compile_commands.json @ONLY)
add_test(NAME Driver.CallGraph
    COMMAND ${CMAKE_COMMAND} -DTOOL=$<TARGET_FILE:clover-lint>
        -DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/calls.cpp
        -P ${CMAKE_CURRENT_SOURCE_DIR}/check_calls.cmake)
add_test(NAME Driver.MissingDatabase COMMAND clover-lint -p missing)
add_test(NAME Driver.UnknownFile COMMAND clover-lint -p . missing.cpp)
# Without the fixture define the same source produces a preprocessor error.
set(fixture_flag "-UFIXTURE")
configure_file(compile_commands.json.in invalid/compile_commands.json @ONLY)
add_test(NAME Driver.InvalidSource COMMAND clover-lint -p invalid --checks=-*,stale-values)
set_tests_properties(Driver.MissingDatabase Driver.UnknownFile Driver.InvalidSource
    PROPERTIES WILL_FAIL TRUE)
add_custom_target(check
    COMMAND ${CMAKE_CTEST_COMMAND} --output-on-failure
    DEPENDS cloverlint_tests clover-lint
    WORKING_DIRECTORY ${PROJECT_BINARY_DIR}
    USES_TERMINAL)

set(seed_flag "-Urun_interpreter")
configure_file(stale_commands.json.in stale/compile_commands.json @ONLY)
set(seed_flag "-Drun_interpreter=unrelated")
configure_file(stale_commands.json.in no_seed/compile_commands.json @ONLY)
foreach(database IN ITEMS stale no_seed)
    add_test(NAME Driver.${database}
        COMMAND ${CMAKE_COMMAND} -DTOOL=$<TARGET_FILE:clover-lint>
            -DDATABASE=${database} -DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/stale_cases.cpp
            -P ${CMAKE_CURRENT_SOURCE_DIR}/check_stale.cmake)
endforeach()

add_test(NAME Driver.IndirectCalls
    COMMAND ${CMAKE_COMMAND} -DTOOL=$<TARGET_FILE:clover-lint>
        -DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/calls.cpp
        -P ${CMAKE_CURRENT_SOURCE_DIR}/check_indirect.cmake)

foreach(fixture IN ITEMS barrier_cases barrier_flow barrier_storage)
    configure_file(barrier_commands.json.in ${fixture}/compile_commands.json @ONLY)
    add_test(NAME Driver.${fixture}
        COMMAND ${CMAKE_COMMAND} -DTOOL=$<TARGET_FILE:clover-lint>
            -DFIXTURE=${fixture} -DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/${fixture}.cpp
            -P ${CMAKE_CURRENT_SOURCE_DIR}/check_barriers.cmake)
endforeach()

configure_file(scanner_coverage_commands.json.in scanner_coverage/compile_commands.json @ONLY)
add_test(NAME Driver.ScannerCoverage
    COMMAND ${CMAKE_COMMAND} -DTOOL=$<TARGET_FILE:clover-lint>
        -DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/barrier_flow.cpp
        -P ${CMAKE_CURRENT_SOURCE_DIR}/check_scanner_coverage.cmake)

add_test(NAME Driver.AllocationLoops
    COMMAND ${CMAKE_COMMAND} -DTOOL=$<TARGET_FILE:clover-lint>
        -DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/calls.cpp
        -P ${CMAKE_CURRENT_SOURCE_DIR}/check_loops.cmake)
