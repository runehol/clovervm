#include "api/clover_entry.h"
#include "interpreter_offsets.h"
#include "jit/aarch64_jit_entry.h"
#include "runtime/interpreter.h"
#include "runtime/native_stack.h"

#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <type_traits>
#include <vector>

using namespace cl;

// Each row is written by the assembly probe before it touches the inputs.
// The last three words are SP, FP and the incoming return address.
extern "C"
{
    uintptr_t cl_probe_frames[3][9] = {};
    static_assert(sizeof(cl_probe_frames[0]) == 72);

#define PROBE_PARAMS                                                           \
    Value acc, Value *fp, const uint8_t *pc, void *dispatch, CodeObject *code, \
        ThreadState *thread

    PRESERVE_NONE Value cl_probe_start(PROBE_PARAMS);
    PRESERVE_NONE Value cl_probe_reserve(PROBE_PARAMS);
    PRESERVE_NONE Value cl_probe_transfer(PROBE_PARAMS);
    PRESERVE_NONE const char *cl_probe_start_reservation(PROBE_PARAMS);

#define CL_RESERVATION(entry, binder)                                          \
    PRESERVE_NONE Value entry(PROBE_PARAMS);                                   \
    extern const char binder;
#define CL_IMPLICIT_RESERVATION CL_RESERVATION
#include "runtime/call_reservation.def"
#undef CL_IMPLICIT_RESERVATION
#undef CL_RESERVATION

    extern const char cl_probe_marker;
    static unsigned marker_hits = 0;

    // Model the cached indirect reservation target even in optimized builds.
    static auto *volatile reservation = &cl_probe_reserve;

    // Passing the address of the accumulator forces the handler to make a
    // temporary spill. No pointer into that spill crosses either tail call.
    static NOINLINE void native_step(volatile long long *word)
    {
        *word = *word + 8;

        // Follow the helper's saved FP to the spilling handler. Bound the
        // second read to our own stack, excluding the interpreter record.
        uintptr_t helper =
            reinterpret_cast<uintptr_t>(__builtin_frame_address(0));
        uintptr_t handler;
        std::memcpy(&handler, reinterpret_cast<void *>(helper),
                    sizeof(handler));
        if(handler < helper + 16 || handler > cl_probe_frames[0][7] - 16 ||
           handler % 16 != 0)
            return;

        uintptr_t record[2];
        std::memcpy(record, reinterpret_cast<void *>(handler), sizeof(record));
#if defined(__aarch64__)
        record[1] = reinterpret_cast<uintptr_t>(
            cl_strip_return_pc(reinterpret_cast<const char *>(record[1])));
#endif
        if(record[0] == cl_probe_frames[0][7] &&
           record[1] == reinterpret_cast<uintptr_t>(&cl_probe_marker))
            ++marker_hits;
    }

    PRESERVE_NONE Value cl_probe_opcode(PROBE_PARAMS)
    {
        native_step(&acc.as.integer);
        // Model the first tail transfer of an implicit call. Both pointer
        // slots carry opaque tagged bits until the binder decodes them.
        MUSTTAIL return reservation(acc, std::bit_cast<Value *>(fp[0]), pc,
                                    dispatch,
                                    std::bit_cast<CodeObject *>(fp[1]), thread);
    }

    PRESERVE_NONE Value cl_probe_binder(PROBE_PARAMS)
    {
        native_step(&acc.as.integer);
        auto *recovered = static_cast<Value *>(dispatch);
        recovered[0] = std::bit_cast<Value>(fp);
        recovered[1] = std::bit_cast<Value>(code);
        MUSTTAIL return cl_probe_transfer(acc, fp, pc, dispatch, code, thread);
    }

    PRESERVE_NONE Value cl_probe_body(PROBE_PARAMS);
    PRESERVE_NONE Value cl_probe_reenter(PROBE_PARAMS);
    PRESERVE_NONE Value cl_probe_catch(PROBE_PARAMS);
    PRESERVE_NONE Value cl_interpreter_catch(PROBE_PARAMS);
    PRESERVE_NONE Value cl_interpreter_enter(PROBE_PARAMS);
    PRESERVE_NONE Value cl_interpreter_call(PROBE_PARAMS);
    PRESERVE_NONE Value cl_interpreter_return(PROBE_PARAMS);

#if defined(__x86_64__)
    static constexpr uintptr_t probe_return_slot = 8;
#else
    static constexpr uintptr_t probe_return_slot = 0;
#endif

    [[noreturn]] static void probe_failure(const char *reason, uint32_t count)
    {
        std::fprintf(stderr, "Interpreter round trip (%u parameters): %s\n",
                     count, reason);
        std::abort();
    }

    // Stand-ins for the fields used by the call and entry stubs. A heap
    // pointer's address already carries its tag, including in fp[-2].
    struct ProbeCode
    {
        std::byte fields[CL_CODE_BELOW_FP_SLOTS + sizeof(uint32_t)]{};
        uint32_t below;
        uint32_t count;
        ProbeCode *child = nullptr;
        Value *frame = nullptr;
        uintptr_t vector = 0;
        uint8_t continuation = 0;
        bool resumed = false;
        const char *native_return = nullptr;
        ProbeCode *outer_root = nullptr;
        ProbeCode *catch_target = nullptr;
        uintptr_t discarded_frames = 0;
        uint8_t handler = 0;
        bool caught = false;

        void *function = nullptr;
    };

    // Place each stand-in at an address with the corresponding heap tag.
    struct alignas(value_ptr_granularity) ProbeTarget
    {
        std::byte padding[value_collectible_ptr_tag]{};
        ProbeCode code;
        alignas(value_ptr_granularity)
            std::byte storage[value_immortal_ptr_tag +
                              CL_FUNCTION_ARGUMENT_BYTES + sizeof(uint32_t)]{};

        ProbeTarget(uint32_t below, uint32_t count, ProbeCode *child = nullptr)
            : code{{}, below, count, child}
        {
            ProbeCode *address = &code;
            std::byte *function = storage + value_immortal_ptr_tag;
            code.function = function;
            auto *entry = &cl_interpreter_enter;
            std::memcpy(code.fields + CL_CODE_CALL_ENTRY, &entry,
                        sizeof(entry));
            std::memcpy(code.fields + CL_CODE_BELOW_FP_SLOTS, &below,
                        sizeof(below));
            std::memcpy(function + CL_FUNCTION_CODE_OBJECT, &address,
                        sizeof(address));
            uint32_t bytes = ((count + 1) & ~1u) * sizeof(Value);
            std::memcpy(code.fields + CL_CODE_ARGUMENT_BYTES, &bytes,
                        sizeof(bytes));
            std::memcpy(function + CL_FUNCTION_ARGUMENT_BYTES, &bytes,
                        sizeof(bytes));
        }
    };

    static uintptr_t probe_dispatch;
    static decltype(&cl_probe_body) probe_thread[] = {
        cl_probe_body, cl_probe_reenter, cl_probe_catch};
    static_assert(offsetof(ProbeTarget, code) == value_collectible_ptr_tag);
    static_assert(CL_CODE_CALL_ENTRY + sizeof(&cl_interpreter_enter) <=
                  CL_CODE_BELOW_FP_SLOTS);
    static_assert(CL_FUNCTION_CODE_OBJECT + sizeof(ProbeCode *) <=
                  CL_FUNCTION_ARGUMENT_BYTES);

    static void check_frame(const uintptr_t (&row)[9], ProbeCode *code,
                            Value *fp)
    {
        uintptr_t low = reinterpret_cast<uintptr_t>(fp - code->below);
        if(low % 16 || row[6] + probe_return_slot != low ||
           row[7] != reinterpret_cast<uintptr_t>(fp) ||
           row[8] != reinterpret_cast<uintptr_t>(&cl_interpreter_marker) ||
           std::bit_cast<ProbeCode *>(fp[-2]) != code)
            probe_failure("frame extent, code or marker", code->count);
    }

    PRESERVE_NONE Value cl_probe_bind_arguments(PROBE_PARAMS)
    {
        auto *caller = std::bit_cast<ProbeCode *>(fp[-2]);
        ProbeCode *callee = caller->child;
        Value *args = fp - caller->below - ((callee->count + 1) & ~1u);
        callee->vector = reinterpret_cast<uintptr_t>(args);
        for(uint32_t i = 0; i < callee->count; ++i)
            args[i] = Value::from_smi(10 + i);
        fp[-1] = std::bit_cast<Value>(pc);
        MUSTTAIL return cl_interpreter_call(std::bit_cast<Value>(dispatch),
                                            args, nullptr, &probe_dispatch,
                                            nullptr, thread);
    }

    // The stack is outer adapter -> middle -> leaf -> native helper ->
    // callback adapter. The outer entry record itself is beyond the walk.
    static NOINLINE void check_walk(ProbeCode &callback)
    {
        ProbeCode *root = callback.outer_root;
        ProbeCode *middle = root->child;
        Value *expected[] = {callback.frame, middle->child->frame,
                             middle->frame, root->frame};
        uintptr_t high = std::bit_cast<uintptr_t>(root->frame[0]);
        auto check = [&](NativeStackWalk walk) {
            size_t index = 0;
            walk.visit_interpreted_frames([&](Value *fp, const Value *low,
                                              const Value *high_bound) {
                if(index == std::size(expected) || fp != expected[index++] ||
                   fp - std::bit_cast<ProbeCode *>(fp[-2])->below < low ||
                   fp + 2 > high_bound)
                    probe_failure("unexpected interpreted frame",
                                  callback.count);
            });
            if(index != std::size(expected))
                probe_failure("missing interpreted frame", callback.count);
        };
        check({callback.frame, &cl_interpreter_marker,
               reinterpret_cast<uintptr_t>(callback.frame - callback.below),
               high});
        check(NativeStackWalk::from_native_safepoint(high));
    }

    static NOINLINE void enter_callback(ProbeCode *root)
    {
        ProbeTarget callback(6, 1);
        callback.code.native_return = &cl_recursive_return;
        callback.code.outer_root = root;
        Value result = cl_recursive_entry(
            std::bit_cast<Value>(callback.code.function), nullptr, 0,
            &probe_dispatch, reinterpret_cast<CodeObject *>(&callback.code),
            reinterpret_cast<ThreadState *>(&probe_thread));
        if(!result.is_smi() || result.get_smi() != 40)
            probe_failure("callback result", callback.code.count);
    }

    PRESERVE_NONE Value cl_probe_body(PROBE_PARAMS)
    {
        auto *current = reinterpret_cast<ProbeCode *>(code);
        current->frame = fp;
        check_frame(cl_probe_frames[0], current, fp);
        if(!fp[-1].is_not_present() || dispatch != &probe_dispatch ||
           thread != reinterpret_cast<ThreadState *>(&probe_thread))
            probe_failure("entry state", current->count);
        if(current->native_return)
        {
            if(!acc.is_smi() || acc.get_smi() != 0 ||
               std::bit_cast<const char *>(fp[1]) != current->native_return ||
               std::bit_cast<void *>(fp[2]) != current->function ||
               std::bit_cast<Value *>(fp[0]) !=
                   fp + 2 + ((current->count + 1) & ~1u))
                probe_failure("native entry or argument extent",
                              current->count);
            for(uint32_t i = 1; i < current->count; ++i)
                if(!fp[2 + i].is_smi() || fp[2 + i].get_smi() != 100 + i)
                    probe_failure("native argument", current->count);
        }
        else
        {
            if(std::bit_cast<void *>(acc) != current->function ||
               current->vector != reinterpret_cast<uintptr_t>(fp + 2) ||
               std::bit_cast<const char *>(fp[1]) != &cl_interpreter_resume)
                probe_failure("argument adoption or return PC", current->count);
            for(uint32_t i = 0; i < current->count; ++i)
                if(!fp[2 + i].is_smi() || fp[2 + i].get_smi() != 10 + i)
                    probe_failure("parameter", current->count);
        }
        if(current->child)
        {
            MUSTTAIL return reserve_fixed(
                Value::not_present(), fp, &current->continuation,
                current->child->function, nullptr, thread);
        }
        if(ProbeCode *target = current->catch_target)
        {
            MUSTTAIL return cl_interpreter_catch(
                std::bit_cast<Value>(target->discarded_frames), target->frame,
                &target->handler, dispatch,
                reinterpret_cast<CodeObject *>(target), thread);
        }
        if(current->outer_root)
        {
            if(current->native_return)
                check_walk(*current);
            else
                enter_callback(current->outer_root);
        }
        MUSTTAIL return cl_interpreter_return(Value::from_smi(40), fp, nullptr,
                                              dispatch, code, thread);
    }

    PRESERVE_NONE Value cl_probe_catch(PROBE_PARAMS)
    {
        auto *target = reinterpret_cast<ProbeCode *>(code);
        check_frame(cl_probe_frames[2], target, fp);
        if(fp != target->frame || pc != &target->handler ||
           std::bit_cast<uintptr_t>(acc) != target->discarded_frames ||
           dispatch != &probe_dispatch ||
           thread != reinterpret_cast<ThreadState *>(&probe_thread))
            probe_failure("catch state", target->count);
        target->caught = true;
        MUSTTAIL return cl_interpreter_return(Value::from_smi(41), fp, nullptr,
                                              dispatch, code, thread);
    }

    PRESERVE_NONE Value cl_probe_reenter(PROBE_PARAMS)
    {
        auto *caller = reinterpret_cast<ProbeCode *>(code);
        check_frame(cl_probe_frames[1], caller, fp);
        if(!acc.is_smi() ||
           thread != reinterpret_cast<ThreadState *>(&probe_thread) ||
           fp != caller->frame ||
           std::bit_cast<uint8_t *>(fp[-1]) != &caller->continuation)
            probe_failure("return or caller cleanup", caller->child->count);
        caller->resumed = true;
        MUSTTAIL return cl_interpreter_return(
            Value::from_smi(acc.get_smi() + 1), fp, nullptr, dispatch, code,
            thread);
    }
#undef PROBE_PARAMS
}

static_assert(std::is_same_v<decltype(&cl_probe_start),
                             jit::AArch64StandaloneJitEntryThunk>);

static int check_transfer(Value first, Value second)
{
    marker_hits = 0;
    Value acc = Value::from_smi(1);
    Value operands[] = {first, second};
    Value recovered[] = {second, first};
    uint8_t pc = 0;
    uintptr_t code = 0;
    uintptr_t thread = 0;
    Value result = cl_probe_start(acc, operands, &pc, recovered,
                                  reinterpret_cast<CodeObject *>(&code),
                                  reinterpret_cast<ThreadState *>(&thread));

    const uintptr_t expected[] = {static_cast<uintptr_t>(acc.as.integer),
                                  reinterpret_cast<uintptr_t>(operands),
                                  reinterpret_cast<uintptr_t>(&pc),
                                  reinterpret_cast<uintptr_t>(recovered),
                                  reinterpret_cast<uintptr_t>(&code),
                                  reinterpret_cast<uintptr_t>(&thread),
                                  cl_probe_frames[0][6],
                                  cl_probe_frames[0][7],
                                  cl_probe_frames[0][8]};
    const char *stages[] = {"entry", "reservation", "transfer"};
    const char *fields[] = {"accumulator",   "frame argument", "PC", "dispatch",
                            "code",          "thread",         "SP", "FP",
                            "return address"};
    if((expected[6] + probe_return_slot) % 16 != 0)
    {
        std::fputs("Interpreter ABI mismatch: misaligned entry stack\n",
                   stderr);
        return 1;
    }
    for(uintptr_t stage = 0; stage < 3; ++stage)
    {
        for(size_t field = 0; field < 9; ++field)
        {
            uintptr_t word = expected[field] + (field == 0 ? 8 * stage : 0);
            if(stage != 0 && field == 1)
                word = std::bit_cast<uintptr_t>(first);
            if(stage != 0 && field == 4)
                word = std::bit_cast<uintptr_t>(second);
            if(cl_probe_frames[stage][field] != word)
            {
                std::fprintf(stderr,
                             "Interpreter ABI mismatch at %s: %s (check "
                             "preserve_none and musttail)\n",
                             stages[stage], fields[field]);
                return 1;
            }
        }
    }
    if(recovered[0] != first || recovered[1] != second)
    {
        std::fputs("Interpreter ABI mismatch: tagged operand recovery\n",
                   stderr);
        return 1;
    }
    if(marker_hits != 2)
    {
        std::fprintf(stderr,
                     "Interpreter ABI mismatch: recovered marker and frame "
                     "in %u of 2 native calls (check frame pointers)\n",
                     marker_hits);
        return 1;
    }
    if(result.as.integer != acc.as.integer + 16)
    {
        std::fputs("Interpreter ABI mismatch: return value\n", stderr);
        return 1;
    }
    return 0;
}

enum class ReservationKind
{
    Ordinary,
    Implicit,
};

struct ReservationCase
{
    const char *name;
    decltype(&cl_probe_reserve) entry;
    const char *binder;
    ReservationKind kind;
};

static constexpr ReservationCase reservations[] = {
#define CL_RESERVATION(entry, binder)                                          \
    {#entry, &entry, &binder, ReservationKind::Ordinary},
#define CL_IMPLICIT_RESERVATION(entry, binder)                                 \
    {#entry, &entry, &binder, ReservationKind::Implicit},
#include "runtime/call_reservation.def"
#undef CL_IMPLICIT_RESERVATION
#undef CL_RESERVATION
};

static int check_reservation(const ReservationCase &test, uint32_t count,
                             uint32_t bytes)
{
    // The stub's only object access is the generated 32-bit field.
    alignas(8) std::byte function[CL_FUNCTION_ARGUMENT_BYTES + sizeof(bytes)]{};
    std::memcpy(function + CL_FUNCTION_ARGUMENT_BYTES, &bytes, sizeof(bytes));
    Value caller = Value::None();
    uint8_t pc = 0;
    uintptr_t cache = 0;
    auto entry = test.entry;
    const bool implicit = test.kind == ReservationKind::Implicit;
    Value *fp =
        implicit ? std::bit_cast<Value *>(Value::from_smi(-7)) : &caller;
    CodeObject *code = implicit ? std::bit_cast<CodeObject *>(Value::None())
                                : reinterpret_cast<CodeObject *>(&cache);
    const char *binder =
        cl_probe_start_reservation(Value::from_smi(42), fp, &pc, function, code,
                                   reinterpret_cast<ThreadState *>(&entry));
    if(binder != test.binder)
    {
        std::fprintf(stderr, "%s (%u parameters): wrong binder\n", test.name,
                     count);
        return 1;
    }

    const auto &before = cl_probe_frames[0];
    const auto &after = cl_probe_frames[1];
    uintptr_t sp = before[6] - bytes;
    uintptr_t destination = sp;
    uintptr_t return_slot = before[8];
#if defined(__x86_64__)
    destination += sizeof(uintptr_t);
    if(bytes != 0)
        return_slot = UINTPTR_MAX;
#endif
    if(destination % 16 != 0 || after[6] != sp || after[7] != before[7] ||
       after[8] != return_slot)
    {
        std::fprintf(stderr,
                     "%s (%u parameters): invalid SP, FP or return slot\n",
                     test.name, count);
        return 1;
    }
    for(size_t i = 0; i < 6; ++i)
    {
        uintptr_t expected = implicit && i == 2 ? destination : before[i];
        if(after[i] != expected)
        {
            std::fprintf(stderr,
                         "%s (%u parameters): argument register %zu mismatch\n",
                         test.name, count, i);
            return 1;
        }
    }
    return 0;
}

static void check_round_trip(uint32_t outer, uint32_t inner,
                             decltype(&cl_outermost_entry) entry,
                             const char *continuation, uint32_t n_args)
{
    ProbeTarget leaf(4, inner);
    ProbeTarget middle(10, outer, &leaf.code);
    ProbeTarget root(6, n_args + 1, &middle.code);
    root.code.native_return = continuation;
    if(continuation == &cl_outermost_return)
        leaf.code.outer_root = &root.code;
    Value args[MaxCloverFunctionEntryAdapterArgs];
    for(uint32_t i = 0; i < n_args; ++i)
        args[i] = Value::from_smi(101 + i);
    Value result = entry(std::bit_cast<Value>(root.code.function),
                         n_args ? args : nullptr, n_args, &probe_dispatch,
                         reinterpret_cast<CodeObject *>(&root.code),
                         reinterpret_cast<ThreadState *>(&probe_thread));
    if(!root.code.resumed || !middle.code.resumed || !result.is_smi() ||
       result.get_smi() != 42)
        probe_failure("nested result", outer);
}

static void check_catch(uintptr_t depth)
{
    // Keep a real caller above the catch so its return must still work.
    // Each target stores pointers into itself, so reserve before construction.
    std::vector<ProbeTarget> targets;
    targets.reserve(depth + 1);
    for(uintptr_t i = 0; i <= depth; ++i)
        targets.emplace_back(i == depth ? 10 : 6, i % 5,
                             i == 0 ? nullptr : &targets.back().code);
    ProbeCode &catcher = targets.back().code;
    catcher.discarded_frames = depth;
    targets.front().code.catch_target = &catcher;
    ProbeTarget root(6, 1, &catcher);
    root.code.native_return = &cl_outermost_return;
    Value result = cl_outermost_entry(
        std::bit_cast<Value>(root.code.function), nullptr, 0, &probe_dispatch,
        reinterpret_cast<CodeObject *>(&root.code),
        reinterpret_cast<ThreadState *>(&probe_thread));
    if(!catcher.caught || !root.code.resumed || !result.is_smi() ||
       result.get_smi() != 42)
        probe_failure("return after catch", depth);
    for(const ProbeTarget &target: targets)
        if(target.code.resumed)
            probe_failure("resumed discarded continuation", depth);
}

int main()
{
    // Compare linked addresses, even if the compiler assumes distinct symbols.
    const char *volatile outermost = &cl_outermost_return;
    if(outermost == &cl_recursive_return)
        probe_failure("merged native continuations", 0);

    constexpr uint32_t padded_bytes[] = {0, 16, 16, 32, 32};
    for(const ReservationCase &test: reservations)
    {
        for(uint32_t n = 0; n < std::size(padded_bytes); ++n)
        {
            if(check_reservation(test, n, padded_bytes[n]))
                return 1;
        }
    }

    for(uint32_t outer = 0; outer < std::size(padded_bytes); ++outer)
        for(uint32_t inner = 0; inner < std::size(padded_bytes); ++inner)
            for(uint32_t n = 0; n <= MaxCloverFunctionEntryAdapterArgs; ++n)
            {
                check_round_trip(outer, inner, cl_outermost_entry,
                                 &cl_outermost_return, n);
                check_round_trip(outer, inner, cl_recursive_entry,
                                 &cl_recursive_return, n);
            }

    for(uintptr_t depth: {0, 1, 2, 254, 255, 256, 509, 510, 511})
        check_catch(depth);

    // Standalone probe: model both heap pointer tags with aligned storage.
    // The transport never dereferences these addresses.
    alignas(value_ptr_granularity) std::byte storage[value_ptr_granularity];
    const Value values[] = {
        Value::from_smi(0),
        Value::from_smi(-1),
        Value::from_smi(value_smi_min),
        Value::from_smi(value_smi_max),
        Value::None(),
        Value::not_present(),
        std::bit_cast<Value>(storage + value_immortal_ptr_tag),
        std::bit_cast<Value>(storage + value_collectible_ptr_tag)};
    for(size_t i = 0; i < std::size(values); ++i)
    {
        if(check_transfer(values[i], values[(i + 1) % std::size(values)]))
            return 1;
    }
    return 0;
}
