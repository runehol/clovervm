#ifndef FIXTURE
#error Expected the compilation database flags
#endif

void dispatch(int);
void dispatch(double);

static void local() {}
void safe_local() { local(); }
void safe_overload() { dispatch(0.5); }

template <typename Callback> void invoke(Callback callback) { callback(); }

struct Caller
{
    void unsafe_template()
    {
        invoke([] { dispatch(1); });
    }
    void safe_template()
    {
        invoke([] { return 42; });
    }
    void unused_lambda()
    {
        auto callback = [] { dispatch(1); };
    }
};

void through_member(Caller &caller) { caller.unsafe_template(); }

enum class Mode
{
    Local,
    Managed
};

template <Mode mode> void conditional()
{
    if constexpr(mode == Mode::Managed)
        dispatch(1);
    else
        dispatch(0.5);
}

void safe_branch() { conditional<Mode::Local>(); }
void managed_branch() { conditional<Mode::Managed>(); }

struct Hooks
{
    void (*field)(int);
    virtual void visit() {}
};

void via_hooks(Hooks &hooks, void (**table)(int))
{
    hooks.field(1);
    hooks.visit();
    hooks.Hooks::visit();
    table[0](1);
}

template <int N> void via_pointer(void (*callback)(int))
{
    auto alias = callback;
    alias(N);
    callback(N);
}

void instantiate()
{
    via_pointer<1>(dispatch);
    via_pointer<2>(dispatch);
}

void via_member_pointer(Hooks &hooks, void (Hooks::*method)())
{
    (hooks.*method)();
}

template <class T> struct Constraint
{
    void check()
    requires requires(T t) { t.visit(); }
    {
    }
};
void instantiate_constraint() { Constraint<Hooks>().check(); }

int reenter()
{
    dispatch(1);
    return 1;
}

void safe_sizeof() { (void)sizeof(reenter()); }
void safe_decltype() { using T = decltype(reenter()); }
void safe_noexcept() { (void) noexcept(reenter()); }
void safe_unreachable()
{
    return;
    dispatch(1);
}

struct Initializer
{
    int member;
    Initializer() : member(reenter()) {}
};

struct DefaultInitializer
{
    int member = reenter();
};

void construct_member() { Initializer init; }
void construct_default_member() { DefaultInitializer init; }
void safe_construction() { (void)sizeof(Initializer{}); }

struct CrossUnit
{
    CrossUnit(int);
    CrossUnit(double);
};

void construct_cross_unit() { CrossUnit obj(1); }
void safe_constructor_overload() { CrossUnit obj(1.0); }

namespace cl
{
    struct ThreadState
    {
        bool safepoint_requested() const;
        void poll_safepoint();
    };
}  // namespace cl

bool safe_query(cl::ThreadState *thread)
{
    return thread->safepoint_requested();
}
void poll(cl::ThreadState *thread) { thread->poll_safepoint(); }
void native_loop(cl::ThreadState *thread) { poll(thread); }

namespace cl
{
    struct YoungBumpAllocator;
    struct StableHeap
    {
        void allocate();
    };
}  // namespace cl

void produce(cl::YoungBumpAllocator &heap);
bool more();

void allocating_loops(cl::ThreadState *thread, cl::YoungBumpAllocator &heap,
                      cl::StableHeap &stable)
{
    produce(heap);
    while(more())
    {
        if(more())
            thread->poll_safepoint();
        produce(heap);  // allocation
    }
    while(more())
    {
        thread->poll_safepoint();
        produce(heap);
        while(more())
            stable.allocate();  // allocation
    }
    do
    {
        produce(heap);  // allocation
        if(more())
            continue;
        thread->poll_safepoint();
    }
    while(more());
    for(int i = 0; i < 3; ++i)
    {
        safe_query(thread);
        poll(thread);
        produce(heap);  // allocation
    }
    while(more())
    {
        if(more())
        {
            produce(heap);
            return;
        }
        if(more())
            continue;
        stable.allocate();
        thread->poll_safepoint();
    }
}

void only_safepoints(cl::ThreadState *thread)
{
    while(more())
    {
        dispatch(1);
        thread->poll_safepoint();
    }
}

void range_loop(cl::StableHeap (&heaps)[4])
{
    for(auto &heap: heaps)
        heap.allocate();  // allocation
}

void retry(cl::StableHeap &heap)
{
again:
    heap.allocate();  // allocation
    if(more())
        goto again;
}

void exit_only(cl::StableHeap &heap)
{
    while(more())
    {
        if(more())
        {
            heap.allocate();
            break;
        }
        (void) noexcept(heap.allocate());
    }
}
