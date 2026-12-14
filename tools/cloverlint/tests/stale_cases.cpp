// dispatch(int) reaches cl::run_interpreter in another translation unit.
void dispatch(int);

namespace cl
{
    struct SMI;
    struct Object;
    struct Float
    {
        void consume(int);
    };

    struct Value
    {
        union
        {
            Object *ptr;
            long integer;
        } as;
        static Value from_smi(int);
        static Value True();
        static Value False();
        static Value None();
        static Value NotImplemented();
        static Value Ellipsis();
        static Value not_present();
        static Value exception_marker();
        static Value from_oop(Float *);
        static Value from_oop(Object *);
        void consume(int);
        bool operator==(Value) const;
    };
    template <typename T> struct TValue
    {
        T *extract() const;
        Value raw_value() const;
        static TValue from_oop(T *);
    };
    struct StackOwned;
    struct View;
    template <typename T, typename Policy> struct Root
    {
        Root(T);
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

namespace cl
{
    template <typename T> struct RawArray
    {
        T &operator[](int);
        T *data();
        T *begin();
    };
    template <typename T> struct ValueArray
    {
        const T operator[](int) const;
        const T *data() const;
    };
    struct Entry
    {
        int index;
        Value value;
        void accept(int);
    };
    struct Table : Object
    {
        Entry field;
        RawArray<int> slots;
        ValueArray<Entry> entries;
        int embedded[3];

        void fields()
        {
            auto &member = field.value;
            auto *ptr = &field.index;
            auto &element = embedded[1];
            call_python();
            member = produce();  // expect: interior reference 'member'
            use(member);         // expect: interior reference 'member'
            *ptr = 3;            // expect: interior pointer 'ptr'
            element++;           // expect: interior reference 'element'
        }
    };
}  // namespace cl

void interior(Table *table)
{
    auto *slot = &table->slots[0];
    auto *copy = slot;
    int &ref = *copy;
    int &alias = ref;
    auto &field = table->field;
    int scalar = table->slots[1];
    const auto &temporary = table->entries[0];
    auto entry = table->entries[0];
    const auto &backing = table->entries.data()[0];
    call_python();
    *slot = scalar;             // expect: interior pointer 'slot'
    ++*copy;                    // expect: interior pointer 'copy'
    alias = 1;                  // expect: interior reference 'alias'
    field.accept(1);            // expect: interior reference 'field'
    consume(backing.index, 1);  // expect: interior reference 'backing'
    consume(temporary.index, entry.index);
}

void rebind(RawArray<int> &slots, bool condition)
{
    int local = 0;
    auto *p = slots.data() + 1;
    auto *q = slots.begin();
    call_python();
    if(condition)
        p = &local;
    *p = 1;  // expect: interior pointer 'p'
    q = slots.data();
    *q = 1;
    p = &local;
    call_python();
    *p = 1;
}

void take(int *, int);
void take(int, const int &);
void interior_arguments(Table *table)
{
    take(&table->slots[0], call_python());  // expect: argument
}
void ref_argument(RawArray<int> &array)
{
    take(call_python(), array[0]);  // expect: argument
}
void interior_receiver(Table *table)
{
    table->field.accept(call_python());  // expect: receiver
}
void native_and_copy(ThreadState *thread, RawArray<int> &array)
{
    auto &native = thread->count;
    consume(array[0], call_python());
    native++;
}

void interior_loop(Table &owner, bool more)
{
    auto &index = owner.field.index;
    while(more)
    {
        ++index;  // expect: interior reference 'index'
        call_python();
    }
}

void interior_reload(HeapRoot<Table, View> root)
{
    auto *index = &root.get()->field.index;
    call_python();
    auto *alias = index;  // expect: interior pointer 'index'
    index = &root.get()->field.index;
    ++*index;
    ++*alias;  // expect: interior pointer 'alias'
}

struct ProbeEntry
{
    Value key;
    Value value;
    TValue<SMI> hash;
    Dict *owner;
    int count;
};

ProbeEntry read_entry();

void field_reloads(ProbeEntry entry, Borrowed<Value> root, DictView live)
{
    call_python();
    use(entry.key);    // expect: managed field 'entry.key'
    use(entry.value);  // expect: managed field 'entry.value'
    use(entry.hash);
    entry.count++;
    entry.owner->size();  // expect: managed field 'entry.owner'
    entry.owner = live.get();
    entry.owner->size();
    entry.key = root.value();
    use(entry.key);
    use(entry.value);  // expect: managed field 'entry.value'
    ProbeEntry copy = entry;
    use(copy.key);
    use(copy.value);  // expect: managed field 'copy.value'
    copy.value = root.value();
    use(copy.value);
    use(entry.value);  // expect: managed field 'entry.value'
    copy = entry;
    use(copy.value);  // expect: managed field 'copy.value'
    // Unknown record assignments preserve the previous state of each field.
    copy = read_entry();
    use(copy.key);
    use(copy.value);  // expect: managed field 'copy.value'
}

void field_sources(Borrowed<Value> root)
{
    auto a = read_entry();
    call_python();
    Value stale = a.value;  // expect: managed field 'a.value'
    use(stale);             // expect: managed value 'stale'
    auto b = read_entry();
    b.key = a.value;  // expect: managed field 'a.value'
    use(b.key);       // expect: managed field 'b.key'
    b.value = stale;  // expect: managed value 'stale'
    use(b.value);     // expect: managed field 'b.value'
    ProbeEntry init{
        root.value(), a.key, {}, nullptr, 0};  // expect: managed field
    use(init.key);
    use(init.value);  // expect: managed field 'init.value'
    call_python();
    pass(init.owner, 1);
}

void field_paths(ValueArray<ProbeEntry> &entries, Borrowed<Value> root,
                 bool more)
{
    auto saved = entries[0];
    while(more)
    {
        use(saved.value);  // expect: managed field 'saved.value'
        auto fresh = entries[1];
        use(fresh.key);
        call_python();
    }
    if(more)
        saved.key = root.value();
    use(saved.key);  // expect: managed field 'saved.key'
    if(more)
        saved.value = root.value();
    else
        saved.value = produce();
    use(saved.value);
}

[[noreturn]] void fatal_error(Value detail)
{
    call_python();
    use(detail);  // expect: managed value 'detail'
    __builtin_trap();
}

void check_result(bool failed, Value detail)
{
    if(failed)
        fatal_error(detail);
}

void fatal_path_only(bool failed, Value value)
{
    check_result(failed, value);
    use(value);
}

void mixed_paths(bool failed, Value value)
{
    check_result(failed, value);
    call_python();
    use(value);  // expect: managed value 'value'
}

// Unlisted calls invalidate snapshots even when their bodies reload the
// outputs.
void maybe_reload(bool slow, Value &value);
void reload_value(Value &value)
{
    StackRoot<Value> root(value);
    call_python();
    value = root.value();
}

void wrapper(Value &value, bool slow) { maybe_reload(slow, value); }

void forwarded(Value value, bool slow)
{
    auto copy = value;
    wrapper(value, slow);
    use(value);  // expect: managed value 'value'
    use(copy);   // expect: managed value 'copy'
}

void reload_pair(Dict *&code, Value &acc)
{
    StackHeapRoot<Dict> live(code);
    StackRoot<Value> root(acc);
    call_python();
    code = live.get();
    acc = root.value();
}

void pair_caller(Dict *code, Value acc)
{
    reload_pair(code, acc);
    code->size();  // expect: heap pointer 'code'
    use(acc);      // expect: managed value 'acc'
}

void partial(Dict *&code, Value &acc, bool failed)
{
    StackHeapRoot<Dict> live(code);
    StackRoot<Value> root(acc);
    call_python();
    code = live.get();
    if(failed)
        return;
    acc = root.value();
}

void partial_caller(Dict *code, Value acc, bool failed)
{
    partial(code, acc, failed);
    code->size();  // expect: heap pointer 'code'
    use(acc);      // expect: managed value 'acc'
}

void late_call(Value &value)
{
    reload_value(value);
    call_python();
}

void late_caller(Value value)
{
    late_call(value);
    use(value);  // expect: managed value 'value'
}

void stale_input(Value value)
{
    call_python();
    wrapper(value, false);  // expect: managed value 'value'
    use(value);             // expect: managed value 'value'
}

void stale_copy(Value &value)
{
    auto saved = value;
    call_python();
    value = saved;  // expect: managed value 'saved'
}

void copy_caller(Value value)
{
    stale_copy(value);
    use(value);  // expect: managed value 'value'
}

void interior_argument(Table *table)
{
    auto &field = table->field.value;
    reload_value(field);
    use(field);  // expect: interior reference 'field'
}

void read_before_reload(Value &value)
{
    StackRoot<Value> root(value);
    call_python();
    use(value);  // expect: managed value 'value'
    value = root.value();
}

void loop_reload(Value &value, bool more)
{
    while(more)
        read_before_reload(value);  // expect: managed value 'value'
}

void loop_caller(Value value, bool more)
{
    loop_reload(value, more);
    use(value);  // expect: managed value 'value'
}

struct Reenter
{
    Reenter() { call_python(); }
};

void construct(Value value)
{
    Reenter r;
    use(value);  // expect: managed value 'value'
}

struct Initializing
{
    int member;
    Initializing(Value value) : member(call_python())
    {
        use(value);  // expect: managed value 'value'
    }
};

void construct_initializer(Value value)
{
    Initializing object(value);
    use(value);  // expect: managed value 'value'
}

struct Pair
{
    Pair(Value, Reenter);
    Pair(Reenter, Value);
};

void nested_construction()
{
    Pair a(produce(), Reenter{});  // expect: argument
    Pair b(Reenter{}, produce());  // expect: argument
    Pair c{produce(), Reenter{}};  // expect: argument
    Pair d{Reenter{}, produce()};
}

struct Repair
{
    Repair(Value &value) { reload_value(value); }
};

void construct_repair(Value &value) { Repair repair(value); }

void repaired_caller(Value value)
{
    construct_repair(value);
    use(value);  // expect: managed value 'value'
}

void unevaluated()
{
    (void)sizeof(call_python());
    (void) noexcept(call_python());
    using T = decltype(call_python());
    (void)sizeof(Reenter{});
}

void safe_caller(Value value)
{
    unevaluated();
    use(value);
}

void evaluated_and_unevaluated(Value value)
{
    (void) noexcept(Reenter{});
    use(value);
    call_python();
    (void) noexcept(use(value));
}

struct Unrepaired
{
    Unrepaired(Value &) { call_python(); }
};

void construct_unrepaired(Value &value) { Unrepaired object(value); }

void unrepaired_caller(Value value)
{
    construct_unrepaired(value);
    use(value);  // expect: managed value 'value'
}

// The index must identify the defining declaration and the instantiated body.
void indexed_overload(Value value);
void indexed_overload(int) {}

void indexed_overload(Value value)
{
    call_python();
    use(value);  // expect: managed value 'value'
}

template <class T> void indexed_template(T value)
{
    call_python();
    use(value);  // expect: managed value 'value'
}

void indexed_nested_definitions(Value value)
{
    indexed_template(value);
    [](Value nested) {
        call_python();
        use(nested);  // expect: managed value 'nested'
    }(produce());
}

struct AggregateInit
{
    Value before;
    int count;
    Value after;
};

struct AggregateDefaultInit
{
    Value key;
    int count = call_python();
};

void aggregate_initializer_order(Borrowed<Value> root)
{
    AggregateInit entry{root.value(), call_python(), root.value()};
    use(entry.before);  // expect: managed field 'entry.before'
    use(entry.after);
    entry.before = root.value();
    use(entry.before);

    AggregateInit designated{
        .before = root.value(), .count = call_python(), .after = root.value()};
    use(designated.before);  // expect: managed field 'designated.before'
    use(designated.after);

    AggregateDefaultInit implicit{root.value()};
    use(implicit.key);  // expect: managed field 'implicit.key'
}

void aggregate_initializer_controls(Borrowed<Value> root)
{
    AggregateInit no_call{root.value(), 0, root.value()};
    use(no_call.before);
    AggregateInit unevaluated{root.value(), sizeof(call_python()),
                              root.value()};
    use(unevaluated.before);
    AggregateInit call_in_field{fresh_result(), 0, root.value()};
    use(call_in_field.before);
}

void lambda_by_reference(Value globals)
{
    auto resolve = [&] {
        consume(globals, 0);
        call_python();
        use(globals);  // expect: managed value 'globals'
    };
    resolve();
}

void lambda_by_value(Value globals)
{
    auto resolve = [globals] {
        consume(globals, 0);
        call_python();
        use(globals);  // expect: managed value 'globals'
    };
    resolve();
}

void lambda_capture_reloads(Value globals, Borrowed<Value> root)
{
    auto by_reference = [&] {
        call_python();
        globals = root.value();
        use(globals);
    };
    auto by_value = [globals, root]() mutable {
        call_python();
        globals = root.value();
        use(globals);
    };
    by_reference();
    by_value();
}

int globals_item(Value, const char *) { return call_python(); }

int lambda_spec_fallback(Value globals)
{
    auto resolve_relative_name = [&] {
        int package = globals_item(globals, "__package__");
        if(!package)
            return globals_item(globals,  // expect: managed value 'globals'
                                "__spec__");
        return package;
    };
    return resolve_relative_name();
}

// Returning from a callback can repair a copy which is then written back
// through reference members. Neither the names nor the field order matter.
struct OutputReferences
{
    Value &tagged;
    Dict *&pointer;
};
struct CallbackStorage
{
    Dict *pointer;
    Value tagged;
};

void restore_outputs(OutputReferences refs)
{
    StackRoot<Value> value_root(refs.tagged);
    StackHeapRoot<Dict> pointer_root(refs.pointer);
    call_python();
    refs.tagged = value_root.value();
    refs.pointer = pointer_root.get();
}

void call_through_pointer(CallbackStorage *storage)
{
    OutputReferences refs{storage->tagged, storage->pointer};
    restore_outputs(refs);
}

void copy_then_write_back(OutputReferences out, bool skip_tagged)
{
    CallbackStorage storage{out.pointer, out.tagged};
    call_through_pointer(&storage);
    out.pointer = storage.pointer;  // expect: managed field 'storage.pointer'
    if(!skip_tagged)
        out.tagged = storage.tagged;  // expect: managed field 'storage.tagged'
}

void both_outputs(Value value, Dict *ptr)
{
    CallbackStorage storage{ptr, value};
    call_through_pointer(&storage);
    use(storage.tagged);      // expect: managed field 'storage.tagged'
    storage.pointer->size();  // expect: managed field 'storage.pointer'
}

void partial_output(Value value, Dict *ptr, bool skip)
{
    copy_then_write_back({value, ptr}, skip);
    ptr->size();  // expect: heap pointer 'ptr'
    use(value);   // expect: managed value 'value'
}

struct ValueOutput
{
    Value &record;
};

void ambiguous_output(ValueOutput first, ValueOutput second)
{
    StackRoot<Value> root(first.record);
    call_python();
    first.record = root.value();
}

void ambiguous_caller(Value value)
{
    ambiguous_output({value}, {value});
    use(value);  // expect: managed value 'value'
}

void write_through_unmodeled_alias(CallbackStorage *storage)
{
    Value before = storage->tagged;
    auto *alias = storage;
    call_through_pointer(storage);
    alias->tagged = before;  // expect: managed value 'before'
}

void unmodeled_alias_caller(Value value, Dict *ptr)
{
    CallbackStorage storage{ptr, value};
    write_through_unmodeled_alias(&storage);
    use(storage.tagged);  // expect: managed field 'storage.tagged'
}

void overwrite_callback_storage(CallbackStorage &storage)
{
    CallbackStorage previous = storage;
    call_through_pointer(&storage);
    storage = previous;
}

void whole_record_writeback_caller(Value value, Dict *ptr)
{
    CallbackStorage storage{ptr, value};
    overwrite_callback_storage(storage);
    use(storage.tagged);  // expect: managed field 'storage.tagged'
}

Value fresh();

void write_output(Value &acc, bool hit)
{
    if(hit)
    {
        acc = fresh();
        return;
    }
    StackRoot<Value> root(acc);
    call_python();
    acc = root.value();
}

void use_output(Value acc, bool hit)
{
    write_output(acc, hit);
    use(acc);  // expect: managed value 'acc'
}

void write_stale_output(Value &acc)
{
    Value stale = acc;
    call_python();
    acc = stale;  // expect: managed value 'stale'
}

void use_stale_output(Value acc)
{
    write_stale_output(acc);
    use(acc);  // expect: managed value 'acc'
}

void write_aliased_output(Value &acc)
{
    Value &alias = acc;
    call_python();
    alias = fresh();  // expect: interior reference 'alias'
}

void use_aliased_output(Value acc)
{
    write_aliased_output(acc);
    use(acc);  // expect: managed value 'acc'
}

void write_before_safepoint(Value &acc)
{
    acc = fresh();
    call_python();
}

void use_output_after_safepoint(Value acc)
{
    write_before_safepoint(acc);
    use(acc);  // expect: managed value 'acc'
}

void write_after_safepoint(Value &acc)
{
    call_python();
    acc = fresh();
}

void use_output_with_safepoint_prefix(Value acc)
{
    write_after_safepoint(acc);
    use(acc);  // expect: managed value 'acc'
}

void overwrite_reloaded_copy_through_reference(Value &out)
{
    Value copy = out;
    Value &alias = copy;
    StackRoot<Value> root(out);
    call_python();
    copy = root.value();
    alias = out;  // expect: managed value 'out'
    out = copy;   // expect: managed value 'copy'
}

void use_reference_aliased_copy(Value out)
{
    overwrite_reloaded_copy_through_reference(out);
    use(out);  // expect: managed value 'out'
}

void overwrite_reloaded_copy_through_pointer(Value &out)
{
    Value copy = out;
    Value *alias = &copy;
    StackRoot<Value> root(out);
    call_python();
    copy = root.value();
    *alias = out;  // expect: managed value 'out'
    out = copy;
}

void use_pointer_aliased_copy(Value out)
{
    overwrite_reloaded_copy_through_pointer(out);
    use(out);  // expect: managed value 'out'
}

void write_unaliased_copy(Value &out)
{
    Value copy = out;
    StackRoot<Value> root(out);
    call_python();
    copy = root.value();
    out = copy;
}

void use_unaliased_copy(Value out)
{
    write_unaliased_copy(out);
    use(out);  // expect: managed value 'out'
}

struct WritebackRecord
{
    Value tagged;
    int status;
};

void writeback_after_later_initializer(Value &out)
{
    StackRoot<Value> root(out);
    WritebackRecord copy{root.value(), call_python()};
    out = copy.tagged;  // expect: managed field 'copy.tagged'
}

void use_writeback_after_later_initializer(Value out)
{
    writeback_after_later_initializer(out);
    use(out);  // expect: managed value 'out'
}

struct ReverseWritebackRecord
{
    int status;
    Value tagged;
};

void aggregate_assignment_order(StackRoot<Value> &root)
{
    WritebackRecord record{root.value(), 0};
    auto &alias = record;
    record = {root.value(), call_python()};
    use(record.tagged);  // expect: managed field 'record.tagged'
    record = {root.value(), 0};
    use(record.tagged);
    alias = {root.value(), call_python()};
    use(record.tagged);  // expect: managed field 'record.tagged'
    alias = {root.value(), 0};
    use(record.tagged);

    ReverseWritebackRecord reverse{0, root.value()};
    auto &reverse_alias = reverse;
    reverse = {call_python(), root.value()};
    use(reverse.tagged);
    reverse_alias = {call_python(), root.value()};
    use(reverse.tagged);
}

void writeback_after_earlier_initializer(Value &out)
{
    StackRoot<Value> root(out);
    ReverseWritebackRecord copy{call_python(), root.value()};
    out = copy.tagged;
}

void use_writeback_after_earlier_initializer(Value out)
{
    writeback_after_earlier_initializer(out);
    use(out);  // expect: managed value 'out'
}

struct NestedWritebackReference
{
    struct
    {
        Value &tagged;
    } refs;
};

void writeback_after_nested_alias(Value &out)
{
    Value copy = out;
    NestedWritebackReference alias{{copy}};
    StackRoot<Value> root(out);
    call_python();
    copy = root.value();
    alias.refs.tagged = out;  // expect: managed value 'out'
    out = copy;
}

void use_writeback_after_nested_alias(Value out)
{
    writeback_after_nested_alias(out);
    use(out);  // expect: managed value 'out'
}

void writeback_after_unrelated_nested_alias(Value &out)
{
    Value copy = out;
    Value unrelated = out;
    NestedWritebackReference alias{{unrelated}};
    StackRoot<Value> root(out);
    call_python();
    copy = root.value();
    alias.refs.tagged = root.value();
    out = copy;
}

void use_writeback_after_unrelated_nested_alias(Value out)
{
    writeback_after_unrelated_nested_alias(out);
    use(out);  // expect: managed value 'out'
}

void write_through_capture(Value &out)
{
    Value copy = out;
    auto overwrite = [&] { copy = out; };
    StackRoot<Value> root(out);
    call_python();
    copy = root.value();
    overwrite();
    out = copy;
}

void write_through_init_capture(Value &out)
{
    Value copy = out;
    auto overwrite = [&alias = copy, &out] { alias = out; };
    StackRoot<Value> root(out);
    call_python();
    copy = root.value();
    overwrite();
    out = copy;
}

void write_private_capture(Value &out)
{
    Value copy = out;
    auto overwrite = [copy, &out]() mutable { copy = out; };
    StackRoot<Value> root(out);
    call_python();
    copy = root.value();
    overwrite();
    out = copy;
}

void read_reference_capture(Value &out)
{
    auto read = [&out] { use(out); };
    read();
    StackRoot<Value> root(out);
    call_python();
    out = root.value();
}

void capture_outputs(Value implicit, Value init, Value private_copy, Value read)
{
    write_through_capture(implicit);
    use(implicit);  // expect: managed value 'implicit'
    init = fresh();
    write_through_init_capture(init);
    use(init);  // expect: managed value 'init'
    private_copy = fresh();
    write_private_capture(private_copy);
    use(private_copy);  // expect: managed value 'private_copy'
    read = fresh();
    read_reference_capture(read);
    use(read);  // expect: managed value 'read'
}

void overwrite_after_field_copy(Value &out)
{
    StackRoot<Value> root(out);
    call_python();
    WritebackRecord copy{out,  // expect: managed value 'out'
                         (out = root.value(), 0)};
    out = copy.tagged;  // expect: managed field 'copy.tagged'
}

void overwrite_before_field_copy(Value &out)
{
    StackRoot<Value> root(out);
    call_python();
    ReverseWritebackRecord copy{(out = root.value(), 0), out};
    out = copy.tagged;
}

void overwrite_on_branches(Value &out, bool first)
{
    StackRoot<Value> root(out);
    call_python();
    WritebackRecord copy{out,  // expect: managed value 'out'
                         first ? (out = root.value(), 1)
                               : (out = root.value(), 2)};
    out = copy.tagged;  // expect: managed field 'copy.tagged'
}

void use_field_outputs(Value after, Value before, Value branched, bool first)
{
    overwrite_after_field_copy(after);
    use(after);  // expect: managed value 'after'
    before = fresh();
    overwrite_before_field_copy(before);
    use(before);  // expect: managed value 'before'
    branched = fresh();
    overwrite_on_branches(branched, first);
    use(branched);  // expect: managed value 'branched'
}

void conditional_loop_writeback(Value &out, int count, bool skip)
{
    StackRoot<Value> root(out);
    while(count-- > 0)
    {
        call_python();
        if(!skip)
            out = root.value();
    }
}

void use_loop_writeback(Value out, int count, bool skip)
{
    conditional_loop_writeback(out, count, skip);
    use(out);  // expect: managed value 'out'
}

void safe_loop_writeback(Value &out, int count)
{
    StackRoot<Value> root(out);
    while(count-- > 0)
    {
        call_python();
        out = root.value();
    }
}

void use_safe_loop_writeback(Value out, int count)
{
    safe_loop_writeback(out, count);
    use(out);  // expect: managed value 'out'
}

struct RecordReference
{
    WritebackRecord &record;
};

struct RecordPointer
{
    WritebackRecord *record;
};

void write_via_record_member(Value &out)
{
    StackRoot<Value> root(out);
    WritebackRecord copy{out, 0};
    RecordReference alias{copy};
    call_python();
    copy.tagged = root.value();
    alias.record.tagged = out;  // expect: managed value 'out'
    out = copy.tagged;
}

void write_via_record_pointer(Value &out)
{
    StackRoot<Value> root(out);
    WritebackRecord copy{out, 0};
    RecordPointer alias{&copy};
    call_python();
    copy.tagged = root.value();
    alias.record->tagged = out;  // expect: managed value 'out'
    out = copy.tagged;
}

void write_via_record_capture(Value &out)
{
    StackRoot<Value> root(out);
    WritebackRecord copy{out, 0};
    auto overwrite = [&] { copy.tagged = out; };
    call_python();
    copy.tagged = root.value();
    overwrite();
    out = copy.tagged;
}

void write_via_record_local(Value &out)
{
    StackRoot<Value> root(out);
    WritebackRecord copy{out, 0};
    auto &alias = copy;
    call_python();
    copy.tagged = root.value();
    alias.tagged = out;  // expect: managed value 'out'
    out = copy.tagged;   // expect: managed field 'copy.tagged'
}

void check_record_writers(Value out)
{
    write_via_record_member(out);
    use(out);  // expect: managed value 'out'
    out = fresh();
    write_via_record_pointer(out);
    use(out);  // expect: managed value 'out'
    out = fresh();
    write_via_record_capture(out);
    use(out);  // expect: managed value 'out'
    out = fresh();
    write_via_record_local(out);
    use(out);  // expect: managed value 'out'
}

void independent_storage(Value &out)
{
    struct Pair
    {
        Value first;
        Value second;
    };
    struct Copy
    {
        Pair record;
    };
    struct View
    {
        const Pair &record;
    };
    StackRoot<Value> root(out);
    Pair pair{out, out};
    Copy other{pair};
    View view{pair};
    Value &sibling = pair.second;
    call_python();
    pair.first = root.value();
    other.record.first = root.value();
    sibling = root.value();
    out = pair.first;
}

void check_independent_storage(Value out)
{
    independent_storage(out);
    use(out);  // expect: managed value 'out'
}

void overwrite_value(Value &dst, Value src) { dst = src; }
void forward_overwrite(Value &dst, Value src);

void write_stale_argument(Value &out)
{
    StackRoot<Value> root(out);
    Value copy = out;
    call_python();
    copy = root.value();
    overwrite_value(copy, out);  // expect: managed value 'out'
    out = copy;
}

void use_stale_argument(Value out)
{
    write_stale_argument(out);
    use(out);  // expect: managed value 'out'
}

void forwarded_write(Value &out)
{
    StackRoot<Value> root(out);
    Value copy = out;
    call_python();
    copy = root.value();
    forward_overwrite(copy, out);  // expect: managed value 'out'
    out = copy;
}

void use_forwarded_write(Value out)
{
    forwarded_write(out);
    use(out);  // expect: managed value 'out'
}

void maybe_write(Value &dst, Value src, bool write)
{
    if(write)
        dst = src;
}

void conditional_write(Value &out, bool write)
{
    StackRoot<Value> root(out);
    call_python();
    Value copy = root.value();
    maybe_write(copy, out, write);  // expect: managed value 'out'
    out = copy;
}

void use_conditional_write(Value out, bool write)
{
    conditional_write(out, write);
    use(out);  // expect: managed value 'out'
}

struct Retained
{
    Value &slot;
    explicit Retained(Value &v) : slot(v) {}
};

void retain_then_write(Value &out)
{
    StackRoot<Value> root(out);
    Value copy = out;
    Retained alias(copy);
    call_python();
    copy = root.value();
    alias.slot = out;  // expect: managed value 'out'
    out = copy;
}

void use_retained(Value out)
{
    retain_then_write(out);
    use(out);  // expect: managed value 'out'
}

struct Inspect
{
    explicit Inspect(Value &v) { use(v); }
};

void read_only(Value &v) { use(v); }

void safe_writes(Value &out)
{
    StackRoot<Value> root(out);
    Value copy = out;
    Inspect inspect(copy);
    call_python();
    copy = root.value();
    read_only(copy);
    forward_overwrite(copy, root.value());
    out = copy;
}

void use_safe_writes(Value out)
{
    safe_writes(out);
    use(out);  // expect: managed value 'out'
}

void unknown_writer(Value &dst);

void escape_through_opaque_call(Value &out)
{
    StackRoot<Value> root(out);
    Value copy = out;
    unknown_writer(copy);
    call_python();
    copy = root.value();
    out = copy;
}

void use_opaque_call(Value out)
{
    escape_through_opaque_call(out);
    use(out);  // expect: managed value 'out'
}

Value identity_value(Value value) { return value; }

void write_returned_value(Value &out)
{
    call_python();
    out = identity_value(out);  // expect: managed value 'out'
}

void use_returned_value(Value out)
{
    write_returned_value(out);
    use(out);  // expect: managed value 'out'
}

void recursive_write(Value &dst, Value src, int depth)
{
    if(depth)
        recursive_write(dst, src, depth - 1);
    else
        dst = src;
}

void write_through_recursion(Value &out)
{
    StackRoot<Value> root(out);
    call_python();
    Value copy = root.value();
    recursive_write(copy, out, 2);  // expect: managed value 'out'
    out = copy;
}

void use_recursive_write(Value out)
{
    write_through_recursion(out);
    use(out);  // expect: managed value 'out'
}

Value &expose(Value &v) { return v; }

void expose_then_write(Value &out)
{
    StackRoot<Value> root(out);
    Value copy = out;
    Value &alias = expose(copy);
    call_python();
    copy = root.value();
    alias = out;  // expect: managed value 'out'
    out = copy;
}

void use_exposed(Value out)
{
    expose_then_write(out);
    use(out);  // expect: managed value 'out'
}

WritebackRecord *expose_record(WritebackRecord &record) { return &record; }

void returned_address(Value &out)
{
    StackRoot<Value> root(out);
    WritebackRecord copy{out, 0};
    auto *alias = expose_record(copy);
    call_python();
    copy.tagged = root.value();
    alias->tagged = out;  // expect: managed value 'out'
    out = copy.tagged;
}

void use_returned_address(Value out)
{
    returned_address(out);
    use(out);  // expect: managed value 'out'
}

void assign_snapshot(Value &dst, Value src, int) { dst = src; }
void assign_reverse(Value &dst, int, Value src) { dst = src; }

void conflicting_arguments(Value &out)
{
    StackRoot<Value> root(out);
    call_python();
    assign_snapshot(out,  // expect: managed value 'out'
                    out,  // expect: managed value 'out'
                    (out = root.value(), 0));
}

void reversed_arguments(Value &out)
{
    StackRoot<Value> root(out);
    call_python();
    assign_reverse(out,  // expect: managed value 'out'
                   (out = root.value(), 0), out);
}

void disjoint_arguments(Value &out)
{
    StackRoot<Value> root(out);
    Value other = out;
    call_python();
    Value copy = root.value();
    assign_snapshot(copy, copy, (other = root.value(), 0));
    out = copy;
}

void use_argument_snapshot(Value a)
{
    conflicting_arguments(a);
    use(a);  // expect: managed value 'a'
}
void use_reverse_snapshot(Value b)
{
    reversed_arguments(b);
    use(b);  // expect: managed value 'b'
}
void use_disjoint_snapshot(Value c)
{
    disjoint_arguments(c);
    use(c);  // expect: managed value 'c'
}

int reload_argument(Value &dst, StackRoot<Value> &root)
{
    dst = root.value();
    return 0;
}

void indirect_sibling(Value &out)
{
    StackRoot<Value> root(out);
    call_python();
    Value copy = out;                            // expect: managed value 'out'
    assign_reverse(out,                          // expect: managed value 'out'
                   reload_argument(copy, root),  // expect: managed value 'copy'
                   copy);                        // expect: managed value 'copy'
}

void use_indirect_sibling(Value out)
{
    indirect_sibling(out);
    use(out);  // expect: managed value 'out'
}

void unescaped_record(Value &out)
{
    StackRoot<Value> root(out);
    WritebackRecord copy{out, 0};
    WritebackRecord independent{out, 0};
    auto *alias = expose_record(independent);
    call_python();
    copy.tagged = root.value();
    alias->tagged = root.value();
    out = copy.tagged;
}

void use_unescaped_record(Value out)
{
    unescaped_record(out);
    use(out);  // expect: managed value 'out'
}

// Braced arguments have a specified order. The second argument is copied
// before the third reloads its source.
struct OrderedAssignment
{
    OrderedAssignment(Value &dst, Value src, int) { dst = src; }
};

void ordered_snapshot(Value &out)
{
    StackRoot<Value> root(out);
    call_python();
    OrderedAssignment result{out,  // expect: managed value 'out'
                             out,  // expect: managed value 'out'
                             (out = root.value(), 0)};
}

void use_ordered_snapshot(Value out)
{
    ordered_snapshot(out);
    use(out);  // expect: managed value 'out'
}

struct OtherFactory
{
    static Value None();
};

void consume(Value, Value);

void inline_values(Float *ptr)
{
    consume(Value::exception_marker(), call_python());
    consume(Value::from_smi(42), call_python());
    consume(call_python(), cl::Value::from_smi(7));
    consume(Value::True(), call_python());
    consume(call_python(), Value::False());
    consume(Value::None(), call_python());
    consume(call_python(), Value::NotImplemented());
    consume(Value::Ellipsis(), call_python());
    consume(call_python(), Value::not_present());
    consume(Value::from_oop(ptr), call_python());        // expect: argument
    consume(call_python(), OtherFactory::None());        // expect: argument
    consume(produce(), Value::from_smi(call_python()));  // expect: argument
}

struct RefView
{
    Value &tagged;
    void overwrite(Value v) { tagged = v; }
    void overwrite_const(Value v) const { tagged = v; }
    void forward(Value v) const { overwrite_const(v); }
    void observe() const { use(tagged); }
};

void overwrite_view(const RefView &view, Value v) { view.tagged = v; }

void const_view_write(Value &out)
{
    StackRoot<Value> root(out);
    Value copy = out;
    RefView refs{copy};
    const RefView &alias = refs;
    call_python();
    copy = root.value();
    alias.tagged = out;  // expect: managed value 'out'
    out = copy;          // expect: managed value 'copy'
}

void receiver_write(Value &out)
{
    StackRoot<Value> root(out);
    Value copy = out;
    RefView refs{copy};
    call_python();
    copy = root.value();
    refs.overwrite(out);  // expect: managed value 'out'
    out = copy;
}

void const_receiver_write(Value &out)
{
    StackRoot<Value> root(out);
    Value copy = out;
    RefView refs{copy};
    const RefView &alias = refs;
    call_python();
    copy = root.value();
    alias.forward(out);  // expect: managed value 'out'
    out = copy;
}

void explicit_view_write(Value &out)
{
    StackRoot<Value> root(out);
    Value copy = out;
    RefView refs{copy};
    call_python();
    copy = root.value();
    overwrite_view(refs, out);  // expect: managed value 'out'
    out = copy;
}

void check_view_writes(Value out)
{
    const_view_write(out);
    use(out);  // expect: managed value 'out'
    out = fresh();
    receiver_write(out);
    use(out);  // expect: managed value 'out'
    out = fresh();
    const_receiver_write(out);
    use(out);  // expect: managed value 'out'
    out = fresh();
    explicit_view_write(out);
    use(out);  // expect: managed value 'out'
}

struct ConstFields
{
    Value stable;
    mutable Value writable;
    void overwrite(Value v) const { writable = v; }
};

void mutable_field_write(Value &out)
{
    StackRoot<Value> root(out);
    ConstFields fields{out, out};
    const auto &view = fields;
    call_python();
    fields.writable = root.value();
    view.overwrite(out);  // expect: managed value 'out'
    out = fields.writable;
}

void inspect_view(Value &out)
{
    StackRoot<Value> root(out);
    Value copy = out;
    RefView refs{copy};
    const auto &alias = refs;
    call_python();
    copy = root.value();
    alias.observe();
    out = copy;
}

void independent_field(Value &out)
{
    StackRoot<Value> root(out);
    ConstFields fields{out, out};
    const auto &view = fields;
    call_python();
    fields.stable = root.value();
    view.overwrite(out);  // expect: managed value 'out'
    out = fields.stable;
}

void check_view_controls(Value out)
{
    mutable_field_write(out);
    use(out);  // expect: managed value 'out'
    out = fresh();
    inspect_view(out);
    use(out);                // expect: managed value 'out'
    independent_field(out);  // expect: managed value 'out'
    use(out);                // expect: managed value 'out'
}

void replace_through_view(Value &out)
{
    StackRoot<Value> root(out);
    WritebackRecord record{out, 0};
    WritebackRecord &alias = record;
    WritebackRecord stale{out, 0};
    call_python();
    record.tagged = root.value();
    alias = stale;
    out = record.tagged;  // expect: managed field 'record.tagged'
}

const RefView &forward_view(const RefView &ref)
{
    const auto &alias = ref;
    return alias;
}

void returned_view(Value &out)
{
    StackRoot<Value> root(out);
    Value copy = out;
    RefView refs{copy};
    const auto &alias = forward_view(refs);
    call_python();
    copy = root.value();
    alias.tagged = out;  // expect: managed value 'out'
    out = copy;
}

void discard_assignment(Value &out)
{
    StackRoot<Value> root(out);
    WritebackRecord record{out, 0};
    WritebackRecord other{out, 0};
    record = other;
    call_python();
    record.tagged = root.value();
    out = record.tagged;
}

void retain_assignment(Value &out)
{
    StackRoot<Value> root(out);
    WritebackRecord record{out, 0};
    WritebackRecord other{out, 0};
    auto &alias = (record = other);
    call_python();
    record.tagged = root.value();
    alias.tagged = out;  // expect: managed value 'out'
    out = record.tagged;
}

void check_record_aliases(Value out)
{
    replace_through_view(out);
    use(out);  // expect: managed value 'out'
    out = fresh();
    returned_view(out);
    use(out);  // expect: managed value 'out'
    out = fresh();
    retain_assignment(out);
    use(out);  // expect: managed value 'out'
    out = fresh();
    discard_assignment(out);
    use(out);  // expect: managed value 'out'
}

namespace cl
{
    struct CodeObject : Object
    {
    };
    enum class Bytecode
    {
        CallPositional,
        CallMethodPositional,
        CallKeyword,
        CallMethodKeyword,
        Unlisted
    };

    template <Bytecode Op>
    void enter_generic_call(Value &accumulator, int, int, int, int,
                            CodeObject *&code_object)
    {
        call_python();
    }

    void enter_exact_property_fget(int, int, int, int, CodeObject *&code_object,
                                   Value &accumulator, Value getter, int)
    {
        call_python();
    }

    void resolve_call_with_reentry(int, int, int, CodeObject *&code_object,
                                   Value &accumulator, Value)
    {
        call_python();
    }
    void resolve_call_with_reentry(Value &accumulator) { call_python(); }

    struct OperatorCallbackFrame
    {
        CodeObject *&code;
        Value &accumulator;
    };
    void walk_operator_table(int, int, int, int, int, int, int,
                             OperatorCallbackFrame frame)
    {
        call_python();
    }
    struct OperatorWalkCallbacks
    {
        CodeObject *code;
        Value accumulator;
        Value other;
    };
    void walk_operator_table_impl(int, int, int, int, int, int, int,
                                  OperatorWalkCallbacks *callbacks)
    {
        call_python();
    }
    void run_generic_operator_step(int, int, int, int, int, int,
                                   Value &operand0, Value &operand1,
                                   Value &operand2)
    {
        call_python();
    }
}  // namespace cl

void preserved_frame(CodeObject *code, Value acc, Value other)
{
    resolve_call_with_reentry(0, 0, 0, code, acc, other);
    code->size();
    use(acc);
    use(other);  // expect: managed value 'other'
    walk_operator_table(0, 0, 0, 0, 0, 0, 0, {code, acc});
    code->size();
    use(acc);
    resolve_call_with_reentry(acc);
    use(acc);  // expect: managed value 'acc'
}

void preserved_fields(CodeObject *code, Value acc)
{
    OperatorWalkCallbacks slots{code, acc, acc};
    walk_operator_table_impl(0, 0, 0, 0, 0, 0, 0, &slots);
    slots.code->size();
    use(slots.accumulator);
    use(slots.other);  // expect: managed field 'slots.other'
    use(acc);          // expect: managed value 'acc'
}

void specific_instantiations(CodeObject *code, Value acc)
{
    Value copy = acc;
    enter_generic_call<Bytecode::CallPositional>(acc, 0, 0, 0, 0, code);
    code->size();
    use(acc);
    use(copy);  // expect: managed value 'copy'
    enter_generic_call<Bytecode::CallMethodPositional>(acc, 0, 0, 0, 0, code);
    code->size();
    use(acc);
    enter_generic_call<Bytecode::CallKeyword>(acc, 0, 0, 0, 0, code);
    code->size();
    use(acc);
    enter_generic_call<Bytecode::CallMethodKeyword>(acc, 0, 0, 0, 0, code);
    code->size();
    use(acc);
    enter_generic_call<Bytecode::Unlisted>(acc, 0, 0, 0, 0, code);
    code->size();  // expect: heap pointer 'code'
    use(acc);      // expect: managed value 'acc'
}

void property_frame(CodeObject *code, Value acc, Value getter)
{
    auto *saved = code;
    enter_exact_property_fget(0, 0, 0, 0, code, acc, getter, 0);
    code->size();
    use(acc);
    use(getter);    // expect: managed value 'getter'
    saved->size();  // expect: heap pointer 'saved'
}

void repeated_binding(Value a, Value b)
{
    run_generic_operator_step(0, 0, 0, 0, 0, 0, a, b, a);
    use(a);  // expect: managed value 'a'
    use(b);
}

void already_stale(CodeObject *code, Value acc)
{
    call_python();
    resolve_call_with_reentry(0, 0, 0, code,  // expect: heap pointer 'code'
                              acc,            // expect: managed value 'acc'
                              fresh());
    use(acc);  // expect: managed value 'acc'
}

namespace cl
{
    void enter_expanded_call(int, int, int, int, Value accumulator, int)
    {
        call_python();
    }
}  // namespace cl

void copy_is_not_a_binding(Value original)
{
    enter_expanded_call(0, 0, 0, 0, original, 0);
    use(original);  // expect: managed value 'original'
}

void distinct_operands(Value a, Value b, Value c)
{
    Value copy = a;
    run_generic_operator_step(0, 0, 0, 0, 0, 0, a, b, c);
    use(a);
    use(b);
    use(c);
    use(copy);  // expect: managed value 'copy'
}

void alias_self_assignment(Value value)
{
    WritebackRecord record{value, 0};
    WritebackRecord &alias = record;
    call_python();
    alias.tagged = alias.tagged;  // expect: managed field 'record.tagged'
    use(record.tagged);           // expect: managed field 'record.tagged'
}

void alias_copy(Value value, StackRoot<Value> &root)
{
    WritebackRecord src{value, 0}, dst{value, 0};
    const auto &read = src;
    auto &write = dst;
    call_python();
    write.tagged = root.value();
    use(dst.tagged);
    write.tagged = read.tagged;  // expect: managed field 'src.tagged'
    use(dst.tagged);             // expect: managed field 'dst.tagged'
    Value copied = read.tagged;  // expect: managed field 'src.tagged'
    use(copied);                 // expect: managed value 'copied'
    write.tagged = root.value();
    use(write.tagged);
    use(dst.tagged);
    use(src.tagged);  // expect: managed field 'src.tagged'
}

void unknown_alias_source(Value value, WritebackRecord *unknown)
{
    WritebackRecord record{value, 0};
    auto &alias = record;
    call_python();
    record = *unknown;
    use(record.tagged);  // expect: managed field 'record.tagged'
    alias.tagged = unknown->tagged;
    use(record.tagged);  // expect: managed field 'record.tagged'
}

void redeclared_in_loop(Value *values, int count)
{
    for(int i = 0; i < count; ++i)
    {
        Value current = values[i];
        use(current);
        call_python();
        use(current);  // expect: managed value 'current'
    }
}

namespace cl
{
    void invoke_descriptor_mutation(int, int, int, int, int, int,
                                    Value &accumulator)
    {
        call_python();
    }
    void invoke_descriptor_mutation(double, int, int, int, int, int,
                                    Value &accumulator)
    {
        call_python();
    }
}  // namespace cl

void ambiguous_contract(Value acc)
{
    invoke_descriptor_mutation(0., 0, 0, 0, 0, 0, acc);
    use(acc);  // expect: managed value 'acc'
}

void whole_record_alias(Value value, StackRoot<Value> &root)
{
    WritebackRecord src{value, 0}, dst{value, 0};
    const auto &read = src;
    auto &write = dst;
    call_python();
    auto copy = read;
    use(copy.tagged);  // expect: managed field 'copy.tagged'
    WritebackRecord repaired{root.value(), 0};
    write = repaired;
    use(dst.tagged);
    write = read;
    use(dst.tagged);  // expect: managed field 'dst.tagged'
    src = read;
    use(src.tagged);  // expect: managed field 'src.tagged'
}

void explicit_copy(Value value, WritebackRecord *unknown,
                   StackRoot<Value> &root)
{
    WritebackRecord record{value, 0};
    call_python();
    record.tagged = static_cast<Value>(unknown->tagged);
    use(record.tagged);  // expect: managed field 'record.tagged'
    record.tagged = static_cast<Value>(root.value());
    use(record.tagged);
}

void unknown_record_assignment(Value value, bool choose, StackRoot<Value> &root)
{
    WritebackRecord direct{value, 0}, record{value, 0};
    auto &alias = record;
    call_python();
    direct = choose ? WritebackRecord(direct) : WritebackRecord(direct);
    use(direct.tagged);  // expect: managed field 'direct.tagged'
    alias = choose ? WritebackRecord(record) : WritebackRecord(record);
    use(record.tagged);  // expect: managed field 'record.tagged'

    direct = {root.value(), 0};
    alias = direct;
    use(direct.tagged);
    use(record.tagged);
}

namespace cl
{
    struct String : Object
    {
        Value child;
    };
    struct VirtualMachine
    {
        String *get_or_create_interned_string_raw(int);
        TValue<String> get_or_create_interned_string_value(int);
        template <typename T> T *make_immortal_internal_raw();
        template <typename T> TValue<T> make_immortal_internal_value();
        template <typename T> T *make_immortal_object_raw();
        template <typename T> TValue<T> make_immortal_object_value();
        TValue<Object> sys_module();
        Borrowed<TValue<Dict>> imported_modules();
        TValue<Object> global_builtins_module();
    };
    TValue<String> interned_string(int)
    {
        call_python();
        return {};
    }
}  // namespace cl
void use(TValue<String>);
void use(String *);
void consume(TValue<String>, int);
void mutate(Value &);
String *ordinary_string();

TValue<String> module_name(VirtualMachine &vm, int i)
{
    return vm.get_or_create_interned_string_value(i);
}

void stable_names(VirtualMachine &vm, StackRoot<TValue<String>> &root)
{
    auto name = module_name(vm, 1);
    auto raw = name.extract();
    Value copy = TValue<String>::from_oop(raw).raw_value();
    Value tagged = Value::from_oop(raw);
    auto interned = interned_string(2);
    auto ptr = vm.get_or_create_interned_string_raw(3);
    auto first = vm.make_immortal_internal_raw<String>();
    auto second = vm.make_immortal_internal_value<String>();
    auto third = vm.make_immortal_object_raw<String>();
    auto fourth = vm.make_immortal_object_value<String>();
    auto sys = vm.sys_module().extract();
    auto modules = vm.imported_modules().value().extract();
    auto builtin = vm.global_builtins_module().raw_value();
    auto movable = ordinary_string();
    auto child = first->child;
    call_python();
    use(name);
    use(raw);
    use(copy);
    use(tagged);
    use(interned);
    use(ptr);
    use(first);
    use(second);
    use(third);
    use(fourth);
    sys->size();
    modules->size();
    use(builtin);  // expect: managed value 'builtin'
    use(movable);  // expect: heap pointer 'movable'
    use(child);    // expect: managed value 'child'
    consume(name, call_python());
    consume(interned_string(3), call_python());
    consume(first->child, call_python());              // expect: argument
    consume(root.value().raw_value(), call_python());  // expect: argument
    consume(produce(),                                 // expect: argument
            interned_string(call_python()).raw_value());
    ptr = ordinary_string();
    call_python();
    use(ptr);  // expect: heap pointer 'ptr'
}

void stable_immediate(bool flag, Value input)
{
    Value small = Value::from_smi(-3);
    Value copy = small;
    Value expected = flag ? Value::True() : Value::False();
    Value mixed = flag ? input : Value::None();
    Value both, either;
    if(flag)
    {
        both = small;
        either = input;
    }
    else
    {
        both = Value::None();
        either = small;
    }
    consume(copy, call_python());
    consume(call_python(), small);
    use(expected);
    use(both);
    use(mixed);   // expect: managed value 'mixed'
    use(either);  // expect: managed value 'either'
    copy = produce();
    call_python();
    use(copy);  // expect: managed value 'copy'
    copy = Value::None();
    call_python();
    use(copy);
}

void mutable_stability()
{
    Value v = Value::None();
    Value alias_target = Value::True();
    auto &alias = alias_target;
    alias = produce();
    mutate(v);
    call_python();
    use(v);             // expect: managed value 'v'
    use(alias_target);  // expect: managed value 'alias_target'
}

void stable_loop(bool repeat)
{
    Value v = Value::True();
    while(repeat)
    {
        call_python();
        use(v);  // expect: managed value 'v'
        v = produce();
    }
}

void stable_address()
{
    Value v = Value::True();
    auto *p = &v;
    *p = produce();
    call_python();
    use(v);  // expect: managed value 'v'
}

void stable_ref_member()
{
    Value v = Value::None();
    RefView view{v};
    view.overwrite(produce());
    call_python();
    use(v);  // expect: managed value 'v'
}

void partial_assignment(Value input, bool choose)
{
    Value v = Value::None();
    (choose ? v : input) = produce();
    call_python();
    use(v);  // expect: managed value 'v'
}

void sibling_overwrite(Value v)
{
    consume(v, (v = Value::None(), call_python()));  // expect: argument
}

void stable_lambda()
{
    Value captured = Value::None();
    auto change = [&] { captured = produce(); };
    change();
    call_python();
    use(captured);  // expect: managed value 'captured'
}

void readonly_capture(VirtualMachine &vm)
{
    auto name = vm.get_or_create_interned_string_value(1);
    auto read = [&] { use(name); };
    read();
    call_python();
    use(name);
}

void stable_result_still_safepoints(Value input)
{
    auto name = interned_string(1);
    use(input);  // expect: managed value 'input'
    call_python();
    use(name);
}

void side_effect();

void writable_init_capture()
{
    Value v = Value::None();
    auto change = [&alias = v] { alias = produce(); };
    change();
    call_python();
    use(v);  // expect: managed value 'v'
}

void writable_comma_alias()
{
    Value v = Value::None();
    auto &alias = (side_effect(), v);
    alias = produce();
    call_python();
    use(v);  // expect: managed value 'v'
}

void writable_comma_capture(bool choose)
{
    Value a = Value::None(), b = Value::True();
    auto change = [&alias = (side_effect(), choose ? a : b)] {
        alias = produce();
    };
    change();
    call_python();
    use(a);  // expect: managed value 'a'
    use(b);  // expect: managed value 'b'
}

void readonly_aliases()
{
    Value v = Value::None();
    auto read = [&alias = v] { use(alias); };
    const auto &view = (side_effect(), v);
    read();
    use(view);
    call_python();
    use(v);
}

void parenthesized_reference_field()
{
    Value v = Value::None();
    RefView view(v);
    view.overwrite(produce());
    call_python();
    use(v);  // expect: managed value 'v'
}

void parenthesized_value_field()
{
    Value v = Value::None();
    WritebackRecord copy(v, 0);
    copy.tagged = produce();
    call_python();
    use(v);
    use(copy.tagged);  // expect: managed field 'copy.tagged'
}

void parenthesized_initializer_order(StackRoot<Value> &root)
{
    WritebackRecord before(root.value(), call_python());
    use(before.tagged);  // expect: managed field 'before.tagged'
    ReverseWritebackRecord after(call_python(), root.value());
    use(after.tagged);
}

void representation_writes(Object *object)
{
    Value direct = Value::None(), pointer = Value::None(), ref = Value::None();
    direct.as.ptr = object;
    auto *address = &pointer.as.ptr;
    *address = object;
    auto &alias = ref.as.ptr;
    alias = object;
    call_python();
    use(direct);   // expect: managed value 'direct'
    use(pointer);  // expect: managed value 'pointer'
    use(ref);      // expect: managed value 'ref'
}

void representation_read()
{
    Value v = Value::None();
    (void)v.as.integer;
    call_python();
    use(v);
}

void assignment_result_alias()
{
    Value v = Value::None();
    auto &alias = (v = Value::None());
    alias = produce();
    call_python();
    use(v);  // expect: managed value 'v'
}

void capture_parenthesized_view()
{
    Value v = Value::None();
    auto change = [&] {
        RefView view(v);
        view.overwrite(produce());
    };
    change();
    call_python();
    use(v);  // expect: managed value 'v'
}

void braced_value_copies()
{
    Value v = Value::True();
    call_python();
    Value array[] = {v};
    WritebackRecord record{v, 0};
    record.tagged = produce();
    array[0] = produce();
    call_python();
    use(v);
}

namespace stability_edges
{
    struct Binding
    {
        Value &slot;
    };

    void private_and_shared_captures()
    {
        Value a = Value::None(), b = Value::None();
        [a, &b]() mutable {
            a = produce();
            b = produce();
            call_python();
            use(a);  // expect: managed value 'a'
        }();
        call_python();
        use(a);
        use(b);  // expect: managed value 'b'
    }

    void capture_initializer_write()
    {
        Value v = Value::None();
        auto f = [copy = (mutate(v), v)] { use(copy); };
        f();
        call_python();
        use(v);  // expect: managed value 'v'
    }

    void standalone_writes(bool flag, int n)
    {
        Value a = Value::None(), b = Value::None();
        if(flag)
            a = Value::True();
        else
            b = produce();
        for(int i = 0; i < n; ++i)
            a = Value::False();
        switch(n)
        {
            case 1:
                a = Value::True();
                break;
            default:
                a = Value::None();
        }
        call_python();
        use(a);
        use(b);  // expect: managed value 'b'
    }

    void unevaluated_writes()
    {
        Value a = Value::None(), b = Value::None(), c = Value::None();
        (void)sizeof(a = produce());
        (void) noexcept(mutate(b));
        using T = decltype(mutate(c));
        call_python();
        use(a);
        use(b);
        use(c);
    }

    void structured_bindings()
    {
        Value a = Value::None(), b = Value::None();
        auto [alias] = Binding{a};
        auto [copy, status] = WritebackRecord{b, 0};
        alias = produce();
        copy = produce();
        call_python();
        use(a);  // expect: managed value 'a'
        use(b);
    }

    void pointer_to_member(Object *object)
    {
        Value v = Value::None();
        auto field = &Value::as;
        (v.*field).ptr = object;
        call_python();
        use(v);  // expect: managed value 'v'
    }

    void pointer_to_assignment()
    {
        Value v = Value::None();
        auto assign =
            static_cast<Value &(Value::*)(const Value &)>(&Value::operator=);
        (v.*assign)(produce());
        call_python();
        use(v);  // expect: managed value 'v'
    }

    void generic_pack()
    {
        Value a = Value::None(), b = Value::None();
        []<class... Ts>(Ts &...slots) { ((slots = produce()), ...); }(a, b);
        call_python();
        use(a);  // expect: managed value 'a'
        use(b);  // expect: managed value 'b'
    }

    void escaped_return()
    {
        Value v = Value::None();
        auto borrow = [&]() -> decltype(auto) { return (v); };
        borrow() = produce();
        call_python();
        use(v);  // expect: managed value 'v'
    }

    void nested_capture()
    {
        Value v = Value::None();
        auto make_change = [&] {
            return [view = RefView(v)] { view.overwrite_const(produce()); };
        };
        make_change()();
        call_python();
        use(v);  // expect: managed value 'v'
    }

    void designated_reference()
    {
        Value v = Value::None();
        RefView{.tagged = v}.overwrite(produce());
        call_python();
        use(v);  // expect: managed value 'v'
    }

    struct OnExit
    {
        Value &slot;
        ~OnExit() { slot = produce(); }
    };

    void destructor_write()
    {
        Value v = Value::None();
        {
            OnExit guard{v};
        }
        call_python();
        use(v);  // expect: managed value 'v'
    }

    void conditional_alias(bool choose)
    {
        Value a = Value::None(), b = Value::True();
        auto *slot = &(choose ? a : b);
        *slot = produce();
        call_python();
        use(a);  // expect: managed value 'a'
        use(b);  // expect: managed value 'b'
    }

    void assignment_through_pointer_result(VirtualMachine &vm)
    {
        auto *name = vm.get_or_create_interned_string_raw(1);
        (name = vm.get_or_create_interned_string_raw(2)) = ordinary_string();
        call_python();
        use(name);  // expect: heap pointer 'name'
    }
}  // namespace stability_edges
