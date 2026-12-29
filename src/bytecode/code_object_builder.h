#ifndef CL_CODE_OBJECT_BUILDER_H
#define CL_CODE_OBJECT_BUILDER_H

#include "bytecode/code_object.h"
#include "gc/write_barrier.h"
#include "object_model/typed_value.h"
#include "runtime/thread_state.h"
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <unordered_map>
#include <utility>
#include <vector>

namespace cl
{
    class CodeObjectBuilder;
    class ExceptionTableRangeSuspension;
    class Function;
    class Tuple;

    enum class JumpOn : uint8_t
    {
        False,
        True,
    };

    enum class JumpKind : uint8_t
    {
        Forward,
        Loop,
    };

    enum class JumpRelocationKind : uint8_t
    {
        BytecodeRelativeI16,
        ExceptionTableStartAbsoluteU32,
        ExceptionTableEndAbsoluteU32,
        ExceptionTableHandlerAbsoluteU32,
    };

    struct JumpRelocation
    {
        JumpRelocationKind kind;
        uint32_t index;
    };

    enum class RegisterAlignment : uint8_t
    {
        None,
        CallFrame,
        MethodCallFrame,  // Align the receiver slot at the second register.
    };

    class JumpTarget
    {
    public:
        JumpTarget(CodeObjectBuilder *_builder) : builder(_builder), target(-1)
        {
        }

        JumpTarget(const JumpTarget &) = delete;
        JumpTarget &operator=(const JumpTarget &) = delete;

        ~JumpTarget();

        Expected<void> resolve();

        Expected<void> add_relocation(uint32_t pos);
        Expected<void>
        add_bytecode_relative_i16_relocation(uint32_t operand_offset);
        Expected<void>
        add_exception_table_start_absolute_u32_relocation(uint32_t entry_idx);
        Expected<void>
        add_exception_table_end_absolute_u32_relocation(uint32_t entry_idx);
        Expected<void>
        add_exception_table_handler_absolute_u32_relocation(uint32_t entry_idx);

    private:
        Expected<void> add_relocation(JumpRelocation relocation);
        Expected<void> resolve_relocation(JumpRelocation relocation);

        CodeObjectBuilder *builder;
        int32_t target;
        std::vector<JumpRelocation> unresolved_relocations;
    };

    class ExceptionTableRangeBuilder
    {
    public:
        ExceptionTableRangeBuilder(CodeObjectBuilder *_builder,
                                   JumpTarget &_handler_target);

        ExceptionTableRangeBuilder(const ExceptionTableRangeBuilder &) = delete;
        ExceptionTableRangeBuilder &
        operator=(const ExceptionTableRangeBuilder &) = delete;

        ~ExceptionTableRangeBuilder();

        void close();
        ExceptionTableRangeSuspension suspend();

    private:
        friend class ExceptionTableRangeSuspension;

        void close_segment();
        void suspend_segment();
        void resume_segment();

        CodeObjectBuilder *builder;
        JumpTarget &handler_target;
        uint32_t start_pc;
        bool closed = false;
        bool suspended = false;
    };

    class ExceptionTableRangeSuspension
    {
    public:
        explicit ExceptionTableRangeSuspension(
            ExceptionTableRangeBuilder &range);

        ExceptionTableRangeSuspension(
            ExceptionTableRangeSuspension &&other) noexcept;
        ExceptionTableRangeSuspension &
        operator=(ExceptionTableRangeSuspension &&other) noexcept;

        ExceptionTableRangeSuspension(const ExceptionTableRangeSuspension &) =
            delete;
        ExceptionTableRangeSuspension &
        operator=(const ExceptionTableRangeSuspension &) = delete;

        ~ExceptionTableRangeSuspension();

    private:
        ExceptionTableRangeBuilder *range;
    };

    class CodeObjectBuilder
    {
    public:
        struct RegisterReservation
        {
            RegisterIndex allocated_reg = 0;
            uint32_t allocated_n_regs = 0;
            RegisterIndex semantic_reg = 0;
        };

        class TemporaryReg
        {
        public:
            TemporaryReg(
                CodeObjectBuilder &_builder, uint32_t _n_regs = 1,
                RegisterAlignment _alignment = RegisterAlignment::None);

            TemporaryReg(const TemporaryReg &) = delete;
            TemporaryReg &operator=(const TemporaryReg &) = delete;

            TemporaryReg(TemporaryReg &&other) noexcept;
            TemporaryReg &operator=(TemporaryReg &&other) = delete;

            ~TemporaryReg();

            RegisterIndex operator[](size_t index) const
            {
                assert(index < n_regs);
                return reservation.semantic_reg + RegisterIndex(index);
            }

        private:
            CodeObjectBuilder *builder;
            uint32_t n_regs;
            RegisterReservation reservation;
        };

        CodeObjectBuilder(ThreadState *thread,
                          const CompilationUnit *compilation_unit,
                          TValue<ModuleObject> defining_module,
                          Scope *local_scope, TValue<String> name,
                          uint32_t entry_source_offset = 0);
        CodeObjectBuilder(VirtualMachine *vm,
                          const CompilationUnit *compilation_unit,
                          TValue<ModuleObject> defining_module,
                          Scope *local_scope, TValue<String> name);

        CodeObjectBuilder(const CodeObjectBuilder &) = delete;
        CodeObjectBuilder &operator=(const CodeObjectBuilder &) = delete;

        CodeObjectBuilder(CodeObjectBuilder &&other) noexcept
            : thread(other.thread), code_obj(other.code_obj),
              finalized(other.finalized),
              has_continuation_slots(other.has_continuation_slots),
              temporary_reg(other.temporary_reg),
              max_temporary_reg(other.max_temporary_reg),
              constant_indices_by_raw_value(
                  std::move(other.constant_indices_by_raw_value))
        {
            other.code_obj = nullptr;
            other.finalized = true;
        }

        CodeObjectBuilder &operator=(CodeObjectBuilder &&other) = delete;

        Scope *get_local_scope_ptr() const
        {
            assert(code_obj != nullptr);
            return code_obj->get_local_scope_ptr();
        }

        Scope *local_scope() const
        {
            assert(code_obj != nullptr);
            return code_obj->local_scope.extract();
        }

        TValue<ModuleObject> defining_module() const
        {
            assert(code_obj != nullptr);
            return code_obj->get_defining_module();
        }

        TValue<String> name() const
        {
            assert(code_obj != nullptr);
            return code_obj->name.value();
        }

        void set_lexical_qualname(TValue<String> qualname)
        {
            assert_not_finalized();
            barrier_store<BarrierStrategy::OwnerFirst>(
                thread, code_obj, &CodeObject::lexical_qualname,
                Optional<TValue<String>>::some(qualname));
        }

        void set_docstring(Optional<TValue<String>> docstring)
        {
            assert_not_finalized();
            barrier_store<BarrierStrategy::ChildFirst>(
                thread, code_obj, &CodeObject::docstring, docstring);
        }

        void set_n_freevars(uint32_t n_freevars)
        {
            assert_not_finalized();
            code_obj->n_freevars = n_freevars;
        }

        uint32_t &n_parameters()
        {
            assert_not_finalized();
            return code_obj->function_signature.n_parameters;
        }

        uint32_t n_parameters() const
        {
            assert(code_obj != nullptr);
            return code_obj->function_signature.n_parameters;
        }

        uint32_t &n_positional_parameters()
        {
            assert_not_finalized();
            return code_obj->function_signature.n_positional_parameters;
        }

        uint32_t n_positional_parameters() const
        {
            assert(code_obj != nullptr);
            return code_obj->function_signature.n_positional_parameters;
        }

        FunctionParameterFlags &parameter_flags()
        {
            assert_not_finalized();
            return code_obj->function_signature.parameter_flags;
        }

        FunctionSignature &function_signature()
        {
            assert_not_finalized();
            return code_obj->function_signature;
        }

        void add_keyword_binding(TValue<String> name, uint16_t parameter_idx)
        {
            assert_not_finalized();
            code_obj->function_keyword_remap.add(thread, code_obj, name,
                                                 parameter_idx);
        }

        uint32_t get_padded_n_parameters() const
        {
            assert(code_obj != nullptr);
            return code_obj->get_padded_n_parameters();
        }

        int32_t frame_offset_for_register(RegisterIndex reg) const
        {
            assert(code_obj != nullptr);
            return code_obj->frame_offset_for_register(reg);
        }

        bool is_call_frame_aligned_register(RegisterIndex first_arg_reg) const;
        void assert_call_args_are_topmost(RegisterIndex first_arg_reg,
                                          uint32_t n_call_arg_regs) const;

        size_t size() const
        {
            assert(code_obj != nullptr);
            return code_obj->size();
        }

        Expected<uint32_t> emit_ldar(uint32_t source_offset, RegisterIndex reg);
        Expected<uint32_t> emit_load_local_checked(uint32_t source_offset,
                                                   RegisterIndex reg);
        Expected<uint32_t> emit_lda_global(uint32_t source_offset,
                                           uint8_t name_idx);
        Expected<uint32_t> emit_lda_global_to(uint32_t source_offset,
                                              uint8_t name_idx,
                                              RegisterIndex dst_reg);
        Expected<uint32_t> emit_star(uint32_t source_offset, RegisterIndex reg);
        Expected<uint32_t> emit_mov(uint32_t source_offset,
                                    RegisterIndex dst_reg,
                                    RegisterIndex src_reg);
        Expected<uint32_t> emit_sta_global(uint32_t source_offset,
                                           uint8_t name_idx);
        Expected<uint32_t> emit_del_local(uint32_t source_offset,
                                          RegisterIndex reg);
        Expected<uint32_t> emit_make_cell(uint32_t source_offset,
                                          RegisterIndex reg);
        Expected<uint32_t> emit_load_cell_checked(uint32_t source_offset,
                                                  RegisterIndex reg);
        Expected<uint32_t> emit_store_cell(uint32_t source_offset,
                                           RegisterIndex reg);
        Expected<uint32_t> emit_del_cell(uint32_t source_offset,
                                         RegisterIndex reg);
        Expected<uint32_t> emit_del_global(uint32_t source_offset,
                                           uint8_t name_idx);
        Expected<uint32_t> emit_lda_none(uint32_t source_offset);
        Expected<uint32_t> emit_lda_true(uint32_t source_offset);
        Expected<uint32_t> emit_lda_false(uint32_t source_offset);
        Expected<uint32_t> emit_lda_smi(uint32_t source_offset, int64_t smi);
        Expected<uint32_t> emit_mov_smi(uint32_t source_offset,
                                        RegisterIndex dst_reg, int64_t smi);
        Expected<uint32_t> emit_lda_constant(uint32_t source_offset,
                                             uint8_t constant_idx);
        Expected<uint32_t> emit_return(uint32_t source_offset);
        Expected<uint32_t>
        emit_return_or_raise_exception(uint32_t source_offset);
        Expected<uint32_t> emit_return_to_native(uint32_t source_offset);
        Expected<uint32_t>
        emit_return_exception_marker_to_native(uint32_t source_offset);
        Expected<uint32_t> emit_lda_active_exception(uint32_t source_offset);
        Expected<uint32_t>
        emit_active_exception_is_instance(uint32_t source_offset);
        Expected<uint32_t>
        emit_drain_active_exception_into(uint32_t source_offset,
                                         RegisterIndex reg);
        Expected<uint32_t> emit_clear_active_exception(uint32_t source_offset);
        Expected<uint32_t>
        emit_reraise_active_exception(uint32_t source_offset);
        Expected<uint32_t> emit_build_class(uint32_t source_offset);
        Expected<uint32_t>
        emit_check_init_returned_none(uint32_t source_offset);
        Expected<uint32_t> emit_raise_assertion_error(uint32_t source_offset);
        Expected<uint32_t>
        emit_raise_assertion_error_with_message(uint32_t source_offset);
        Expected<uint32_t> emit_raise_unwind(uint32_t source_offset);
        Expected<uint32_t>
        emit_raise_unwind_with_context(uint32_t source_offset,
                                       RegisterIndex context_reg);
        Expected<uint32_t> emit_raise_bare(uint32_t source_offset);
        Expected<uint32_t> emit_create_os_error(uint32_t source_offset,
                                                RegisterIndex class_reg);
        Expected<uint32_t>
        emit_create_instance_known_class(uint32_t source_offset,
                                         uint8_t class_idx);
        Expected<uint32_t> emit_create_list_known_class(uint32_t source_offset,
                                                        uint8_t class_idx);
        Expected<uint32_t>
        emit_create_exception_known_class(uint32_t source_offset,
                                          uint8_t class_idx);
        Expected<uint32_t>
        emit_create_stop_iteration_known_class(uint32_t source_offset,
                                               uint8_t class_idx);
        Expected<uint32_t>
        emit_is_instance_of_known_class(uint32_t source_offset,
                                        uint8_t class_idx);
        Expected<uint32_t> emit_create_function(uint32_t source_offset,
                                                uint8_t code_idx);
        Expected<uint32_t>
        emit_create_function_with_defaults(uint32_t source_offset,
                                           uint8_t code_idx,
                                           RegisterIndex defaults_reg);
        Expected<uint32_t> emit_copy_free_vars(uint32_t source_offset);
        Expected<uint32_t>
        emit_create_function_with_closure(uint32_t source_offset,
                                          uint8_t code_idx,
                                          RegisterIndex closure_reg);
        Expected<uint32_t> emit_create_function_with_defaults_and_closure(
            uint32_t source_offset, uint8_t code_idx,
            RegisterIndex defaults_reg, RegisterIndex closure_reg);
        Expected<uint32_t> emit_create_tuple(uint32_t source_offset,
                                             RegisterIndex first_reg,
                                             uint8_t n_regs);
        Expected<uint32_t> emit_create_list(uint32_t source_offset,
                                            RegisterIndex first_reg,
                                            uint8_t n_regs);
        Expected<uint32_t> emit_list_append(uint32_t source_offset,
                                            RegisterIndex builder_reg);
        Expected<uint32_t> emit_build_call_keywords(uint32_t source_offset,
                                                    RegisterIndex callable_reg,
                                                    RegisterIndex dict_reg);
        Expected<uint32_t> emit_merge_call_keywords(uint32_t source_offset,
                                                    RegisterIndex callable_reg,
                                                    RegisterIndex dict_reg);
        Expected<uint32_t> emit_add_call_keyword(uint32_t source_offset,
                                                 RegisterIndex callable_reg,
                                                 RegisterIndex dict_reg,
                                                 uint8_t name_const,
                                                 RegisterIndex value_reg);
        Expected<uint32_t> emit_dict_next_entry(uint32_t source_offset,
                                                RegisterIndex source_reg,
                                                RegisterIndex index_reg,
                                                RegisterIndex entry_reg);
        Expected<uint32_t> emit_dict_try_string_keyed_insert_if_absent(
            uint32_t source_offset, RegisterIndex dict_reg,
            RegisterIndex key_reg, RegisterIndex value_reg,
            RegisterIndex result_reg);
        Expected<uint32_t> emit_list_extend(uint32_t source_offset,
                                            RegisterIndex builder_reg);
        Expected<uint32_t> emit_list_to_tuple(uint32_t source_offset,
                                              RegisterIndex builder_reg);
        Expected<uint32_t> emit_to_exact_tuple(uint32_t source_offset,
                                               RegisterIndex source_reg);
        Expected<uint32_t> emit_to_exact_list(uint32_t source_offset,
                                              RegisterIndex source_reg);
        Expected<uint32_t> emit_create_dict(uint32_t source_offset,
                                            RegisterIndex first_reg,
                                            uint8_t n_entries);
        Expected<uint32_t> emit_create_binary_slice(uint32_t source_offset,
                                                    RegisterIndex start_reg);
        Expected<uint32_t> emit_create_ternary_slice(uint32_t source_offset,
                                                     RegisterIndex start_reg,
                                                     RegisterIndex stop_reg);
        Expected<uint32_t> emit_create_class(uint32_t source_offset,
                                             uint8_t body_constant_idx,
                                             RegisterIndex first_arg_reg);
        Expected<uint32_t> emit_load_method(uint32_t source_offset,
                                            RegisterIndex base_reg,
                                            uint8_t name_idx,
                                            RegisterIndex pair_reg);
        Expected<uint32_t> emit_load_attr(uint32_t source_offset,
                                          RegisterIndex receiver_reg,
                                          uint8_t name_idx);
        Expected<uint32_t> emit_store_attr(uint32_t source_offset,
                                           RegisterIndex receiver_reg,
                                           uint8_t name_idx);
        Expected<uint32_t> emit_del_attr(uint32_t source_offset,
                                         RegisterIndex receiver_reg,
                                         uint8_t name_idx);
        Expected<uint32_t> emit_call_special_method(
            uint32_t source_offset, RegisterIndex first_arg_reg,
            uint8_t name_idx, uint8_t argc, uint8_t missing_exception_type_idx,
            uint8_t missing_exception_message_idx);
        Expected<uint32_t> emit_get_item(uint32_t source_offset,
                                         RegisterIndex receiver_reg);
        Expected<uint32_t> emit_get_item_from(uint32_t source_offset,
                                              RegisterIndex receiver_reg,
                                              RegisterIndex key_reg);
        Expected<uint32_t> emit_set_item(uint32_t source_offset,
                                         RegisterIndex receiver_reg,
                                         RegisterIndex value_reg);
        Expected<uint32_t> emit_del_item(uint32_t source_offset,
                                         RegisterIndex receiver_reg);
        Expected<uint32_t> emit_jump(uint32_t source_offset, JumpTarget &target,
                                     JumpKind kind);
        Expected<uint32_t> emit_conditional_jump(uint32_t source_offset,
                                                 JumpTarget &target,
                                                 JumpOn when, JumpKind kind);
        Expected<uint32_t> emit_jump(uint32_t source_offset,
                                     JumpTarget &target);
        Expected<uint32_t> emit_jump_if_false(uint32_t source_offset,
                                              JumpTarget &target);
        Expected<uint32_t> emit_jump_if_true(uint32_t source_offset,
                                             JumpTarget &target);
        Expected<uint32_t> emit_loop_jump(uint32_t source_offset,
                                          JumpTarget &target);
        Expected<uint32_t> emit_loop_jump_if_false(uint32_t source_offset,
                                                   JumpTarget &target);
        Expected<uint32_t> emit_loop_jump_if_true(uint32_t source_offset,
                                                  JumpTarget &target);
        Expected<uint32_t> emit_jump_if_equal_smi(uint32_t source_offset,
                                                  int8_t expected,
                                                  JumpTarget &target);
        Expected<uint32_t> emit_for_iter(uint32_t source_offset,
                                         RegisterIndex iterator_reg,
                                         JumpTarget &target);
        Expected<uint32_t> emit_for_prep_range(uint32_t source_offset,
                                               Bytecode op,
                                               RegisterIndex range_regs,
                                               JumpTarget &target);
        Expected<uint32_t> emit_for_iter_range(uint32_t source_offset,
                                               Bytecode op,
                                               RegisterIndex range_regs,
                                               JumpTarget &target);
        Expected<uint32_t> emit_operator_reg(uint32_t source_offset,
                                             Bytecode op,
                                             RegisterIndex lhs_reg);
        Expected<uint32_t> emit_operator_smi(uint32_t source_offset,
                                             Bytecode op, int64_t rhs);
        Expected<uint32_t> emit_ternary_operator(uint32_t source_offset,
                                                 Bytecode op,
                                                 RegisterIndex operand0_reg,
                                                 RegisterIndex operand1_reg);
        Expected<uint32_t> emit_unary_op(uint32_t source_offset, Bytecode op);
        Expected<uint32_t>
        emit_dict_promote_string_keyed(uint32_t source_offset,
                                       RegisterIndex receiver_reg);
        Expected<uint32_t> emit_dict_try_string_keyed_setdefault(
            uint32_t source_offset, RegisterIndex receiver_reg,
            RegisterIndex key_reg, RegisterIndex default_reg,
            RegisterIndex result_reg);
        Expected<uint32_t> emit_dict_try_string_keyed_pop(
            uint32_t source_offset, RegisterIndex receiver_reg,
            RegisterIndex key_reg, RegisterIndex result_reg);
        Expected<uint32_t> emit_dict_probe_start(uint32_t source_offset,
                                                 RegisterIndex receiver_reg,
                                                 RegisterIndex generation_reg,
                                                 RegisterIndex hash_idx_reg);
        Expected<uint32_t>
        emit_dict_probe_for_lookup(uint32_t source_offset,
                                   RegisterIndex receiver_reg,
                                   RegisterIndex hash_idx_reg);
        Expected<uint32_t>
        emit_dict_probe_for_insert(uint32_t source_offset,
                                   RegisterIndex receiver_reg,
                                   RegisterIndex hash_idx_reg);
        Expected<uint32_t> emit_dict_probe_advance(uint32_t source_offset,
                                                   RegisterIndex receiver_reg);
        Expected<uint32_t> emit_dict_entry_key(uint32_t source_offset,
                                               RegisterIndex receiver_reg);
        Expected<uint32_t> emit_dict_entry_value(uint32_t source_offset,
                                                 RegisterIndex receiver_reg);
        Expected<uint32_t> emit_dict_entry_still_matches(
            uint32_t source_offset, RegisterIndex receiver_reg,
            RegisterIndex generation_reg, RegisterIndex hash_idx_reg,
            RegisterIndex entry_idx_reg, RegisterIndex candidate_key_reg);
        Expected<uint32_t>
        emit_dict_resize_for_insert(uint32_t source_offset,
                                    RegisterIndex receiver_reg);
        Expected<uint32_t>
        emit_dict_insert_new(uint32_t source_offset, RegisterIndex receiver_reg,
                             RegisterIndex hash_idx_reg,
                             RegisterIndex first_tombstone_idx_reg,
                             RegisterIndex hash_reg, RegisterIndex key_reg,
                             RegisterIndex value_reg);
        Expected<uint32_t> emit_dict_overwrite_entry(
            uint32_t source_offset, RegisterIndex receiver_reg,
            RegisterIndex entry_idx_reg, RegisterIndex value_reg);
        Expected<uint32_t> emit_dict_delete_entry(uint32_t source_offset,
                                                  RegisterIndex receiver_reg,
                                                  RegisterIndex hash_idx_reg);
        Expected<uint32_t> emit_to_bool(uint32_t source_offset);
        Expected<uint32_t> emit_to_bool_not(uint32_t source_offset);
        Expected<uint32_t> emit_call_code_object(uint32_t source_offset,
                                                 uint8_t code_object_idx,
                                                 RegisterIndex first_arg_reg,
                                                 uint8_t argc);
        Expected<uint32_t> emit_import_name(uint32_t source_offset,
                                            uint8_t name_idx, uint8_t level);
        Expected<uint32_t> emit_import_from(uint32_t source_offset,
                                            uint8_t name_idx);
        Expected<uint32_t> emit_call_intrinsic(uint32_t source_offset,
                                               Bytecode op, uint8_t target_idx);
        Expected<uint32_t> emit_call_extension(uint32_t source_offset,
                                               Bytecode op, uint8_t target_idx);
        Expected<uint32_t>
        emit_call_runtime_intrinsic0(uint32_t source_offset,
                                     RuntimeIntrinsic0 intrinsic);
        Expected<uint32_t> emit_call_expanded(uint32_t source_offset,
                                              RegisterIndex callable_reg,
                                              RegisterIndex containers_reg,
                                              RegisterIndex first_arg_reg);
        Expected<uint32_t> emit_call_method_expanded(
            uint32_t source_offset, RegisterIndex pair_reg,
            RegisterIndex containers_reg, RegisterIndex first_arg_reg);
        Expected<uint32_t> emit_call_positional(uint32_t source_offset,
                                                RegisterIndex callable_reg,
                                                RegisterIndex first_arg_reg,
                                                uint8_t argc);
        Expected<uint32_t>
        emit_call_keyword(uint32_t source_offset, RegisterIndex callable_reg,
                          RegisterIndex first_arg_reg, uint8_t n_pos_args,
                          RegisterIndex first_kw_value_reg, uint8_t n_kw_args,
                          uint8_t keyword_names_idx);
        Expected<uint32_t> emit_call_method_positional(uint32_t source_offset,
                                                       RegisterIndex pair_reg,
                                                       uint8_t n_pos_args);
        Expected<uint32_t>
        emit_call_method_keyword(uint32_t source_offset, RegisterIndex pair_reg,
                                 uint8_t n_pos_args,
                                 RegisterIndex first_kw_value_reg,
                                 uint8_t n_kw_args, uint8_t keyword_names_idx);
        uint32_t add_exception_table_entry(JumpTarget &start, JumpTarget &end,
                                           JumpTarget &handler);
        uint32_t add_exception_table_entry(uint32_t start_pc, uint32_t end_pc,
                                           JumpTarget &handler);

        Expected<uint8_t> allocate_constant(Value val);
        Expected<uint8_t> allocate_constant(TValue<String> val)
        {
            return allocate_constant(val.raw_value());
        }
        Expected<uint8_t>
        add_native_function_target(NativeFunctionTarget target);

        void reserve_parameter_slots_and_frame_header();
        void configure_positional_function(uint32_t n_parameters);
        Expected<CodeObject *> finalize();
        Expected<TValue<Function>>
        finalize_immortal_function(VirtualMachine *vm,
                                   Optional<TValue<String>> docstring =
                                       Optional<TValue<String>>::none(),
                                   Optional<TValue<Tuple>> default_parameters =
                                       Optional<TValue<Tuple>>::none());

    private:
        friend class JumpTarget;
        friend class ExceptionTableRangeBuilder;

        Expected<uint8_t> allocate_attribute_read_cache();
        Expected<uint8_t> allocate_attribute_mutation_cache();
        Expected<uint8_t> allocate_module_global_read_cache();
        Expected<uint8_t> allocate_module_global_mutation_cache();
        Expected<uint8_t> allocate_function_call_cache();
        Expected<uint32_t> allocate_operator_cache();
        Expected<uint8_t> allocate_keyword_call_cache();
        Expected<uint8_t> allocate_expanded_call_cache();
        template <typename... Operands>
        Expected<uint32_t> emit_operator(uint32_t source_offset, Bytecode op,
                                         Operands... operands);
        uint32_t emplace_back(uint32_t source_offset, uint8_t c);
        Expected<uint32_t> emit_opcode(uint32_t source_offset, Bytecode c);
        void record_continuation_slots(Bytecode opcode);
        Expected<uint32_t>
        emit_instruction(uint32_t source_offset, Bytecode opcode,
                         std::initializer_list<int64_t> operands);
        Expected<uint32_t> emit_opcode_constant_idx(uint32_t source_offset,
                                                    Bytecode c,
                                                    uint8_t constant_idx);
        Expected<uint32_t>
        emit_opcode_constant_idx_cache_idx(uint32_t source_offset, Bytecode c,
                                           uint8_t constant_idx,
                                           uint8_t cache_idx);
        Expected<uint32_t> emit_opcode_constant_idx_reg(uint32_t source_offset,
                                                        Bytecode c,
                                                        uint8_t constant_idx,
                                                        RegisterIndex reg);
        Expected<uint32_t>
        emit_opcode_constant_idx_reg_argc(uint32_t source_offset, Bytecode c,
                                          uint8_t constant_idx,
                                          RegisterIndex reg, uint8_t argc);
        Expected<uint32_t> emit_opcode_reg(uint32_t source_offset, Bytecode c,
                                           RegisterIndex reg);
        Expected<uint32_t> emit_opcode_reg_range(uint32_t source_offset,
                                                 Bytecode c, RegisterIndex reg,
                                                 uint8_t n_regs);
        Expected<uint32_t> emit_opcode_native_target_idx(uint32_t source_offset,
                                                         Bytecode c,
                                                         uint8_t target_idx);
        Expected<uint32_t> emit_opcode_reg_constant_idx_cache_idx(
            uint32_t source_offset, Bytecode c, RegisterIndex reg,
            uint8_t constant_idx, uint8_t cache_idx);
        Expected<uint32_t> emit_expanded_call(Bytecode opcode,
                                              uint32_t source_offset,
                                              RegisterIndex target_reg,
                                              RegisterIndex containers_reg,
                                              RegisterIndex first_arg_reg);
        Expected<uint32_t> emit_opcode_reg_reg(uint32_t source_offset,
                                               Bytecode c,
                                               RegisterIndex first_reg,
                                               RegisterIndex second_reg);
        Expected<uint32_t> emit_opcode_reg_jump(uint32_t source_offset,
                                                Bytecode c, RegisterIndex reg,
                                                JumpTarget &target);
        Expected<uint32_t> emit_jump(uint32_t source_offset, Bytecode c,
                                     JumpTarget &target);
        void set_int16(uint32_t pos, int16_t v);
        void set_uint16(uint32_t pos, uint16_t v);
        [[nodiscard]] Expected<uint8_t>
        encode_register_operand(RegisterIndex reg) const;
        void emit_enter(uint32_t source_offset);
        void set_exception_table_start_pc(uint32_t entry_idx, uint32_t pc);
        void set_exception_table_end_pc(uint32_t entry_idx, uint32_t pc);
        void set_exception_table_handler_pc(uint32_t entry_idx, uint32_t pc);
        void assert_not_finalized() const;
        RegisterIndex first_temporary_reg() const;
        void sync_temporary_reg_base();
        RegisterReservation reserve_registers(uint32_t n_regs,
                                              RegisterAlignment alignment);
        void release_registers(RegisterReservation reservation);

        ThreadState *const thread;
        CodeObject *code_obj;
        bool finalized = false;
        bool has_continuation_slots = false;
        RegisterIndex temporary_reg = FrameHeaderSize;
        RegisterIndex max_temporary_reg = FrameHeaderSize;
        std::unordered_map<uint64_t, uint32_t> constant_indices_by_raw_value;
    };

}  // namespace cl

#endif  // CL_CODE_OBJECT_BUILDER_H
