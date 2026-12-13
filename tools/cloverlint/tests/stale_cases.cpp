// dispatch(int) reaches cl::run_interpreter in another translation unit.
void dispatch(int);

namespace cl
{
    struct SMI;
    struct Float
    {
        void consume(int);
    };

    struct Value
    {
        void consume(int);
        bool operator==(Value) const;
    };
    template <typename T> struct TValue
    {
    };
    struct StackOwned;
    struct View;
    template <typename T, typename Policy> struct Root
    {
        T value() const;
        Value raw_value() const;
        Float *extract() const;
        Root<T, View> borrow();
    };
    template <typename T> using StackRoot = Root<T, StackOwned>;
    template <typename T> using Borrowed = Root<T, View>;
}  // namespace cl

using namespace cl;

int call_python()
{
    dispatch(1);
    return 1;
}

void use(Value);
void use(TValue<Float>);
void use(TValue<SMI>);
void consume(Value, int);
void consume(int, Value);
void consume(Borrowed<Value>, int);
void consume(TValue<SMI>, int);
void consume(int, int);
Value produce();
Value fresh_result()
{
    call_python();
    return produce();
}

void siblings(StackRoot<Value> &root)
{
    consume(root.value(), call_python());          // expect: argument
    consume(call_python(), root.value());          // expect: argument
    consume(produce(), call_python());             // expect: argument
    consume(root.raw_value(), 1 + call_python());  // expect: argument
    consume(root.borrow(), call_python());
    consume(fresh_result(), 1);
    consume(1, call_python());
    const int result = call_python();
    consume(root.value(), result);
}

void receivers(StackRoot<TValue<Float>> &root)
{
    root.extract()->consume(call_python());  // expect: receiver
    produce().consume(call_python());        // expect: receiver
    int result = call_python();
    root.extract()->consume(result);
    produce().consume(result);
}

void snapshots(Value arg, TValue<Float> typed, TValue<SMI> immediate,
               StackRoot<Value> &root)
{
    auto before = root.value();
    use(arg);
    call_python();
    use(arg);    // expect: managed value 'arg'
    use(typed);  // expect: managed value 'typed'
    use(immediate);
    consume(immediate, call_python());
    use(before);            // expect: managed value 'before'
    Value copied = before;  // expect: managed value 'before'
    use(copied);            // expect: managed value 'copied'
    before = root.value();
    use(before);
    use(root.raw_value());
}

void branches(Value key, bool condition, Borrowed<Value> root)
{
    if(condition)
        call_python();
    use(key);  // expect: managed value 'key'
    if(condition)
        key = root.value();
    else
        key = produce();
    use(key);
}

void early_exit(Value key, bool condition)
{
    if(condition)
    {
        call_python();
        return;
    }
    use(key);
}

#define TRY_CALL(expr)                                                         \
    ({                                                                         \
        int result = (expr);                                                   \
        if(!result)                                                            \
            return;                                                            \
        result;                                                                \
    })
void retry(Borrowed<Value> key, bool restart)
{
    Value saved = key.value();
    for(;;)
    {
        use(saved);  // expect: managed value 'saved'
        TRY_CALL(call_python());
        if(restart)
            continue;
        break;
    }
}

void probe(Borrowed<Value> key, bool more)
{
    while(more)
    {
        Value candidate = produce();
        if(candidate == key.value())
            return;
        TRY_CALL(call_python());
        use(key.value());
    }
}

void caller(StackRoot<Value> &key)
{
    probe(key.borrow(), true);
    use(key.value());
}
