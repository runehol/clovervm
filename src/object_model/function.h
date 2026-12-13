#ifndef CL_FUNCTION_H
#define CL_FUNCTION_H

#include "builtin_types/tuple.h"
#include "bytecode/code_object.h"
#include "object_model/builtin_class_registry.h"
#include "object_model/member.h"
#include "object_model/object.h"
#include "object_model/typed_value.h"
#include "object_model/value.h"
#include <algorithm>
#include <cstdint>
#include <vector>

namespace cl
{
    class ClassObject;
    class VirtualMachine;
    class ModuleObject;

    struct NativeFunctionMetadata
    {
        Optional<TValue<String>> qualname = Optional<TValue<String>>::none();
        Optional<TValue<String>> module = Optional<TValue<String>>::none();

        static NativeFunctionMetadata
        for_builtin_module(const ModuleObject &module);
        static NativeFunctionMetadata
        for_builtin_method(VirtualMachine *vm, const ClassObject &owner,
                           TValue<String> name);
    };

    class Function : public InlineSlotObject
    {
    public:
        static constexpr NativeLayoutId native_layout =
            NativeLayoutId::Function;
        static constexpr uint32_t VarArgs = UINT32_MAX;
        static constexpr uint32_t kCodeObjectSlot = 0;
        static constexpr uint32_t kDefaultParametersSlot = 1;
        static constexpr uint32_t kDocstringSlot = 2;
        static constexpr uint32_t kClosureSlot = 3;
        static constexpr uint32_t kNameSlot = 4;
        static constexpr uint32_t kQualnameSlot = 5;
        static constexpr uint32_t kModuleSlot = 6;
        static constexpr uint32_t kPredefinedInlineSlotCount = kModuleSlot + 1;
        static constexpr uint32_t kInlineSlotCount = kPredefinedInlineSlotCount;

        Function(
            ClassObject *cls, TValue<CodeObject> _code_object,
            Optional<TValue<String>> _docstring,
            Optional<TValue<Tuple>> _default_parameters =
                Optional<TValue<Tuple>>::none(),
            Optional<TValue<Tuple>> closure = Optional<TValue<Tuple>>::none(),
            NativeFunctionMetadata metadata = {})
            : InlineSlotObject(cls, native_layout), code_object(_code_object),
              default_parameters(_default_parameters), docstring(_docstring),
              closure_(closure), name_(_code_object.extract()->name.value()),
              qualname_(metadata.qualname.has_value()
                            ? metadata.qualname.value()
                            : initial_qualname(*_code_object.extract())),
              module_(metadata.module.has_value()
                          ? metadata.module.value().raw_value()
                          : initial_module(*_code_object.extract()))
        {
            uint32_t n_freevars = _code_object.extract()->n_freevars;
            if(n_freevars != 0 || closure.has_value())
            {
                validate_closure(n_freevars, closure);
            }
            refresh_signature_from_code_object();
            assert_parameter_layout(_code_object);
            if(_default_parameters.has_value())
            {
                assert(call_signature.min_positional_arity <=
                       call_signature.function.n_positional_parameters);
                assert(call_signature.function.first_default_slot <=
                       call_signature.function.n_parameters);
                assert(_default_parameters.value().extract()->size() ==
                       default_span_size(call_signature.function));
            }
        }

        bool accepts_arity(uint32_t n_args) const
        {
            return n_args >= call_signature.min_positional_arity &&
                   n_args <= call_signature.max_positional_arity;
        }

        bool accepts_positional_only_call_arity(uint32_t n_args) const
        {
            return accepts_arity(n_args) &&
                   !call_signature.function
                        .has_required_keyword_only_parameters;
        }

        bool has_varargs() const
        {
            return call_signature.function.has_varargs();
        }

        bool has_kwargs() const { return call_signature.function.has_kwargs(); }

        bool has_default_for_parameter(uint32_t parameter_idx) const
        {
            return has_default_for_parameter(call_signature.function,
                                             parameter_idx);
        }

        static uint32_t default_span_size(FunctionSignature signature)
        {
            if(signature.default_presence_mask == 0)
            {
                return 0;
            }
            uint32_t span_size = 0;
            uint64_t mask = signature.default_presence_mask;
            while(mask != 0)
            {
                ++span_size;
                mask >>= 1;
            }
            return span_size;
        }

        static bool has_default_for_parameter(FunctionSignature signature,
                                              uint32_t parameter_idx)
        {
            if(signature.default_presence_mask == 0 ||
               parameter_idx < signature.first_default_slot)
            {
                return false;
            }
            uint32_t default_idx = parameter_idx - signature.first_default_slot;
            if(default_idx >= 64)
            {
                return false;
            }
            return (signature.default_presence_mask &
                    (uint64_t(1) << default_idx)) != 0;
        }

        void refresh_signature_from_code_object()
        {
            call_signature.function = code_object.extract()->function_signature;
            call_signature.min_positional_arity =
                min_arity_for_code(code_object.value(), default_parameters);
            call_signature.max_positional_arity =
                max_arity_for_code(code_object.value());
        }

        Member<TValue<CodeObject>> code_object;
        Member<Optional<TValue<Tuple>>> default_parameters;
        Member<Optional<TValue<String>>> docstring;

    private:
        Member<Optional<TValue<Tuple>>> closure_;
        Member<TValue<String>> name_;
        Member<TValue<String>> qualname_;
        Member<Value> module_;

    public:
        Optional<TValue<Tuple>> closure() const { return closure_.value(); }
        TValue<String> qualname() const { return qualname_.value(); }

        FunctionCallSignature call_signature;

        CL_DECLARE_STATIC_VALUE_SPAN_EXTENDS(Function, InlineSlotObject,
                                             kPredefinedInlineSlotCount);
        CL_DECLARE_STATIC_OBJECT_SIZE(Function);

    private:
        static TValue<String> initial_qualname(const CodeObject &code)
        {
            auto qualname = code.lexical_qualname.value();
            return qualname.has_value() ? qualname.value() : code.name.value();
        }
        static Value initial_module(const CodeObject &code);

        static void validate_closure(uint32_t n_freevars,
                                     Optional<TValue<Tuple>> closure);

        static uint32_t
        min_arity_for_code(TValue<CodeObject> code_object,
                           Optional<TValue<Tuple>> default_parameters)
        {
            if(!default_parameters.has_value())
            {
                return code_object.extract()
                    ->function_signature.n_positional_parameters;
            }
            FunctionSignature signature =
                code_object.extract()->function_signature;
            assert(signature.first_default_slot <= signature.n_parameters);
            assert(default_parameters.value().extract()->size() ==
                   default_span_size(signature));
            uint32_t min_arity = 0;
            for(uint32_t parameter_idx = 0;
                parameter_idx < signature.n_positional_parameters;
                ++parameter_idx)
            {
                if(!has_default_for_parameter(signature, parameter_idx))
                {
                    min_arity = parameter_idx + 1;
                }
            }
            return min_arity;
        }

        static uint32_t max_arity_for_code(TValue<CodeObject> code_object)
        {
            return code_object.extract()->has_varargs()
                       ? VarArgs
                       : code_object.extract()
                             ->function_signature.n_positional_parameters;
        }

        static void assert_parameter_layout(TValue<CodeObject> code_object)
        {
            assert(code_object.extract()->function_signature.n_parameters ==
                   code_object.extract()
                           ->function_signature.n_positional_parameters +
                       code_object.extract()
                           ->function_signature.n_kwonly_parameters +
                       (code_object.extract()->has_varargs() ? 1 : 0) +
                       (code_object.extract()->has_kwargs() ? 1 : 0));
        }
    };

    static_assert(std::is_trivially_destructible_v<Function>);

    BuiltinClassDefinition make_function_class(VirtualMachine *vm);
    void install_function_class_methods(VirtualMachine *vm);

};  // namespace cl

#endif  // CL_FUNCTION_H
