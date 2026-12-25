#include "jit/allocation/probe_order.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstddef>
#include <span>

namespace cl::jit::allocation
{
    namespace
    {
        bool prefer_slot(const PlacementPreference &a,
                         const PlacementPreference &b)
        {
            if(a.benefit != b.benefit)
                return a.benefit > b.benefit;
            // Spill offsets strictly decrease with slot ID.
            return a.location.stack().byte_offset() >
                   b.location.stack().byte_offset();
        }

        std::optional<PhysicalLocation>
        next_unpreferred_slot(const SpillRegion &spills, AllocationType type,
                              const PlacementPreferences &preferred,
                              size_t &slot)
        {
            while(slot < spills.count(type))
            {
                const auto location = spills.slot(type, slot++);
                if(std::ranges::find(preferred, location,
                                     &PlacementPreference::location) ==
                   preferred.end())
                    return location;
            }
            return std::nullopt;
        }
    }  // namespace

    SpillProbeOrder::SpillProbeOrder(PlacementPreferences &preferences,
                                     AllocationType type,
                                     const SpillRegion &spills)
        : preferred_(preferences), type_(type), spills_(spills)
    {
        const auto rejected = std::ranges::remove_if(
            preferences, [&](const PlacementPreference &entry) {
                return entry.benefit == 0 || entry.location.is_register() ||
                       !spills.contains(type, entry.location.stack());
            });
        preferences.erase(rejected.begin(), rejected.end());
        std::ranges::sort(preferences, prefer_slot);
    }

    std::optional<PhysicalLocation> SpillProbeOrder::next()
    {
        if(candidate_ < preferred_.size())
            return preferred_[candidate_++].location;
        return next_unpreferred_slot(spills_, type_, preferred_, slot_);
    }

    void ProbeOrder::build(const RegisterClassDefinition &registers,
                           const OccupancyTable &occupancy,
                           const PlacementPreferences &preferences,
                           uint64_t rotation_counter, AllocationGroup group,
                           AllocationType type, const SpillRegion &spills)
    {
        assert(registers.register_class() == register_class(type));
        candidate_ = slot_ = 0;
        preferred_.clear();
        ordinary_.clear();
        unused_preserved_.clear();
        spill_type_.reset();
        if(group == AllocationGroup::Deferred)
            spill_type_ = type;

        RegisterSet positive;
        for(const PlacementPreference &entry: preferences)
        {
            if(entry.benefit == 0)
                continue;
            if(entry.location.is_register())
            {
                const PhysicalRegister reg = entry.location.reg();
                if(!registers.members().contains(reg))
                    continue;
                positive.insert(reg);
            }
            else if(!spill_type_ ||
                    !spills.contains(type, entry.location.stack()))
                continue;
            preferred_.push_back(entry);
        }

        // Only positive registers need a tie-break index.
        std::array<uint8_t, PhysicalRegister::MaxRegistersPerClass> rank;
        const auto &pool = registers.allocation_order();
        for(size_t i = 0; i < pool.size(); ++i)
        {
            const PhysicalRegister reg = pool[i];
            if(positive.contains(reg))
                rank[reg.number()] = static_cast<uint8_t>(i);
            else if(registers.requires_preservation().contains(reg) &&
                    occupancy.lookup(PhysicalLocation::reg(reg)).empty())
                unused_preserved_.push_back(reg);
            else
                ordinary_.push_back(reg);
        }

        std::ranges::sort(preferred_, [&](const PlacementPreference &a,
                                          const PlacementPreference &b) {
            if(a.benefit != b.benefit)
                return a.benefit > b.benefit;
            if(a.location.is_register() != b.location.is_register())
                return a.location.is_register();
            if(a.location.is_register())
                return rank[a.location.reg().number()] <
                       rank[b.location.reg().number()];
            return prefer_slot(a, b);
        });

        const auto rotate = [rotation_counter](auto tied) {
            if(tied.size() > 1)
                std::ranges::rotate(tied, tied.begin() +
                                              rotation_counter % tied.size());
        };
        for(size_t begin = 0; begin < preferred_.size();)
        {
            if(!preferred_[begin].location.is_register())
            {
                ++begin;
                continue;
            }
            size_t end = begin + 1;
            while(end < preferred_.size() &&
                  preferred_[end].location.is_register() &&
                  preferred_[end].benefit == preferred_[begin].benefit)
                ++end;
            rotate(std::span(preferred_).subspan(begin, end - begin));
            begin = end;
        }
        rotate(std::span(ordinary_));
        rotate(std::span(unused_preserved_));
    }

    std::optional<PhysicalLocation> ProbeOrder::next(const SpillRegion &spills)
    {
        if(candidate_ < preferred_.size())
            return preferred_[candidate_++].location;
        const size_t ordinary = candidate_ - preferred_.size();
        if(ordinary < ordinary_.size())
        {
            ++candidate_;
            return PhysicalLocation::reg(ordinary_[ordinary]);
        }
        if(spill_type_)
        {
            if(const auto location = next_unpreferred_slot(spills, *spill_type_,
                                                           preferred_, slot_))
                return location;
            spill_type_.reset();
        }
        const size_t preserved = ordinary - ordinary_.size();
        if(preserved == unused_preserved_.size())
            return std::nullopt;
        ++candidate_;
        return PhysicalLocation::reg(unused_preserved_[preserved]);
    }
}  // namespace cl::jit::allocation
