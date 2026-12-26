#include "gc/evacuation_sources.h"

#include "memory/bump_heap.h"
#include "memory/heap_constants.h"
#include "memory/slab_allocator.h"
#include "memory/slab_pool.h"

#include <gtest/gtest.h>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <type_traits>
#include <vector>

using namespace cl;
using namespace cl::gc;

namespace
{
    // Disposable headers in test-owned raw storage.
    // Oversized reservations below exercise mappings, not layout admission.
    HeapObject *make_header(BumpHeap &space, HeapGenerationState generation,
                            size_t extent = sizeof(HeapObject))
    {
        auto *object = std::construct_at(
            reinterpret_cast<HeapObject *>(space.allocate(extent)),
            NativeLayoutId::TestOnly, uint32_t{0x1234beef});
        object->set_generation_state(generation);
        return object;
    }

    using HeaderBytes = std::array<std::byte, sizeof(HeapObject)>;

    void expect_disjoint_mappings(BumpHeap &left, BumpHeap &right)
    {
        left.visit_slabs([&](const SlabAllocator &left_slab) {
            uintptr_t left_begin =
                reinterpret_cast<uintptr_t>(left_slab.start());
            uintptr_t left_end = reinterpret_cast<uintptr_t>(left_slab.end());
            right.visit_slabs([&](const SlabAllocator &right_slab) {
                uintptr_t right_begin =
                    reinterpret_cast<uintptr_t>(right_slab.start());
                uintptr_t right_end =
                    reinterpret_cast<uintptr_t>(right_slab.end());
                EXPECT_TRUE(left_end <= right_begin || right_end <= left_begin);
            });
        });
    }
}  // namespace

static_assert(!std::is_copy_constructible_v<EvacuationSources>);
static_assert(!std::is_copy_assignable_v<EvacuationSources>);

TEST(GCEvacuationSources, ClearsAllSourceFlagsOnScopeExit)
{
    SlabPool pool;
    BumpHeap young(pool, value_collectible_ptr_tag);
    BumpHeap old(pool, value_collectible_ptr_tag);
    auto *small = make_header(young, HeapGenerationState::Young);
    auto *large =
        make_header(old, HeapGenerationState::Old, DefaultSlabSize + 1);
    std::array spaces{
        EvacuationSource{&young.space(), HeapGenerationState::Young},
        EvacuationSource{&old.space(), HeapGenerationState::Old}};
    {
        EvacuationSources selected(spaces);
        EXPECT_TRUE(selected.contains(small));
        EXPECT_TRUE(selected.contains(large));
        young.visit_slabs([](const SlabAllocator &slab) {
            EXPECT_EQ(EvacuationSourceKind::Young, slab.evacuation_source());
        });
        old.visit_slabs([](const SlabAllocator &slab) {
            EXPECT_EQ(EvacuationSourceKind::Old, slab.evacuation_source());
        });
    }
    for(auto *heap: {&young, &old})
        heap->visit_slabs([](const SlabAllocator &slab) {
            EXPECT_EQ(EvacuationSourceKind::None, slab.evacuation_source());
        });
}

TEST(GCEvacuationSources, MinorRoutingAppendsToExistingDestinations)
{
    SlabPool pool;
    BumpHeap nursery(pool, value_collectible_ptr_tag);
    BumpHeap old(pool, value_collectible_ptr_tag);
    BumpHeap non_moving(pool, value_collectible_ptr_tag);
    auto *existing_old = make_header(old, HeapGenerationState::Old);
    auto *existing_fixed = make_header(non_moving, HeapGenerationState::Old);
    existing_fixed->make_non_moving();
    HeaderBytes old_before = std::bit_cast<HeaderBytes>(*existing_old);
    HeaderBytes fixed_before = std::bit_cast<HeaderBytes>(*existing_fixed);
    std::array<HeapObject *, 4> inputs;
    for(auto &input: inputs)
    {
        input = make_header(nursery, HeapGenerationState::Young);
    }
    std::array spaces{
        EvacuationSource{&nursery.space(), HeapGenerationState::Young}};
    EvacuationSources selected(spaces);

    // Raw headers exercise routing and storage only, not copying or GC lifetime
    // authority. Alternate destinations and force both to grow new mappings.
    for(size_t index = 0; index < inputs.size(); ++index)
    {
        BumpHeap &destination = index % 2 == 0 ? old : non_moving;
        auto *copy = make_header(destination, HeapGenerationState::Old,
                                 DefaultSlabSize + 1);
        if(index % 2 != 0)
        {
            copy->make_non_moving();
        }
        inputs[index]->install_forwarding_target(copy);
        EXPECT_TRUE(selected.contains(inputs[index]));
        EXPECT_FALSE(selected.contains(copy));
        EXPECT_EQ(copy, inputs[index]->forwarding_target());
    }
    EXPECT_FALSE(selected.contains(existing_old));
    EXPECT_FALSE(selected.contains(existing_fixed));
    EXPECT_EQ(old_before, std::bit_cast<HeaderBytes>(*existing_old));
    EXPECT_EQ(fixed_before, std::bit_cast<HeaderBytes>(*existing_fixed));
    expect_disjoint_mappings(nursery, old);
    expect_disjoint_mappings(nursery, non_moving);
    expect_disjoint_mappings(old, non_moving);
}

TEST(GCEvacuationSources, FullRoutingRetainsFreshOldAndExistingNonMovingStorage)
{
    SlabPool pool;
    BumpHeap next_old(pool, value_collectible_ptr_tag);
    BumpHeap non_moving(pool, value_collectible_ptr_tag);
    auto *existing_fixed = make_header(non_moving, HeapGenerationState::Old);
    existing_fixed->make_non_moving();
    HeaderBytes fixed_before = std::bit_cast<HeaderBytes>(*existing_fixed);
    std::vector<HeapObject *> survivors;
    {
        BumpHeap nursery(pool, value_collectible_ptr_tag);
        BumpHeap previous_old(pool, value_collectible_ptr_tag);
        std::array inputs{
            make_header(nursery, HeapGenerationState::Young),
            make_header(previous_old, HeapGenerationState::Old),
            make_header(previous_old, HeapGenerationState::OldRemembered)};
        std::array spaces{
            EvacuationSource{&nursery.space(), HeapGenerationState::Young},
            EvacuationSource{&previous_old.space(), HeapGenerationState::Old}};
        EvacuationSources selected(spaces);
        for(HeapObject *input: inputs)
        {
            auto *ordinary = make_header(next_old, HeapGenerationState::Old,
                                         DefaultSlabSize + 1);
            auto *fixed = make_header(non_moving, HeapGenerationState::Old,
                                      DefaultSlabSize + 1);
            fixed->make_non_moving();
            survivors.push_back(ordinary);
            survivors.push_back(fixed);
            input->install_forwarding_target(ordinary);
            EXPECT_TRUE(selected.contains(input));
            EXPECT_FALSE(selected.contains(ordinary));
            EXPECT_FALSE(selected.contains(fixed));
        }
        for(BumpHeap *source: {&nursery, &previous_old})
        {
            expect_disjoint_mappings(*source, next_old);
            expect_disjoint_mappings(*source, non_moving);
        }
        expect_disjoint_mappings(next_old, non_moving);
    }
    for(HeapObject *survivor: survivors)
    {
        EXPECT_EQ(HeapGenerationState::Old, survivor->generation_state());
        EXPECT_EQ(uint32_t{0x1234beef}, survivor->property_slot_count());
    }
    EXPECT_EQ(fixed_before, std::bit_cast<HeaderBytes>(*existing_fixed));
    // Subsequent minor promotions append into the retained full destination.
    make_header(next_old, HeapGenerationState::Old);
    EXPECT_EQ(HeapGenerationState::Old, survivors.front()->generation_state());
}

TEST(GCEvacuationSources, EmptySelectionAndEmptySpaceContainNoObjects)
{
    SlabPool pool;
    BumpHeap empty(pool, value_collectible_ptr_tag);
    BumpHeap outside(pool, value_collectible_ptr_tag);
    HeapObject *object = make_header(outside, HeapGenerationState::Old);
    empty.release_slabs();
    {
        EvacuationSources no_sources(std::span<const EvacuationSource>{});
        EXPECT_FALSE(no_sources.contains(object));
    }
    std::array selected{
        EvacuationSource{&empty.space(), HeapGenerationState::Young}};
    EvacuationSources empty_source(selected);
    EXPECT_FALSE(empty_source.contains(object));
}

TEST(GCEvacuationSources, ContainsSelectedInputsButNotSameGenerationCopies)
{
    SlabPool pool;
    BumpHeap nursery(pool, value_collectible_ptr_tag);
    BumpHeap old(pool, value_collectible_ptr_tag);
    BumpHeap destination(pool, value_collectible_ptr_tag);
    BumpHeap stable(pool, value_collectible_ptr_tag);
    BumpHeap unselected(pool, value_collectible_ptr_tag);
    auto *young = make_header(nursery, HeapGenerationState::Young);
    auto *old_object = make_header(old, HeapGenerationState::Old);
    auto *remembered = make_header(old, HeapGenerationState::OldRemembered);
    auto *uncollected = make_header(unselected, HeapGenerationState::Old);
    auto *fixed = make_header(stable, HeapGenerationState::Old);
    fixed->make_non_moving();
    std::array young_spaces{
        EvacuationSource{&nursery.space(), HeapGenerationState::Young}};
    std::array full_spaces{
        EvacuationSource{&old.space(), HeapGenerationState::Old},
        EvacuationSource{&nursery.space(), HeapGenerationState::Young}};
    {
        EvacuationSources minor(young_spaces);
        EXPECT_TRUE(minor.contains(young));
        EXPECT_FALSE(minor.contains(old_object));
        EXPECT_FALSE(minor.contains(remembered));
    }
    EvacuationSources full(full_spaces);
    EXPECT_TRUE(full.contains(young));
    EXPECT_TRUE(full.contains(old_object));
    EXPECT_TRUE(full.contains(remembered));
    EXPECT_FALSE(full.contains(uncollected));
    EXPECT_FALSE(full.contains(fixed));

    // Destinations may grow after the source snapshot. Old, movable headers
    // alone cannot distinguish them from the selected old source objects.
    for(size_t idx = 0; idx < 3; ++idx)
    {
        auto *copy = make_header(destination, HeapGenerationState::Old,
                                 DefaultSlabSize + 1);
        EXPECT_FALSE(full.contains(copy));
    }
}

TEST(GCEvacuationSources, ForwardingPreservesContainmentWithoutReadingLayout)
{
    for(HeapGenerationState generation:
        {HeapGenerationState::Young, HeapGenerationState::Old,
         HeapGenerationState::OldRemembered})
    {
        SlabPool pool;
        BumpHeap source(pool, value_collectible_ptr_tag);
        BumpHeap destination(pool, value_collectible_ptr_tag);
        auto *original = make_header(source, generation);
        auto *copy = make_header(destination, HeapGenerationState::Old);
        auto *fixed_copy = make_header(destination, HeapGenerationState::Old);
        fixed_copy->make_non_moving();
        auto *second = make_header(source, generation);
        std::array spaces{EvacuationSource{
            &source.space(), generation == HeapGenerationState::Young
                                 ? HeapGenerationState::Young
                                 : HeapGenerationState::Old}};
        EvacuationSources selected(spaces);
        HeaderBytes before = std::bit_cast<HeaderBytes>(*original);
        EXPECT_TRUE(selected.contains(original));
        EXPECT_EQ(before, std::bit_cast<HeaderBytes>(*original));

        original->install_forwarding_target(copy);
        second->install_forwarding_target(fixed_copy);
        HeaderBytes forwarded = std::bit_cast<HeaderBytes>(*original);
        EXPECT_TRUE(selected.contains(original));
        EXPECT_TRUE(selected.contains(second));
        EXPECT_FALSE(selected.contains(copy));
        EXPECT_FALSE(selected.contains(fixed_copy));
        EXPECT_EQ(copy, original->forwarding_target());
        EXPECT_EQ(fixed_copy, second->forwarding_target());
        EXPECT_EQ(generation, original->generation_state());
        EXPECT_EQ(forwarded, std::bit_cast<HeaderBytes>(*original));
    }
}

TEST(GCEvacuationSources, FindsEveryMappingAcrossSlabGrowthAndLargeReservations)
{
    SlabPool pool;
    BumpHeap source(pool, value_collectible_ptr_tag);
    std::vector<HeapObject *> objects;
    for(size_t idx = 0; idx < 16; ++idx)
    {
        objects.push_back(make_header(source, HeapGenerationState::Young,
                                      DefaultSlabSize + idx * 32));
    }
    std::array spaces{
        EvacuationSource{&source.space(), HeapGenerationState::Young}};
    EvacuationSources selected(spaces);
    for(HeapObject *object: objects)
    {
        EXPECT_TRUE(selected.contains(object));
    }
}

TEST(GCEvacuationSources, FindsObjectsOnLaterPagesOfTheSameSlab)
{
    SlabPool pool;
    BumpHeap source(pool, value_collectible_ptr_tag);
    auto *first = make_header(source, HeapGenerationState::Young);
    (void)source.allocate(SlabLookupGranuleSize);
    auto *later = make_header(source, HeapGenerationState::Young);

    size_t slab_count = 0;
    source.visit_slabs([&](const SlabAllocator &) { ++slab_count; });
    ASSERT_EQ(slab_count, 1u);
    ASSERT_NE(reinterpret_cast<uintptr_t>(first) >> SlabLookupGranuleShift,
              reinterpret_cast<uintptr_t>(later) >> SlabLookupGranuleShift);

    std::array spaces{
        EvacuationSource{&source.space(), HeapGenerationState::Young}};
    EvacuationSources selected(spaces);
    EXPECT_TRUE(selected.contains(first));
    EXPECT_TRUE(selected.contains(later));
}

TEST(GCEvacuationSourcesDeathTest, RejectsNullSpaceAndInvalidSpaceGeneration)
{
    SlabPool pool;
    BumpHeap space(pool, value_collectible_ptr_tag);
    std::array null_space{
        EvacuationSource{nullptr, HeapGenerationState::Young}};
    EXPECT_DEATH((void)EvacuationSources(null_space), "must not be null");
    std::array invalid{
        EvacuationSource{&space.space(), HeapGenerationState::OldRemembered}};
    EXPECT_DEATH((void)EvacuationSources(invalid), "must be Young or Old");
}

TEST(GCEvacuationSourcesDeathTest, RejectsOverlappingSelections)
{
    SlabPool pool;
    BumpHeap space(pool, value_collectible_ptr_tag);
    make_header(space, HeapGenerationState::Young);
    std::array duplicate{
        EvacuationSource{&space.space(), HeapGenerationState::Young},
        EvacuationSource{&space.space(), HeapGenerationState::Young}};
    EXPECT_DEATH((void)EvacuationSources(duplicate), "mappings overlap");
}

TEST(GCEvacuationSourcesDeathTest,
     NeverSkipsNonMovingObjectInsideSelectedStorage)
{
    SlabPool pool;
    BumpHeap space(pool, value_collectible_ptr_tag);
    auto *object = make_header(space, HeapGenerationState::Young);
    object->make_non_moving();
    std::array spaces{
        EvacuationSource{&space.space(), HeapGenerationState::Young}};
    EvacuationSources selected(spaces);
    EXPECT_DEATH((void)selected.contains(object), "non-moving object");
}

TEST(GCEvacuationSourcesDeathTest,
     RejectsGenerationMismatchInsideSelectedStorage)
{
    SlabPool pool;
    BumpHeap space(pool, value_collectible_ptr_tag);
    auto *young = make_header(space, HeapGenerationState::Young);
    auto *old = make_header(space, HeapGenerationState::Old);
    auto *remembered = make_header(space, HeapGenerationState::OldRemembered);
    std::array young_spaces{
        EvacuationSource{&space.space(), HeapGenerationState::Young}};
    std::array old_spaces{
        EvacuationSource{&space.space(), HeapGenerationState::Old}};
    {
        EvacuationSources old_selection(old_spaces);
        EXPECT_DEATH((void)old_selection.contains(young),
                     "generation does not match");
    }
    EvacuationSources young_selection(young_spaces);
    EXPECT_DEATH((void)young_selection.contains(old),
                 "generation does not match");
    EXPECT_DEATH((void)young_selection.contains(remembered),
                 "generation does not match");
}
