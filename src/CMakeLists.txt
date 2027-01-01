find_package(Threads)

if(APPLE)
    set(CL_VIRTUAL_MEMORY_SOURCE platform/virtual_memory_mach.cpp)
elseif(UNIX)
    set(CL_VIRTUAL_MEMORY_SOURCE platform/virtual_memory_posix.cpp)
endif()

if(UNIX)
    set(CL_FILE_IO_PLATFORM_SOURCE platform/file_io_posix.cpp)
else()
    message(FATAL_ERROR "FileIO currently requires a POSIX platform")
endif()

set(CL_TRUSTED_BUILTINS_FILE "${CMAKE_CURRENT_SOURCE_DIR}/bootstrap/builtin_implementations.py")
set(CL_TRUSTED_SYS_FILE "${CMAKE_CURRENT_SOURCE_DIR}/bootstrap/sys.py")
set(CL_TRUSTED_TEXTIO_FILE "${CL_STDLIB_DIR}/_textio.py")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${CL_TRUSTED_BUILTINS_FILE}"
    "${CL_TRUSTED_SYS_FILE}"
    "${CL_TRUSTED_TEXTIO_FILE}")
file(READ "${CL_TRUSTED_BUILTINS_FILE}" CL_TRUSTED_BUILTIN_SOURCE)
file(READ "${CL_TRUSTED_SYS_FILE}" CL_TRUSTED_SYS_SOURCE)
file(READ "${CL_TRUSTED_TEXTIO_FILE}" CL_TRUSTED_TEXTIO_SOURCE)
configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/bootstrap/builtins.inc.in"
    "${CMAKE_CURRENT_BINARY_DIR}/builtins.inc"
    @ONLY)

configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/bootstrap/build_config.h.in"
    "${CMAKE_CURRENT_BINARY_DIR}/build_config.h"
    @ONLY)

add_library(interpreter_layout OBJECT runtime/interpreter_offsets.cpp)
set_target_properties(interpreter_layout PROPERTIES INTERPROCEDURAL_OPTIMIZATION OFF)
target_include_directories(interpreter_layout PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/include")
target_link_libraries(interpreter_layout PRIVATE project_options project_warnings
    absl::function_ref absl::inlined_vector absl::flat_hash_map)
set(offset_header "${CMAKE_CURRENT_BINARY_DIR}/interpreter_offsets.h")
add_custom_command(OUTPUT "${offset_header}"
    COMMAND "${CMAKE_COMMAND}" "-DOBJECT=$<TARGET_OBJECTS:interpreter_layout>"
            "-DOUTPUT=${offset_header}" -P "${PROJECT_SOURCE_DIR}/cmake/InterpreterOffsets.cmake"
    DEPENDS interpreter_layout $<TARGET_OBJECTS:interpreter_layout>
            "${PROJECT_SOURCE_DIR}/cmake/InterpreterOffsets.cmake"
    VERBATIM)
add_custom_target(interpreter_offsets DEPENDS "${offset_header}")

add_library(libclovervm_objects OBJECT
    "${offset_header}"
    gc/graph_marker.h
    gc/remembered_set.cpp
    gc/remembered_set.h
    gc/write_barrier.cpp
    gc/write_barrier.h
    gc/collection_observer.h
    gc/collection_policy.cpp
    gc/collection_policy.h
    gc/collection_statistics.h
    gc/tracing_collector.h
    gc/weak_repair.h
    gc/clover_heap_adapter.h
    gc/evacuation_destinations.cpp
    gc/evacuation_destinations.h
    gc/evacuation_sources.cpp
    gc/evacuation_sources.h
    gc/stable_spaces.cpp
    gc/stable_spaces.h
    codecs/codec.cpp
    codecs/codec.h
    codecs/incremental_codec.cpp
    codecs/incremental_codec.h
    ${CL_FILE_IO_PLATFORM_SOURCE}
    ${CL_VIRTUAL_MEMORY_SOURCE}
    platform/virtual_memory.h
    object_model/attr.cpp
    object_model/attr.h
    object_model/attribute_cache.h
    object_model/attribute_descriptor.h
    compiler/ast.h
    compiler/ast_print.h
    compiler/ast_validation.cpp
    compiler/ast_validation.h
    object_model/builtin_class_registry.h
    bytecode/bytecode.h
    bytecode/bytecode_decoder.cpp
    bytecode/bytecode_decoder.h
    bytecode/bytecode_instruction.cpp
    bytecode/bytecode_instruction.h
    bytecode/bytecode_operands.h
    api/clover_api.cpp
    "${CMAKE_SOURCE_DIR}/include/clovervm/clovervm.h"
    "${CMAKE_SOURCE_DIR}/include/clovervm/native_module.h"
    bytecode/code_object.cpp
    bytecode/code_object.h
    bytecode/code_object_strong_slots.h
    bytecode/inline_cache_slots.h
    bytecode/code_object_builder.cpp
    bytecode/code_object_builder.h
    bytecode/code_object_print.h
    object_model/class_object.cpp
    object_model/class_object.h
    object_model/constructor_thunk.cpp
    object_model/constructor_thunk.h
    compiler/codegen.cpp
    compiler/codegen.h
    compiler/codegen_scope_analysis.cpp
    compiler/codegen_scope_analysis.h
    compiler/compilation_unit.h
    builtin_types/bigint.cpp
    builtin_types/bigint.h
    builtin_types/bytearray.cpp
    builtin_types/bytearray.h
    builtin_types/text_codec.cpp
    builtin_types/text_codec.h
    builtin_types/bytes.cpp
    builtin_types/bytes.h
    builtin_types/dict.cpp
    builtin_types/dict.h
    builtin_types/dict_view.cpp
    builtin_types/dict_view.h
    builtin_types/ellipsis_type.cpp
    builtin_types/ellipsis_type.h
    api/extension_api.cpp
    api/extension_handle.cpp
    api/extension_handle.h
    api/native_module_api.cpp
    api/native_module_api_internal.h
    runtime/exception_handling.h
    runtime/unicode_error.cpp
    runtime/unicode_error.h
    runtime/os_error.cpp
    runtime/os_error.h
    runtime/exception_object.cpp
    runtime/exception_object.h
    runtime/system_exit.cpp
    runtime/system_exit.h
    runtime/exception_propagation.h
    runtime/call_target.cpp
    runtime/call_target.h
    runtime/expanded_call.cpp
    runtime/expanded_call.h
    runtime/gc_module.cpp
    runtime/gc_module.h
    runtime/fatal.cpp
    runtime/fatal.h
    util/bit_set_vector.h
    util/compiler.h
    util/result.h
    builtin_types/enumerate.cpp
    builtin_types/enumerate.h
    builtin_types/property.cpp
    builtin_types/property.h
    builtin_types/zip.cpp
    builtin_types/zip.h
    builtin_types/io_base.cpp
    builtin_types/io_base.h
    builtin_types/file_io.cpp
    builtin_types/file_io.h
    builtin_types/random_engine.cpp
    builtin_types/random_engine.h
    builtin_types/weak_reference.cpp
    builtin_types/weak_reference.h
    platform/file_io.h
    builtin_types/float.cpp
    builtin_types/float.h
    builtin_types/num_parse.cpp
    builtin_types/num_parse.h
    builtin_types/num_parse_unicode.inc
    builtin_types/hash.cpp
    builtin_types/hash.h
    object_model/cell.cpp
    object_model/cell.h
    object_model/bound_method.cpp
    object_model/class_method.cpp
    object_model/static_method.cpp
    object_model/function.cpp
    object_model/function.h
    memory/slab_pool.cpp
    memory/slab_pool.h
    memory/heap_constants.h
    memory/heap_construction.h
    object_model/heap_object.h
    object_model/instance.cpp
    object_model/instance.h
    builtin_types/int.cpp
    builtin_types/int.h
    builtin_types/intern_store.h
    import_system/import_system.cpp
    import_system/import_system.h
    jit/aarch64_assembler.cpp
    jit/aarch64_assembler.h
    jit/aarch64_allocation_constraints.cpp
    jit/aarch64_allocation_constraints.h
    jit/aarch64_calling_convention.h
    jit/aarch64_cfg_emitter.cpp
    jit/aarch64_cfg_emitter.h
    jit/aarch64_backend.cpp
    jit/aarch64_stubs.cpp
    jit/aarch64_backend.h
    jit/aarch64_jit_entry.cpp
    jit/aarch64_jit_entry.h
    jit/aarch64_jit_registers.h
    jit/aarch64_transition.cpp
    jit/aarch64_transition.h
    jit/allocation_constraints.cpp
    jit/allocation_constraints.h
    jit/frame_layout.cpp
    jit/frame_layout.h
    jit/physical_location.h
    jit/resolved_location.h
    jit/reference_map.h
    jit/allocation_target.h
    jit/regalloc/allocation_state.cpp
    jit/regalloc/allocation_state.h
    jit/regalloc/allocator.cpp
    jit/regalloc/allocator.h
    jit/regalloc/assignment.cpp
    jit/regalloc/assignment.h
    jit/regalloc/frequency.h
    jit/regalloc/live_range_scanner.cpp
    jit/regalloc/live_range_scanner.h
    jit/regalloc/numbering.h
    jit/regalloc/packing.cpp
    jit/regalloc/packing.h
    jit/regalloc/coverage.cpp
    jit/regalloc/coverage.h
    jit/regalloc/occupancy.h
    jit/regalloc/overlap.h
    jit/regalloc/place.cpp
    jit/regalloc/place.h
    jit/regalloc/preferences.cpp
    jit/regalloc/preferences.h
    jit/regalloc/problem.cpp
    jit/regalloc/problem.h
    jit/regalloc/publication.cpp
    jit/regalloc/publication.h
    jit/regalloc/reference_map_site.h
    jit/regalloc/priority.cpp
    jit/regalloc/priority.h
    jit/regalloc/placement_search.cpp
    jit/regalloc/placement_search.h
    jit/regalloc/probe_order.cpp
    jit/regalloc/probe_order.h
    jit/regalloc/requirements.cpp
    jit/regalloc/requirements.h
    jit/regalloc/slice_bounds.h
    jit/regalloc/split.cpp
    jit/regalloc/split.h
    jit/regalloc/split_strategy.cpp
    jit/regalloc/split_strategy.h
    jit/allocation_type.h
    jit/block_fixed_point.h
    jit/block_id.h
    jit/block_order.cpp
    jit/block_order.h
    jit/block_parameter_join.cpp
    jit/block_parameter_join.h
    jit/bytecode_temporary_liveness.cpp
    jit/bytecode_temporary_liveness.h
    jit/cfg_verifier.cpp
    jit/cfg_materializer.cpp
    jit/cfg_verifier.h
    jit/compilation_storage.cpp
    jit/compilation_storage.h
    jit/compilation_session.cpp
    jit/compilation_session.h
    jit/constant_folding.cpp
    jit/constant_folding.h
    jit/control_flow_graph.cpp
    jit/control_flow_graph.h
    jit/control_flow_graph_id.h
    jit/core_bytecode_translator.cpp
    jit/core_bytecode_translator.h
    jit/core_ir_optimization.cpp
    jit/core_ir_optimization.h
    jit/dead_code_elimination.cpp
    jit/dead_code_elimination.h
    jit/deduplicating_queue.h
    jit/emission_assignments.h
    jit/equivalent_block_parameters.cpp
    jit/equivalent_block_parameters.h
    jit/f64_box_simplification.cpp
    jit/f64_box_simplification.h
    jit/tagged_value_fact_analysis.cpp
    jit/tagged_value_fact_analysis.h
    jit/tagged_value_guard_simplification.cpp
    jit/tagged_value_guard_simplification.h
    jit/graph_builder.cpp
    jit/graph_builder.h
    jit/graph_queries.cpp
    jit/graph_queries.h
    jit/graph_rewriter.cpp
    jit/graph_rewriter.h
    jit/code_cache.cpp
    jit/code_cache.h
    jit/instruction.cpp
    jit/instruction.h
    jit/instruction_id.h
    jit/instruction_reconstruction.h
    jit/instruction_traversal.h
    jit/ir_print.cpp
    jit/ir_print.h
    jit/instruction_operand_table.cpp
    jit/instruction_operand_table.h
    jit/jit_config.h
    jit/jit_compilation_error.h
    jit/jit_compiler.cpp
    jit/jit_compiler.h
    jit/jit_code_object.cpp
    jit/jit_code_object.h
    jit/code_cache_types.h
    jit/machine_code_emitter.h
    jit/machine_ssa_lowering.cpp
    jit/machine_ssa_lowering.h
    jit/platform_code_memory.h
    jit/physical_register.cpp
    jit/physical_register.h
    jit/preferred_code_memory.cpp
    jit/register_allocation_error.h
    jit/register_transfer_schedule.cpp
    jit/register_transfer_schedule.h
    jit/side_exit_binding.h
    jit/side_exit_region.cpp
    jit/side_exit_region.h
    jit/side_exit_region_id.h
    jit/standard_code_memory.cpp
    jit/standard_code_memory.h
    jit/materializer_composition.cpp
    jit/materializer_composition.h
    jit/materializer_resolver.cpp
    jit/materializer_resolver.h
    jit/transfer_schedule.h
    jit/transition_executor.cpp
    jit/transition_executor.h
    jit/transition_program.cpp
    jit/transition_program.h
    jit/transition_program_emitter.cpp
    jit/transition_program_emitter.h
    jit/use_lists.cpp
    jit/use_lists.h
    runtime/interpreter.cpp
    runtime/interpreter.h
    runtime/machine_address.h
    runtime/machine_address_internal.h
    runtime/native_stack.h
    runtime/reference_map_table.cpp
    runtime/reference_map_table.h
    builtin_types/bool.cpp
    builtin_types/bool.h
    bootstrap/builtins.cpp
    bootstrap/builtins.h
    bootstrap/builtin_implementations.py
    bootstrap/builtins.inc.in
    bootstrap/sys.py
    compiler/parser.cpp
    compiler/parser.h
    builtin_types/range_iterator.cpp
    builtin_types/range_iterator.h
    cli/repl.cpp
    cli/repl.h
    runtime/method_call.h
    runtime/runtime_helpers.h
    memory/managed_frame_roots.h
    memory/borrowed_fwd.h
    memory/root.h
    object_model/shape.cpp
    object_model/shape.h
    object_model/slot_dict.cpp
    object_model/slot_dict.h
    builtin_types/slice.cpp
    builtin_types/slice.h
    compiler/source_text.cpp
    compiler/source_text.h
    compiler/token.cpp
    compiler/token.h
    compiler/token_print.h
    compiler/tokenizer.h
    builtin_types/tuple.cpp
    builtin_types/tuple.h
    builtin_types/string_iterator.cpp
    builtin_types/string_iterator.h
    builtin_types/tuple_iterator.cpp
    builtin_types/tuple_iterator.h
    builtin_types/unicode.cpp
    builtin_types/unicode.h
    runtime/virtual_machine.cpp
    runtime/virtual_machine.h
    builtin_types/list.cpp
    builtin_types/list.h
    builtin_types/list_iterator.cpp
    builtin_types/list_iterator.h
    builtin_types/module_object.cpp
    builtin_types/module_object.h
    builtin_types/module_loader_object.cpp
    builtin_types/module_loader_object.h
    import_system/module_finder.cpp
    import_system/module_finder.h
    builtin_types/module_spec_object.cpp
    builtin_types/module_spec_object.h
    import_system/module_global_cache.h
    import_system/native_extension_loader.cpp
    import_system/native_extension_loader.h
    import_system/native_extension_loader_internal.h
    import_system/native_extension_loader_posix.cpp
    import_system/module_global.cpp
    import_system/module_global.h
    import_system/module_global_descriptor.h
    object_model/native_function.cpp
    object_model/native_function.h
    memory/native_layout_declarations.h
    memory/native_layout_descriptor.cpp
    memory/native_layout_descriptor.h
    memory/native_layout_id.h
    memory/native_layout_registry.h
    memory/native_layout_types.h
    builtin_types/none_type.cpp
    builtin_types/none_type.h
    builtin_types/not_implemented_type.cpp
    builtin_types/not_implemented_type.h
    object_model/object.cpp
    object_model/object.h
    object_model/overflow_slots.cpp
    object_model/overflow_slots.h
    object_model/member.h
    runtime/operator_dispatch.h
    runtime/operator_walk.cpp
    runtime/operator_walk.h
    runtime/protocol_helper_functions.cpp
    runtime/protocol_helper_functions.h
    compiler/scope.cpp
    compiler/scope.h
    object_model/shape_descriptor.h
    memory/safepoint_requests.h
    memory/slab_allocator.cpp
    memory/slab_allocator.h
    memory/slab_bitmap.h
    memory/allocation_pressure.h
    memory/stable_heap.cpp
    memory/stable_heap.h
    memory/stable_size_class.cpp
    memory/stable_size_class.h
    memory/bump_cursor.h
    memory/bump_heap.cpp
    memory/bump_heap.h
    memory/heap_object_copy.cpp
    memory/heap_object_copy.h
    api/clover_entry.cpp
    api/clover_entry.h
    builtin_types/str.cpp
    builtin_types/str.h
    builtin_types/str_percent_format.cpp
    builtin_types/str_percent_format.h
    runtime/thread_state.cpp
    runtime/thread_state.h
    object_model/typed_value.cpp
    object_model/typed_value.h
    compiler/tokenizer.cpp
    object_model/validity_cell.h
    object_model/value.h
    object_model/value_string.cpp
    object_model/value_string.h
    builtin_types/string_builder.cpp
    builtin_types/string_builder.h
    object_model/vm_array_backing.h
    object_model/vm_array.h
    object_model/weak_validity_cell_array.cpp
    object_model/weak_validity_cell_array.h
)

if(CLOVERVM_VERIFY_REMEMBERED_SETS)
    target_sources(libclovervm_objects PRIVATE
        gc/remembered_set_verifier.cpp
        gc/remembered_set_verifier.h)
endif()

if(CL_ARCH)
    target_sources(libclovervm_objects PRIVATE runtime/${CL_ARCH}_interpreter.S)
    set_property(SOURCE bytecode/code_object_builder.cpp APPEND PROPERTY
        COMPILE_DEFINITIONS CL_HAS_INTERPRETER_STUBS)
endif()

if(CL_AARCH64)
    target_sources(libclovervm_objects PRIVATE runtime/aarch64_strip_return_pc.S)
endif()

if(APPLE AND CL_AARCH64)
    target_sources(libclovervm_objects PRIVATE
        jit/map_jit_code_memory.cpp
        jit/map_jit_code_memory.h)

    if(CMAKE_CXX_COMPILER_ID STREQUAL "AppleClang")
        # Keep hot element stores and slice copies inline. The machine
        # outliner can turn a few instructions into calls on every iteration.
        set_property(SOURCE
            builtin_types/bytes.cpp
            builtin_types/dict.cpp
            builtin_types/list.cpp
            builtin_types/str.cpp
            APPEND PROPERTY COMPILE_OPTIONS "$<$<CONFIG:Release>:-mno-outline>")
    endif()
endif()

if(CL_AARCH64)
    target_sources(libclovervm_objects PRIVATE jit/aarch64_jit_entry.S)
endif()

add_library(libclovervm SHARED)
target_link_libraries(libclovervm PRIVATE libclovervm_objects)

set_target_properties(libclovervm_objects PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN YES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED YES
    CXX_EXTENSIONS NO
)

set_target_properties(libclovervm PROPERTIES
    OUTPUT_NAME clovervm
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED YES
    CXX_EXTENSIONS NO
)

# add project sources to include path
target_include_directories(
    libclovervm_objects PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/")
target_include_directories(
    libclovervm_objects PUBLIC "${CMAKE_CURRENT_BINARY_DIR}/")
target_include_directories(
    libclovervm_objects PUBLIC "${CMAKE_SOURCE_DIR}/include")
target_link_libraries(
    libclovervm_objects PRIVATE project_options project_warnings
                               FastFloat::fast_float simdutf::simdutf ctre::ctre)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|AppleClang|GNU")
    target_compile_options(libclovervm_objects PRIVATE -fno-exceptions)
else()
    message(FATAL_ERROR
        "libclovervm no-exceptions build is not configured for this compiler")
endif()
target_compile_definitions(libclovervm_objects
    PRIVATE CLOVERVM_BUILDING_SHARED)
target_link_libraries(
    libclovervm_objects PUBLIC absl::btree absl::inlined_vector
                              absl::flat_hash_map absl::flat_hash_set
                              absl::function_ref)
target_link_libraries(libclovervm_objects PUBLIC fmt::fmt)
target_link_libraries(libclovervm_objects PUBLIC ${CMAKE_DL_LIBS})

target_include_directories(libclovervm PUBLIC "${CMAKE_SOURCE_DIR}/include")

clovervm_export_symbols(libclovervm EMBEDDER_API EXTENSION_API)

add_executable(clovervm
    cli/clovervm.cpp
)

add_executable(clovervm-jit-dump
    cli/jit_dump.cpp
)

set_target_properties(clovervm PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED YES
    CXX_EXTENSIONS NO
)

set_target_properties(clovervm-jit-dump PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED YES
    CXX_EXTENSIONS NO
)

target_link_libraries(clovervm PRIVATE ${CMAKE_THREAD_LIBS_INIT})
target_link_libraries(clovervm PRIVATE project_options project_warnings)
target_link_libraries(clovervm PRIVATE cxxopts::cxxopts)
target_link_libraries(clovervm PRIVATE libclovervm)
target_include_directories(clovervm PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_include_directories(clovervm PRIVATE "${CMAKE_SOURCE_DIR}/include")
add_dependencies(clovervm clovervm_native_module__errno
                          clovervm_native_module__json
                          clovervm_native_module__math
                          clovervm_native_module__os
                          clovervm_native_module__struct_ieee
                          clovervm_native_module__tempfile
                          clovervm_native_module__zlib
                          clovervm_native_module__time)

target_link_libraries(clovervm-jit-dump PRIVATE ${CMAKE_THREAD_LIBS_INIT})
target_link_libraries(
    clovervm-jit-dump PRIVATE project_options project_warnings)
target_link_libraries(clovervm-jit-dump PRIVATE cxxopts::cxxopts)
target_link_libraries(clovervm-jit-dump PRIVATE libclovervm_objects)
add_dependencies(clovervm-jit-dump clovervm_native_module__json
                                   clovervm_native_module__math
                                   clovervm_native_module__time)

install(TARGETS clovervm DESTINATION bin)
install(FILES "${PROJECT_SOURCE_DIR}/dependencies/mt19937-LICENSE"
        DESTINATION share/licenses/clovervm)

enable_sanitizers(clovervm)
enable_sanitizers(clovervm-jit-dump)
