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

namespace cl
{
    struct HeapObject
    {
        int count;
        int size() const;
    };
    struct Object : HeapObject
    {
    };
    template <typename T, typename Policy> struct HeapRoot
    {
        HeapRoot(T *);
        T *get() const;
    };
    template <typename T> using StackHeapRoot = HeapRoot<T, StackOwned>;

    void pass(Object *, int);
    void pass(int, Object *);
    struct Dict : Object
    {
        static int shared;
        static void helper();
        void accept(int);

        void probe(bool compare)
        {
            StackHeapRoot<Dict> self(this);
            size();
            int local = count;
            if(compare)
                call_python();
            helper();
            shared = local;
            self.get()->size();
            size();   // expect: 'this' implicitly calling method 'size'
            count++;  // expect: 'this' implicitly accessing member 'count'
            this->count = local;  // expect: 'this'
            pass(this, local);    // expect: 'this'
        }

        void retry(bool more) const
        {
            while(more)
            {
                size();  // expect: 'this' implicitly calling method 'size'
                call_python();
            }
        }

        int early_exit(bool stop)
        {
            if(stop)
                return call_python();
            return count;
        }

        void copies()
        {
            auto *self = this;
            call_python();
            self->size();                // expect: heap pointer 'self'
            const Object *other = this;  // expect: 'this'
            other->size();               // expect: heap pointer 'other'
        }

        void implicit_receiver()
        {
            accept(call_python());  // expect: receiver
        }
        void explicit_receiver()
        {
            this->accept(call_python());  // expect: receiver
        }
        void dereferenced_receiver()
        {
            (*this).accept(call_python());  // expect: receiver
        }
        void first()
        {
            pass(this, call_python());  // expect: argument
        }
        void second()
        {
            pass(call_python(), this);  // expect: 'this'
        }
    };

    struct ThreadState
    {
        int count;
        void helper();
        void run()
        {
            call_python();
            count++;
            helper();
        }
    };
}  // namespace cl

using DictView = HeapRoot<Dict, View>;

void pointers(Dict *dict, const HeapObject *base, DictView root,
              ThreadState *thread, int *native)
{
    auto *saved = root.get();
    call_python();
    thread->helper();
    ++*native;
    base->size();                // expect: heap pointer 'base'
    dict->size();                // expect: heap pointer 'dict'
    dict = saved;                // expect: heap pointer 'saved'
    dict->size();                // expect: heap pointer 'dict'
    const Object *copy = saved;  // expect: heap pointer 'saved'
    copy->size();                // expect: heap pointer 'copy'
    dict = root.get();
    dict->size();
    root.get()->size();
}

void reload(Dict *dict, DictView root, bool condition)
{
    call_python();
    if(condition)
        dict = root.get();
    dict->size();  // expect: heap pointer 'dict'
    if(condition)
        dict = root.get();
    else
        dict = nullptr;
    if(dict)
        dict->size();
}

void retry_pointer(DictView root, bool more)
{
    auto *saved = root.get();
    while(more)
    {
        saved->size();  // expect: heap pointer 'saved'
        auto *current = root.get();
        current->size();
        call_python();
    }
}

Dict *produce_dict();
void pointer_arguments(Dict *dict)
{
    pass(dict, call_python());            // expect: argument
    pass(call_python(), produce_dict());  // expect: argument
    pass(nullptr, call_python());
}

void pointer_receiver(Dict *dict)
{
    dict->accept(call_python());  // expect: receiver
}

void dereferenced_pointer(Dict *dict)
{
    (*dict).accept(call_python());  // expect: receiver
}

void reset_pointer(Dict *dict, DictView root)
{
    Dict *empty = nullptr;
    dict = nullptr;
    call_python();
    pass(empty, 1);
    pass(dict, 1);
    dict = root.get();
    call_python();
    dict->size();  // expect: heap pointer 'dict'
}
