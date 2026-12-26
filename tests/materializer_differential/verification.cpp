#include "verification.h"

#include "format.h"

#include <algorithm>
#include <stdexcept>
#include <variant>

namespace cl::jit::differential
{
    namespace
    {
        Storage lookup(const std::vector<Origin> &origins,
                       const Storage &location)
        {
            auto it =
                std::ranges::find(origins, location, &Origin::destination);
            return it == origins.end() ? location : it->source;
        }

        // The shared differential format only supports 64-bit copies.
        AllocationType copy_type(PhysicalRegister reg)
        {
            return reg.register_class() == RegisterClass::GPR
                       ? AllocationType::GPR64Raw
                       : AllocationType::SIMD64;
        }

        void require(Summary &summary, const Storage &source,
                     AllocationType type)
        {
            auto &requirements = summary.requirements;
            auto it =
                std::ranges::find(requirements, source, &Requirement::source);
            if(it == requirements.end())
                requirements.push_back({source, type});
            else if(it->type != type)
                throw FormatError("inconsistent allocation types in sequence");
        }

        void write(std::vector<Origin> &origins, const Origin &update)
        {
            auto it = std::ranges::find(origins, update.destination,
                                        &Origin::destination);
            if(update.destination == update.source)
            {
                if(it != origins.end())
                    origins.erase(it);
            }
            else if(it == origins.end())
                origins.push_back(update);
            else
                it->source = update.source;
        }
    }  // namespace

    Storage Summary::origin(const Storage &location) const
    {
        return lookup(origins, location);
    }

    Summary summarize(const Sequence &first, const Sequence &second)
    {
        Summary summary;
        std::vector<Origin> writes;
        std::vector<Storage> cells;
        auto check = [&](const Storage &location) {
            if(!std::holds_alternative<StackExtent>(location))
                return;
            for(const Storage &cell: cells)
            {
                if(location == cell)
                    return;
                if(interferes(location, cell))
                    throw FormatError("partially overlapping stack accesses");
            }
            cells.push_back(location);
        };
        for(const Sequence *part: {&first, &second})
        {
            for(const Phase &phase: *part)
            {
                // All reads see the same pre-phase origins. Every copy of an
                // incoming value must agree on its allocation type.
                writes.clear();
                for(const Transfer &transfer: phase)
                {
                    const Storage src = storage(transfer.type, transfer.source);
                    const Storage dst =
                        storage(transfer.type, transfer.destination);
                    check(src);
                    check(dst);
                    const Storage source = summary.origin(src);
                    require(summary, source, transfer.type);
                    writes.push_back({dst, source});
                }
                for(const Origin &update: writes)
                    write(summary.origins, update);
            }
        }
        return summary;
    }

    void JointVerifier::move(PhysicalRegister dst, PhysicalRegister src)
    {
        if(dst.register_class() != src.register_class())
            throw std::runtime_error("cross-class register move");
        copy(copy_type(src), dst, src);
    }

    void JointVerifier::load(PhysicalRegister dst, StackLocation src)
    {
        const AllocationType type = copy_type(dst);
        copy(type, dst, storage(type, PhysicalLocation::stack(src)));
    }

    void JointVerifier::store(StackLocation dst, PhysicalRegister src)
    {
        const AllocationType type = copy_type(src);
        copy(type, storage(type, PhysicalLocation::stack(dst)), src);
    }

    void JointVerifier::copy(AllocationType type, const Storage &dst,
                             const Storage &src)
    {
        // Lean's requiredInputs restricts reads to incoming values that
        // supply a changed destination. Scratch has no incoming value.
        const Storage origin = lookup(origins_, src);
        if(std::ranges::find(input_.origins, origin, &Origin::source) ==
           input_.origins.end())
            throw std::runtime_error(
                "copy reads an unnecessary or undefined input");
        auto requirement = std::ranges::find(input_.requirements, origin,
                                             &Requirement::source);
        if(requirement == input_.requirements.end() ||
           requirement->type != type)
            throw std::runtime_error(
                "copy reads an incompatible allocation type");

        const ScratchPair pair = scratch_for(scratch_, type);
        const PhysicalRegister *reg = std::get_if<PhysicalRegister>(&dst);
        if(!reg || (*reg != pair.saved && *reg != pair.temporary))
            ++program_writes_;
        write(origins_, {dst, origin});
    }

    void JointVerifier::finish() const
    {
        for(const Origin &expected: input_.origins)
            if(lookup(origins_, expected.destination) != expected.source)
                throw std::runtime_error("incorrect copy origin");

        // Each changed destination already accounts for at least one write.
        // Equality excludes additional writes, even if they cancel.
        if(program_writes_ != input_.origins.size())
            throw std::runtime_error("extra program writes");
    }
}  // namespace cl::jit::differential
