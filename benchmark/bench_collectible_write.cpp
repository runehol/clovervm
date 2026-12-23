#include <benchmark/benchmark.h>

#include "builtin_types/float.h"
#include "builtin_types/module_object.h"
#include "builtin_types/tuple.h"
#include "builtin_types/unicode.h"
#include "bytecode/code_object.h"
#include "compiler/parser.h"
#include "gc/remembered_set.h"
#include "memory/root.h"
#include "object_model/function.h"
#include "runtime/exception_object.h"
#include "runtime/thread_state.h"
#include "runtime/virtual_machine.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <utility>
#include <vector>

namespace
{
    using namespace cl;
    using Clock = std::chrono::steady_clock;
    using Generation = HeapGenerationState;

    enum class StoreKind
    {
        Global,
        Instance
    };
    enum class StoreCase
    {
        OldImmediate,
        OldToOld,
        OldToYoungRemembered,
        YoungImmediate,
        YoungToYoung
    };
    enum class InsertionCase
    {
        First,
        Remembered
    };

    const Value immediate = Value::from_smi(7);

    constexpr wchar_t global_source[] = LR"(
saved = 0
def run(obj, value, n):
    global saved
    while n:
        saved = value
        n -= 1
    return n
(run, None)
)";
    constexpr wchar_t instance_source[] = LR"(
class Box:
    pass
box = Box()
box.saved = 0
def run(obj, value, n):
    while n:
        obj.saved = value
        n -= 1
    return n
(run, box)
)";

    void require(bool condition, const char *message)
    {
        if(!condition)
            throw std::runtime_error(message);
    }

    struct StoreSite
    {
        StoreSite(ThreadState *thread, TValue<Function> function,
                  Value receiver)
            : function(thread, function), receiver(thread, receiver)
        {
        }

        RegisteredRoot<TValue<Function>> function;
        RegisteredRoot<> receiver;
    };

    class StoreWorkload
    {
    public:
        explicit StoreWorkload(StoreKind kind) : kind_(kind)
        {
            // Keep the benchmark's collection epoch under explicit control.
            vm_.set_allocation_budget_for_testing(0);
        }

        ThreadState *thread() const { return thread_; }

        std::unique_ptr<StoreSite> make_site()
        {
            Value result = run_file(
                kind_ == StoreKind::Global ? global_source : instance_source);
            require(has_native_layout<Tuple>(result),
                    "store setup did not return a tuple");
            StackRoot<TValue<Tuple>> pair(
                thread_, TValue<Tuple>::from_value_assumed(result));
            auto site = std::make_unique<StoreSite>(
                thread_,
                TValue<Function>::from_value_assumed(
                    pair.value().extract()->item_unchecked(0)),
                pair.value().extract()->item_unchecked(1));
            store(*site, immediate);
            return site;
        }

        void collect_minor()
        {
            const auto before = vm_.collection_statistics().minor.count;
            vm_.request_collection(CollectionKind::Minor);
            require(run_file(L"42\n") == Value::from_smi(42) &&
                        vm_.collection_statistics().minor.count == before + 1 &&
                        !vm_.safepoint_requests().pending(),
                    "expected a completed minor collection");
        }

        uint64_t collection_count() const
        {
            return vm_.collection_statistics().total.count;
        }

        size_t record_count()
        {
            size_t count = 0;
            vm_.visit_remembered_sets([&](const gc::RememberedSet &set) {
                set.for_each_owner([&](HeapObject *) { ++count; });
            });
            return count;
        }

        void check_site(const StoreSite &site, Generation generation) const
        {
            auto *code = site.function.value().extract()->code_object.extract();
            const HeapObject *owner;
            if(kind_ == StoreKind::Global)
            {
                auto *module = code->get_defining_module().extract();
                const auto &caches =
                    code->inline_caches.module_global_mutation_caches;
                require(caches.size() == 1 && caches[0].matches() &&
                            caches[0].store_existing.storage_owner == module &&
                            caches[0].store_existing.storage_kind ==
                                StorageKind::Inline,
                        "expected a cached inline global store");
                owner = module;
            }
            else
            {
                const Value receiver = site.receiver.value();
                const auto &caches =
                    code->inline_caches.attribute_mutation_caches;
                require(caches.size() == 1 && caches[0].matches(receiver) &&
                            caches[0].plan.kind ==
                                AttributeMutationPlanKind::StoreExisting &&
                            caches[0].plan.storage_kind == StorageKind::Inline,
                        "expected a cached inline attribute store");
                owner = receiver.as.ptr;
            }
            require(owner->generation_state() == generation,
                    "unexpected store owner generation");
        }

        [[nodiscard]] Value invoke(const StoreSite &site, Value value,
                                   Value writes)
        {
            return thread_->call_clovervm_function(
                site.function.value(), site.receiver.value(), value, writes);
        }

        void store(const StoreSite &site, Value value)
        {
            check_result(invoke(site, value, Value::from_smi(1)));
        }

        void check_result(Value result) const
        {
            if(result.is_exception_marker())
                throw std::runtime_error(unicode::encode_utf8(
                    format_pending_python_exception(thread_)));
            require(result == Value::from_smi(0),
                    "store loop did not complete");
        }

    private:
        Value run_file(const wchar_t *source)
        {
            Expected<CodeObject *> compiled =
                thread_->compile(source, StartRule::File);
            if(compiled.has_exception())
                throw std::runtime_error(unicode::encode_utf8(
                    format_pending_python_exception(thread_)));
            Value result = thread_->run_clovervm_code_object(compiled.value());
            if(result.is_exception_marker())
                throw std::runtime_error(unicode::encode_utf8(
                    format_pending_python_exception(thread_)));
            return result;
        }

        VirtualMachine vm_;
        ThreadState *thread_ = vm_.get_default_thread();
        ThreadState::ActivationScope active_{thread_};
        StoreKind kind_;
    };

    void BM_MatchedStore(benchmark::State &state, StoreKind kind,
                         StoreCase store_case)
    {
        try
        {
            StoreWorkload workload(kind);
            ThreadState *thread = workload.thread();
            const auto old_site = workload.make_site();
            StackRoot<TValue<Float>> old_child(
                thread, thread->make_object_value<Float>(3.5));
            workload.collect_minor();
            const auto young_site = workload.make_site();
            StackRoot<TValue<Float>> young_child(
                thread, thread->make_object_value<Float>(3.5));
            require(old_child.value().extract()->generation_state() ==
                            Generation::Old &&
                        young_child.value().extract()->generation_state() ==
                            Generation::Young,
                    "unexpected store child generation");

            const bool young_owner = store_case == StoreCase::YoungImmediate ||
                                     store_case == StoreCase::YoungToYoung;
            const StoreSite &site = young_owner ? *young_site : *old_site;
            Generation generation =
                young_owner ? Generation::Young : Generation::Old;
            workload.check_site(site, generation);

            StackRoot<> stored(thread, immediate);
            if(store_case == StoreCase::OldToOld)
                stored = old_child.value().raw_value();
            if(store_case == StoreCase::OldToYoungRemembered ||
               store_case == StoreCase::YoungToYoung)
                stored = young_child.value().raw_value();
            workload.store(site, stored.value());
            if(store_case == StoreCase::OldToYoungRemembered)
                generation = Generation::OldRemembered;
            workload.check_site(site, generation);

            const auto collections = workload.collection_count();
            const auto records = workload.record_count();
            const Value writes = Value::from_smi(state.range(0));
            for(auto _: state)
            {
                Value result = workload.invoke(site, stored.value(), writes);
                if(result != Value::from_smi(0))
                    workload.check_result(result);
            }

            require(workload.collection_count() == collections,
                    "collection during steady store loop");
            require(workload.record_count() == records,
                    "unexpected recording during steady store loop");
            workload.check_site(site, generation);
            state.SetItemsProcessed(state.iterations() * state.range(0));
        }
        catch(const std::exception &error)
        {
            state.SkipWithError(error.what());
        }
    }

    BENCHMARK_CAPTURE(BM_MatchedStore, GlobalOldImmediate, StoreKind::Global,
                      StoreCase::OldImmediate)
        ->Arg(100000);
    BENCHMARK_CAPTURE(BM_MatchedStore, GlobalOldToOld, StoreKind::Global,
                      StoreCase::OldToOld)
        ->Arg(100000);
    BENCHMARK_CAPTURE(BM_MatchedStore, GlobalOldToYoungRemembered,
                      StoreKind::Global, StoreCase::OldToYoungRemembered)
        ->Arg(100000);
    BENCHMARK_CAPTURE(BM_MatchedStore, GlobalYoungImmediate, StoreKind::Global,
                      StoreCase::YoungImmediate)
        ->Arg(100000);
    BENCHMARK_CAPTURE(BM_MatchedStore, GlobalYoungToYoung, StoreKind::Global,
                      StoreCase::YoungToYoung)
        ->Arg(100000);
    BENCHMARK_CAPTURE(BM_MatchedStore, InstanceOldImmediate,
                      StoreKind::Instance, StoreCase::OldImmediate)
        ->Arg(100000);
    BENCHMARK_CAPTURE(BM_MatchedStore, InstanceOldToOld, StoreKind::Instance,
                      StoreCase::OldToOld)
        ->Arg(100000);
    BENCHMARK_CAPTURE(BM_MatchedStore, InstanceOldToYoungRemembered,
                      StoreKind::Instance, StoreCase::OldToYoungRemembered)
        ->Arg(100000);
    BENCHMARK_CAPTURE(BM_MatchedStore, InstanceYoungImmediate,
                      StoreKind::Instance, StoreCase::YoungImmediate)
        ->Arg(100000);
    BENCHMARK_CAPTURE(BM_MatchedStore, InstanceYoungToYoung,
                      StoreKind::Instance, StoreCase::YoungToYoung)
        ->Arg(100000);

    Clock::duration measure_insertion_batch(
        StoreWorkload &workload,
        const std::vector<std::unique_ptr<StoreSite>> &sites,
        InsertionCase insertion_case)
    {
        workload.collect_minor();
        ThreadState *thread = workload.thread();
        StackRoot<TValue<Float>> child(thread,
                                       thread->make_object_value<Float>(3.5));
        require(child.value().extract()->generation_state() ==
                    Generation::Young,
                "expected a young insertion child");
        const bool remembered = insertion_case == InsertionCase::Remembered;

        for(const auto &site: sites)
        {
            workload.check_site(*site, Generation::Old);
            workload.store(*site,
                           remembered ? child.value().raw_value() : immediate);
            // The control keeps its record when the young reference is removed.
            workload.store(*site, immediate);
            workload.check_site(*site, remembered ? Generation::OldRemembered
                                                  : Generation::Old);
        }

        const auto collections = workload.collection_count();
        const auto records = workload.record_count();
        const Value one_write = Value::from_smi(1);
        const auto start = Clock::now();
        Value result = Value::from_smi(0);
        for(const auto &site: sites)
        {
            result =
                workload.invoke(*site, child.value().raw_value(), one_write);
            if(result != Value::from_smi(0))
                break;
        }
        const auto elapsed = Clock::now() - start;
        workload.check_result(result);
        require(workload.collection_count() == collections,
                "collection during insertion batch");
        require(workload.record_count() ==
                    records + (remembered ? 0 : sites.size()),
                "unexpected recording count during insertion batch");

        for(const auto &site: sites)
        {
            workload.check_site(*site, Generation::OldRemembered);
            workload.store(*site, immediate);
        }
        return elapsed;
    }

    void BM_StoreFirstInsertion(benchmark::State &state, StoreKind kind)
    {
        constexpr size_t owner_count = 64;
        try
        {
            StoreWorkload workload(kind);
            std::vector<std::unique_ptr<StoreSite>> sites;
            sites.reserve(owner_count);
            for(size_t index = 0; index < owner_count; ++index)
                sites.push_back(workload.make_site());

            // Exercise both paths and provision remembered-set storage.
            measure_insertion_batch(workload, sites, InsertionCase::First);
            measure_insertion_batch(workload, sites, InsertionCase::Remembered);

            Clock::duration first{};
            Clock::duration remembered{};
            auto first_case = InsertionCase::First;
            auto second_case = InsertionCase::Remembered;
            for(auto _: state)
            {
                const auto first_batch =
                    measure_insertion_batch(workload, sites, first_case);
                const auto second_batch =
                    measure_insertion_batch(workload, sites, second_case);
                first += first_case == InsertionCase::First ? first_batch
                                                            : second_batch;
                remembered += first_case == InsertionCase::Remembered
                                  ? first_batch
                                  : second_batch;
                std::swap(first_case, second_case);
                state.SetIterationTime(
                    std::chrono::duration<double>(first_batch + second_batch)
                        .count());
            }

            const int64_t writes_per_case =
                state.iterations() * static_cast<int64_t>(owner_count);
            const double first_ns =
                std::chrono::duration<double, std::nano>(first).count() /
                static_cast<double>(writes_per_case);
            const double remembered_ns =
                std::chrono::duration<double, std::nano>(remembered).count() /
                static_cast<double>(writes_per_case);
            state.counters["first_ns/write"] = first_ns;
            state.counters["remembered_ns/write"] = remembered_ns;
            state.counters["insertion_ns/write"] = first_ns - remembered_ns;
            state.SetItemsProcessed(2 * writes_per_case);
        }
        catch(const std::exception &error)
        {
            state.SkipWithError(error.what());
        }
    }
}  // namespace

void register_store_first_insertion_benchmarks()
{
    // Fixed pairs keep untimed setup bounded when Google Benchmark calibrates.
    benchmark::RegisterBenchmark("BM_StoreFirstInsertion/Global",
                                 BM_StoreFirstInsertion, StoreKind::Global)
        ->Iterations(500)
        ->UseManualTime();
    benchmark::RegisterBenchmark("BM_StoreFirstInsertion/Instance",
                                 BM_StoreFirstInsertion, StoreKind::Instance)
        ->Iterations(500)
        ->UseManualTime();
}
