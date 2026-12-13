#ifndef CL_NATIVE_LAYOUT_REGISTRY_H
#define CL_NATIVE_LAYOUT_REGISTRY_H

#include <cstdint>

#define CL_NATIVE_LAYOUT_REGISTRY(V)                                           \
    V(BigInt, Stable);                                                         \
    V(ByteArray, Stable);                                                      \
    V(ByteArrayIterator, Stable);                                              \
    V(Bytes, Stable);                                                          \
    V(BytesIterator, Stable);                                                  \
    V(List, Stable);                                                           \
    V(Tuple, Stable);                                                          \
    V(EnumerateIterator, Stable);                                              \
    V(ZipIterator, Stable);                                                    \
    V(RangeIterator, Stable);                                                  \
    V(StringIterator, Stable);                                                 \
    V(TupleIterator, Stable);                                                  \
    V(ListIterator, Stable);                                                   \
    V(DictKeysView, Stable);                                                   \
    V(DictValuesView, Stable);                                                 \
    V(DictItemsView, Stable);                                                  \
    V(DictKeyIterator, Stable);                                                \
    V(DictValueIterator, Stable);                                              \
    V(DictItemIterator, Stable);                                               \
    V(ModuleObject, Stable);                                                   \
    V(ModuleLoaderObject, Stable);                                             \
    V(ModuleSpecObject, Stable);                                               \
    V(ExceptionObject, Stable);                                                \
    V(StopIterationObject, Stable);                                            \
    V(OSErrorObject, Stable);                                                  \
    V(Float, Stable);                                                          \
    V(Cell, Stable);                                                           \
    V(Function, Stable);                                                       \
    V(Dict, Stable);                                                           \
    V(SlotDict, Stable);                                                       \
    V(IOBaseObject, Stable);                                                   \
    V(BufferedIOBaseObject, Stable);                                           \
    V(RawIOBaseObject, Stable);                                                \
    V(FileIOObject, Stable);                                                   \
    V(Slice, Stable);                                                          \
    V(Property, Stable);                                                       \
    V(BoundMethod, Stable);                                                    \
    V(StaticMethod, Stable);                                                   \
    V(ClassMethod, Stable);                                                    \
    V(String, Stable);                                                         \
    V(Instance, Stable);                                                       \
    V(CodeObject, Stable);                                                     \
    V(jit::JitCodeObject, Stable);                                             \
    V(ValidityCell, Stable);                                                   \
    V(Scope, Stable);                                                          \
    V(Shape, Stable);                                                          \
    V(OverflowSlots, Stable);                                                  \
    V(RawArrayBacking, Stable);                                                \
    V(ValueArrayBacking, Stable);                                              \
    V(HeapPtrArrayBacking, Stable);                                            \
    V(HandleChunk, Stable);                                                    \
    V(RandomEngine, Stable);                                                   \
    V(ClassObject, Stable);

namespace cl
{
    namespace jit
    {
        class JitCodeObject;
    }

    enum class Mobility : uint8_t
    {
        Stable,
        Movable,
    };

    template <typename T> struct LayoutMobility;

    // Keep every layout stable until full evacuation and retirement are wired.
    // Declare the concrete classes here so allocation needs no layout
    // definitions.
#define CL_DECLARE_LAYOUT_MOBILITY(type, policy)                               \
    template <> struct LayoutMobility<class type>                              \
    {                                                                          \
        static constexpr Mobility value = Mobility::policy;                    \
        static_assert(value == Mobility::Stable);                              \
    }
    CL_NATIVE_LAYOUT_REGISTRY(CL_DECLARE_LAYOUT_MOBILITY);
#undef CL_DECLARE_LAYOUT_MOBILITY
}  // namespace cl

#endif  // CL_NATIVE_LAYOUT_REGISTRY_H
