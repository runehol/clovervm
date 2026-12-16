#include "gc/write_barrier.h"
#include "object_model/object.h"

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
            barrier_store(nullptr, this, &Node::private_, value);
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
        barrier_store(nullptr, owner, field, child);
    };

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
        barrier_store(nullptr, &owner, &Node::number,
                      Optional<TValue<SMI>>::some(value));
        EXPECT_EQ(owner.number.raw_value(), value.raw_value());
        barrier_store(nullptr, &owner, &Node::number,
                      Optional<TValue<SMI>>::none());
        EXPECT_TRUE(owner.number.value().is_none());
    }

    template <BarrierStrategy strategy> void check_stores()
    {
        Node owner;
        Derived child;
        owner.set_generation_state(HeapGenerationState::Old);
        child.set_generation_state(HeapGenerationState::Young);
        Value value = Value::from_oop(&child);
        ensure_write_barrier(nullptr, &owner);
        ensure_write_barrier<strategy>(nullptr, &owner, value);
        ensure_write_barrier<strategy>(nullptr, &owner, &child);
        EXPECT_TRUE(owner.payload.raw_value().is_none());
        EXPECT_EQ(owner.next.get(), nullptr);

        int evaluations = 0;
        auto make_value = [&] {
            ++evaluations;
            return value;
        };
        barrier_store<strategy>(nullptr, &owner, &Node::payload, make_value());
        EXPECT_EQ(evaluations, 1);
        EXPECT_EQ(owner.payload.raw_value(), value);
        barrier_store<strategy>(nullptr, &owner, &Node::next, &child);
        EXPECT_EQ(owner.next.get(), &child);
        barrier_store<strategy>(nullptr, &owner, &Node::next, nullptr);
        EXPECT_EQ(owner.next.get(), nullptr);
        EXPECT_EQ(owner.generation_state(), HeapGenerationState::Old);
        EXPECT_EQ(child.generation_state(), HeapGenerationState::Young);
    }

    TEST(WriteBarrier, StrategiesOnlyPerformTheStore)
    {
        check_stores<BarrierStrategy::OwnerFirst>();
        check_stores<BarrierStrategy::ChildFirst>();
        check_stores<BarrierStrategy::OwnerOnly>();
    }
}  // namespace
