#ifndef CL_TRUSTED_HANDLER_H
#define CL_TRUSTED_HANDLER_H

#include "object_model/value.h"

#include <cstddef>
#include <cstdint>
#include <tuple>

namespace cl
{
    class ThreadState;
    class VirtualMachine;

    using UnaryHandler = Value (*)(ThreadState *, Value);
    using BinaryHandler = Value (*)(ThreadState *, Value, Value);
    using TernaryHandler = Value (*)(ThreadState *, Value, Value, Value);
    using TrustedHandlerTarget = void (*)();

    enum class TrustedHandlerArity : uint8_t
    {
        None = 0,
        Unary = 1,
        Binary = 2,
        Ternary = 3,
    };

    enum class TrustedHandlerEffects : uint8_t
    {
        None = 0,
        Allocate = 1 << 0,
        MutateExistingObjects = 1 << 1,
        MayRaise = 1 << 2,
        CallPython = 1 << 3,
        MayEnterSafepoint = 1 << 4,
    };

    constexpr TrustedHandlerEffects operator|(TrustedHandlerEffects lhs,
                                              TrustedHandlerEffects rhs)
    {
        return static_cast<TrustedHandlerEffects>(static_cast<uint8_t>(lhs) |
                                                  static_cast<uint8_t>(rhs));
    }

    constexpr bool has_trusted_handler_effects(TrustedHandlerEffects effects,
                                               TrustedHandlerEffects required)
    {
        uint8_t effect_bits = static_cast<uint8_t>(effects);
        uint8_t required_bits = static_cast<uint8_t>(required);
        return (effect_bits & required_bits) == required_bits;
    }

    constexpr TrustedHandlerEffects
    normalize_trusted_handler_effects(TrustedHandlerEffects effects)
    {
        if(has_trusted_handler_effects(effects,
                                       TrustedHandlerEffects::CallPython))
            return effects | TrustedHandlerEffects::Allocate |
                   TrustedHandlerEffects::MutateExistingObjects |
                   TrustedHandlerEffects::MayEnterSafepoint;
        return effects;
    }

    enum class TrustedHandlerSemantics : uint16_t
    {
        Generic,
        Add,
        Sub,
        RSub,
        Mul,
        TrueDiv,
        RTrueDiv,
        FloorDiv,
        RFloorDiv,
        Mod,
        RMod,
        Equal,
        NotEqual,
        Less,
        LessEqual,
        Greater,
        GreaterEqual,
        Neg,
        Pos,
    };

    struct TrustedHandlerMetadata
    {
        TrustedHandlerArity arity;
        TrustedHandlerEffects effects;
        TrustedHandlerSemantics semantics;

        bool operator==(const TrustedHandlerMetadata &) const = default;
    };

    template <typename Target> struct TrustedHandlerFunctionTraits
    {
        static constexpr bool supported = false;
    };

    template <> struct TrustedHandlerFunctionTraits<UnaryHandler>
    {
        static constexpr bool supported = true;
        static constexpr TrustedHandlerArity arity = TrustedHandlerArity::Unary;
    };

    template <> struct TrustedHandlerFunctionTraits<BinaryHandler>
    {
        static constexpr bool supported = true;
        static constexpr TrustedHandlerArity arity =
            TrustedHandlerArity::Binary;
    };

    template <> struct TrustedHandlerFunctionTraits<TernaryHandler>
    {
        static constexpr bool supported = true;
        static constexpr TrustedHandlerArity arity =
            TrustedHandlerArity::Ternary;
    };

    template <typename Target>
    inline constexpr bool is_trusted_handler_function_v =
        TrustedHandlerFunctionTraits<Target>::supported;

    template <typename Target>
    concept TrustedHandlerFunction = is_trusted_handler_function_v<Target>;

    template <TrustedHandlerFunction Target>
    constexpr TrustedHandlerArity trusted_handler_arity(Target)
    {
        return TrustedHandlerFunctionTraits<Target>::arity;
    }

    template <TrustedHandlerFunction Target>
    TrustedHandlerTarget erase_trusted_handler_target(Target target)
    {
        return reinterpret_cast<TrustedHandlerTarget>(target);
    }

    enum class TrustedResolutionKind : uint8_t
    {
        NoTrustedHandlerCallUntrusted,
        TrustedHandler,
        KnownNotImplementedSkipMethod,
    };

    class TrustedResolution
    {
    public:
        static TrustedResolution no_trusted_handler_call_untrusted()
        {
            return TrustedResolution(
                TrustedResolutionKind::NoTrustedHandlerCallUntrusted);
        }

        static TrustedResolution known_not_implemented_skip_method()
        {
            return TrustedResolution(
                TrustedResolutionKind::KnownNotImplementedSkipMethod);
        }

        TrustedResolutionKind kind() const { return kind_; }
        bool has_trusted_handler() const
        {
            return kind_ == TrustedResolutionKind::TrustedHandler;
        }
        TrustedHandlerMetadata metadata() const { return metadata_; }
        UnaryHandler unary() const { return unary_; }
        BinaryHandler binary() const { return binary_; }
        TernaryHandler ternary() const { return ternary_; }

    private:
        template <auto, TrustedHandlerEffects, TrustedHandlerSemantics>
        friend class TrustedHandlerDefinition;

        explicit TrustedResolution(TrustedResolutionKind kind)
            : kind_(kind), unary_(nullptr)
        {
        }

        template <TrustedHandlerFunction Target>
        TrustedResolution(Target target, TrustedHandlerEffects effects,
                          TrustedHandlerSemantics semantics)
            : kind_(TrustedResolutionKind::TrustedHandler),
              metadata_{trusted_handler_arity(target), effects, semantics}
        {
            if constexpr(TrustedHandlerFunctionTraits<Target>::arity ==
                         TrustedHandlerArity::Unary)
                unary_ = target;
            else if constexpr(TrustedHandlerFunctionTraits<Target>::arity ==
                              TrustedHandlerArity::Binary)
                binary_ = target;
            else
                ternary_ = target;
        }

        TrustedResolutionKind kind_;
        TrustedHandlerMetadata metadata_{};
        union
        {
            UnaryHandler unary_;
            BinaryHandler binary_;
            TernaryHandler ternary_;
        };
    };

    template <auto Target, TrustedHandlerEffects Effects,
              TrustedHandlerSemantics Semantics =
                  TrustedHandlerSemantics::Generic>
    class TrustedHandlerDefinition
    {
        static_assert(is_trusted_handler_function_v<decltype(Target)>);
        static_assert(Target != nullptr);

    public:
        static constexpr auto target = Target;
        static constexpr TrustedHandlerArity arity =
            trusted_handler_arity(Target);
        static constexpr TrustedHandlerEffects effects =
            normalize_trusted_handler_effects(Effects);
        static constexpr TrustedHandlerSemantics semantics = Semantics;

        static void register_with(VirtualMachine &vm);

        static TrustedResolution resolution()
        {
            return TrustedResolution(Target, effects, semantics);
        }
    };

    template <typename... HandlerDefinitions> class TrustedHandlerResolverBase
    {
    protected:
        template <size_t Index>
        using Handler =
            std::tuple_element_t<Index, std::tuple<HandlerDefinitions...>>;

    public:
        static void register_handlers(VirtualMachine &vm)
        {
            (HandlerDefinitions::register_with(vm), ...);
        }
    };

}  // namespace cl

#endif  // CL_TRUSTED_HANDLER_H
