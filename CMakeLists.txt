
# Preamble
cmake_minimum_required (VERSION 3.13)
project (clovervm LANGUAGES CXX C ASM)

set(CLOVERVM_VERSION "0.0.0")
set(CLOVERVM_SYS_VERSION "${CLOVERVM_VERSION} (clovervm)")

# Project wide setup

set (CMAKE_CXX_STANDARD 20)
set (CMAKE_CXX_STANDARD_REQUIRED ON)
set (CMAKE_CXX_EXTENSIONS OFF)

include(cmake/StandardProjectSettings.cmake)
include(cmake/Architecture.cmake)

# Native entry stubs expect the interpreter's preserve_none register layout.
if(CL_ARCH)
    include(CheckCXXSourceCompiles)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${PROJECT_SOURCE_DIR}/src/util/compiler.h")
    # Re-evaluate when a reconfigure changes compiler flags or the header.
    unset(CLOVERVM_USES_PRESERVE_NONE CACHE)
    check_cxx_source_compiles("
        #include \"${PROJECT_SOURCE_DIR}/src/util/compiler.h\"
        #define STRINGIFY_IMPL(x) #x
        #define STRINGIFY(x) STRINGIFY_IMPL(x)
        static_assert(sizeof(STRINGIFY(PRESERVE_NONE)) > 1);
        int main() { return 0; }
    " CLOVERVM_USES_PRESERVE_NONE)
    if(NOT CLOVERVM_USES_PRESERVE_NONE)
        message(FATAL_ERROR
            "CloverVM's ${CL_ARCH} interpreter requires a C++ compiler with "
            "preserve_none enabled. The native stubs cannot use the ordinary ABI.")
    endif()
endif()

# Link this 'library' to set the c++ standard / compile-time options requested
add_library(project_options INTERFACE)
target_compile_features(project_options INTERFACE c_std_11 cxx_std_20)
# Safepoints in callbacks must walk through C modules and C++ handlers.
target_compile_options(project_options INTERFACE
    $<$<COMPILE_LANGUAGE:C>:-fno-omit-frame-pointer>
    $<$<COMPILE_LANGUAGE:CXX>:-fno-omit-frame-pointer>)

# Pure tail dispatch needs no record. Keep Clang from pushing and popping
# RBP on x86-64 handlers that cannot suspend inside a native call.
if(CL_X86_64 AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    target_compile_options(project_options INTERFACE
        $<$<COMPILE_LANGUAGE:CXX>:-momit-leaf-frame-pointer>)
endif()

# Link this 'library' to use the warnings specified in CompilerWarnings.cmake
add_library(project_warnings INTERFACE)

# standard compiler warnings
include(cmake/CompilerWarnings.cmake)
set_project_warnings(project_warnings)

# sanitizer options if supported by compiler
include(cmake/Sanitizers.cmake)
enable_sanitizers(project_options)

# enable doxygen
include(cmake/Doxygen.cmake)
enable_doxygen()

# allow for static analysis options
include(cmake/StaticAnalyzers.cmake)

set(CL_STDLIB_DIR "${CMAKE_SOURCE_DIR}/stdlib")
set(CL_BUILD_STDLIB_DIR "${CMAKE_BINARY_DIR}/stdlib")
include(cmake/CloverExports.cmake)
include(cmake/CloverNativeModules.cmake)





# Main targets built by this project

option(CLOVERVM_BUILD_BENCHMARK
       "Build the benchmark binary as part of the default target" ON)
option(CLOVERVM_ENABLE_JIT
       "Enable JIT compilation during ordinary program execution" OFF)
option(CLOVERVM_VERIFY_REMEMBERED_SETS
       "Verify reachable generational edges before collection" OFF)

if(CLOVERVM_ENABLE_JIT AND NOT CL_AARCH64)
    message(FATAL_ERROR
            "CLOVERVM_ENABLE_JIT requires a native AArch64 target")
endif()

if(CLOVERVM_ENABLE_JIT)
    set(CL_JIT_TIERING_ENABLED 1)
else()
    set(CL_JIT_TIERING_ENABLED 0)
endif()

add_subdirectory(src)
add_subdirectory(stdlib)

# Things typically only needed if we are the top level project
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    enable_testing()
	# Externally provided content
	add_subdirectory(dependencies)
    add_subdirectory(tests)
    if(CLOVERVM_BUILD_BENCHMARK)
        if(NOT TARGET benchmark::benchmark)
            message(FATAL_ERROR
                    "CLOVERVM_BUILD_BENCHMARK requires benchmark::benchmark. "
                    "Enable CLOVERVM_BUILD_BENCHMARK_DEPS or provide the target "
                    "before adding benchmark/.")
        endif()
        add_subdirectory(benchmark)
    endif()

endif()
