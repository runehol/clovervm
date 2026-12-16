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
    struct Node : HeapObject
    {
        MemberHeapPtr<Node> next;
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
