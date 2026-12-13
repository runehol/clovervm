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
add_test(NAME Driver.InvalidSource COMMAND clover-lint -p invalid)
set_tests_properties(Driver.MissingDatabase Driver.UnknownFile Driver.InvalidSource
    PROPERTIES WILL_FAIL TRUE)
add_custom_target(check
    COMMAND ${CMAKE_CTEST_COMMAND} --output-on-failure
    DEPENDS cloverlint_tests clover-lint
    WORKING_DIRECTORY ${PROJECT_BINARY_DIR}
    USES_TERMINAL)
