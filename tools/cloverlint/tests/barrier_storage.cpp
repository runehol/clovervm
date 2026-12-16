namespace std
{
    template <class T> T *construct_at(T *, const T &);
}
namespace cl
{
    struct HeapObject
    {
    };
    struct Value
    {
        using semantic_type = Value;
        static Value None();
    };
    enum class Mobility
    {
        Movable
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
        T *storage_data();
        void set(T value)
        {
            std::construct_at(storage_data() + 1, value);  // warn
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
}  // namespace cl
