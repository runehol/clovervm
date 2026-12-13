namespace cl
{
    using DispatchTableEntry = void (*)(int);
    union TrustedHandler
    {
        void (*unary)();
    };
    union NativeFunctionTarget
    {
        void (*fixed0)();
        void (*extension0)();
    };

    void interpret(DispatchTableEntry entry, TrustedHandler trusted,
                   NativeFunctionTarget native, void (*callback)())
    {
        auto *dispatch = entry;
        dispatch(1);
        trusted.unary();
        native.fixed0();
        native.extension0();
        callback();
    }
}  // namespace cl
