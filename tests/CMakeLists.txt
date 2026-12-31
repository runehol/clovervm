include( CTest )

include(GoogleTest)

# Use the interpreter's own selection, including its ordinary-ABI fallback.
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
    message(STATUS "Skipping interpreter ABI probe: preserve_none is inactive")
elseif(CL_ARCH)
    add_executable(interpreter_abi_probe interpreter_abi_probe.cpp
        ${CL_ARCH}_interpreter_abi_probe.S
        "${PROJECT_SOURCE_DIR}/src/runtime/${CL_ARCH}_interpreter.S")
    add_dependencies(interpreter_abi_probe interpreter_offsets)
    target_include_directories(interpreter_abi_probe PRIVATE
        "${PROJECT_SOURCE_DIR}/src" "${PROJECT_BINARY_DIR}/src")
    target_link_libraries(interpreter_abi_probe PRIVATE project_options project_warnings
        absl::function_ref)
    target_compile_options(interpreter_abi_probe PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions>)
    set_target_properties(interpreter_abi_probe PROPERTIES
        CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES)

    add_test(NAME InterpreterABI COMMAND interpreter_abi_probe)
    set_tests_properties(InterpreterABI PROPERTIES LABELS "regular;full")
    if(NOT CMAKE_CROSSCOMPILING)
        add_custom_target(check_interpreter_abi ALL
            COMMAND interpreter_abi_probe
            COMMENT "Checking interpreter preserve_none registers and tail transfers"
            VERBATIM)
        add_dependencies(libclovervm_objects check_interpreter_abi)
    endif()
endif()

add_executable(test_clovervm)

set_target_properties(test_clovervm PROPERTIES
  CXX_STANDARD 20
  CXX_STANDARD_REQUIRED YES
  CXX_EXTENSIONS NO
)

enable_sanitizers(test_clovervm)

if(CLOVERVM_VERIFY_REMEMBERED_SETS)
    target_sources(test_clovervm PRIVATE test_gc_remembered_set_verifier.cpp)
endif()

target_sources(test_clovervm PRIVATE
	test_helpers.cpp
	gc_test_heap.h
	test_gc_mark_phase.cpp
	test_gc_minor_collection.cpp
	test_gc_remembered_set.cpp
	test_gc_write_barrier.cpp
	test_gc_evacuation_destinations.cpp
	test_gc_evacuation_sources.cpp
	test_gc_stable_spaces.cpp
	test_gc_evacuation_primitives.cpp
	test_gc_tracing_collector.cpp
	test_gc_real_layout_evacuation.cpp
	test_gc_no_exceptions.cpp
	test_gc_weak_repair.cpp
	test_codec.cpp
	test_incremental_codec.cpp
	test_codec_c.c
	test_bytes_iterator.cpp
	test_bytearray.cpp
	test_line_tab.cpp
	test_separator_search.cpp
	test_bigint.cpp
	test_bit_set_vector.cpp
	test_bytecode.cpp
	test_codegen.cpp
	test_exception_handling.cpp
	test_enumerate_zip.cpp
	test_expanded_call.cpp
	test_float.cpp
	test_num_parse.cpp
	test_hash.cpp
	test_heap.cpp
	test_heap_object_copy.cpp
	test_heap_object.cpp
	test_heap_reference_slot.cpp
	test_root.cpp
	test_persistent_roots.cpp
	test_published_roots.cpp
	test_vm_persistent_roots.cpp
	test_builtin_class_roots.cpp
	test_strong_reference_slots.cpp
	test_weak_reference_processing.cpp
	test_weakref.cpp
	test_import_system.cpp
	test_aarch64_assembler.cpp
	test_aarch64_allocation_constraints.cpp
	test_aarch64_link_register_preservation.cpp
	test_aarch64_transition.cpp
	test_code_cache.cpp
	test_jit_allocation_constraints.cpp
	test_jit_allocation_type.cpp
	jit_allocation_histories.cpp
	jit_allocation_reference.cpp
	jit_transfer_verifier.cpp
	jit_transfer_verifier.h
	test_jit_allocation_assignment.cpp
	test_jit_allocation_integration.cpp
	test_jit_allocation_numbering.cpp
	test_jit_allocation_scanner.cpp
	test_jit_allocation_state.cpp
	test_jit_allocation_packing.cpp
	test_jit_slice_coverage.cpp
	test_jit_allocation_overlap.cpp
	test_jit_allocation_place.cpp
	test_jit_allocation_requirements.cpp
	test_jit_allocation_split.cpp
	test_jit_allocation_problem.cpp
	test_jit_allocation_preferences.cpp
	test_jit_allocation_priority.cpp
	test_jit_allocation_placement_search.cpp
	test_jit_allocation_probe_order.cpp
	test_jit_allocation_publication.cpp
	test_jit_parallel_assignment_resolver.cpp
	test_jit_storage.cpp
	test_jit_tagged_value_facts.cpp
	test_transition_program.cpp
	test_transition_program_emitter.cpp
	test_transition_executor.cpp
	test_jit_bytecode_state.cpp
	test_jit_bytecode_temporary_liveness.cpp
	test_jit_block_fixed_point.cpp
	test_jit_block_order.cpp
	test_jit_block_parameter_join.cpp
	test_jit_cfg.cpp
	test_jit_cfg_materializer.cpp
	test_jit_core_bytecode_translator.cpp
	test_jit_core_ir_optimization.cpp
	test_jit_constant_folding.cpp
	test_jit_dead_code_elimination.cpp
	test_jit_equivalent_block_parameters.cpp
	test_jit_f64_box_simplification.cpp
	test_jit_frame_layout.cpp
	test_jit_graph_rewrites.cpp
	test_jit_code_object.cpp
	test_jit_reference_map_table.cpp
	test_jit_ir_print.cpp
	test_jit_side_exit_lowering.cpp
	test_jit_materializer_composition.cpp
	test_jit_materializer_resolver.cpp
	test_jit_transfer_schedule.cpp
	test_machine_address.cpp
	test_machine_code_emitter.cpp
	test_native_module_build.cpp
	test_extension_bytes.cpp
	test_clover_api.cpp
	test_file_io.cpp
	test_python_source_files.cpp
	test_result.cpp
	test_attr.cpp
	test_dict.cpp
	test_parser.cpp
	test_tokenizer.cpp
	test_interpreter.cpp
	test_list.cpp
	test_module_global.cpp
	test_module_object.cpp
	test_native_layout_descriptor.cpp
	test_shape.cpp
	test_scope.cpp
	test_heap_reclamation.cpp
	test_thread_state.cpp
	test_trusted_handler.cpp
	test_member.cpp
	test_typed_value.cpp
	test_unicode.cpp
	test_tuple.cpp
	)

set_source_files_properties(test_gc_no_exceptions.cpp PROPERTIES
	COMPILE_OPTIONS "-fno-exceptions")

add_subdirectory(gc_differential)
add_subdirectory(materializer_differential)
add_subdirectory(allocation_differential)

target_link_libraries(test_clovervm PRIVATE gtest_main)
target_link_libraries(test_clovervm PRIVATE libclovervm_objects)
target_link_libraries(test_clovervm PRIVATE project_options project_warnings)
clovervm_export_symbols(test_clovervm EXTENSION_API)
add_dependencies(test_clovervm clovervm
                             clovervm_native_module__binascii
                             clovervm_native_module__errno
                             clovervm_native_module__json
                             clovervm_native_module__math
                             clovervm_native_module__os
                             clovervm_native_module__struct_ieee
                             clovervm_native_module__tempfile
                             clovervm_native_module__zlib
                             clovervm_native_module__time)

set(CLOVERVM_TEST_EXTENSION_API_SYMBOLS
	"${CMAKE_CURRENT_BINARY_DIR}/clovervm_extension_api_symbols.txt")
clovervm_write_symbol_list("${CLOVERVM_TEST_EXTENSION_API_SYMBOLS}"
	EXTENSION_API)

clovervm_add_native_module(_test_native
	SOURCES
		native_modules/_test_native.c)
add_dependencies(test_clovervm clovervm_native_module__test_native)
clovervm_add_native_module(_test_native_missing_symbol
	SOURCES
		native_modules/_test_native_missing_symbol.c)
add_dependencies(test_clovervm
	clovervm_native_module__test_native_missing_symbol)
clovervm_add_native_module(_test_native_bad_value
	SOURCES
		native_modules/_test_native_bad_value.c)
add_dependencies(test_clovervm
	clovervm_native_module__test_native_bad_value)
clovervm_add_native_module(_test_native_fail_no_exception
	SOURCES
		native_modules/_test_native_fail_no_exception.c)
add_dependencies(test_clovervm
	clovervm_native_module__test_native_fail_no_exception)
clovervm_add_native_module(_test_native_success_with_exception
	SOURCES
		native_modules/_test_native_success_with_exception.c)
add_dependencies(test_clovervm
	clovervm_native_module__test_native_success_with_exception)

add_custom_target(check_native_module_linkage
	COMMAND ${CMAKE_COMMAND}
		-DMODULE_PATH=$<TARGET_FILE:clovervm_native_module__test_native>
		-DFORBIDDEN_LIBRARY=$<TARGET_FILE_NAME:libclovervm>
		-DALLOWED_UNDEFINED_SYMBOLS_FILE=${CLOVERVM_TEST_EXTENSION_API_SYMBOLS}
		-DNM=${CMAKE_NM}
		-DOBJDUMP=${CMAKE_OBJDUMP}
		-DPLATFORM_NAME=${CMAKE_SYSTEM_NAME}
		-P ${PROJECT_SOURCE_DIR}/cmake/CheckNativeModuleLinkage.cmake
	DEPENDS clovervm_native_module__test_native
	USES_TERMINAL
)

if(CL_ARCH)
	target_sources(test_clovervm PRIVATE test_native_stack.cpp)
endif()

if(CL_AARCH64)
	target_sources(test_clovervm PRIVATE test_aarch64_execution.cpp aarch64_test_entry.S)
endif()

if(APPLE AND CL_AARCH64)
	target_sources(test_clovervm PRIVATE test_map_jit.cpp)
endif()

# Heavy suites replay broad source fixtures with forced reclamation. Keep the
# source-level marker shared by GTest filtering and CTest labels, including
# parameterized suites whose instantiation prefix precedes the suite name.
set(CLOVERVM_HEAVY_TEST_FILTER "Heavy*.*:*/Heavy*.*")

gtest_discover_tests(test_clovervm
	WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
	DISCOVERY_MODE PRE_TEST
	TEST_FILTER "-${CLOVERVM_HEAVY_TEST_FILTER}"
	TEST_LIST clovervm_regular_tests
	PROPERTIES LABELS full)

gtest_discover_tests(test_clovervm
	WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
	DISCOVERY_MODE PRE_TEST
	TEST_FILTER "${CLOVERVM_HEAVY_TEST_FILTER}"
	TEST_LIST clovervm_full_only_tests
	PROPERTIES LABELS full)

# Older GoogleTest.cmake versions flatten list-valued discovery properties.
# Apply the regular label after discovery, outside that serialization path.
set_property(DIRECTORY APPEND PROPERTY TEST_INCLUDE_FILES
	"${CMAKE_CURRENT_SOURCE_DIR}/test_labels.cmake")

set(clovervm_cli_check_command
    "${CMAKE_COMMAND}"
    "-DRUNNER=$<TARGET_FILE:clovervm>"
    "-DTEST_DIR=${CMAKE_CURRENT_BINARY_DIR}/cli-check"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/check_clovervm_cli.cmake")
add_custom_target(check_clovervm_cli
    COMMAND ${clovervm_cli_check_command}
    DEPENDS clovervm clovervm_native_module__os clovervm_native_module__errno
    VERBATIM)
add_test(NAME CloverVMCLI COMMAND ${clovervm_cli_check_command})
set_tests_properties(CloverVMCLI PROPERTIES LABELS "regular;full")

function(add_clovervm_check target)
    # Keep more shards ready than Ninja can usually run at once.
    set(shard_count 80)
    math(EXPR last_shard "${shard_count} - 1")
    set(shards "")
    foreach(index RANGE "${last_shard}")
        set(shard "${target}_shard_${index}")
        set(dir "${CMAKE_CURRENT_BINARY_DIR}/${target}-shards/$<CONFIG>/${index}")
        add_custom_target(${shard}
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${dir}/tmp"
            COMMAND "${CMAKE_COMMAND}" -E env
                "TMPDIR=${dir}/tmp"
                "GTEST_TOTAL_SHARDS=${shard_count}"
                "GTEST_SHARD_INDEX=${index}"
                $<TARGET_FILE:test_clovervm> ${ARGN} --gtest_brief=1
                "--gtest_output=xml:${dir}/report.xml"
            DEPENDS test_clovervm
            COMMENT "Running ${target} GoogleTest shard ${index}"
            WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
            VERBATIM)
        list(APPEND shards "${shard}")
    endforeach()

    add_custom_target(${target}
        COMMAND clovervm -c "assert 1 + 2 == 3"
        DEPENDS ${shards} clovervm check_native_module_linkage check_gc_cpp
            check_clovervm_cli check_materializer_cpp
        WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
        VERBATIM)
endfunction()

add_clovervm_check(check "--gtest_filter=-${CLOVERVM_HEAVY_TEST_FILTER}")
add_clovervm_check(check-all)
