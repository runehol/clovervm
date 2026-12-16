// Keep this translation unit free of safepointing calls. It must still be
// selected even when the graph has no seed anywhere in the database.
namespace cl
{
    struct Value
    {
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
    struct Node : HeapObject
    {
        Member<Value> value;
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
            count = 1;
        }
    };
    void leaf(Node *owner, Node *child, Value v)
    {
        owner->next = child;           // warn
        owner->value = child->value;   // warn
        owner->next.operator=(child);  // warn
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

}  // namespace cl
