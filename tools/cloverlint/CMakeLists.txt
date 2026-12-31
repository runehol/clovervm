cmake_minimum_required(VERSION 3.24)
project(CloverLint LANGUAGES C CXX)

find_package(LLVM REQUIRED CONFIG)
find_package(Clang REQUIRED CONFIG)

add_library(cloverlint_analysis call_graph.cpp safepoint_analysis.cpp)
target_compile_features(cloverlint_analysis PUBLIC cxx_std_20)
target_include_directories(cloverlint_analysis PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

add_executable(clover-lint main.cpp collect_calls.cpp allocation_loop_analysis.cpp
    clover_types.cpp function_cfg.cpp scanner_coverage.cpp stale_value_analysis.cpp
    write_barrier_analysis.cpp)
target_compile_features(clover-lint PRIVATE cxx_std_20)
target_include_directories(clover-lint SYSTEM PRIVATE
    ${LLVM_INCLUDE_DIRS} ${CLANG_INCLUDE_DIRS})
target_link_libraries(clover-lint PRIVATE cloverlint_analysis clangTidyUtils clang-cpp LLVM)

# LibTooling otherwise looks for builtin headers relative to clover-lint.
execute_process(
    COMMAND "${LLVM_TOOLS_BINARY_DIR}/clang" -print-resource-dir
    OUTPUT_VARIABLE clang_resource_dir
    OUTPUT_STRIP_TRAILING_WHITESPACE
    COMMAND_ERROR_IS_FATAL ANY)
target_compile_definitions(clover-lint PRIVATE
    CLOVERLINT_RESOURCE_DIR="${clang_resource_dir}")

include(CTest)
if(BUILD_TESTING)
    add_subdirectory(tests)
endif()
