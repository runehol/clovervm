namespace cl
{
    struct HeapObject
    {
    };
    template <class T> struct MemberHeapPtr
    {
        MemberHeapPtr &operator=(T *);
    };
    enum class Mobility
    {
        Stable,
        Movable
    };
    struct ThreadState;
    struct Node : HeapObject
    {
        MemberHeapPtr<Node> next;
        void set(ThreadState *, Node *);
    };
    struct Nursery : Node
    {
        static constexpr Mobility mobility = Mobility::Movable;
    };
    struct Stable : Node
    {
        static constexpr Mobility mobility = Mobility::Stable;
    };
    struct ThreadState
    {
        template <class T> T *make_internal_raw();
    };
    void run_interpreter();
    void indirect(void (*call)()) { call(); }

    void ensure_write_barrier(ThreadState *, HeapObject *);
    enum class BarrierStrategy
    {
        OwnerFirst,
        ChildFirst,
        OwnerOnly
    };
    template <BarrierStrategy strategy = BarrierStrategy::OwnerFirst>
    void ensure_write_barrier(ThreadState *, HeapObject *, HeapObject *);
    struct Value
    {
        using semantic_type = Value;
    };
    template <class T> struct Optional
    {
        using semantic_type = T;
    };
    template <class T> struct Member
    {
        Member &operator=(T);
    };
    template <BarrierStrategy strategy = BarrierStrategy::OwnerFirst, class T>
    requires requires { typename T::semantic_type; }
    void ensure_write_barrier(ThreadState *, HeapObject *, T);
    void ensure_write_barrier(ThreadState *, Stable *);
    namespace unrelated
    {
        void ensure_write_barrier(ThreadState *, HeapObject *);
    }

    void Node::set(ThreadState *thread, Node *child)
    {
        ensure_write_barrier(thread, this);
        next = child;
        this->next = child;
        run_interpreter();  // witness
        next = child;       // warn
    }

    void owners(ThreadState *thread, Node *owner, Node *other, Node *child)
    {
        ensure_write_barrier(thread, owner);
        owner->next = child;
        owner->next = other;
        other->next = child;  // warn
        auto *local = other;
        ensure_write_barrier(thread, local);
        local->next = child;
        local = child;
        local->next = other;  // warn
    }

    void joins(ThreadState *thread, Node *owner, Node *child, bool b)
    {
        if(b)
            ensure_write_barrier(thread, owner);
        owner->next = child;  // warn
        if(b)
            ensure_write_barrier(thread, owner);
        else
            ensure_write_barrier(thread, owner);
        owner->next = child;
    }

    void invalidate(ThreadState *thread, Node *owner, Node *child,
                    void (*call)())
    {
        ensure_write_barrier(thread, owner);
        call();               // witness
        owner->next = child;  // warn
        ensure_write_barrier(thread, owner);
        owner->next = child;
        indirect(call);       // witness
        owner->next = child;  // warn
    }

    void contracts(ThreadState *thread, Node *owner, Node *child,
                   Stable *stable)
    {
        unrelated::ensure_write_barrier(thread, owner);
        owner->next = child;  // warn
        ensure_write_barrier(thread, stable);
        stable->next = child;  // warn
        ensure_write_barrier(thread, owner, stable);
        owner->next = child;  // warn
    }

    struct Tagged : HeapObject
    {
        Member<Value> value;
        Member<Optional<Value>> optional;
        void set_optional(ThreadState *thread, Optional<Value> a,
                          Optional<Value> b)
        {
            ensure_write_barrier(thread, this, a);
            optional = a;
            a = b;
            optional = a;  // warn
        }
        void set(ThreadState *thread, Value a, Value b)
        {
            ensure_write_barrier(thread, this, a);
            value = a;
            value = b;  // warn
            a = b;
            value = a;  // warn
            ensure_write_barrier<BarrierStrategy::OwnerOnly>(thread, this, a);
            value = b;
        }
    };

    void pairs(ThreadState *thread, Node *owner, Node *other, Node *a, Node *b)
    {
        ensure_write_barrier(thread, owner, a);
        owner->next = a;
        owner->next = a;
        owner->next = b;  // warn
        other->next = a;  // warn
        ensure_write_barrier<BarrierStrategy::ChildFirst>(thread, owner, b);
        owner->next = b;
        owner->next = a;
        b = other;
        owner->next = b;  // warn
        owner->next = a;
        owner = other;
        owner->next = a;  // warn
    }

    void strengthen(ThreadState *thread, Node *owner, Node *other, Node *child)
    {
        auto *fresh = thread->make_internal_raw<Nursery>();
        ensure_write_barrier(thread, owner, fresh);
        owner->next = child;
        other->next = child;  // warn
        ensure_write_barrier<BarrierStrategy::OwnerOnly>(thread, other,
                                                         nullptr);
        other->next = child;
    }

    void mixed_join(ThreadState *thread, Node *owner, Node *child, Node *other,
                    bool b)
    {
        if(b)
        {
            child = thread->make_internal_raw<Nursery>();
            ensure_write_barrier(thread, owner, child);
            owner->next = other;
        }
        else
            ensure_write_barrier(thread, owner, child);
        owner->next = child;
        owner->next = other;  // warn
    }

    void pair_flow(ThreadState *thread, Node *owner, Node *child, bool b,
                   void (*call)())
    {
        if(b)
            ensure_write_barrier(thread, owner, child);
        owner->next = child;  // warn
        if(b)
            ensure_write_barrier(thread, owner, child);
        else
            ensure_write_barrier<BarrierStrategy::ChildFirst>(thread, owner,
                                                              child);
        owner->next = child;
        run_interpreter();
        owner->next = child;  // warn
        ensure_write_barrier(thread, owner, child);
        call();
        owner->next = child;  // warn
        ensure_write_barrier(thread, owner, child);
        indirect(call);
        owner->next = child;  // warn
        ensure_write_barrier(thread, owner, child);
        while(b)
        {
            owner->next = child;  // warn
            child = thread->make_internal_raw<Nursery>();
        }
    }

    void example(ThreadState *thread, Node *other, bool b, void (*call)())
    {
        auto *owner = thread->make_internal_raw<Node>();
        owner->next = other;
        if(b)
            run_interpreter();
        owner->next = other;  // warn
        auto *fresh = thread->make_internal_raw<Nursery>();
        indirect(call);
        fresh->next = other;  // warn
        auto *stable = thread->make_internal_raw<Stable>();
        call();
        stable->next = other;  // warn
        other->next = stable;
        auto *loop = thread->make_internal_raw<Node>();
        while(b)
        {
            loop->next = other;  // warn
            run_interpreter();
        }
    }
}  // namespace cl
