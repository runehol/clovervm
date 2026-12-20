#ifndef CL_NATIVE_LAYOUT_REGISTRY_H
#define CL_NATIVE_LAYOUT_REGISTRY_H

#include <type_traits>

#define CL_NATIVE_LAYOUT_REGISTRY(V)                                           \
    V(BigInt);                                                                 \
    V(ByteArray);                                                              \
    V(ByteArrayIterator);                                                      \
    V(Bytes);                                                                  \
    V(BytesIterator);                                                          \
    V(List);                                                                   \
    V(Tuple);                                                                  \
    V(EnumerateIterator);                                                      \
    V(ZipIterator);                                                            \
    V(RangeIterator);                                                          \
    V(StringIterator);                                                         \
    V(TupleIterator);                                                          \
    V(ListIterator);                                                           \
    V(DictKeysView);                                                           \
    V(DictValuesView);                                                         \
    V(DictItemsView);                                                          \
    V(DictKeyIterator);                                                        \
    V(DictValueIterator);                                                      \
    V(DictItemIterator);                                                       \
    V(ModuleObject);                                                           \
    V(ModuleLoaderObject);                                                     \
    V(ModuleSpecObject);                                                       \
    V(ExceptionObject);                                                        \
    V(StopIterationObject);                                                    \
    V(OSErrorObject);                                                          \
    V(Float);                                                                  \
    V(Cell);                                                                   \
    V(Function);                                                               \
    V(Dict);                                                                   \
    V(SlotDict);                                                               \
    V(IOBaseObject);                                                           \
    V(BufferedIOBaseObject);                                                   \
    V(RawIOBaseObject);                                                        \
    V(FileIOObject);                                                           \
    V(Slice);                                                                  \
    V(Property);                                                               \
    V(BoundMethod);                                                            \
    V(StaticMethod);                                                           \
    V(ClassMethod);                                                            \
    V(String);                                                                 \
    V(Instance);                                                               \
    V(CodeObject);                                                             \
    V(jit::JitCodeObject);                                                     \
    V(ValidityCell);                                                           \
    V(Scope);                                                                  \
    V(Shape);                                                                  \
    V(OverflowSlots);                                                          \
    V(RawArrayBacking);                                                        \
    V(ValueArrayBacking);                                                      \
    V(DictBacking);                                                            \
    V(WeakValidityCellArrayBacking);                                           \
    V(HandleChunk);                                                            \
    V(WeakReference);                                                          \
    V(RandomEngine);                                                           \
    V(ClassObject);

namespace cl
{
    namespace jit
    {
        class JitCodeObject;
    }

    // Inherited layout metadata does not register a derived C++ type.
    template <typename T> struct IsRegisteredNativeLayout : std::false_type
    {
    };

#define CL_REGISTER_NATIVE_LAYOUT(type)                                        \
    template <> struct IsRegisteredNativeLayout<class type> : std::true_type   \
    {                                                                          \
    }
    CL_NATIVE_LAYOUT_REGISTRY(CL_REGISTER_NATIVE_LAYOUT);
#undef CL_REGISTER_NATIVE_LAYOUT
}  // namespace cl

#endif  // CL_NATIVE_LAYOUT_REGISTRY_H
