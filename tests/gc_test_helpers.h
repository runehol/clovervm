#ifndef CL_GC_TEST_HELPERS_H
#define CL_GC_TEST_HELPERS_H

#include "builtin_types/module_object.h"
#include "bytecode/code_object.h"
#include "gc/clover_heap_adapter.h"
#include "runtime/thread_state.h"
#include "runtime/virtual_machine.h"

namespace cl::test
{
    // A distinct stable object with no incoming roots of its own.
    inline TValue<CodeObject> make_stable_test_code(ThreadState &thread)
    {
        auto &vm = *thread.get_machine();
        return thread.make_object_value<CodeObject>(
            nullptr,
            TValue<ModuleObject>::from_oop(
                vm.global_builtins_module().extract()),
            nullptr, vm.get_or_create_interned_string_value(L"<gc-test>"));
    }

    // Inspect the source only while the trace observer still has both heaps.
    inline HeapObject *trace_survivor(const gc::CloverHeapAdapter &marks,
                                      HeapObject *source)
    {
        if(auto *copy = marks.forwarded_to(source))
            return copy;
        return marks.is_marked(source) ? source : nullptr;
    }
}  // namespace cl::test

#endif  // CL_GC_TEST_HELPERS_H
