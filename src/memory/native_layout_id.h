#ifndef CL_NATIVE_LAYOUT_ID_H
#define CL_NATIVE_LAYOUT_ID_H

#include <cstdint>

namespace cl
{
    enum class NativeLayoutId : uint8_t
    {
        Invalid = 0,

        BigInt,
        String,
        Bytes,
        BytesIterator,
        ByteArray,
        ByteArrayIterator,
        List,
        Tuple,
        Dict,
        SlotDict,
        Slice,
        IOBase,
        RawIOBase,
        BufferedIOBase,
        FileIO,
        Float,
        Function,
        EnumerateIterator,
        ZipIterator,
        RangeIterator,
        TupleIterator,
        StringIterator,
        ListIterator,
        DictKeysView,
        DictValuesView,
        DictItemsView,
        DictKeyIterator,
        DictValueIterator,
        DictItemIterator,
        ModuleObject,
        ModuleLoaderObject,
        ModuleSpecObject,
        CodeObject,
        JitCodeObject,
        ClassObject,
        Exception,
        StopIteration,
        OSError,
        Instance,
        Scope,
        Shape,
        ValidityCell,
        OverflowSlots,
        RawArrayBacking,
        ValueArrayBacking,
        DictBacking,
        WeakValidityCellArrayBacking,
        HandleChunk,
        Cell,
        TestOnly,
        Property,
        BoundMethod,
        StaticMethod,
        ClassMethod,

        RandomEngine,
        WeakReference,

        Count,
    };

}  // namespace cl

#endif  // CL_NATIVE_LAYOUT_ID_H
