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
    void ensure_write_barrier(ThreadState *, HeapObject *, HeapObject *);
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
