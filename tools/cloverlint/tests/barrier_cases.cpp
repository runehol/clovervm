// Keep this translation unit free of safepointing calls. It must still be
// selected even when the graph has no seed anywhere in the database.
namespace cl
{
    struct Value
    {
        static Value from_smi(int);
        static Value None();
    };
    template <class T> struct Optional
    {
        static Optional none();
    };
    template <class T> struct Member
    {
        Member() = default;
        Member(T);
        Member &operator=(T);
    };
    template <class T> struct MemberHeapPtr
    {
        MemberHeapPtr &operator=(T *);
    };
    struct HeapObject
    {
    };
    enum class Mobility
    {
        Stable,
        Movable
    };
    struct Node : HeapObject
    {
        Member<Value> value;
        Member<Optional<Value>> optional;
        MemberHeapPtr<Node> next;
        int count;
        Node(Value initial, Node *other) : value(initial)
        {
            next = other;
            other->value = initial;  // warn
        }
        void set(Value child)
        {
            value = child;  // warn
            value = Value::None();
            count = 1;
        }
    };
    struct Nursery : Node
    {
        static constexpr Mobility mobility = Mobility::Movable;
    };
    struct Stable : Node
    {
        static constexpr Mobility mobility = Mobility::Stable;
    };
    struct String : Stable
    {
        static constexpr bool may_initialize_young_references = false;
    };
    struct Exempt : Node
    {
        static constexpr bool may_initialize_young_references = false;
    };
    struct Tiny : Nursery
    {
        static constexpr bool may_initialize_young_references = false;
    };
    struct ThreadState
    {
        template <class T> T *make_internal_raw();
        template <class T> T *make_object_raw();
    };
    template <class T> T *make_internal_raw();
    template <class T> T *make_object_raw();
    struct VirtualMachine
    {
        String *get_or_create_interned_string_raw();
        Node *sys_module();
        Node *imported_modules();
    };

    void leaf(Node *owner, Node *child, Value v)
    {
        owner->next = child;  // warn
        owner->next = nullptr;
        owner->optional = Optional<Value>::none();
        owner->value = Value::from_smi(3);
        owner->value = child->value;   // warn
        owner->next.operator=(child);  // warn
        auto immediate = Value::from_smi(7);
        owner->value = immediate;
        immediate = v;
        owner->value = immediate;  // warn
        Node local_owner(v, owner);
        local_owner.next = child;
        Member<Value> local(v);
        local = v;
        struct Plain
        {
            Member<Value> value;
        };
        Plain stack{v};
        stack.value = v;
        (void) noexcept(owner->value = v);
    }

    void allocation_contracts(ThreadState *thread, VirtualMachine *vm,
                              Node *owner, Node *child)
    {
        thread->make_object_raw<Nursery>()->next = child;
        make_internal_raw<Nursery>()->next = child;
        make_object_raw<Nursery>()->next = child;  // warn
        owner->next = vm->sys_module();            // warn
        owner->next = vm->imported_modules();      // warn
    }

    void placement(ThreadState *thread, VirtualMachine *vm, Node *owner,
                   Node *child, Stable *shape)
    {
        auto *young = thread->make_internal_raw<Nursery>();
        young->next = child;
        thread->make_internal_raw<Tiny>()->next = child;
        auto *stable = thread->make_internal_raw<Stable>();
        stable->next = child;
        owner->next = stable;
        auto *either = thread->make_internal_raw<Node>();
        either->next = child;
        owner->next = either;  // warn
        owner->next = young;   // warn
        auto *exempt = thread->make_internal_raw<Exempt>();
        exempt->next = child;  // warn
        auto *str = thread->make_internal_raw<String>();
        str->next = shape;
        str->next = young;  // warn
        auto *interned = vm->get_or_create_interned_string_raw();
        owner->next = interned;
        interned->next = child;  // warn
    }
}  // namespace cl
