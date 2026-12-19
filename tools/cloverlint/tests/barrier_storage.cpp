extern "C" void *memcpy(void *, const void *, decltype(sizeof(0)));
extern "C" void *memmove(void *, const void *, decltype(sizeof(0)));
namespace std
{
    using ::memcpy;
    template <class T> T *launder(T *);
    using ::memmove;
    template <class T, class A, class B, class C> T *construct_at(T *, A, B, C);
    template <class T> T *construct_at(T *, const T &);
}  // namespace std
namespace cl
{
    struct HeapObject
    {
    };
    struct Value
    {
        using semantic_type = Value;
        static Value None();
        union
        {
            HeapObject *ptr;
            long long integer;
        } as;
    };
    enum class Mobility
    {
        Movable,
        Stable
    };
    enum class ReferenceKind
    {
        DynamicSmiSpan
    };
    struct ValueArrayBacking : HeapObject
    {
        static constexpr auto mobility = Mobility::Movable;
        static constexpr auto native_reference_kind =
            ReferenceKind::DynamicSmiSpan;
        Value elements[1];
    };
    struct RawArrayBacking : HeapObject
    {
        unsigned char bytes[1];
    };
    struct ThreadState
    {
        template <class T> T *make_internal_raw();
    };
    template <class T> struct MemberHeapPtr
    {
        MemberHeapPtr &operator=(T *);
    };
    enum class BarrierStrategy
    {
        OwnerFirst,
        ChildFirst,
        OwnerOnly
    };
    template <BarrierStrategy strategy = BarrierStrategy::OwnerFirst, class E,
              class T>
    void barrier_store(ThreadState *, HeapObject *, E *, MemberHeapPtr<T> E::*,
                       T *);
    void ensure_write_barrier(ThreadState *, HeapObject *);
    void run_interpreter();

    template <class T> struct ValueArray
    {
        MemberHeapPtr<ValueArrayBacking> backing;
        static T *storage_data(ValueArrayBacking *b)
        {
            return reinterpret_cast<T *>(b->elements);
        }
        void safe(ThreadState *thread, HeapObject *owner, T value)
        {
            auto *b = thread->make_internal_raw<ValueArrayBacking>();
            auto *data = storage_data(b);
            for(int i = 0; i < 4; ++i)
                std::construct_at(data + i, value);
            barrier_store(thread, owner, this, &ValueArray::backing, b);
        }
        void publication(ThreadState *thread, T value)
        {
            auto *b = thread->make_internal_raw<ValueArrayBacking>();
            auto *data = storage_data(b);
            std::construct_at(data, value);
            backing = b;  // warn
        }
        void elements(ThreadState *thread, HeapObject *owner, T value)
        {
            auto *b = thread->make_internal_raw<ValueArrayBacking>();
            auto *data = storage_data(b);
            run_interpreter();                   // witness
            std::construct_at(data + 1, value);  // warn
            barrier_store(thread, owner, this, &ValueArray::backing, b);
        }
        void both(ThreadState *thread, T value)
        {
            auto *b = thread->make_internal_raw<ValueArrayBacking>();
            auto *data = storage_data(b);
            run_interpreter();               // witness
            std::construct_at(data, value);  // warn
            backing = b;                     // warn
        }
    };
    template struct ValueArray<Value>;

    struct Holder : HeapObject
    {
        ValueArray<Value> items;
    };
    void embedded(ThreadState *thread, Holder *h, ValueArrayBacking *child)
    {
        h->items.backing = child;  // warn
        ensure_write_barrier(thread, h);
        h->items.backing = child;
        ValueArray<Value> local;
        local.backing = child;
    }
    void payload_assignment(ThreadState *thread, ValueArrayBacking *owner,
                            HeapObject *unknown)
    {
        Value child = Value::None();
        child.as.ptr = unknown;
        owner->elements[0] = child;  // warn
        child.as.ptr = thread->make_internal_raw<ValueArrayBacking>();
        owner->elements[0] = child;  // warn
        child.as.ptr = nullptr;
        owner->elements[0] = child;
    }

    void pointers(ThreadState *thread, ValueArrayBacking *a,
                  ValueArrayBacking *b, Value child, bool choose)
    {
        auto *p = a->elements;
        auto *q = p + 1;
        ensure_write_barrier(thread, b);
        q[2] = child;  // warn
        ensure_write_barrier(thread, a);
        *q = child;
        run_interpreter();
        *q = child;  // warn
        a = b;
        ensure_write_barrier(thread, a);
        *q = child;  // warn
        if(choose)
            p = b->elements;
        p[0] = child;  // warn
        p[0] = Value::None();
    }
    template <BarrierStrategy strategy = BarrierStrategy::OwnerFirst, class T>
    void ensure_write_barrier(ThreadState *, HeapObject *, T);
    void pairs(ThreadState *thread, ValueArrayBacking *a, ValueArrayBacking *b,
               Value child, Value other, bool choose)
    {
        auto *p = &a->elements[0];
        ensure_write_barrier(thread, a, child);
        p[0] = child;
        p[0] = other;  // warn
        auto *q = choose ? a->elements : b->elements;
        *q = child;  // warn
        Value *r;
        if(choose)
            r = a->elements;
        else
            r = b->elements;
        *r = child;  // warn
    }
    struct PtrBacking : HeapObject
    {
        static constexpr auto native_reference_kind =
            ReferenceKind::DynamicSmiSpan;
        HeapObject *elements[1];
    };
    void cast(PtrBacking *b, Holder *child)
    {
        auto **data = reinterpret_cast<Holder **>(b->elements);
        data[0] = child;  // warn
        data[0] = nullptr;
    }
    void untraced(Value *stack, Value child, RawArrayBacking *raw)
    {
        stack[1] = child;
        raw->bytes[0] = 42;
    }
    struct Entry
    {
        Value key;
        Value value;
        int hash;
    };
    template <class T> struct Member
    {
        Member &operator=(T);
    };
    struct WrappedEntry
    {
        Member<Value> value;
    };

    void wrapped_entries(ThreadState *thread, ValueArrayBacking *owner,
                         Value child)
    {
        auto *entries = ValueArray<WrappedEntry>::storage_data(owner);
        entries[0].value = child;                    // warn
        entries[0].*(&WrappedEntry::value) = child;  // warn

        ensure_write_barrier(thread, owner);
        entries[0].value = child;
        entries[0].*(&WrappedEntry::value) = child;
    }

    namespace unrelated
    {
        void memcpy(void *, const void *, decltype(sizeof(0)));
    }

    bool needs_write_barrier(HeapObject *, Value);
    bool needs_write_barrier(HeapObject *, HeapObject *);

    void fast_store(ValueArrayBacking *a, ValueArrayBacking *b,
                    Value Entry::*member, Value value, Value other)
    {
        if(needs_write_barrier(a, value))
            return;
        auto *p = std::launder(ValueArray<Entry>::storage_data(a));
        p->*member = value;
        p->*member = other;      // warn
        b->elements[0] = value;  // warn
        value = other;
        p->*member = value;  // warn
    }

    void predicate_edges(ValueArrayBacking *a, Value value)
    {
        needs_write_barrier(a, value);
        a->elements[0] = value;  // warn
        if(needs_write_barrier(a, value))
            a->elements[1] = value;  // warn
        else
            a->elements[2] = value;
        a->elements[3] = value;  // warn
        if(needs_write_barrier(a, value))
            return;
        run_interpreter();
        a->elements[4] = value;  // warn
    }

    void wrong_predicate(PtrBacking *a, HeapObject *child)
    {
        if(needs_write_barrier(a, child))
            return;
        a->elements[0] = child;  // warn
    }

    void unprotected(ValueArrayBacking *a, Value Entry::*member, Value key,
                     Value value, const Entry *source, unsigned count)
    {
        auto *p = reinterpret_cast<Entry *>(a->elements);
        std::launder(p)->*member = value;  // warn
        p->*member = value;                // warn
        p[1].*member = key;                // warn
        p->value = value;                  // warn
        p->*member = Value::None();
        p->hash = 42;
        std::construct_at(p, key, value, 0);                       // warn
        std::construct_at(p, *source);                             // warn
        std::memcpy(p, source, sizeof(Entry));                     // warn
        std::memmove(p + 1, p, count);                             // warn
        __builtin___memcpy_chk(p, source, count, sizeof(Entry));   // warn
        __builtin___memmove_chk(p, source, count, sizeof(Entry));  // warn
        constexpr unsigned empty = 0;
        std::memcpy(p, source, empty);
        std::memmove(p, source, 0);
        unrelated::memcpy(p, source, count);
        std::memcpy(&value, a->elements, sizeof(value));
    }

    void conditional(ThreadState *thread, ValueArrayBacking *a, Value key,
                     Value child, const Entry *source)
    {
        auto *p = reinterpret_cast<Entry *>(a->elements);
        ensure_write_barrier(thread, a, child);
        std::launder(p)->*(&Entry::value) = child;
        p->*(&Entry::value) = child;
        (*p).*(&Entry::key) = key;              // warn
        std::construct_at(p, key, child, 0);    // warn
        std::memcpy(p, source, sizeof(Entry));  // warn
        std::memmove(p, p + 1, sizeof(Entry));  // warn
    }

    void protected_stores(ThreadState *thread, ValueArrayBacking *a, Value key,
                          Value child, const Entry *source)
    {
        auto *p = reinterpret_cast<Entry *>(a->elements);
        ensure_write_barrier(thread, a);
        p->*(&Entry::value) = child;
        (*p).*(&Entry::key) = key;
        std::construct_at(p, key, child, 0);
        std::memcpy(p, source, sizeof(Entry));
        std::memmove(p, p + 1, sizeof(Entry));
        run_interpreter();                      // witness
        p->*(&Entry::value) = child;            // warn
        std::construct_at(p, key, child, 0);    // warn
        std::memcpy(p, source, sizeof(Entry));  // warn
        std::memmove(p, p + 1, sizeof(Entry));  // warn
    }

    void fresh(ThreadState *thread, Value key, Value child, const Entry *source)
    {
        auto *a = thread->make_internal_raw<ValueArrayBacking>();
        auto *p = reinterpret_cast<Entry *>(a->elements);
        p->*(&Entry::value) = child;
        std::construct_at(p, key, child, 0);
        std::memcpy(p, source, sizeof(Entry));
        std::memmove(p, p + 1, sizeof(Entry));
    }

    void bytes(ThreadState *thread, RawArrayBacking *raw, Value value,
               const void *src)
    {
        std::memcpy(raw->bytes, src, 1);
        ensure_write_barrier(thread, raw, value);
        std::memmove(raw->bytes, src, 1);
        ensure_write_barrier(thread, raw);
        std::memcpy(raw->bytes, src, 1);
    }

    struct OverflowSlots : HeapObject
    {
        Value *slot_value_base();
    };
    struct Object : HeapObject
    {
        Value *inline_slot_base();
        Value *inline_slot_base(int);
        void properties(ThreadState *thread, OverflowSlots *overflow,
                        Value child)
        {
            auto *slots = inline_slot_base();
            slots[0] = Value::None();
            slots[0] = child;  // warn
            ensure_write_barrier(thread, this, child);
            slots[0] = child;
            overflow->slot_value_base()[0] = child;  // warn
            ensure_write_barrier(thread, overflow);
            overflow->slot_value_base()[0] = child;
            run_interpreter();                       // witness
            slots[0] = child;                        // warn
            overflow->slot_value_base()[0] = child;  // warn
            inline_slot_base(42)[0] = child;
        }
        void joined(ThreadState *thread, OverflowSlots *overflow, Value child,
                    bool use_inline)
        {
            Value *slots = nullptr;
            if(use_inline)
                slots = inline_slot_base();
            else
                slots = overflow->slot_value_base();
            slots[0] = child;  // warn
            // Branch-specific proofs are still lost when owners disagree.
            if(use_inline)
            {
                ensure_write_barrier(thread, this);
                slots = inline_slot_base();
            }
            else
            {
                ensure_write_barrier(thread, overflow);
                slots = overflow->slot_value_base();
            }
            slots[0] = child;  // warn
        }
    };
    struct InlineSlotObject : Object
    {
        Value *inline_slot_base();
    };
    struct Native
    {
        Value *inline_slot_base();
        Value *slot_value_base();
    };
    void direct(ThreadState *thread, InlineSlotObject *owner, Value child,
                Native *native)
    {
        owner->inline_slot_base()[0] = child;  // warn
        ensure_write_barrier(thread, owner);
        owner->inline_slot_base()[0] = child;
        native->inline_slot_base()[0] = child;
        native->slot_value_base()[0] = child;
    }
}  // namespace cl
