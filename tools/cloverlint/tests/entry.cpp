namespace cl
{
    void run_interpreter();
}

static void local() { cl::run_interpreter(); }

void dispatch(int) { local(); }
void dispatch(double) {}

namespace cl
{
    struct Value;
}
void reload_value(cl::Value &value);
void maybe_reload(bool slow, cl::Value &value)
{
    if(slow)
        reload_value(value);
}

struct CrossUnit
{
    CrossUnit(int);
    CrossUnit(double);
};

CrossUnit::CrossUnit(int) { dispatch(1); }
CrossUnit::CrossUnit(double) {}

namespace cl
{
    struct Float;
    struct Value
    {
        static Value from_smi(int);
        static Value True();
        static Value False();
        static Value None();
        static Value NotImplemented();
        static Value Ellipsis();
        static Value not_present();
        static Value from_oop(Float *);
        void consume(int);
        bool operator==(Value) const;
    };
}  // namespace cl

void overwrite_value(cl::Value &dst, cl::Value src);
void forward_overwrite(cl::Value &dst, cl::Value src)
{
    overwrite_value(dst, src);
}

namespace cl
{
    struct YoungBumpAllocator
    {
        void allocate();
    };
}  // namespace cl

void produce(cl::YoungBumpAllocator &heap) { heap.allocate(); }
