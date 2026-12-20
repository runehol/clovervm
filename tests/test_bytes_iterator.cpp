#include "builtin_types/bytes.h"
#include "memory/native_layout_descriptor.h"
#include "memory/root.h"
#include "object_model/function.h"
#include "test_helpers.h"
#include <fstream>
#include <iterator>

using namespace cl;

TEST(HeavyBytesIterator, SemanticsSurviveEverySafepointReclamation)
{
    std::ifstream input("tests/python/bytes_iteration.py");
    ASSERT_TRUE(input);
    std::string source((std::istreambuf_iterator<char>(input)), {});
    std::wstring wide(source.begin(), source.end());
    test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context.run_file(wide.c_str()).is_exception_marker());
}

TEST(BytesIterator, DescriptorAndSourceSlotAreCompleteAndRewritable)
{
    test::VmTestContext context;
    auto thread = context.thread();
    ThreadState::ActivationScope activation(thread);
    const uint8_t payload[] = {255};
    TValue<Bytes> source(thread->make_object_value<Bytes>(std::span(payload)));
    TValue<Bytes> replacement(
        thread->make_object_value<Bytes>(std::span(payload)));
    TValue<BytesIterator> iterator(
        thread->make_object_value<BytesIterator>(source));
    const auto &references =
        native_layout_descriptor_for(NativeLayoutId::BytesIterator).references;
    EXPECT_EQ(ReferenceKind::StaticSpan, references.kind);
    EXPECT_EQ(Object::native_static_reference_count() + 2,
              references.static_reference_count);
    EXPECT_EQ(sizeof(BytesIterator), object_size_in_bytes(iterator.extract()));
    EXPECT_FALSE(references.has_custom_strong_slots);
    size_t source_slots = 0;
    visit_strong_reference_slots(
        iterator.extract(), [&](HeapReferenceSlot slot) {
            if(slot.load_pointer() == source.extract())
            {
                ++source_slots;
                slot.rewrite_pointer(replacement.extract());
            }
        });
    EXPECT_EQ(1u, source_slots);
    EXPECT_EQ(replacement, iterator.extract()->source.value().value());
    // Restore the original iterator source after simulated relocation.
    visit_strong_reference_slots(
        iterator.extract(), [&](HeapReferenceSlot slot) {
            if(slot.load_pointer() == replacement.extract())
                slot.rewrite_pointer(source.extract());
        });
}

TEST(BytesIterator, SourceSurvivesReclamationAndIsReleasedOnExhaustion)
{
    test::VmTestContext context;
    auto thread = context.thread();
    ThreadState::ActivationScope activation(thread);
    const uint8_t payload[] = {255};
    TValue<Bytes> source = thread->make_object_value<Bytes>(std::span(payload));
    StackRoot<TValue<BytesIterator>> iterator(
        thread, thread->make_object_value<BytesIterator>(source));
    ASSERT_TRUE(context.collect_at_safepoint());
    auto next_name =
        context.vm().get_or_create_interned_string_value(L"__next__");
    EXPECT_EQ(Value::from_smi(255),
              thread->call_clovervm_method(iterator.raw_value(), next_name));
    ASSERT_TRUE(iterator.extract()->source.value());
    {
        // Exception transport may safepoint after the iterator drops its edge.
        StackRoot<TValue<Bytes>> observer(
            thread, iterator.extract()->source.value().value());
        ASSERT_TRUE(
            thread->call_clovervm_method(iterator.raw_value(), next_name)
                .is_exception_marker());
        EXPECT_EQ(
            thread->class_for_native_layout(NativeLayoutId::StopIteration),
            thread->class_of_value(
                thread->pending_exception_object().raw_value()));
        thread->clear_pending_exception();
        EXPECT_FALSE(iterator.extract()->source.value());
    }
    ASSERT_TRUE(context.collect_at_safepoint());
    ASSERT_TRUE(thread->call_clovervm_method(iterator.raw_value(), next_name)
                    .is_exception_marker());
    thread->clear_pending_exception();
}

TEST(BytesIterator, InternalClassAndDirectReceiverValidation)
{
    test::VmTestContext context;
    auto thread = context.thread();
    ThreadState::ActivationScope activation(thread);
    ClassObject *cls =
        context.vm().class_for_native_layout(NativeLayoutId::BytesIterator);
    EXPECT_EQ(L"bytes_iterator",
              std::wstring(string_as_wchar_t(cls->get_name())));
    EXPECT_EQ(Value::not_present(),
              context.vm().global_builtins_module().extract()->get_own_property(
                  cls->get_name()));
    for(const wchar_t *name: {L"__iter__", L"__next__"})
    {
        Value method = cls->get_own_property(
            context.vm().get_or_create_interned_string_value(name));
        ASSERT_TRUE(has_native_layout<Function>(method));
        ASSERT_TRUE(
            thread
                ->call_clovervm_function(
                    TValue<Function>::from_value_assumed(method), Value::None())
                .is_exception_marker());
        EXPECT_EQ(thread->class_for_builtin_name(L"TypeError"),
                  thread->class_of_value(
                      thread->pending_exception_object().raw_value()));
        thread->clear_pending_exception();
    }
}
