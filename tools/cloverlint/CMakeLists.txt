cmake_minimum_required(VERSION 3.20)
project(CloverLint LANGUAGES C CXX)

find_package(LLVM REQUIRED CONFIG)
find_package(Clang REQUIRED CONFIG)

add_executable(clover-lint main.cpp)
target_compile_features(clover-lint PRIVATE cxx_std_20)
target_include_directories(clover-lint SYSTEM PRIVATE
    ${LLVM_INCLUDE_DIRS} ${CLANG_INCLUDE_DIRS})
target_link_libraries(clover-lint PRIVATE clang-cpp LLVM)

# LibTooling otherwise looks for builtin headers relative to clover-lint.
execute_process(
    COMMAND "${LLVM_TOOLS_BINARY_DIR}/clang" -print-resource-dir
    OUTPUT_VARIABLE clang_resource_dir
    OUTPUT_STRIP_TRAILING_WHITESPACE
    COMMAND_ERROR_IS_FATAL ANY)
target_compile_definitions(clover-lint PRIVATE
    CLOVERLINT_RESOURCE_DIR="${clang_resource_dir}")
