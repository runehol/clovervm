add_library(materializer_format OBJECT format.cpp format.h verification.cpp verification.h)
target_link_libraries(materializer_format PRIVATE
    libclovervm_objects nlohmann_json::nlohmann_json project_options project_warnings)
enable_sanitizers(materializer_format)

target_sources(test_clovervm PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/test_format.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/test_verification.cpp")
target_link_libraries(test_clovervm PRIVATE materializer_format)

add_library(materializer_runner OBJECT runner.cpp runner.h projection.cpp)
target_link_libraries(materializer_runner PRIVATE
    libclovervm_objects nlohmann_json::nlohmann_json project_options project_warnings)
enable_sanitizers(materializer_runner)

target_sources(test_clovervm PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/test_runner.cpp")
target_link_libraries(test_clovervm PRIVATE materializer_runner nlohmann_json::nlohmann_json)

add_executable(materializer_cpp main.cpp)
target_link_libraries(materializer_cpp PRIVATE
    materializer_format materializer_runner libclovervm_objects
    project_options project_warnings)
enable_sanitizers(materializer_cpp)

set(materializer_check_command
    "${CMAKE_COMMAND}"
    "-DRUNNER=$<TARGET_FILE:materializer_cpp>"
    "-DFIXTURE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    "-DTEST_DIR=${CMAKE_CURRENT_BINARY_DIR}/cli-check"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/check_cli.cmake")
add_custom_target(check_materializer_cpp
    COMMAND ${materializer_check_command}
    DEPENDS materializer_cpp
    VERBATIM)
add_test(NAME MaterializerCLI COMMAND ${materializer_check_command})
set_tests_properties(MaterializerCLI PROPERTIES LABELS "regular;full")
