add_library(materializer_format OBJECT format.cpp format.h)
target_link_libraries(materializer_format PRIVATE
    libclovervm_objects nlohmann_json::nlohmann_json project_options project_warnings)
enable_sanitizers(materializer_format)

target_sources(test_clovervm PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/test_format.cpp")
target_link_libraries(test_clovervm PRIVATE materializer_format)

add_library(materializer_runner OBJECT runner.cpp runner.h)
target_link_libraries(materializer_runner PRIVATE
    libclovervm_objects project_options project_warnings)
enable_sanitizers(materializer_runner)

target_sources(test_clovervm PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/test_runner.cpp")
target_link_libraries(test_clovervm PRIVATE materializer_runner)
