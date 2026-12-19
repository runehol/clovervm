#include "builtin_types/float.h"
#include "gc/write_barrier.h"
#include "memory/root.h"
#include "object_model/bound_method.h"
#include "object_model/function.h"
#include "object_model/object.h"
#include "test_helpers.h"

#include <gtest/gtest.h>

namespace
{
    using namespace cl;

    struct Node : Object
    {
        Node() : Object(BootstrapObjectTag{}, NativeLayoutId::TestOnly) {}

        Member<Value> payload{Value::None()};
        Member<Optional<TValue<SMI>>> number;
        MemberHeapPtr<Node> next;
        int scalar = 0;

        void set_private(TValue<SMI> value)
        {
            barrier_store<BarrierStrategy::OwnerFirst>(nullptr, this,
                                                       &Node::private_, value);
        }
        Value get_private() const { return private_.raw_value(); }

    private:
        Member<TValue<SMI>> private_{TValue<SMI>::from_smi(0)};
    };

    struct Derived : Node
    {
    };

    template <class Owner, auto field, class Child>
    concept CanStore = requires(Owner *owner, Child child) {
        barrier_store<BarrierStrategy::OwnerFirst>(nullptr, owner, field,
                                                   child);
    };

    template <class T>
    concept HasDefaultStore = requires(Node *owner, T child) {
        barrier_store(nullptr, owner, &Node::payload, child);
    };
    template <class T>
    concept HasDefaultCheck = requires(Node *owner, T child) {
        ensure_write_barrier(nullptr, owner, child);
    };
    static_assert(!HasDefaultStore<Value>);
    static_assert(!HasDefaultCheck<Value>);
    static_assert(!HasDefaultCheck<Node *>);

    static_assert(CanStore<Derived, &Node::next, Derived *>);
    static_assert(!CanStore<HeapObject, &Node::next, Node *>);
    static_assert(!CanStore<Node, &Node::next, HeapObject *>);
    static_assert(!CanStore<Node, &Node::number, Value>);
    static_assert(!CanStore<Node, &Node::scalar, int>);

    TEST(WriteBarrier, StoresTypedPrivateAndOptionalValues)
    {
        Node owner;
        auto value = TValue<SMI>::from_smi(42);
        owner.set_private(value);
        EXPECT_EQ(owner.get_private(), value.raw_value());
        barrier_store<BarrierStrategy::OwnerFirst>(
            nullptr, &owner, &Node::number, Optional<TValue<SMI>>::some(value));
        EXPECT_EQ(owner.number.raw_value(), value.raw_value());
        barrier_store<BarrierStrategy::OwnerFirst>(
            nullptr, &owner, &Node::number, Optional<TValue<SMI>>::none());
        EXPECT_TRUE(owner.number.value().is_none());
    }

    void expect_record(ThreadState *thread, HeapObject *owner)
    {
#if CLOVERVM_ENABLE_GENERATIONAL_GC
        EXPECT_EQ(owner->generation_state(),
                  HeapGenerationState::OldRemembered);
        int count = 0;
        thread->remembered_set().for_each_owner(
            [&](HeapObject *entry) { count += entry == owner; });
        EXPECT_EQ(count, 1);
#else
        EXPECT_EQ(owner->generation_state(), HeapGenerationState::Old);
#endif
    }

    TEST(WriteBarrier, InlineCacheFillsRememberTheCaller)
    {
        test::VmTestContext context;
        auto *thread = context.thread();
        ThreadState::ActivationScope active(thread);
        // Give each cache its own caller so another fill cannot mask a miss.
        StackRoot<Value> cases(thread, context.run_file(LR"(
class Box:
    def __init__(self): self.value = 1
box = Box()
value = 1
def read_attr(obj): return obj.value
def write_attr(obj): obj.value = 2
def read_global(arg): return value
def write_global(arg):
    global value
    value = arg
def target(x): return x
def positional(f): return f(1)
def keyword(f): return f(x=1)
def negate(x): return -x
((read_attr, box), (write_attr, box), (read_global, None), (write_global, 2),
 (positional, target), (keyword, target), (negate, 1.5))
)"));
        ASSERT_TRUE(has_native_layout<Tuple>(cases.value()));
        ASSERT_TRUE(context.collect_at_safepoint());
        for(size_t i = 0; i < cases.value().get_ptr<Tuple>()->size(); ++i)
        {
            SCOPED_TRACE(i);
            auto *pair = cases.value()
                             .get_ptr<Tuple>()
                             ->item_unchecked(i)
                             .get_ptr<Tuple>();
            auto caller =
                TValue<Function>::from_value_assumed(pair->item_unchecked(0));
            StackHeapRoot<CodeObject> code(
                thread, caller.extract()->code_object.extract());
            ASSERT_EQ(code->generation_state(), HeapGenerationState::Old);
            ASSERT_FALSE(
                thread->call_clovervm_function(caller, pair->item_unchecked(1))
                    .is_exception_marker());
            expect_record(thread, code.get());
        }
    }

    template <BarrierStrategy strategy> void check_stores()
    {
        // The VM retires its borrowed records before the stack owners die.
        Node owner, raw_owner;
        Derived child;
        test::VmTestContext context;
        auto *thread = context.thread();
        auto value = Value::from_oop(thread->make_object_raw<Float>(1.5));
        ensure_write_barrier<strategy>(thread, &owner, value);
        EXPECT_EQ(owner.generation_state(), HeapGenerationState::Young);
        owner.set_generation_state(HeapGenerationState::Old);
        raw_owner.set_generation_state(HeapGenerationState::Old);
        if constexpr(strategy != BarrierStrategy::OwnerOnly)
        {
            ensure_write_barrier<strategy>(thread, &owner, Value::None());
            ensure_write_barrier<strategy>(
                thread, &owner,
                Value::from_oop(
                    context.vm().make_immortal_object_raw<Float>(2.5)));
            ensure_write_barrier<strategy>(thread, &owner, &raw_owner);
            ensure_write_barrier<strategy>(thread, &owner, nullptr);
            EXPECT_EQ(owner.generation_state(), HeapGenerationState::Old);
        }
        int evaluations = 0;
        auto make_value = [&] {
            ++evaluations;
            return value;
        };
        barrier_store<strategy>(thread, &owner, &Node::payload, make_value());
        EXPECT_EQ(evaluations, 1);
        EXPECT_EQ(owner.payload.raw_value(), value);
        ensure_write_barrier<strategy>(thread, &owner, value);
        expect_record(thread, &owner);
        barrier_store<strategy>(thread, &raw_owner, &Node::next, &child);
        EXPECT_EQ(raw_owner.next.get(), &child);
        barrier_store<strategy>(thread, &raw_owner, &Node::next, nullptr);
        EXPECT_EQ(raw_owner.next.get(), nullptr);
        expect_record(thread, &raw_owner);
        EXPECT_EQ(child.generation_state(), HeapGenerationState::Young);
    }

    TEST(WriteBarrier, PredicateOnlyRequestsUnrememberedOldToYoungStores)
    {
        Node owner;
        test::VmTestContext context;
        auto *thread = context.thread();
        ThreadState::ActivationScope active(thread);
        StackHeapRoot<Float> old_child(thread,
                                       thread->make_object_raw<Float>(3.5));
        ASSERT_TRUE(context.collect_at_safepoint());
        auto child = Value::from_oop(thread->make_object_raw<Float>(1.5));
        EXPECT_FALSE(needs_write_barrier(&owner, child));
        owner.set_generation_state(HeapGenerationState::Old);
        EXPECT_FALSE(
            needs_write_barrier(&owner, Value::from_oop(old_child.get())));
        EXPECT_FALSE(needs_write_barrier(&owner, Value::from_smi(1)));
        EXPECT_FALSE(needs_write_barrier(
            &owner, Value::from_oop(
                        context.vm().make_immortal_object_raw<Float>(2.5))));
#if CLOVERVM_ENABLE_GENERATIONAL_GC
        EXPECT_TRUE(needs_write_barrier(&owner, child));
        EXPECT_EQ(owner.generation_state(), HeapGenerationState::Old);
#endif
        ensure_write_barrier(thread, &owner);
        EXPECT_FALSE(needs_write_barrier(&owner, child));
        expect_record(thread, &owner);
    }

    TEST(WriteBarrier, StrategiesRecordOnceAndStoreOnce)
    {
        check_stores<BarrierStrategy::OwnerFirst>();
        check_stores<BarrierStrategy::ChildFirst>();
        check_stores<BarrierStrategy::OwnerOnly>();
    }

    TEST(WriteBarrier, ConservativeChecksDeduplicateAcrossThreads)
    {
        Node owner, other;
        test::VmTestContext context;
        auto *thread = context.thread();
        auto *second = context.vm().make_new_thread();
        owner.set_generation_state(HeapGenerationState::Old);
        other.set_generation_state(HeapGenerationState::Old);
        ensure_write_barrier(thread, &owner);
        ensure_write_barrier(second, &owner);
        EXPECT_TRUE(owner.payload.raw_value().is_none());
        expect_record(thread, &owner);
        barrier_store<BarrierStrategy::OwnerOnly>(
            thread, &other, &Node::payload, Value::True());
        expect_record(thread, &other);
#if CLOVERVM_ENABLE_GENERATIONAL_GC
        EXPECT_TRUE(second->remembered_set().empty());
#endif
    }

    struct Embedded
    {
        explicit Embedded(HeapObject *owner)
        {
            barrier_store<BarrierStrategy::OwnerFirst>(
                nullptr, owner, this, &Embedded::value_, Value::True());
        }

        template <BarrierStrategy strategy>
        void set(ThreadState *thread, HeapObject *owner, Value value,
                 Node *child)
        {
            barrier_store<strategy>(thread, owner, this, &Embedded::value_,
                                    value);
            barrier_store<strategy>(thread, owner, this, &Embedded::next,
                                    child);
        }
        Value value() const { return value_.value(); }
        MemberHeapPtr<Node> next;

    private:
        Member<Value> value_{Value::None()};
    };

    // Model the registered two-slot layout with both cells nested. No test
    // object is published to the collector.
    struct Owner : InlineSlotObject
    {
        struct Nested
        {
            Embedded fields;
        };
        Owner()
            : InlineSlotObject(BootstrapObjectTag{},
                               BoundMethod::native_layout),
              nested{Embedded(this)}
        {
        }
        Nested nested;
    };
    static_assert(sizeof(Owner) == sizeof(BoundMethod));

    template <BarrierStrategy strategy> void check_embedded()
    {
        Owner owner;
        Node child;
        auto &fields = owner.nested.fields;
        EXPECT_EQ(fields.value(), Value::True());
        test::VmTestContext context;
        auto *thread = context.thread();
        auto value = Value::from_oop(thread->make_object_raw<Float>(1.5));
        owner.set_generation_state(HeapGenerationState::Old);
        fields.set<strategy>(thread, &owner, value, &child);
        expect_record(thread, &owner);
        EXPECT_EQ(fields.value(), value);
        EXPECT_EQ(fields.next.get(), &child);
        barrier_store<strategy>(thread, &owner, &fields, &Embedded::next,
                                nullptr);
        EXPECT_EQ(fields.next.get(), nullptr);
    }

    TEST(WriteBarrier, EmbeddedPrivateFieldsDuringAndAfterConstruction)
    {
        check_embedded<BarrierStrategy::OwnerFirst>();
        check_embedded<BarrierStrategy::ChildFirst>();
        check_embedded<BarrierStrategy::OwnerOnly>();
    }

#ifndef NDEBUG
    TEST(WriteBarrier, EmbeddedStoreRequiresTheContainingOwner)
    {
        Owner owner;
        Owner other;
        auto *fields = &owner.nested.fields;
        EXPECT_DEATH(barrier_store<BarrierStrategy::OwnerFirst>(
                         nullptr, &other, fields, &Embedded::next, nullptr),
                     "is_embedded_in");
        EXPECT_FALSE(is_embedded_in(nullptr, fields));
        EXPECT_FALSE(is_embedded_in(&owner, static_cast<Embedded *>(nullptr)));
        EXPECT_FALSE(
            barrier_detail::contains(&owner, fields, sizeof(Embedded) + 1));
        HeapObject custom(NativeLayoutId::ValueArrayBacking);
        EXPECT_FALSE(is_embedded_in(&custom, &custom));
    }
#endif
}  // namespace
