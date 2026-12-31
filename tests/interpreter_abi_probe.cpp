#include "interpreter_offsets.h"
#include "jit/aarch64_jit_entry.h"

#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <type_traits>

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
#if defined(__aarch64__)
    uintptr_t cl_probe_return_pc(uintptr_t saved_lr);
#endif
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
        record[1] = cl_probe_return_pc(record[1]);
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
#if defined(__x86_64__)
    constexpr uintptr_t return_slot = 8;
#else
    constexpr uintptr_t return_slot = 0;
#endif
    if((expected[6] + return_slot) % 16 != 0)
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

int main()
{
    constexpr uint32_t padded_bytes[] = {0, 16, 16, 32, 32};
    for(const ReservationCase &test: reservations)
    {
        for(uint32_t n = 0; n < std::size(padded_bytes); ++n)
        {
            if(check_reservation(test, n, padded_bytes[n]))
                return 1;
        }
    }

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
