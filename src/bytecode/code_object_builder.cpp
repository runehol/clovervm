#include "bytecode/code_object_builder.h"

#include "bytecode/bytecode_operands.h"
#include "object_model/function.h"
#include "runtime/thread_state.h"
#include "runtime/virtual_machine.h"

#include <algorithm>
#include <array>
#include <exception>
#include <stdexcept>
#include <string>
#include <utility>

namespace cl
{
    namespace
    {
        static constexpr uint32_t kMaxU8Operand = 255;

        Expected<uint8_t> check_u8_operand_index(ThreadState *thread,
                                                 uint32_t idx,
                                                 const wchar_t *table_name)
        {
            if(idx > kMaxU8Operand)
            {
                std::wstring message = table_name;
                message += L" index out of range";
                return Expected<uint8_t>::raise_exception(
                    thread, L"SystemError", message.c_str());
            }
            return Expected<uint8_t>::ok(uint8_t(idx));
        }
    }  // namespace

    JumpTarget::~JumpTarget()
    {
        if(std::uncaught_exceptions() > 0 ||
           builder->thread->has_pending_exception())
        {
            return;
        }
        assert(target != -1);
        assert(unresolved_relocations.empty());
    }

    Expected<void> JumpTarget::add_relocation(uint32_t pos)
    {
        return add_bytecode_relative_i16_relocation(pos);
    }

    Expected<void>
    JumpTarget::add_bytecode_relative_i16_relocation(uint32_t operand_offset)
    {
        return add_relocation(JumpRelocation{
            JumpRelocationKind::BytecodeRelativeI16, operand_offset});
    }

    Expected<void>
    JumpTarget::add_exception_table_start_absolute_u32_relocation(
        uint32_t entry_idx)
    {
        return add_relocation(JumpRelocation{
            JumpRelocationKind::ExceptionTableStartAbsoluteU32, entry_idx});
    }

    Expected<void> JumpTarget::add_exception_table_end_absolute_u32_relocation(
        uint32_t entry_idx)
    {
        return add_relocation(JumpRelocation{
            JumpRelocationKind::ExceptionTableEndAbsoluteU32, entry_idx});
    }

    Expected<void>
    JumpTarget::add_exception_table_handler_absolute_u32_relocation(
        uint32_t entry_idx)
    {
        return add_relocation(JumpRelocation{
            JumpRelocationKind::ExceptionTableHandlerAbsoluteU32, entry_idx});
    }

    Expected<void> JumpTarget::add_relocation(JumpRelocation relocation)
    {
        if(target == -1)
        {
            unresolved_relocations.push_back(relocation);
            return Expected<void>::ok();
        }
        else
        {
            return resolve_relocation(relocation);
        }
    }

    Expected<void> JumpTarget::resolve_relocation(JumpRelocation relocation)
    {
        switch(relocation.kind)
        {
            case JumpRelocationKind::BytecodeRelativeI16:
                {
                    uint32_t pos = relocation.index;
                    int32_t rel_dest = target - (pos + 2);
                    if(rel_dest != int16_t(rel_dest))
                    {
                        return Expected<void>::raise_exception(
                            builder->thread, L"SystemError",
                            L"Relocation out of range");
                    }
                    builder->set_int16(pos, rel_dest);
                    break;
                }
            case JumpRelocationKind::ExceptionTableStartAbsoluteU32:
                builder->set_exception_table_start_pc(relocation.index, target);
                break;
            case JumpRelocationKind::ExceptionTableEndAbsoluteU32:
                builder->set_exception_table_end_pc(relocation.index, target);
                break;
            case JumpRelocationKind::ExceptionTableHandlerAbsoluteU32:
                builder->set_exception_table_handler_pc(relocation.index,
                                                        target);
                break;
        }
        return Expected<void>::ok();
    }

    Expected<void> JumpTarget::resolve()
    {
        assert(target == -1);
        target = builder->size();
        for(JumpRelocation relocation: unresolved_relocations)
        {
            CL_TRY(resolve_relocation(relocation));
        }
        unresolved_relocations.clear();
        return Expected<void>::ok();
    }

    ExceptionTableRangeBuilder::ExceptionTableRangeBuilder(
        CodeObjectBuilder *_builder, JumpTarget &_handler_target)
        : builder(_builder), handler_target(_handler_target),
          start_pc(_builder->size())
    {
    }

    ExceptionTableRangeBuilder::~ExceptionTableRangeBuilder()
    {
        if(std::uncaught_exceptions() > 0 ||
           builder->thread->has_pending_exception())
        {
            return;
        }
        assert(closed);
    }

    void ExceptionTableRangeBuilder::close()
    {
        assert(!closed);
        assert(!suspended);
        close_segment();
        closed = true;
    }

    ExceptionTableRangeSuspension ExceptionTableRangeBuilder::suspend()
    {
        return ExceptionTableRangeSuspension(*this);
    }

    void ExceptionTableRangeBuilder::close_segment()
    {
        // Ranges are appended at close time. With depth-first AST codegen,
        // inner protected ranges close before outer ranges, which puts
        // overlapping entries in exception-table priority order.
        builder->add_exception_table_entry(start_pc, builder->size(),
                                           handler_target);
    }

    void ExceptionTableRangeBuilder::suspend_segment()
    {
        assert(!closed);
        assert(!suspended);
        close_segment();
        suspended = true;
    }

    void ExceptionTableRangeBuilder::resume_segment()
    {
        assert(!closed);
        assert(suspended);
        start_pc = builder->size();
        suspended = false;
    }

    ExceptionTableRangeSuspension::ExceptionTableRangeSuspension(
        ExceptionTableRangeBuilder &_range)
        : range(&_range)
    {
        range->suspend_segment();
    }

    ExceptionTableRangeSuspension::ExceptionTableRangeSuspension(
        ExceptionTableRangeSuspension &&other) noexcept
        : range(other.range)
    {
        other.range = nullptr;
    }

    ExceptionTableRangeSuspension &ExceptionTableRangeSuspension::operator=(
        ExceptionTableRangeSuspension &&other) noexcept
    {
        if(this == &other)
        {
            return *this;
        }
        if(range != nullptr)
        {
            range->resume_segment();
        }
        range = other.range;
        other.range = nullptr;
        return *this;
    }

    ExceptionTableRangeSuspension::~ExceptionTableRangeSuspension()
    {
        if(range != nullptr)
        {
            range->resume_segment();
        }
    }

    CodeObjectBuilder::TemporaryReg::TemporaryReg(CodeObjectBuilder &_builder,
                                                  uint32_t _n_regs,
                                                  RegisterAlignment _alignment)
        : builder(&_builder), n_regs(_n_regs)
    {
        reservation = builder->reserve_registers(n_regs, _alignment);
    }

    CodeObjectBuilder::TemporaryReg::TemporaryReg(TemporaryReg &&other) noexcept
        : builder(other.builder), n_regs(other.n_regs),
          reservation(other.reservation)
    {
        other.builder = nullptr;
        other.n_regs = 0;
        other.reservation = {};
    }

    CodeObjectBuilder::TemporaryReg::~TemporaryReg()
    {
        if(builder == nullptr)
        {
            return;
        }
        builder->release_registers(reservation);
    }

    CodeObjectBuilder::CodeObjectBuilder(
        ThreadState *thread, const CompilationUnit *compilation_unit,
        TValue<ModuleObject> defining_module, Scope *local_scope,
        TValue<String> name, uint32_t entry_source_offset)
        : thread(thread),
          code_obj(thread->make_object_raw<CodeObject>(
              compilation_unit, defining_module, local_scope, name))
    {
        emit_enter(entry_source_offset);
    }

    CodeObjectBuilder::CodeObjectBuilder(
        VirtualMachine *vm, const CompilationUnit *compilation_unit,
        TValue<ModuleObject> defining_module, Scope *local_scope,
        TValue<String> name)
        : thread(vm->get_default_thread()),
          code_obj(vm->make_immortal_object_raw<CodeObject>(
              compilation_unit, defining_module, local_scope, name))
    {
        emit_enter(0);
    }

    void CodeObjectBuilder::emit_enter(uint32_t source_offset)
    {
        assert(code_obj->code.empty());
        emplace_back(source_offset, uint8_t(Bytecode::Enter));
        emplace_back(source_offset, 0);
        emplace_back(source_offset, 0);
    }

    RegisterIndex CodeObjectBuilder::first_temporary_reg() const
    {
        assert(code_obj != nullptr);
        if(code_obj->local_scope == nullptr)
        {
            return FrameHeaderSize;
        }
        return get_local_scope_ptr()->size();
    }

    Expected<uint8_t>
    CodeObjectBuilder::encode_register_operand(RegisterIndex reg) const
    {
        int32_t offset = frame_offset_for_register(reg);
        if(!std::in_range<int8_t>(offset))
            return Expected<uint8_t>::raise_exception(
                thread, L"SystemError", L"Register operand out of range");
        return Expected<uint8_t>::ok(uint8_t(offset));
    }

    bool CodeObjectBuilder::is_call_frame_aligned_register(
        RegisterIndex first_arg_reg) const
    {
        int32_t first_arg_offset = frame_offset_for_register(first_arg_reg);
        int32_t new_fp_offset = first_arg_offset + 1 - FrameHeaderSize;
        return (new_fp_offset & 1) == 0;
    }

    void CodeObjectBuilder::assert_call_args_are_topmost(
        RegisterIndex first_arg_reg, uint32_t n_call_arg_regs) const
    {
        assert(n_call_arg_regs > 0);
        assert(is_call_frame_aligned_register(first_arg_reg));
        assert(first_arg_reg + int32_t(n_call_arg_regs) == temporary_reg);
    }

    void CodeObjectBuilder::reserve_parameter_slots_and_frame_header()
    {
        Scope *local_scope = get_local_scope_ptr();
        local_scope->reserve_empty_slots(thread, n_parameters());
        uint32_t n_parameter_padding =
            get_padded_n_parameters() - n_parameters();
        local_scope->reserve_empty_slots(thread, n_parameter_padding);
        local_scope->reserve_empty_slots(thread, FrameHeaderSize);
    }

    void
    CodeObjectBuilder::configure_positional_function(uint32_t n_parameters_)
    {
        n_parameters() = n_parameters_;
        n_positional_parameters() = n_parameters_;
        function_signature().n_pos_or_kw_parameters = n_parameters_;
        reserve_parameter_slots_and_frame_header();
    }

    Expected<uint32_t> CodeObjectBuilder::emit_ldar(uint32_t source_offset,
                                                    RegisterIndex reg)
    {
        return emit_opcode_reg(source_offset, Bytecode::Ldar, reg);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_load_local_checked(uint32_t source_offset,
                                               RegisterIndex reg)
    {
        return emit_opcode_reg(source_offset, Bytecode::LoadLocalChecked, reg);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_lda_global(uint32_t source_offset, uint8_t name_idx)
    {
        uint8_t cache_idx = CL_TRY(allocate_module_global_read_cache());
        return emit_opcode_constant_idx_cache_idx(
            source_offset, Bytecode::LdaGlobal, name_idx, cache_idx);
    }

    Expected<uint32_t> CodeObjectBuilder::emit_lda_global_to(
        uint32_t source_offset, uint8_t name_idx, RegisterIndex dst_reg)
    {
        uint8_t cache_idx = CL_TRY(allocate_module_global_read_cache());
        uint32_t result = CL_TRY(emit_opcode_constant_idx_cache_idx(
            source_offset, Bytecode::LdaGlobalTo, name_idx, cache_idx));
        emplace_back(source_offset, CL_TRY(encode_register_operand(dst_reg)));
        return Expected<uint32_t>::ok(result);
    }

    Expected<uint32_t> CodeObjectBuilder::emit_star(uint32_t source_offset,
                                                    RegisterIndex reg)
    {
        return emit_opcode_reg(source_offset, Bytecode::Star, reg);
    }

    Expected<uint32_t> CodeObjectBuilder::emit_mov(uint32_t source_offset,
                                                   RegisterIndex dst_reg,
                                                   RegisterIndex src_reg)
    {
        return emit_opcode_reg_reg(source_offset, Bytecode::Mov, dst_reg,
                                   src_reg);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_sta_global(uint32_t source_offset, uint8_t name_idx)
    {
        uint8_t cache_idx = CL_TRY(allocate_module_global_mutation_cache());
        return emit_opcode_constant_idx_cache_idx(
            source_offset, Bytecode::StaGlobal, name_idx, cache_idx);
    }

    Expected<uint32_t> CodeObjectBuilder::emit_del_local(uint32_t source_offset,
                                                         RegisterIndex reg)
    {
        return emit_opcode_reg(source_offset, Bytecode::DelLocal, reg);
    }

    Expected<uint32_t> CodeObjectBuilder::emit_make_cell(uint32_t source_offset,
                                                         RegisterIndex reg)
    {
        return emit_opcode_reg(source_offset, Bytecode::MakeCell, reg);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_load_cell_checked(uint32_t source_offset,
                                              RegisterIndex reg)
    {
        return emit_opcode_reg(source_offset, Bytecode::LoadCellChecked, reg);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_store_cell(uint32_t source_offset,
                                       RegisterIndex reg)
    {
        return emit_opcode_reg(source_offset, Bytecode::StoreCell, reg);
    }

    Expected<uint32_t> CodeObjectBuilder::emit_del_cell(uint32_t source_offset,
                                                        RegisterIndex reg)
    {
        return emit_opcode_reg(source_offset, Bytecode::DelCell, reg);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_del_global(uint32_t source_offset, uint8_t name_idx)
    {
        return emit_opcode_constant_idx(source_offset, Bytecode::DelGlobal,
                                        name_idx);
    }

    Expected<uint32_t> CodeObjectBuilder::emit_lda_none(uint32_t source_offset)
    {
        return emit_opcode(source_offset, Bytecode::LdaNone);
    }

    Expected<uint32_t> CodeObjectBuilder::emit_lda_true(uint32_t source_offset)
    {
        return emit_opcode(source_offset, Bytecode::LdaTrue);
    }

    Expected<uint32_t> CodeObjectBuilder::emit_lda_false(uint32_t source_offset)
    {
        return emit_opcode(source_offset, Bytecode::LdaFalse);
    }

    Expected<uint32_t> CodeObjectBuilder::emit_lda_smi(uint32_t source_offset,
                                                       int64_t smi)
    {
        return emit_instruction(source_offset, Bytecode::LdaSmi, {smi});
    }

    Expected<uint32_t> CodeObjectBuilder::emit_mov_smi(uint32_t source_offset,
                                                       RegisterIndex dst_reg,
                                                       int64_t smi)
    {
        return emit_instruction(source_offset, Bytecode::MovSmi,
                                {dst_reg, smi});
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_lda_constant(uint32_t source_offset,
                                         uint8_t constant_idx)
    {
        return emit_opcode_constant_idx(source_offset, Bytecode::LdaConstant,
                                        constant_idx);
    }

    Expected<uint32_t> CodeObjectBuilder::emit_return(uint32_t source_offset)
    {
        return emit_opcode(source_offset, Bytecode::Return);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_return_or_raise_exception(uint32_t source_offset)
    {
        return emit_opcode(source_offset, Bytecode::ReturnOrRaiseException);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_return_to_native(uint32_t source_offset)
    {
        return emit_opcode(source_offset, Bytecode::ReturnToNative);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_return_exception_marker_to_native(
        uint32_t source_offset)
    {
        return emit_opcode(source_offset,
                           Bytecode::ReturnExceptionMarkerToNative);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_lda_active_exception(uint32_t source_offset)
    {
        return emit_opcode(source_offset, Bytecode::LdaActiveException);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_active_exception_is_instance(uint32_t source_offset)
    {
        return emit_opcode(source_offset, Bytecode::ActiveExceptionIsInstance);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_drain_active_exception_into(uint32_t source_offset,
                                                        RegisterIndex reg)
    {
        return emit_opcode_reg(source_offset,
                               Bytecode::DrainActiveExceptionInto, reg);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_clear_active_exception(uint32_t source_offset)
    {
        return emit_opcode(source_offset, Bytecode::ClearActiveException);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_reraise_active_exception(uint32_t source_offset)
    {
        return emit_opcode(source_offset, Bytecode::ReraiseActiveException);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_build_class(uint32_t source_offset)
    {
        return emit_opcode(source_offset, Bytecode::BuildClass);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_check_init_returned_none(uint32_t source_offset)
    {
        return emit_opcode(source_offset, Bytecode::CheckInitReturnedNone);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_raise_assertion_error(uint32_t source_offset)
    {
        return emit_opcode(source_offset, Bytecode::RaiseAssertionError);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_raise_assertion_error_with_message(
        uint32_t source_offset)
    {
        return emit_opcode(source_offset,
                           Bytecode::RaiseAssertionErrorWithMessage);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_raise_unwind(uint32_t source_offset)
    {
        return emit_opcode(source_offset, Bytecode::RaiseUnwind);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_raise_unwind_with_context(uint32_t source_offset,
                                                      RegisterIndex context_reg)
    {
        return emit_opcode_reg(source_offset, Bytecode::RaiseUnwindWithContext,
                               context_reg);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_raise_bare(uint32_t source_offset)
    {
        return emit_opcode(source_offset, Bytecode::RaiseBare);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_create_os_error(uint32_t source_offset,
                                            RegisterIndex class_reg)
    {
        return emit_opcode_reg(source_offset, Bytecode::CreateOSError,
                               class_reg);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_create_instance_known_class(uint32_t source_offset,
                                                        uint8_t class_idx)
    {
        return emit_opcode_constant_idx(
            source_offset, Bytecode::CreateInstanceKnownClass, class_idx);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_create_list_known_class(uint32_t source_offset,
                                                    uint8_t class_idx)
    {
        return emit_opcode_constant_idx(
            source_offset, Bytecode::CreateListKnownClass, class_idx);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_create_exception_known_class(uint32_t source_offset,
                                                         uint8_t class_idx)
    {
        return emit_opcode_constant_idx(
            source_offset, Bytecode::CreateExceptionKnownClass, class_idx);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_create_stop_iteration_known_class(
        uint32_t source_offset, uint8_t class_idx)
    {
        return emit_opcode_constant_idx(
            source_offset, Bytecode::CreateStopIterationKnownClass, class_idx);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_is_instance_of_known_class(uint32_t source_offset,
                                                       uint8_t class_idx)
    {
        return emit_opcode_constant_idx(
            source_offset, Bytecode::IsInstanceOfKnownClass, class_idx);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_create_function(uint32_t source_offset,
                                            uint8_t code_idx)
    {
        return emit_opcode_constant_idx(source_offset, Bytecode::CreateFunction,
                                        code_idx);
    }

    Expected<uint32_t> CodeObjectBuilder::emit_create_function_with_defaults(
        uint32_t source_offset, uint8_t code_idx, RegisterIndex defaults_reg)
    {
        return emit_opcode_constant_idx_reg(
            source_offset, Bytecode::CreateFunctionWithDefaults, code_idx,
            defaults_reg);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_copy_free_vars(uint32_t source_offset)
    {
        return Expected<uint32_t>::ok(
            emplace_back(source_offset, uint8_t(Bytecode::CopyFreeVars)));
    }

    Expected<uint32_t> CodeObjectBuilder::emit_create_function_with_closure(
        uint32_t source_offset, uint8_t code_idx, RegisterIndex closure_reg)
    {
        return emit_opcode_constant_idx_reg(source_offset,
                                            Bytecode::CreateFunctionWithClosure,
                                            code_idx, closure_reg);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_create_function_with_defaults_and_closure(
        uint32_t source_offset, uint8_t code_idx, RegisterIndex defaults_reg,
        RegisterIndex closure_reg)
    {
        uint32_t offset = emplace_back(
            source_offset,
            uint8_t(Bytecode::CreateFunctionWithDefaultsAndClosure));
        emplace_back(source_offset, code_idx);
        emplace_back(source_offset,
                     CL_TRY(encode_register_operand(defaults_reg)));
        emplace_back(source_offset,
                     CL_TRY(encode_register_operand(closure_reg)));
        return Expected<uint32_t>::ok(offset);
    }

    Expected<uint32_t> CodeObjectBuilder::emit_create_tuple(
        uint32_t source_offset, RegisterIndex first_reg, uint8_t n_regs)
    {
        return emit_opcode_reg_range(source_offset, Bytecode::CreateTuple,
                                     first_reg, n_regs);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_create_list(uint32_t source_offset,
                                        RegisterIndex first_reg, uint8_t n_regs)
    {
        return emit_opcode_reg_range(source_offset, Bytecode::CreateList,
                                     first_reg, n_regs);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_list_append(uint32_t source_offset,
                                        RegisterIndex builder_reg)
    {
        return emit_opcode_reg(source_offset, Bytecode::ListAppend,
                               builder_reg);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_build_call_keywords(uint32_t source_offset,
                                                RegisterIndex callable_reg,
                                                RegisterIndex dict_reg)
    {
        return emit_opcode_reg_reg(source_offset, Bytecode::BuildCallKeywords,
                                   callable_reg, dict_reg);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_merge_call_keywords(uint32_t source_offset,
                                                RegisterIndex callable_reg,
                                                RegisterIndex dict_reg)
    {
        return emit_opcode_reg_reg(source_offset, Bytecode::MergeCallKeywords,
                                   callable_reg, dict_reg);
    }

    Expected<uint32_t> CodeObjectBuilder::emit_add_call_keyword(
        uint32_t source_offset, RegisterIndex callable_reg,
        RegisterIndex dict_reg, uint8_t name_const, RegisterIndex value_reg)
    {
        uint32_t result =
            emplace_back(source_offset, uint8_t(Bytecode::AddCallKeyword));
        emplace_back(source_offset,
                     CL_TRY(encode_register_operand(callable_reg)));
        emplace_back(source_offset, CL_TRY(encode_register_operand(dict_reg)));
        emplace_back(source_offset, name_const);
        emplace_back(source_offset, CL_TRY(encode_register_operand(value_reg)));
        return Expected<uint32_t>::ok(result);
    }
    Expected<uint32_t> CodeObjectBuilder::emit_dict_next_entry(
        uint32_t source_offset, RegisterIndex source_reg,
        RegisterIndex index_reg, RegisterIndex entry_reg)
    {
        uint32_t result =
            emplace_back(source_offset, uint8_t(Bytecode::DictNextEntry));
        emplace_back(source_offset,
                     CL_TRY(encode_register_operand(source_reg)));
        emplace_back(source_offset, CL_TRY(encode_register_operand(index_reg)));
        emplace_back(source_offset, CL_TRY(encode_register_operand(entry_reg)));
        return Expected<uint32_t>::ok(result);
    }
    Expected<uint32_t>
    CodeObjectBuilder::emit_dict_try_string_keyed_insert_if_absent(
        uint32_t source_offset, RegisterIndex dict_reg, RegisterIndex key_reg,
        RegisterIndex value_reg, RegisterIndex result_reg)
    {
        uint32_t result = emplace_back(
            source_offset, uint8_t(Bytecode::DictTryStringKeyedInsertIfAbsent));
        emplace_back(source_offset, CL_TRY(encode_register_operand(dict_reg)));
        emplace_back(source_offset, CL_TRY(encode_register_operand(key_reg)));
        emplace_back(source_offset, CL_TRY(encode_register_operand(value_reg)));
        emplace_back(source_offset,
                     CL_TRY(encode_register_operand(result_reg)));
        return Expected<uint32_t>::ok(result);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_list_extend(uint32_t source_offset,
                                        RegisterIndex builder_reg)
    {
        return emit_opcode_reg(source_offset, Bytecode::ListExtend,
                               builder_reg);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_list_to_tuple(uint32_t source_offset,
                                          RegisterIndex builder_reg)
    {
        return emit_opcode_reg(source_offset, Bytecode::ListToTuple,
                               builder_reg);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_to_exact_tuple(uint32_t source_offset,
                                           RegisterIndex source_reg)
    {
        return emit_opcode_reg(source_offset, Bytecode::ToExactTuple,
                               source_reg);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_to_exact_list(uint32_t source_offset,
                                          RegisterIndex source_reg)
    {
        return emit_opcode_reg(source_offset, Bytecode::ToExactList,
                               source_reg);
    }

    Expected<uint32_t> CodeObjectBuilder::emit_create_dict(
        uint32_t source_offset, RegisterIndex first_reg, uint8_t n_entries)
    {
        return emit_opcode_reg_range(source_offset, Bytecode::CreateDict,
                                     first_reg, n_entries);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_create_binary_slice(uint32_t source_offset,
                                                RegisterIndex start_reg)
    {
        return emit_opcode_reg(source_offset, Bytecode::CreateBinarySlice,
                               start_reg);
    }

    Expected<uint32_t> CodeObjectBuilder::emit_create_ternary_slice(
        uint32_t source_offset, RegisterIndex start_reg, RegisterIndex stop_reg)
    {
        uint32_t result =
            emplace_back(source_offset, uint8_t(Bytecode::CreateTernarySlice));
        emplace_back(source_offset, CL_TRY(encode_register_operand(start_reg)));
        emplace_back(source_offset, CL_TRY(encode_register_operand(stop_reg)));
        return Expected<uint32_t>::ok(result);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_create_class(uint32_t source_offset,
                                         uint8_t body_constant_idx,
                                         RegisterIndex first_arg_reg)
    {
        assert_call_args_are_topmost(first_arg_reg, ClassBodyParameterCount);
        return emit_opcode_constant_idx_reg(source_offset,
                                            Bytecode::CreateClass,
                                            body_constant_idx, first_arg_reg);
    }

    Expected<uint32_t> CodeObjectBuilder::emit_load_method(
        uint32_t source_offset, RegisterIndex base_reg, uint8_t name_idx,
        RegisterIndex pair_reg)
    {
        uint8_t cache_idx = CL_TRY(allocate_attribute_read_cache());
        uint32_t offset = CL_TRY(emit_opcode_reg_constant_idx_cache_idx(
            source_offset, Bytecode::LoadMethod, base_reg, name_idx,
            cache_idx));
        CL_TRY(emit_opcode_reg(source_offset, Bytecode::FinishLoadMethod,
                               pair_reg));
        return Expected<uint32_t>::ok(offset);
    }

    Expected<uint32_t> CodeObjectBuilder::emit_load_attr(
        uint32_t source_offset, RegisterIndex receiver_reg, uint8_t name_idx)
    {
        uint8_t cache_idx = CL_TRY(allocate_attribute_read_cache());
        return emit_opcode_reg_constant_idx_cache_idx(
            source_offset, Bytecode::LoadAttr, receiver_reg, name_idx,
            cache_idx);
    }

    Expected<uint32_t> CodeObjectBuilder::emit_store_attr(
        uint32_t source_offset, RegisterIndex receiver_reg, uint8_t name_idx)
    {
        uint8_t cache_idx = CL_TRY(allocate_attribute_mutation_cache());
        return emit_opcode_reg_constant_idx_cache_idx(
            source_offset, Bytecode::StoreAttr, receiver_reg, name_idx,
            cache_idx);
    }

    Expected<uint32_t> CodeObjectBuilder::emit_del_attr(
        uint32_t source_offset, RegisterIndex receiver_reg, uint8_t name_idx)
    {
        uint8_t cache_idx = CL_TRY(allocate_attribute_mutation_cache());
        return emit_opcode_reg_constant_idx_cache_idx(
            source_offset, Bytecode::DelAttr, receiver_reg, name_idx,
            cache_idx);
    }

    Expected<uint32_t> CodeObjectBuilder::emit_call_special_method(
        uint32_t source_offset, RegisterIndex first_arg_reg, uint8_t name_idx,
        uint8_t argc, uint8_t missing_exception_type_idx,
        uint8_t missing_exception_message_idx)
    {
        assert_call_args_are_topmost(first_arg_reg, uint32_t(argc) + 1);
        Bytecode opcode;
        switch(argc)
        {
            case 0:
                opcode = Bytecode::CallSpecialMethod0;
                break;
            case 1:
                opcode = Bytecode::CallSpecialMethod1;
                break;
            case 2:
                opcode = Bytecode::CallSpecialMethod2;
                break;
            case 3:
                opcode = Bytecode::CallSpecialMethod3;
                break;
            default:
                return Expected<uint32_t>::raise_exception(
                    thread, L"OverflowError",
                    L"special method calls support at most 3 arguments");
        }
        uint8_t cache_idx = CL_TRY(allocate_operator_cache());
        uint32_t result = emplace_back(source_offset, uint8_t(opcode));
        emplace_back(source_offset,
                     CL_TRY(encode_register_operand(first_arg_reg)));
        emplace_back(source_offset, name_idx);
        emplace_back(source_offset, cache_idx);
        emplace_back(source_offset, missing_exception_type_idx);
        emplace_back(source_offset, missing_exception_message_idx);
        return Expected<uint32_t>::ok(result);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_get_item(uint32_t source_offset,
                                     RegisterIndex receiver_reg)
    {
        uint8_t cache_idx = CL_TRY(allocate_operator_cache());
        uint32_t result =
            emplace_back(source_offset, uint8_t(Bytecode::GetItem));
        emplace_back(source_offset,
                     CL_TRY(encode_register_operand(receiver_reg)));
        emplace_back(source_offset, cache_idx);
        return Expected<uint32_t>::ok(result);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_get_item_from(uint32_t source_offset,
                                          RegisterIndex receiver_reg,
                                          RegisterIndex key_reg)
    {
        uint8_t cache_idx = CL_TRY(allocate_operator_cache());
        uint32_t result =
            emplace_back(source_offset, uint8_t(Bytecode::GetItemFrom));
        emplace_back(source_offset,
                     CL_TRY(encode_register_operand(receiver_reg)));
        emplace_back(source_offset, CL_TRY(encode_register_operand(key_reg)));
        emplace_back(source_offset, cache_idx);
        return Expected<uint32_t>::ok(result);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_set_item(uint32_t source_offset,
                                     RegisterIndex receiver_reg,
                                     RegisterIndex value_reg)
    {
        uint8_t cache_idx = CL_TRY(allocate_operator_cache());
        uint32_t result =
            emplace_back(source_offset, uint8_t(Bytecode::SetItem));
        emplace_back(source_offset,
                     CL_TRY(encode_register_operand(receiver_reg)));
        emplace_back(source_offset, CL_TRY(encode_register_operand(value_reg)));
        emplace_back(source_offset, cache_idx);
        return Expected<uint32_t>::ok(result);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_del_item(uint32_t source_offset,
                                     RegisterIndex receiver_reg)
    {
        uint8_t cache_idx = CL_TRY(allocate_operator_cache());
        uint32_t result =
            emplace_back(source_offset, uint8_t(Bytecode::DelItem));
        emplace_back(source_offset,
                     CL_TRY(encode_register_operand(receiver_reg)));
        emplace_back(source_offset, cache_idx);
        return Expected<uint32_t>::ok(result);
    }

    Expected<uint32_t> CodeObjectBuilder::emit_jump(uint32_t source_offset,
                                                    JumpTarget &target,
                                                    JumpKind kind)
    {
        return emit_jump(source_offset,
                         kind == JumpKind::Loop ? Bytecode::LoopJump
                                                : Bytecode::Jump,
                         target);
    }

    Expected<uint32_t> CodeObjectBuilder::emit_conditional_jump(
        uint32_t source_offset, JumpTarget &target, JumpOn when, JumpKind kind)
    {
        if(kind == JumpKind::Loop)
            return emit_jump(source_offset,
                             when == JumpOn::True ? Bytecode::LoopJumpIfTrue
                                                  : Bytecode::LoopJumpIfFalse,
                             target);
        return emit_jump(source_offset,
                         when == JumpOn::True ? Bytecode::JumpIfTrue
                                              : Bytecode::JumpIfFalse,
                         target);
    }

    Expected<uint32_t> CodeObjectBuilder::emit_jump(uint32_t source_offset,
                                                    JumpTarget &target)
    {
        return emit_jump(source_offset, target, JumpKind::Forward);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_jump_if_false(uint32_t source_offset,
                                          JumpTarget &target)
    {
        return emit_conditional_jump(source_offset, target, JumpOn::False,
                                     JumpKind::Forward);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_jump_if_true(uint32_t source_offset,
                                         JumpTarget &target)
    {
        return emit_conditional_jump(source_offset, target, JumpOn::True,
                                     JumpKind::Forward);
    }

    Expected<uint32_t> CodeObjectBuilder::emit_loop_jump(uint32_t source_offset,
                                                         JumpTarget &target)
    {
        return emit_jump(source_offset, target, JumpKind::Loop);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_loop_jump_if_false(uint32_t source_offset,
                                               JumpTarget &target)
    {
        return emit_conditional_jump(source_offset, target, JumpOn::False,
                                     JumpKind::Loop);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_loop_jump_if_true(uint32_t source_offset,
                                              JumpTarget &target)
    {
        return emit_conditional_jump(source_offset, target, JumpOn::True,
                                     JumpKind::Loop);
    }

    Expected<uint32_t> CodeObjectBuilder::emit_jump_if_equal_smi(
        uint32_t source_offset, int8_t expected, JumpTarget &target)
    {
        uint32_t result =
            emplace_back(source_offset, uint8_t(Bytecode::JumpIfEqualSmi));
        emplace_back(source_offset, uint8_t(expected));
        uint32_t relocation_pos = code_obj->code.size();
        emplace_back(source_offset, 0);
        emplace_back(source_offset, 0);
        CL_TRY(target.add_relocation(relocation_pos));
        return Expected<uint32_t>::ok(result);
    }

    Expected<uint32_t> CodeObjectBuilder::emit_for_iter(
        uint32_t source_offset, RegisterIndex iterator_reg, JumpTarget &target)
    {
        return emit_opcode_reg_jump(source_offset, Bytecode::ForIter,
                                    iterator_reg, target);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_for_prep_range(uint32_t source_offset, Bytecode op,
                                           RegisterIndex range_regs,
                                           JumpTarget &target)
    {
        assert(op == Bytecode::ForPrepRange1 || op == Bytecode::ForPrepRange2 ||
               op == Bytecode::ForPrepRange3);
        return emit_opcode_reg_jump(source_offset, op, range_regs, target);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_for_iter_range(uint32_t source_offset, Bytecode op,
                                           RegisterIndex range_regs,
                                           JumpTarget &target)
    {
        assert(op == Bytecode::ForIterRange1 ||
               op == Bytecode::ForIterRangeStep);
        return emit_opcode_reg_jump(source_offset, op, range_regs, target);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_operator_reg(uint32_t source_offset, Bytecode op,
                                         RegisterIndex lhs_reg)
    {
        assert(op != Bytecode::Invalid);
        uint32_t result = emplace_back(source_offset, uint8_t(op));
        emplace_back(source_offset, CL_TRY(encode_register_operand(lhs_reg)));
        CL_TRY(emit_operator_cache_suffix(source_offset, op));
        return Expected<uint32_t>::ok(result);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_operator_smi(uint32_t source_offset, Bytecode op,
                                         int8_t rhs)
    {
        assert(op != Bytecode::Invalid);
        uint32_t result = emplace_back(source_offset, uint8_t(op));
        emplace_back(source_offset, rhs);
        CL_TRY(emit_operator_cache_suffix(source_offset, op));
        return Expected<uint32_t>::ok(result);
    }

    Expected<uint32_t> CodeObjectBuilder::emit_ternary_operator(
        uint32_t source_offset, Bytecode op, RegisterIndex operand0_reg,
        RegisterIndex operand1_reg)
    {
        assert(op == Bytecode::TernaryPow);
        uint32_t result = emplace_back(source_offset, uint8_t(op));
        emplace_back(source_offset,
                     CL_TRY(encode_register_operand(operand0_reg)));
        emplace_back(source_offset,
                     CL_TRY(encode_register_operand(operand1_reg)));
        CL_TRY(emit_operator_cache_suffix(source_offset, op));
        return Expected<uint32_t>::ok(result);
    }

    Expected<uint32_t> CodeObjectBuilder::emit_unary_op(uint32_t source_offset,
                                                        Bytecode op)
    {
        uint32_t result = CL_TRY(emit_opcode(source_offset, op));
        CL_TRY(emit_operator_cache_suffix(source_offset, op));
        return Expected<uint32_t>::ok(result);
    }

    Expected<uint32_t> CodeObjectBuilder::emit_dict_promote_string_keyed(
        uint32_t source_offset, RegisterIndex receiver_reg)
    {
        return emit_opcode_reg(source_offset, Bytecode::DictPromoteStringKeyed,
                               receiver_reg);
    }

    Expected<uint32_t> CodeObjectBuilder::emit_dict_try_string_keyed_setdefault(
        uint32_t source_offset, RegisterIndex receiver_reg,
        RegisterIndex key_reg, RegisterIndex default_reg,
        RegisterIndex result_reg)
    {
        uint32_t result = emplace_back(
            source_offset, uint8_t(Bytecode::DictTryStringKeyedSetDefault));
        emplace_back(source_offset,
                     CL_TRY(encode_register_operand(receiver_reg)));
        emplace_back(source_offset, CL_TRY(encode_register_operand(key_reg)));
        emplace_back(source_offset,
                     CL_TRY(encode_register_operand(default_reg)));
        emplace_back(source_offset,
                     CL_TRY(encode_register_operand(result_reg)));
        return Expected<uint32_t>::ok(result);
    }

    Expected<uint32_t> CodeObjectBuilder::emit_dict_try_string_keyed_pop(
        uint32_t source_offset, RegisterIndex receiver_reg,
        RegisterIndex key_reg, RegisterIndex result_reg)
    {
        uint32_t result = emplace_back(
            source_offset, uint8_t(Bytecode::DictTryStringKeyedPop));
        emplace_back(source_offset,
                     CL_TRY(encode_register_operand(receiver_reg)));
        emplace_back(source_offset, CL_TRY(encode_register_operand(key_reg)));
        emplace_back(source_offset,
                     CL_TRY(encode_register_operand(result_reg)));
        return Expected<uint32_t>::ok(result);
    }

    Expected<uint32_t> CodeObjectBuilder::emit_dict_probe_start(
        uint32_t source_offset, RegisterIndex receiver_reg,
        RegisterIndex generation_reg, RegisterIndex hash_idx_reg)
    {
        uint32_t result =
            emplace_back(source_offset, uint8_t(Bytecode::DictProbeStart));
        emplace_back(source_offset,
                     CL_TRY(encode_register_operand(receiver_reg)));
        emplace_back(source_offset,
                     CL_TRY(encode_register_operand(generation_reg)));
        emplace_back(source_offset,
                     CL_TRY(encode_register_operand(hash_idx_reg)));
        return Expected<uint32_t>::ok(result);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_dict_probe_for_lookup(uint32_t source_offset,
                                                  RegisterIndex receiver_reg,
                                                  RegisterIndex hash_idx_reg)
    {
        uint32_t result =
            emplace_back(source_offset, uint8_t(Bytecode::DictProbeForLookup));
        emplace_back(source_offset,
                     CL_TRY(encode_register_operand(receiver_reg)));
        emplace_back(source_offset,
                     CL_TRY(encode_register_operand(hash_idx_reg)));
        return Expected<uint32_t>::ok(result);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_dict_probe_for_insert(uint32_t source_offset,
                                                  RegisterIndex receiver_reg,
                                                  RegisterIndex hash_idx_reg)
    {
        uint32_t result =
            emplace_back(source_offset, uint8_t(Bytecode::DictProbeForInsert));
        emplace_back(source_offset,
                     CL_TRY(encode_register_operand(receiver_reg)));
        emplace_back(source_offset,
                     CL_TRY(encode_register_operand(hash_idx_reg)));
        return Expected<uint32_t>::ok(result);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_dict_probe_advance(uint32_t source_offset,
                                               RegisterIndex receiver_reg)
    {
        return emit_opcode_reg(source_offset, Bytecode::DictProbeAdvance,
                               receiver_reg);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_dict_entry_key(uint32_t source_offset,
                                           RegisterIndex receiver_reg)
    {
        return emit_opcode_reg(source_offset, Bytecode::DictEntryKey,
                               receiver_reg);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_dict_entry_value(uint32_t source_offset,
                                             RegisterIndex receiver_reg)
    {
        return emit_opcode_reg(source_offset, Bytecode::DictEntryValue,
                               receiver_reg);
    }

    Expected<uint32_t> CodeObjectBuilder::emit_dict_entry_still_matches(
        uint32_t source_offset, RegisterIndex receiver_reg,
        RegisterIndex generation_reg, RegisterIndex hash_idx_reg,
        RegisterIndex entry_idx_reg, RegisterIndex candidate_key_reg)
    {
        uint32_t result = emplace_back(
            source_offset, uint8_t(Bytecode::DictEntryStillMatches));
        emplace_back(source_offset,
                     CL_TRY(encode_register_operand(receiver_reg)));
        emplace_back(source_offset,
                     CL_TRY(encode_register_operand(generation_reg)));
        emplace_back(source_offset,
                     CL_TRY(encode_register_operand(hash_idx_reg)));
        emplace_back(source_offset,
                     CL_TRY(encode_register_operand(entry_idx_reg)));
        emplace_back(source_offset,
                     CL_TRY(encode_register_operand(candidate_key_reg)));
        return Expected<uint32_t>::ok(result);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_dict_resize_for_insert(uint32_t source_offset,
                                                   RegisterIndex receiver_reg)
    {
        return emit_opcode_reg(source_offset, Bytecode::DictResizeForInsert,
                               receiver_reg);
    }

    Expected<uint32_t> CodeObjectBuilder::emit_dict_insert_new(
        uint32_t source_offset, RegisterIndex receiver_reg,
        RegisterIndex hash_idx_reg, RegisterIndex first_tombstone_idx_reg,
        RegisterIndex hash_reg, RegisterIndex key_reg, RegisterIndex value_reg)
    {
        uint32_t result =
            emplace_back(source_offset, uint8_t(Bytecode::DictInsertNew));
        emplace_back(source_offset,
                     CL_TRY(encode_register_operand(receiver_reg)));
        emplace_back(source_offset,
                     CL_TRY(encode_register_operand(hash_idx_reg)));
        emplace_back(source_offset,
                     CL_TRY(encode_register_operand(first_tombstone_idx_reg)));
        emplace_back(source_offset, CL_TRY(encode_register_operand(hash_reg)));
        emplace_back(source_offset, CL_TRY(encode_register_operand(key_reg)));
        emplace_back(source_offset, CL_TRY(encode_register_operand(value_reg)));
        return Expected<uint32_t>::ok(result);
    }

    Expected<uint32_t> CodeObjectBuilder::emit_dict_overwrite_entry(
        uint32_t source_offset, RegisterIndex receiver_reg,
        RegisterIndex entry_idx_reg, RegisterIndex value_reg)
    {
        uint32_t result =
            emplace_back(source_offset, uint8_t(Bytecode::DictOverwriteEntry));
        emplace_back(source_offset,
                     CL_TRY(encode_register_operand(receiver_reg)));
        emplace_back(source_offset,
                     CL_TRY(encode_register_operand(entry_idx_reg)));
        emplace_back(source_offset, CL_TRY(encode_register_operand(value_reg)));
        return Expected<uint32_t>::ok(result);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_dict_delete_entry(uint32_t source_offset,
                                              RegisterIndex receiver_reg,
                                              RegisterIndex hash_idx_reg)
    {
        uint32_t result =
            emplace_back(source_offset, uint8_t(Bytecode::DictDeleteEntry));
        emplace_back(source_offset,
                     CL_TRY(encode_register_operand(receiver_reg)));
        emplace_back(source_offset,
                     CL_TRY(encode_register_operand(hash_idx_reg)));
        return Expected<uint32_t>::ok(result);
    }

    Expected<uint32_t> CodeObjectBuilder::emit_to_bool(uint32_t source_offset)
    {
        uint8_t cache_idx = CL_TRY(allocate_operator_cache());
        uint32_t result = CL_TRY(emit_opcode(source_offset, Bytecode::ToBool));
        emplace_back(source_offset, cache_idx);
        CL_TRY(emit_opcode(source_offset, Bytecode::FinishTruthiness));
        return Expected<uint32_t>::ok(result);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_to_bool_not(uint32_t source_offset)
    {
        uint8_t cache_idx = CL_TRY(allocate_operator_cache());
        uint32_t result =
            CL_TRY(emit_opcode(source_offset, Bytecode::ToBoolNot));
        emplace_back(source_offset, cache_idx);
        CL_TRY(emit_opcode(source_offset, Bytecode::FinishTruthinessNot));
        return Expected<uint32_t>::ok(result);
    }

    Expected<uint32_t> CodeObjectBuilder::emit_call_code_object(
        uint32_t source_offset, uint8_t code_object_idx,
        RegisterIndex first_arg_reg, uint8_t argc)
    {
        assert_call_args_are_topmost(first_arg_reg,
                                     std::max<uint32_t>(argc, 1));
        return emit_opcode_constant_idx_reg_argc(
            source_offset, Bytecode::CallCodeObject, code_object_idx,
            first_arg_reg, argc);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_import_name(uint32_t source_offset,
                                        uint8_t name_idx, uint8_t level)
    {
        uint32_t result = CL_TRY(emit_opcode_constant_idx(
            source_offset, Bytecode::ImportName, name_idx));
        emplace_back(source_offset, level);
        return Expected<uint32_t>::ok(result);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_import_from(uint32_t source_offset,
                                        uint8_t name_idx)
    {
        return emit_opcode_constant_idx(source_offset, Bytecode::ImportFrom,
                                        name_idx);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_call_intrinsic(uint32_t source_offset, Bytecode op,
                                           uint8_t target_idx)
    {
        assert(
            op == Bytecode::CallIntrinsic0 || op == Bytecode::CallIntrinsic1 ||
            op == Bytecode::CallIntrinsic2 || op == Bytecode::CallIntrinsic3 ||
            op == Bytecode::CallIntrinsic4 || op == Bytecode::CallIntrinsic5 ||
            op == Bytecode::CallIntrinsic6 || op == Bytecode::CallIntrinsic7);
        return emit_opcode_native_target_idx(source_offset, op, target_idx);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_call_extension(uint32_t source_offset, Bytecode op,
                                           uint8_t target_idx)
    {
        assert(
            op == Bytecode::CallExtension0 || op == Bytecode::CallExtension1 ||
            op == Bytecode::CallExtension2 || op == Bytecode::CallExtension3 ||
            op == Bytecode::CallExtension4 || op == Bytecode::CallExtension5 ||
            op == Bytecode::CallExtension6 || op == Bytecode::CallExtension7);
        return emit_opcode_native_target_idx(source_offset, op, target_idx);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_call_runtime_intrinsic0(uint32_t source_offset,
                                                    RuntimeIntrinsic0 intrinsic)
    {
        uint32_t result = emplace_back(
            source_offset, uint8_t(Bytecode::CallRuntimeIntrinsic0));
        emplace_back(source_offset, uint8_t(intrinsic));
        return Expected<uint32_t>::ok(result);
    }

    Expected<uint32_t> CodeObjectBuilder::emit_call_expanded(
        uint32_t source_offset, RegisterIndex callable_reg,
        RegisterIndex containers_reg, RegisterIndex first_arg_reg)
    {
        assert(callable_reg < first_arg_reg);
        return emit_expanded_call(Bytecode::CallExpanded, source_offset,
                                  callable_reg, containers_reg, first_arg_reg);
    }

    Expected<uint32_t> CodeObjectBuilder::emit_call_method_expanded(
        uint32_t source_offset, RegisterIndex pair_reg,
        RegisterIndex containers_reg, RegisterIndex first_arg_reg)
    {
        assert(pair_reg + 1 < first_arg_reg);
        assert(pair_reg + 1 < containers_reg || containers_reg + 1 < pair_reg);
        return emit_expanded_call(Bytecode::CallMethodExpanded, source_offset,
                                  pair_reg, containers_reg, first_arg_reg);
    }

    Expected<uint32_t> CodeObjectBuilder::emit_expanded_call(
        Bytecode opcode, uint32_t source_offset, RegisterIndex target_reg,
        RegisterIndex containers_reg, RegisterIndex first_arg_reg)
    {
        assert_call_args_are_topmost(first_arg_reg, 1);
        assert(containers_reg + 1 < first_arg_reg);
        uint8_t cache_idx = CL_TRY(allocate_expanded_call_cache());
        uint32_t result = emplace_back(source_offset, uint8_t(opcode));
        emplace_back(source_offset,
                     CL_TRY(encode_register_operand(target_reg)));
        emplace_back(source_offset,
                     CL_TRY(encode_register_operand(containers_reg)));
        emplace_back(source_offset,
                     CL_TRY(encode_register_operand(first_arg_reg)));
        emplace_back(source_offset, cache_idx);
        return Expected<uint32_t>::ok(result);
    }

    Expected<uint32_t> CodeObjectBuilder::emit_call_positional(
        uint32_t source_offset, RegisterIndex callable_reg,
        RegisterIndex first_arg_reg, uint8_t argc)
    {
        assert_call_args_are_topmost(first_arg_reg,
                                     std::max<uint32_t>(argc, 1));
        uint32_t result =
            emplace_back(source_offset, uint8_t(Bytecode::CallPositional));
        uint8_t cache_idx = CL_TRY(allocate_function_call_cache());
        emplace_back(source_offset,
                     CL_TRY(encode_register_operand(callable_reg)));
        emplace_back(source_offset,
                     CL_TRY(encode_register_operand(first_arg_reg)));
        emplace_back(source_offset, argc);
        emplace_back(source_offset, cache_idx);
        return Expected<uint32_t>::ok(result);
    }

    Expected<uint32_t> CodeObjectBuilder::emit_call_keyword(
        uint32_t source_offset, RegisterIndex callable_reg,
        RegisterIndex first_arg_reg, uint8_t n_pos_args,
        RegisterIndex first_kw_value_reg, uint8_t n_kw_args,
        uint8_t keyword_names_idx)
    {
        assert_call_args_are_topmost(first_arg_reg,
                                     std::max<uint32_t>(n_pos_args, 1));
        uint32_t result =
            emplace_back(source_offset, uint8_t(Bytecode::CallKeyword));
        uint8_t cache_idx = CL_TRY(allocate_keyword_call_cache());
        emplace_back(source_offset,
                     CL_TRY(encode_register_operand(callable_reg)));
        emplace_back(source_offset,
                     CL_TRY(encode_register_operand(first_arg_reg)));
        emplace_back(source_offset, n_pos_args);
        emplace_back(source_offset,
                     CL_TRY(encode_register_operand(first_kw_value_reg)));
        emplace_back(source_offset, n_kw_args);
        emplace_back(source_offset, keyword_names_idx);
        emplace_back(source_offset, cache_idx);
        return Expected<uint32_t>::ok(result);
    }

    Expected<uint32_t> CodeObjectBuilder::emit_call_method_positional(
        uint32_t source_offset, RegisterIndex pair_reg, uint8_t n_pos_args)
    {
        assert_call_args_are_topmost(pair_reg + 1, uint32_t(n_pos_args) + 1);
        uint8_t cache_idx = CL_TRY(allocate_function_call_cache());
        uint32_t result = emplace_back(source_offset,
                                       uint8_t(Bytecode::CallMethodPositional));
        emplace_back(source_offset, CL_TRY(encode_register_operand(pair_reg)));
        emplace_back(source_offset, n_pos_args);
        emplace_back(source_offset, cache_idx);
        return Expected<uint32_t>::ok(result);
    }

    Expected<uint32_t> CodeObjectBuilder::emit_call_method_keyword(
        uint32_t source_offset, RegisterIndex pair_reg, uint8_t n_pos_args,
        RegisterIndex first_kw_value_reg, uint8_t n_kw_args,
        uint8_t keyword_names_idx)
    {
        assert_call_args_are_topmost(pair_reg + 1, uint32_t(n_pos_args) + 1);
        assert(n_kw_args == 0 || first_kw_value_reg + n_kw_args <= pair_reg);
        uint8_t cache_idx = CL_TRY(allocate_keyword_call_cache());
        uint32_t result =
            emplace_back(source_offset, uint8_t(Bytecode::CallMethodKeyword));
        emplace_back(source_offset, CL_TRY(encode_register_operand(pair_reg)));
        emplace_back(source_offset, n_pos_args);
        emplace_back(source_offset,
                     CL_TRY(encode_register_operand(first_kw_value_reg)));
        emplace_back(source_offset, n_kw_args);
        emplace_back(source_offset, keyword_names_idx);
        emplace_back(source_offset, cache_idx);
        return Expected<uint32_t>::ok(result);
    }

    Expected<uint8_t> CodeObjectBuilder::allocate_constant(Value val)
    {
        uint64_t raw_value = uint64_t(val.as.integer);
        auto existing = constant_indices_by_raw_value.find(raw_value);
        if(existing != constant_indices_by_raw_value.end())
        {
            return Expected<uint8_t>::ok(uint8_t(existing->second));
        }

        uint32_t idx = code_obj->constant_table.size();
        uint8_t encoded_idx =
            CL_TRY(check_u8_operand_index(thread, idx, L"constant table"));
        code_obj->constant_table.emplace_back(val);
        constant_indices_by_raw_value.emplace(raw_value, idx);
        return Expected<uint8_t>::ok(encoded_idx);
    }

    Expected<uint8_t>
    CodeObjectBuilder::add_native_function_target(NativeFunctionTarget target)
    {
        uint32_t idx = code_obj->native_function_targets.size();
        uint8_t encoded_idx = CL_TRY(check_u8_operand_index(
            thread, idx, L"native function target table"));
        code_obj->native_function_targets.push_back(target);
        return Expected<uint8_t>::ok(encoded_idx);
    }

    uint32_t CodeObjectBuilder::add_exception_table_entry(JumpTarget &start,
                                                          JumpTarget &end,
                                                          JumpTarget &handler)
    {
        assert_not_finalized();
        uint32_t idx = code_obj->exception_table.size();
        code_obj->exception_table.push_back({0, 0, 0});
        start.add_exception_table_start_absolute_u32_relocation(idx).value();
        end.add_exception_table_end_absolute_u32_relocation(idx).value();
        handler.add_exception_table_handler_absolute_u32_relocation(idx)
            .value();
        return idx;
    }

    uint32_t CodeObjectBuilder::add_exception_table_entry(uint32_t start_pc,
                                                          uint32_t end_pc,
                                                          JumpTarget &handler)
    {
        assert_not_finalized();
        uint32_t idx = code_obj->exception_table.size();
        code_obj->exception_table.push_back({start_pc, end_pc, 0});
        handler.add_exception_table_handler_absolute_u32_relocation(idx)
            .value();
        return idx;
    }

    Expected<CodeObject *> CodeObjectBuilder::finalize()
    {
        assert_not_finalized();
        int32_t local_scope_size = FrameHeaderSize;
        if(code_obj->local_scope != nullptr)
        {
            local_scope_size = get_local_scope_ptr()->size();
            uint32_t named_local_and_header_slots =
                local_scope_size - get_padded_n_parameters();
            assert(named_local_and_header_slots >= FrameHeaderSize);
            code_obj->n_locals = named_local_and_header_slots - FrameHeaderSize;
        }
        assert(code_obj->n_freevars <= code_obj->n_locals);
        sync_temporary_reg_base();
        assert(temporary_reg == local_scope_size);
        assert(max_temporary_reg >= local_scope_size);
        code_obj->n_temporaries = max_temporary_reg - local_scope_size;
        uint32_t n_slots = code_obj->get_padded_n_ordinary_below_frame_slots() +
                           (has_continuation_slots ? 2 : 0);
        if(n_slots > UINT16_MAX)
        {
            return Expected<CodeObject *>::raise_exception(
                thread, L"SystemError", L"Enter slot count out of range");
        }
        assert((n_slots & 1) == 0);
        assert(Bytecode(code_obj->code[0]) == Bytecode::Enter);
        code_obj->interpreter_above_fp_slots =
            code_obj->get_padded_n_parameters() + FrameHeaderSize;
        code_obj->interpreter_below_fp_slots = uint16_t(n_slots);
        set_uint16(1, code_obj->interpreter_below_fp_slots);
        finalized = true;
        return Expected<CodeObject *>::ok(code_obj);
    }

    Expected<TValue<Function>> CodeObjectBuilder::finalize_immortal_function(
        VirtualMachine *vm, Optional<TValue<String>> docstring,
        Optional<TValue<Tuple>> default_parameters)
    {
        TValue<CodeObject> code =
            TValue<CodeObject>::from_oop(CL_TRY(finalize()));
        if(default_parameters.has_value())
        {
            return Expected<TValue<Function>>::ok(
                vm->make_immortal_object_value<Function>(code, docstring,
                                                         default_parameters));
        }
        return Expected<TValue<Function>>::ok(
            vm->make_immortal_object_value<Function>(code, docstring));
    }

    Expected<uint8_t> CodeObjectBuilder::allocate_attribute_read_cache()
    {
        uint32_t idx = code_obj->inline_caches.attribute_read_caches.size();
        uint8_t encoded_idx = CL_TRY(
            check_u8_operand_index(thread, idx, L"attribute read cache table"));
        code_obj->inline_caches.attribute_read_caches.emplace_back();
        return Expected<uint8_t>::ok(encoded_idx);
    }

    Expected<uint8_t> CodeObjectBuilder::allocate_attribute_mutation_cache()
    {
        uint32_t idx = code_obj->inline_caches.attribute_mutation_caches.size();
        uint8_t encoded_idx = CL_TRY(check_u8_operand_index(
            thread, idx, L"attribute mutation cache table"));
        code_obj->inline_caches.attribute_mutation_caches.emplace_back();
        return Expected<uint8_t>::ok(encoded_idx);
    }

    Expected<uint8_t> CodeObjectBuilder::allocate_module_global_read_cache()
    {
        uint32_t idx = code_obj->inline_caches.module_global_read_caches.size();
        uint8_t encoded_idx = CL_TRY(check_u8_operand_index(
            thread, idx, L"module global read cache table"));
        code_obj->inline_caches.module_global_read_caches.emplace_back();
        return Expected<uint8_t>::ok(encoded_idx);
    }

    Expected<uint8_t> CodeObjectBuilder::allocate_module_global_mutation_cache()
    {
        uint32_t idx =
            code_obj->inline_caches.module_global_mutation_caches.size();
        uint8_t encoded_idx = CL_TRY(check_u8_operand_index(
            thread, idx, L"module global mutation cache table"));
        code_obj->inline_caches.module_global_mutation_caches.emplace_back();
        return Expected<uint8_t>::ok(encoded_idx);
    }

    Expected<uint8_t> CodeObjectBuilder::allocate_function_call_cache()
    {
        uint32_t idx = code_obj->inline_caches.function_call_caches.size();
        uint8_t encoded_idx = CL_TRY(
            check_u8_operand_index(thread, idx, L"function call cache table"));
        code_obj->inline_caches.function_call_caches.emplace_back();
        return Expected<uint8_t>::ok(encoded_idx);
    }

    Expected<uint8_t> CodeObjectBuilder::allocate_operator_cache()
    {
        uint32_t idx = code_obj->inline_caches.operator_caches.size();
        uint8_t encoded_idx = CL_TRY(
            check_u8_operand_index(thread, idx, L"operator cache table"));
        code_obj->inline_caches.operator_caches.emplace_back();
        return Expected<uint8_t>::ok(encoded_idx);
    }

    Expected<void>
    CodeObjectBuilder::emit_operator_cache_suffix(uint32_t source_offset,
                                                  Bytecode op)
    {
        const BytecodeInfo &info = bytecode_info(op);
        if(info.cache_operand_index >= 0)
        {
            assert(info.format_info().operand(info.cache_operand_index).kind ==
                   BytecodeOperandKind::OperatorCache);
            uint8_t cache_idx = CL_TRY(allocate_operator_cache());
            emplace_back(source_offset, cache_idx);
        }
        if(info.format_info().continuation_offset)
            CL_TRY(emit_opcode(source_offset, continuation_opcode(op)));
        return Expected<void>::ok();
    }

    Expected<uint8_t> CodeObjectBuilder::allocate_expanded_call_cache()
    {
        uint32_t idx = code_obj->inline_caches.expanded_call_caches.size();
        uint8_t encoded_idx = CL_TRY(
            check_u8_operand_index(thread, idx, L"expanded call cache table"));
        code_obj->inline_caches.expanded_call_caches.emplace_back();
        return Expected<uint8_t>::ok(encoded_idx);
    }

    Expected<uint8_t> CodeObjectBuilder::allocate_keyword_call_cache()
    {
        uint32_t idx = code_obj->inline_caches.keyword_call_caches.size();
        uint8_t encoded_idx = CL_TRY(
            check_u8_operand_index(thread, idx, L"keyword call cache table"));
        code_obj->inline_caches.keyword_call_caches.emplace_back();
        return Expected<uint8_t>::ok(encoded_idx);
    }

    uint32_t CodeObjectBuilder::emplace_back(uint32_t source_offset, uint8_t c)
    {
        assert_not_finalized();
        uint32_t offset = code_obj->code.size();
        code_obj->code.push_back(c);
        code_obj->source_offsets.push_back(source_offset);
        return offset;
    }

    void CodeObjectBuilder::record_continuation_slots(Bytecode opcode)
    {
        switch(bytecode_info(opcode).compound_role)
        {
            case BytecodeCompoundRole::BinaryOperatorContinuation:
            case BytecodeCompoundRole::TernaryOperatorContinuation:
            case BytecodeCompoundRole::TruthinessContinuation:
            case BytecodeCompoundRole::ConditionalTruthinessContinuation:
                has_continuation_slots = true;
                break;
            default:
                break;
        }
    }

    Expected<uint32_t> CodeObjectBuilder::emit_opcode(uint32_t source_offset,
                                                      Bytecode c)
    {
        assert(c != Bytecode::Invalid);
        record_continuation_slots(c);
        return Expected<uint32_t>::ok(emplace_back(source_offset, uint8_t(c)));
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_instruction(uint32_t source_offset, Bytecode opcode,
                                        std::initializer_list<int64_t> operands)
    {
        assert_not_finalized();
        assert(is_valid_bytecode(opcode));
        const BytecodeInfo &info = bytecode_info(opcode);
        assert(operands.size() == info.format_info().operand_count);

        // The whole bundle shares one width, including operands on the tail.
        std::array<int64_t, BytecodeOperandLimit> values;
        OperandWidth width = OperandWidth::Default;
        size_t index = 0;
        for(int64_t value: operands)
        {
            BytecodeOperandKind kind = info.format_info().operand(index).kind;
            if(kind == BytecodeOperandKind::Register)
            {
                assert(value >= 0 && std::in_range<RegisterIndex>(value));
                value = frame_offset_for_register(RegisterIndex(value));
            }
            while(!info.format_info(width).operand(index).fits(value))
            {
                if(!is_scalable_operand(kind) || width == OperandWidth::Wide32)
                    return Expected<uint32_t>::raise_exception(
                        thread, L"SystemError",
                        L"Bytecode operand out of range");
                width = width == OperandWidth::Default ? OperandWidth::Wide16
                                                       : OperandWidth::Wide32;
            }
            values[index++] = value;
        }

        const BytecodeFormatInfo &layout = info.format_info(width);
        if(code_obj->code.size() > UINT32_MAX - layout.length())
            return Expected<uint32_t>::raise_exception(
                thread, L"SystemError", L"Bytecode size out of range");
        uint32_t start = uint32_t(code_obj->code.size());
        code_obj->code.resize(start + layout.length());
        code_obj->source_offsets.resize(start + layout.length(), source_offset);
        uint8_t *pc = code_obj->code.data() + start;
        write_bytecode_header(pc, opcode, width);
        if(layout.continuation_offset)
        {
            Bytecode tail = continuation_opcode(opcode);
            write_bytecode_header(pc + layout.continuation_offset, tail, width);
            record_continuation_slots(tail);
        }
        for(size_t i = 0; i < layout.operand_count; ++i)
            write_operand(pc, layout.operand(i), values[i]);
        return Expected<uint32_t>::ok(start);
    }

    Expected<uint32_t> CodeObjectBuilder::emit_opcode_constant_idx(
        uint32_t source_offset, Bytecode c, uint8_t constant_idx)
    {
        assert(c != Bytecode::Invalid);
        uint32_t result = emplace_back(source_offset, uint8_t(c));
        emplace_back(source_offset, constant_idx);
        return Expected<uint32_t>::ok(result);
    }

    Expected<uint32_t> CodeObjectBuilder::emit_opcode_constant_idx_cache_idx(
        uint32_t source_offset, Bytecode c, uint8_t constant_idx,
        uint8_t cache_idx)
    {
        assert(c != Bytecode::Invalid);
        uint32_t result = emplace_back(source_offset, uint8_t(c));
        emplace_back(source_offset, constant_idx);
        emplace_back(source_offset, cache_idx);
        return Expected<uint32_t>::ok(result);
    }

    Expected<uint32_t> CodeObjectBuilder::emit_opcode_constant_idx_reg(
        uint32_t source_offset, Bytecode c, uint8_t constant_idx,
        RegisterIndex reg)
    {
        assert(c != Bytecode::Invalid);
        uint32_t result = emplace_back(source_offset, uint8_t(c));
        emplace_back(source_offset, constant_idx);
        emplace_back(source_offset, CL_TRY(encode_register_operand(reg)));
        return Expected<uint32_t>::ok(result);
    }

    Expected<uint32_t> CodeObjectBuilder::emit_opcode_constant_idx_reg_argc(
        uint32_t source_offset, Bytecode c, uint8_t constant_idx,
        RegisterIndex reg, uint8_t argc)
    {
        assert(c != Bytecode::Invalid);
        uint32_t result = emplace_back(source_offset, uint8_t(c));
        emplace_back(source_offset, constant_idx);
        emplace_back(source_offset, CL_TRY(encode_register_operand(reg)));
        emplace_back(source_offset, argc);
        return Expected<uint32_t>::ok(result);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_opcode_reg(uint32_t source_offset, Bytecode c,
                                       RegisterIndex reg)
    {
        assert(c != Bytecode::Invalid);
        int32_t r_offset = -frame_offset_for_register(reg) - 1;
        if(r_offset >= 0 && r_offset < n_fastpath_ldar_star)
        {
            if(c == Bytecode::Ldar)
            {
                return Expected<uint32_t>::ok(emplace_back(
                    source_offset, uint8_t(Bytecode::Ldar0) + r_offset));
            }
            else if(c == Bytecode::Star)
            {
                return Expected<uint32_t>::ok(emplace_back(
                    source_offset, uint8_t(Bytecode::Star0) + r_offset));
            }
        }
        uint32_t result = emplace_back(source_offset, uint8_t(c));
        emplace_back(source_offset, CL_TRY(encode_register_operand(reg)));
        return Expected<uint32_t>::ok(result);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_opcode_reg_range(uint32_t source_offset, Bytecode c,
                                             RegisterIndex reg, uint8_t n_regs)
    {
        assert(c != Bytecode::Invalid);
        uint32_t result = emplace_back(source_offset, uint8_t(c));
        emplace_back(source_offset, CL_TRY(encode_register_operand(reg)));
        emplace_back(source_offset, n_regs);
        return Expected<uint32_t>::ok(result);
    }

    Expected<uint32_t> CodeObjectBuilder::emit_opcode_native_target_idx(
        uint32_t source_offset, Bytecode c, uint8_t target_idx)
    {
        assert(c != Bytecode::Invalid);
        uint32_t result = emplace_back(source_offset, uint8_t(c));
        emplace_back(source_offset, target_idx);
        return Expected<uint32_t>::ok(result);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_opcode_reg_constant_idx_cache_idx(
        uint32_t source_offset, Bytecode c, RegisterIndex reg,
        uint8_t constant_idx, uint8_t cache_idx)
    {
        assert(c != Bytecode::Invalid);
        uint32_t result = emplace_back(source_offset, uint8_t(c));
        emplace_back(source_offset, CL_TRY(encode_register_operand(reg)));
        emplace_back(source_offset, constant_idx);
        emplace_back(source_offset, cache_idx);
        return Expected<uint32_t>::ok(result);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_opcode_reg_reg(uint32_t source_offset, Bytecode c,
                                           RegisterIndex first_reg,
                                           RegisterIndex second_reg)
    {
        assert(c != Bytecode::Invalid);
        uint32_t result = emplace_back(source_offset, uint8_t(c));
        emplace_back(source_offset, CL_TRY(encode_register_operand(first_reg)));
        emplace_back(source_offset,
                     CL_TRY(encode_register_operand(second_reg)));
        return Expected<uint32_t>::ok(result);
    }

    Expected<uint32_t>
    CodeObjectBuilder::emit_opcode_reg_jump(uint32_t source_offset, Bytecode c,
                                            RegisterIndex reg,
                                            JumpTarget &target)
    {
        assert(c != Bytecode::Invalid);
        uint32_t result = emplace_back(source_offset, uint8_t(c));
        emplace_back(source_offset, CL_TRY(encode_register_operand(reg)));
        uint32_t pos = code_obj->code.size();
        emplace_back(source_offset, 0);
        emplace_back(source_offset, 0);
        CL_TRY(target.add_relocation(pos));

        return Expected<uint32_t>::ok(result);
    }

    Expected<uint32_t> CodeObjectBuilder::emit_jump(uint32_t source_offset,
                                                    Bytecode c,
                                                    JumpTarget &target)
    {
        assert(c != Bytecode::Invalid);
        uint32_t result = emplace_back(source_offset, uint8_t(c));
        if(bytecode_info(c).compound_role ==
           BytecodeCompoundRole::ConditionalTruthiness)
        {
            uint8_t cache_idx = CL_TRY(allocate_operator_cache());
            emplace_back(source_offset, cache_idx);
            CL_TRY(emit_opcode(source_offset, continuation_opcode(c)));
        }
        uint32_t pos = code_obj->code.size();
        emplace_back(source_offset, 0);
        emplace_back(source_offset, 0);
        CL_TRY(target.add_relocation(pos));

        return Expected<uint32_t>::ok(result);
    }

    void CodeObjectBuilder::set_int16(uint32_t pos, int16_t v)
    {
        set_uint16(pos, uint16_t(v));
    }

    void CodeObjectBuilder::set_uint16(uint32_t pos, uint16_t v)
    {
        assert_not_finalized();
        assert(pos < code_obj->code.size());
        assert(code_obj->code.size() - pos >= sizeof(v));
        code_obj->code[pos + 0] = (v >> 0) & 0xff;
        code_obj->code[pos + 1] = (v >> 8) & 0xff;
    }

    void CodeObjectBuilder::set_exception_table_start_pc(uint32_t entry_idx,
                                                         uint32_t pc)
    {
        assert(entry_idx < code_obj->exception_table.size());
        code_obj->exception_table[entry_idx].start_pc = pc;
    }

    void CodeObjectBuilder::set_exception_table_end_pc(uint32_t entry_idx,
                                                       uint32_t pc)
    {
        assert(entry_idx < code_obj->exception_table.size());
        code_obj->exception_table[entry_idx].end_pc = pc;
    }

    void CodeObjectBuilder::set_exception_table_handler_pc(uint32_t entry_idx,
                                                           uint32_t pc)
    {
        assert(entry_idx < code_obj->exception_table.size());
        code_obj->exception_table[entry_idx].handler_pc = pc;
    }

    void CodeObjectBuilder::assert_not_finalized() const
    {
        assert(code_obj != nullptr);
        assert(!finalized);
    }

    void CodeObjectBuilder::sync_temporary_reg_base()
    {
        RegisterIndex base = first_temporary_reg();
        if(temporary_reg < base)
        {
            temporary_reg = base;
        }
        max_temporary_reg = std::max(max_temporary_reg, temporary_reg);
    }

    CodeObjectBuilder::RegisterReservation
    CodeObjectBuilder::reserve_registers(uint32_t n_regs,
                                         RegisterAlignment alignment)
    {
        assert_not_finalized();
        assert(n_regs > 0);
        sync_temporary_reg_base();
        RegisterIndex allocated_reg = temporary_reg;
        RegisterIndex semantic_reg = temporary_reg;
        if(alignment != RegisterAlignment::None)
        {
            RegisterIndex anchor_reg =
                semantic_reg +
                (alignment == RegisterAlignment::MethodCallFrame ? 1 : 0);
            if(!is_call_frame_aligned_register(anchor_reg))
                ++semantic_reg;
        }
        uint32_t allocated_n_regs = semantic_reg - allocated_reg + n_regs;
        temporary_reg += int32_t(allocated_n_regs);
        max_temporary_reg = std::max(max_temporary_reg, temporary_reg);
        return {allocated_reg, allocated_n_regs, semantic_reg};
    }

    void CodeObjectBuilder::release_registers(RegisterReservation reservation)
    {
        temporary_reg -= int32_t(reservation.allocated_n_regs);
        assert(reservation.allocated_reg == temporary_reg);
    }
}  // namespace cl
