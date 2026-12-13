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
