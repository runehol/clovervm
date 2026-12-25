add_library(allocator_format OBJECT export.cpp format.cpp format.h placement.cpp placement.h)
target_link_libraries(allocator_format PRIVATE
    libclovervm_objects nlohmann_json::nlohmann_json project_options project_warnings)
enable_sanitizers(allocator_format)

target_sources(test_clovervm PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/test_format.cpp")
target_link_libraries(test_clovervm PRIVATE allocator_format nlohmann_json::nlohmann_json)

add_executable(allocator_cpp main.cpp)
target_link_libraries(allocator_cpp PRIVATE
    allocator_format libclovervm_objects nlohmann_json::nlohmann_json
    project_options project_warnings)
enable_sanitizers(allocator_cpp)
