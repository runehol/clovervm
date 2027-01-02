#ifndef CL_CODE_OBJECT_H
#define CL_CODE_OBJECT_H

#include "builtin_types/module_object.h"
#include "bytecode/bytecode.h"
#include "compiler/scope.h"
#include "import_system/module_global_cache.h"
#include "jit/jit_config.h"
#include "object_model/attribute_cache.h"
#include "object_model/builtin_class_registry.h"
#include "object_model/function_call_adaptation.h"
#include "object_model/heap_ptr.h"
#include "object_model/member.h"
#include "object_model/shape_key.h"
#include "object_model/typed_value.h"
#include "object_model/value.h"
#include "object_model/vm_array.h"
#include "runtime/call_adaptation.h"
#include "runtime/call_target.h"
#include "runtime/machine_address.h"
#include "runtime/operator_dispatch.h"
#include "runtime/trusted_handler.h"
#include <algorithm>
#include <array>
#include <cassert>
#include <clovervm/native_module.h>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <type_traits>
#include <vector>

namespace cl
{
    class ThreadState;
    class VirtualMachine;
    namespace jit
    {
        class JitCodeObject;
    }

    enum class FunctionParameterFlags : uint8_t
    {
        None = 0,
        HasVarArgs = 1U << 0,
        HasKwArgs = 1U << 1,
    };

    inline FunctionParameterFlags operator|(FunctionParameterFlags lhs,
                                            FunctionParameterFlags rhs)
    {
        return FunctionParameterFlags(uint32_t(lhs) | uint32_t(rhs));
    }

    inline FunctionParameterFlags &operator|=(FunctionParameterFlags &lhs,
                                              FunctionParameterFlags rhs)
    {
        lhs = lhs | rhs;
        return lhs;
    }

    inline bool has_function_parameter_flag(FunctionParameterFlags flags,
                                            FunctionParameterFlags flag)
    {
        return (uint32_t(flags) & uint32_t(flag)) != 0;
    }

    struct FunctionSignature
    {
        uint32_t n_parameters = 0;
        uint32_t n_positional_parameters = 0;
        uint32_t n_posonly_parameters = 0;
        uint32_t n_pos_or_kw_parameters = 0;
        uint32_t n_kwonly_parameters = 0;
        uint32_t first_default_slot = 0;
        uint64_t default_presence_mask = 0;
        bool has_required_keyword_only_parameters = false;
        FunctionParameterFlags parameter_flags = FunctionParameterFlags::None;
        // Includes ABI padding. Set when the code object is finalized.
        uint32_t argument_bytes = 0;

        bool has_varargs() const
        {
            return has_function_parameter_flag(
                parameter_flags, FunctionParameterFlags::HasVarArgs);
        }

        bool has_kwargs() const
        {
            return has_function_parameter_flag(
                parameter_flags, FunctionParameterFlags::HasKwArgs);
        }
    };

    static_assert(sizeof(FunctionSignature) == 40);

    struct FunctionCallSignature
    {
        FunctionSignature function;
        uint32_t min_positional_arity = 0;
        uint32_t max_positional_arity = 0;
    };

    struct FunctionKeywordRemap
    {
        static constexpr uint64_t embedded_value_count =
            ValueArray<Value>::embedded_value_count +
            RawArray<uint16_t>::embedded_value_count;

        ValueArray<Value> keyword_bindable_names;
        RawArray<uint16_t> keyword_bindable_parameter_indexes;

        size_t size() const { return keyword_bindable_names.size(); }
        bool empty() const { return keyword_bindable_names.empty(); }
        Value name_at(size_t idx) const { return keyword_bindable_names[idx]; }
        uint16_t parameter_index_at(size_t idx) const
        {
            return keyword_bindable_parameter_indexes[idx];
        }

        void add(ThreadState *thread, HeapObject *owner, TValue<String> name,
                 uint16_t parameter_idx)
        {
            keyword_bindable_names.push_back(thread, owner, name.raw_value());
            keyword_bindable_parameter_indexes.push_back(thread, owner,
                                                         parameter_idx);
        }

        void copy_from(ThreadState *thread, HeapObject *owner,
                       const FunctionKeywordRemap &other)
        {
            keyword_bindable_names.copy_from(thread, owner,
                                             other.keyword_bindable_names);
            keyword_bindable_parameter_indexes.copy_from(
                thread, owner, other.keyword_bindable_parameter_indexes);
        }
    };

    using IntrinsicFunction0 = Value (*)(ThreadState *);
    using IntrinsicFunction1 = Value (*)(ThreadState *, Value);
    using IntrinsicFunction2 = Value (*)(ThreadState *, Value, Value);
    using IntrinsicFunction3 = Value (*)(ThreadState *, Value, Value, Value);
    using IntrinsicFunction4 = Value (*)(ThreadState *, Value, Value, Value,
                                         Value);
    using IntrinsicFunction5 = Value (*)(ThreadState *, Value, Value, Value,
                                         Value, Value);
    using IntrinsicFunction6 = Value (*)(ThreadState *, Value, Value, Value,
                                         Value, Value, Value);
    using IntrinsicFunction7 = Value (*)(ThreadState *, Value, Value, Value,
                                         Value, Value, Value, Value);

    union TrustedHandler
    {
        TrustedHandlerTarget raw;
        UnaryHandler unary;
        BinaryHandler binary;
        TernaryHandler ternary;

        TrustedHandler() : raw(nullptr) {}

        bool is_null() const { return raw == nullptr; }

        static TrustedHandler none() { return TrustedHandler(); }

        TrustedHandlerTarget target(TrustedHandlerArity arity) const
        {
            switch(arity)
            {
                case TrustedHandlerArity::Unary:
                    return erase_trusted_handler_target(unary);
                case TrustedHandlerArity::Binary:
                    return erase_trusted_handler_target(binary);
                case TrustedHandlerArity::Ternary:
                    return erase_trusted_handler_target(ternary);
                case TrustedHandlerArity::None:
                    return nullptr;
            }
            __builtin_unreachable();
        }

        static TrustedHandler from_resolution(TrustedResolution resolution)
        {
            assert(resolution.kind == TrustedResolutionKind::TrustedHandler);
            TrustedHandler pointer;
            switch(resolution.arity)
            {
                case TrustedHandlerArity::Unary:
                    pointer.unary = resolution.unary;
                    return pointer;

                case TrustedHandlerArity::Binary:
                    pointer.binary = resolution.binary;
                    return pointer;

                case TrustedHandlerArity::Ternary:
                    pointer.ternary = resolution.ternary;
                    return pointer;

                case TrustedHandlerArity::None:
                    break;
            }

            assert(false && "missing trusted handler");
            __builtin_unreachable();
        }
    };

    enum class TrustedHandlerOperandOrder
    {
        Normal,
        Reflected,
    };

    using TrustedHandlerResolver =
        TrustedResolution (*)(VirtualMachine *, ShapeKey, ShapeKey,
                              TrustedHandlerOperandOrder, TrustedHandlerArity);

    union NativeFunctionTarget
    {
        IntrinsicFunction0 fixed0 = nullptr;
        IntrinsicFunction1 fixed1;
        IntrinsicFunction2 fixed2;
        IntrinsicFunction3 fixed3;
        IntrinsicFunction4 fixed4;
        IntrinsicFunction5 fixed5;
        IntrinsicFunction6 fixed6;
        IntrinsicFunction7 fixed7;
        clover_extension_fn_0 extension0;
        clover_extension_fn_1 extension1;
        clover_extension_fn_2 extension2;
        clover_extension_fn_3 extension3;
        clover_extension_fn_4 extension4;
        clover_extension_fn_5 extension5;
        clover_extension_fn_6 extension6;
        clover_extension_fn_7 extension7;
    };

    struct CompilationUnit;
    class CodeObject;
    class Function;
    class ClassObject;
    class ValidityCell;

    struct FunctionCallInlineCache
    {
        CallTargetGuard guard;
        Function *function = nullptr;
        AdaptationEntry adaptation_entry = nullptr;
        uint32_t n_args = UINT32_MAX;
        ReceiverBinding receiver_binding = ReceiverBinding::None;
    };

    static_assert(sizeof(FunctionCallInlineCache) == 48,
                  "FunctionCallInlineCache should stay compact");

    struct ExpandedCallCachedPlan;

    struct ExpandedCallInlineCache
    {
        ExpandedCallInlineCache();
        ~ExpandedCallInlineCache();
        ExpandedCallInlineCache(const ExpandedCallInlineCache &other);
        ExpandedCallInlineCache &
        operator=(const ExpandedCallInlineCache &other);
        ExpandedCallInlineCache(ExpandedCallInlineCache &&) noexcept;
        ExpandedCallInlineCache &operator=(ExpandedCallInlineCache &&) noexcept;

        CallTargetGuard guard;
        Function *function = nullptr;
        AdaptationEntry adaptation_entry = nullptr;
        ReceiverBinding receiver_binding = ReceiverBinding::None;
        // LoadMethod can yield the same function with or without a receiver.
        bool has_method_receiver = false;
        std::unique_ptr<ExpandedCallCachedPlan> binding_plan;
    };

    static_assert(sizeof(ExpandedCallInlineCache) == 56,
                  "ExpandedCallInlineCache should stay compact");

    struct OperatorInlineCache
    {
        ShapeKey operand_shape_keys[2];
        ValidityCell *operand_lookup_validity_cells[2] = {nullptr, nullptr};
        TrustedHandler trusted_handler;
        Function *function = nullptr;
        CodeObject *code_object = nullptr;
        uint32_t n_args = UINT32_MAX;
        uint32_t resume_index = UINT32_MAX;
        FunctionCallAdaptation adaptation = FunctionCallAdaptation::FixedArity;
        bool reflected_untrusted_call = false;
        bool has_self = false;
        TruthResultKind truth_result_kind = TruthResultKind::Bool;
        TrustedHandlerMetadata trusted_handler_metadata{};

        bool empty() const { return !operand_shape_keys[0].is_valid(); }

        ALWAYSINLINE bool matches_unary(Value operand0) const
        {
            return operand_shape_keys[0] == ShapeKey::from_value(operand0) &&
                   operand_lookup_validity_cell_matches(0);
        }

        ALWAYSINLINE bool matches_binary(Value operand0, Value operand1) const
        {
            return operand_shape_keys[0] == ShapeKey::from_value(operand0) &&
                   operand_shape_keys[1] == ShapeKey::from_value(operand1) &&
                   operand_lookup_validity_cell_matches(0);
        }

        ALWAYSINLINE bool matches_reflectable_binary(Value operand0,
                                                     Value operand1) const
        {
            return operand_shape_keys[0] == ShapeKey::from_value(operand0) &&
                   operand_shape_keys[1] == ShapeKey::from_value(operand1) &&
                   operand_lookup_validity_cell_matches(0) &&
                   operand_lookup_validity_cell_matches(1);
        }

        ALWAYSINLINE bool matches_ternary(Value operand0, Value operand1) const
        {
            // Ternary operator caches intentionally guard only operand0 and
            // operand1. Operand2 is runtime call state, not a cache key.
            return operand_shape_keys[0] == ShapeKey::from_value(operand0) &&
                   operand_shape_keys[1] == ShapeKey::from_value(operand1) &&
                   operand_lookup_validity_cell_matches(0);
        }

        ALWAYSINLINE bool matches_reflectable_ternary(Value operand0,
                                                      Value operand1) const
        {
            return matches_ternary(operand0, operand1) &&
                   operand_lookup_validity_cell_matches(1);
        }

        void populate_operand0_method_lookup_validity(
            Value receiver, const AttributeReadDescriptor &descriptor)
        {
            assert(receiver.is_ptr());
            assert(descriptor.is_cacheable());
            populate_operand_lookup_validity_cell(
                0, descriptor.lookup_validity_cell);
            operand_lookup_validity_cells[1] = nullptr;
        }

        void populate_operand_lookup_validity_cell(uint8_t operand_index,
                                                   ValidityCell *validity_cell)
        {
            assert(operand_index < 2);
            assert(validity_cell != nullptr);
            operand_lookup_validity_cells[operand_index] = validity_cell;
        }

        void populate_binary_shapes(ShapeKey operand0_shape_key,
                                    ShapeKey operand1_shape_key)
        {
            operand_shape_keys[0] = operand0_shape_key;
            operand_shape_keys[1] = operand1_shape_key;
        }

        static OperatorInlineCache untrusted_function_call(
            ShapeKey operand0_shape_key, ShapeKey operand1_shape_key,
            Function *function, CodeObject *code_object, uint32_t n_args,
            uint32_t resume_index, bool reflected_untrusted_call, bool has_self,
            FunctionCallAdaptation adaptation,
            ValidityCell *operand0_lookup_validity_cell,
            ValidityCell *operand1_lookup_validity_cell)
        {
            OperatorInlineCache cache;
            cache.populate_binary_shapes(operand0_shape_key,
                                         operand1_shape_key);
            cache.function = function;
            cache.code_object = code_object;
            cache.n_args = n_args;
            cache.resume_index = resume_index;
            cache.reflected_untrusted_call = reflected_untrusted_call;
            cache.adaptation = adaptation;
            cache.has_self = has_self;
            cache.operand_lookup_validity_cells[0] =
                operand0_lookup_validity_cell;
            cache.operand_lookup_validity_cells[1] =
                operand1_lookup_validity_cell;
            return cache;
        }

        static OperatorInlineCache
        trusted_handler_call(ShapeKey operand0_shape_key,
                             ShapeKey operand1_shape_key,
                             TrustedResolution resolution,
                             ValidityCell *operand0_lookup_validity_cell,
                             ValidityCell *operand1_lookup_validity_cell)
        {
            assert(resolution.kind == TrustedResolutionKind::TrustedHandler);
            OperatorInlineCache cache;
            cache.populate_binary_shapes(operand0_shape_key,
                                         operand1_shape_key);
            cache.trusted_handler = TrustedHandler::from_resolution(resolution);
            cache.trusted_handler_metadata = resolution.metadata;
            cache.operand_lookup_validity_cells[0] =
                operand0_lookup_validity_cell;
            cache.operand_lookup_validity_cells[1] =
                operand1_lookup_validity_cell;
            return cache;
        }

        void clear()
        {
            operand_shape_keys[0] = ShapeKey{};
            operand_shape_keys[1] = ShapeKey{};
            operand_lookup_validity_cells[0] = nullptr;
            operand_lookup_validity_cells[1] = nullptr;
            trusted_handler = TrustedHandler::none();
            trusted_handler_metadata = {};
            function = nullptr;
            code_object = nullptr;
            n_args = UINT32_MAX;
            resume_index = UINT32_MAX;
            adaptation = FunctionCallAdaptation::FixedArity;
            reflected_untrusted_call = false;
            has_self = false;
            truth_result_kind = TruthResultKind::Bool;
        }

    private:
        ALWAYSINLINE bool
        operand_lookup_validity_cell_matches(uint8_t operand_index) const
        {
            assert(operand_index < 2);
            ValidityCell *cell = operand_lookup_validity_cells[operand_index];
            return cell != nullptr && cell->is_valid();
        }
    };

    struct KeywordCallInlineCache
    {
        KeywordCallInlineCache() = default;

        KeywordCallInlineCache(const KeywordCallInlineCache &other)
        {
            *this = other;
        }

        KeywordCallInlineCache &operator=(const KeywordCallInlineCache &other)
        {
            if(this == &other)
            {
                return *this;
            }

            std::unique_ptr<int32_t[]> cloned_keyword_destinations;
            if(other.keyword_destinations != nullptr)
            {
                cloned_keyword_destinations =
                    std::make_unique<int32_t[]>(other.n_kw_args);
                std::copy_n(other.keyword_destinations.get(), other.n_kw_args,
                            cloned_keyword_destinations.get());
            }

            guard = other.guard;
            function = other.function;
            adaptation_entry = other.adaptation_entry;
            receiver_binding = other.receiver_binding;
            keyword_destinations = std::move(cloned_keyword_destinations);
            default_fill_start_slot = other.default_fill_start_slot;
            n_pos_args = other.n_pos_args;
            n_kw_args = other.n_kw_args;
            return *this;
        }

        KeywordCallInlineCache(KeywordCallInlineCache &&) noexcept = default;
        KeywordCallInlineCache &
        operator=(KeywordCallInlineCache &&) noexcept = default;

        CallTargetGuard guard;
        Function *function = nullptr;
        AdaptationEntry adaptation_entry = nullptr;
        std::unique_ptr<int32_t[]> keyword_destinations;
        uint16_t default_fill_start_slot = 0;
        uint16_t n_pos_args = UINT16_MAX;
        uint16_t n_kw_args = 0;
        ReceiverBinding receiver_binding = ReceiverBinding::None;
    };

    static_assert(sizeof(KeywordCallInlineCache) == 56,
                  "KeywordCallInlineCache should stay compact");

    struct ExceptionTableEntry
    {
        uint32_t start_pc;
        uint32_t end_pc;
        uint32_t handler_pc;
    };

    struct InlineCacheTables
    {
        template <typename Visitor> void visit_strong_slots(Visitor &&visitor);
        void clear();

        std::vector<AttributeReadInlineCache> attribute_read_caches;
        std::vector<AttributeMutationInlineCache> attribute_mutation_caches;
        std::vector<ModuleGlobalReadInlineCache> module_global_read_caches;
        std::vector<ModuleGlobalMutationInlineCache>
            module_global_mutation_caches;
        std::vector<FunctionCallInlineCache> function_call_caches;
        std::vector<OperatorInlineCache> operator_caches;
        std::vector<KeywordCallInlineCache> keyword_call_caches;
        std::vector<ExpandedCallInlineCache> expanded_call_caches;
    };

    static constexpr int32_t FrameHeaderPreviousFpOffset = 0;
    static constexpr int32_t FrameHeaderCompiledReturnPcOffset = 1;
    static constexpr int32_t FrameHeaderSavedPcOffset = -1;
    static constexpr int32_t FrameHeaderCodeObjectOffset = -2;
    static constexpr int32_t FrameHeaderContinuationOffset = -3;
    static constexpr int32_t FrameHeaderSavedOperandOffset = -4;
    static constexpr int32_t FrameAboveFpSlots = 2;
    static constexpr int32_t FrameBelowFpSlots = 4;
    static constexpr int32_t FrameHeaderSize =
        FrameAboveFpSlots + FrameBelowFpSlots;

    constexpr RegisterIndex parameter_register(uint32_t index)
    {
        return FrameAboveFpSlots + int32_t(index);
    }

    constexpr RegisterIndex local_register(uint32_t index)
    {
        return -FrameBelowFpSlots - 1 - int32_t(index);
    }

    constexpr RegisterIndex register_for_scope_slot(uint32_t slot,
                                                    uint32_t n_parameters)
    {
        return slot < n_parameters ? parameter_register(slot)
                                   : local_register(slot - n_parameters);
    }

    static constexpr uint32_t ClassBodyParameterCount = 2;

    static constexpr uintptr_t FrameAlignmentBytes = 16;

    template <typename Pointer>
    static ALWAYSINLINE Value encode_frame_payload_ptr(Pointer ptr)
    {
        static_assert(std::is_pointer_v<Pointer>);
        static_assert(sizeof(intptr_t) <= sizeof(int64_t));

        Value value;
        value.as.integer =
            static_cast<int64_t>(reinterpret_cast<intptr_t>(ptr));
        return value;
    }

    template <typename Pointer>
    static ALWAYSINLINE Pointer decode_frame_payload_ptr(Value value)
    {
        static_assert(std::is_pointer_v<Pointer>);
        static_assert(sizeof(intptr_t) <= sizeof(int64_t));

        return reinterpret_cast<Pointer>(
            static_cast<intptr_t>(static_cast<int64_t>(value.as.integer)));
    }

    constexpr uint32_t round_up_to_abi_alignment(uint32_t value)
    {
        return (value + 1u) & ~1u;
    }

    static_assert(round_up_to_abi_alignment(0) == 0);
    static_assert(round_up_to_abi_alignment(1) == 2);
    static_assert(round_up_to_abi_alignment(2) == 2);
    static_assert(round_up_to_abi_alignment(3) == 4);

    class CodeObject : public Object
    {
    public:
        static constexpr uint32_t kPredefinedInlineSlotCount = 0;

        static constexpr NativeLayoutId native_layout =
            NativeLayoutId::CodeObject;
        static constexpr Mobility mobility = Mobility::Stable;

        CodeObject(ClassObject *cls, const CompilationUnit *_compilation_unit,
                   TValue<ModuleObject> _defining_module, Scope *_local_scope,
                   TValue<String> _name)
            : Object(cls, native_layout), defining_module(_defining_module),
              local_scope(_local_scope), name(_name),
              lexical_qualname(Optional<TValue<String>>::none()),
              docstring(Optional<TValue<String>>::none()),
              compilation_unit(_compilation_unit)
        {
        }

        Member<TValue<ModuleObject>> defining_module;
        MemberHeapPtr<Scope> local_scope;
        Member<TValue<String>> name;
        // Source definitions only. Independent of mutable runtime names.
        Member<Optional<TValue<String>>> lexical_qualname;
        Member<Optional<TValue<String>>> docstring;
        const CompilationUnit *compilation_unit;
        // Set at finalization on ports with native interpreter stubs.
        InterpreterEntry interpreter_call_entry = nullptr;
        // AArch64 starts with a static interpreter adapter. Publication
        // replaces it with an executable address borrowed from jit_code.
        MachineAddress jit_call_entry = MachineAddress::null();
        MemberHeapPtr<jit::JitCodeObject> jit_code;
        uint32_t jit_tiering_budget = jit::InitialJitTieringBudget;

        FunctionSignature function_signature;
        FunctionKeywordRemap function_keyword_remap;
        uint32_t n_locals = 0;
        // Free variables occupy the first named local slots after the header.
        uint32_t n_freevars = 0;
        uint32_t n_temporaries = 0;
        uint32_t interpreter_above_fp_slots = FrameAboveFpSlots;
        uint32_t interpreter_below_fp_slots = FrameBelowFpSlots;

        Scope *get_local_scope_ptr() const { return local_scope.extract(); }
        TValue<ModuleObject> get_defining_module() const
        {
            return defining_module.value();
        }

        bool has_varargs() const { return function_signature.has_varargs(); }

        bool has_kwargs() const { return function_signature.has_kwargs(); }

        std::vector<uint8_t> code;

        std::vector<uint32_t> source_offsets;
        std::vector<Member<Value>> constant_table;
        InlineCacheTables inline_caches;
        std::array<NativeFunctionTarget, 2> native_function_targets{};
        std::vector<ExceptionTableEntry> exception_table;
        TrustedHandlerResolver trusted_handler_resolver = nullptr;

        uint32_t get_padded_n_parameters() const
        {
            return round_up_to_abi_alignment(function_signature.n_parameters);
        }

        void finalize_argument_layout()
        {
            const uint32_t parameter_slots = get_padded_n_parameters();
            function_signature.argument_bytes = parameter_slots * sizeof(Value);
            interpreter_above_fp_slots = parameter_slots + FrameAboveFpSlots;
        }

        uint32_t get_padded_n_ordinary_below_frame_slots() const
        {
            return round_up_to_abi_alignment(n_locals + n_temporaries);
        }

        uint32_t get_interpreter_below_fp_slots() const
        {
            return interpreter_below_fp_slots;
        }

        Value *interpreter_frame_low(Value *fp) const
        {
            return fp - get_interpreter_below_fp_slots();
        }

        Value *interpreter_frame_pointer(Value *caller_low) const
        {
            return caller_low - interpreter_above_fp_slots;
        }

        // An empty argument vector still identifies the top of the caller's
        // frame. Invocation can adopt it without a special case for zero arity.
        [[nodiscard]] Value *reserve_arguments(Value *caller_low) const
        {
            return caller_low -
                   function_signature.argument_bytes / sizeof(Value);
        }

        bool has_jit_code() const { return jit_code != nullptr; }
        jit::JitCodeObject *get_jit_code() const { return jit_code.extract(); }
        void publish_jit_code(jit::JitCodeObject *object);

        bool consume_jit_tiering_budget()
        {
            if(jit_tiering_budget == 0)
            {
                return false;
            }
            return jit_tiering_budget-- == 1;
        }

        RegisterIndex register_for_scope_slot(uint32_t slot) const
        {
            return cl::register_for_scope_slot(slot,
                                               function_signature.n_parameters);
        }

        uint32_t scope_slot_for_register(RegisterIndex reg) const
        {
            assert(reg >= parameter_register(0) || reg <= local_register(0));
            return reg >= parameter_register(0)
                       ? uint32_t(reg - parameter_register(0))
                       : function_signature.n_parameters +
                             uint32_t(local_register(0) - reg);
        }

        size_t size() const
        {
            assert(code.size() == source_offsets.size());
            return code.size();
        }

        ALWAYSINLINE uint32_t offset_for_interpreted_pc(const uint8_t *pc) const
        {
            const uint8_t *base = code.data();
            assert(pc >= base);
            assert(pc <= base + code.size());
            return uint32_t(pc - base);
        }

        ALWAYSINLINE const uint8_t *
        interpreted_pc_for_offset(uint32_t offset) const
        {
            assert(offset < code.size());
            return code.data() + offset;
        }

        ALWAYSINLINE const ExceptionTableEntry *
        find_exception_handler(uint32_t pc_offset) const
        {
            for(const ExceptionTableEntry &entry: exception_table)
            {
                if(pc_offset >= entry.start_pc && pc_offset < entry.end_pc)
                {
                    return &entry;
                }
            }
            return nullptr;
        }

        static void destroy(VirtualMachine *vm, HeapObject *obj);
        template <typename Visitor>
        void visit_custom_strong_slots(Visitor &&visitor);

        CL_DECLARE_CUSTOM_STRONG_SLOTS(CodeObject);
        CL_DECLARE_NATIVE_DESTROY(CodeObject, destroy);
        CL_DECLARE_STATIC_OBJECT_SIZE(CodeObject);
    };

    template <typename Resolver>
    void install_trusted_handler_resolver(VirtualMachine &vm,
                                          CodeObject &code_object)
    {
        static_assert(std::is_same_v<decltype(&Resolver::resolve),
                                     TrustedHandlerResolver>);
        Resolver::register_handlers(vm);
        code_object.trusted_handler_resolver = &Resolver::resolve;
    }

    BuiltinClassDefinition make_code_object_class(VirtualMachine *vm);

}  // namespace cl

#endif  // CL_CODE_OBJECT_H
