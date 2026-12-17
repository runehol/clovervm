#include "gc/write_barrier.h"
#include "object_model/bound_method.h"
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

    struct Embedded
    {
        explicit Embedded(HeapObject *owner)
        {
            barrier_store<BarrierStrategy::OwnerFirst>(
                nullptr, owner, this, &Embedded::value_, Value::True());
        }

        template <BarrierStrategy strategy>
        void set(HeapObject *owner, Value value, Node *child)
        {
            barrier_store<strategy>(nullptr, owner, this, &Embedded::value_,
                                    value);
            barrier_store<strategy>(nullptr, owner, this, &Embedded::next,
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
        auto value = Value::from_oop(&child);
        fields.set<strategy>(&owner, value, &child);
        EXPECT_EQ(fields.value(), value);
        EXPECT_EQ(fields.next.get(), &child);
        barrier_store<strategy>(nullptr, &owner, &fields, &Embedded::next,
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
