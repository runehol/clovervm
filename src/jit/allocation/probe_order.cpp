#include "jit/allocation/probe_order.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <span>

namespace cl::jit::allocation
{
    void build_register_probe_order(const RegisterClassDefinition &registers,
                                    const OccupancyTable &occupancy,
                                    const PlacementPreferences &preferences,
                                    uint64_t rotation_counter,
                                    RegisterProbeOrder &order)
    {
        // Only read benefits for marked registers. The common empty case
        // requires no initialization of the benefit table.
        constexpr size_t limit = PhysicalRegister::MaxRegistersPerClass;
        std::array<uint64_t, limit> benefits;
        RegisterSet positive;
        for(const PlacementPreference &entry: preferences)
        {
            if(!entry.location.is_register() || entry.benefit == 0)
                continue;
            const PhysicalRegister reg = entry.location.reg();
            if(!registers.members().contains(reg))
                continue;
            positive.insert(reg);
            benefits[reg.number()] = entry.benefit;
        }

        // Indices preserve backend order even for non-numeric register lists.
        using Group = absl::InlinedVector<uint8_t, limit>;
        Group preferred, ordinary, unused_preserved;
        const auto &pool = registers.allocation_order();
        for(size_t i = 0; i < pool.size(); ++i)
        {
            const auto index = static_cast<uint8_t>(i);
            const PhysicalRegister reg = pool[i];
            if(positive.contains(reg))
                preferred.push_back(index);
            else if(registers.requires_preservation().contains(reg) &&
                    occupancy.lookup(PhysicalLocation::reg(reg)).empty())
                unused_preserved.push_back(index);
            else
                ordinary.push_back(index);
        }

        order.clear();
        order.reserve(pool.size());
        const auto append = [&](std::span<const uint8_t> group) {
            if(group.empty())
                return;
            const size_t start = rotation_counter % group.size();
            for(uint8_t i: group.subspan(start))
                order.push_back(pool[i]);
            for(uint8_t i: group.first(start))
                order.push_back(pool[i]);
        };

        const auto benefit = [&](uint8_t i) {
            return benefits[pool[i].number()];
        };
        std::ranges::sort(preferred, [&](uint8_t a, uint8_t b) {
            if(benefit(a) != benefit(b))
                return benefit(a) > benefit(b);
            return a < b;
        });
        for(size_t begin = 0; begin < preferred.size();)
        {
            size_t end = begin + 1;
            while(end < preferred.size() &&
                  benefit(preferred[begin]) == benefit(preferred[end]))
                ++end;
            append(std::span(preferred).subspan(begin, end - begin));
            begin = end;
        }
        append(ordinary);
        append(unused_preserved);
    }
}  // namespace cl::jit::allocation
