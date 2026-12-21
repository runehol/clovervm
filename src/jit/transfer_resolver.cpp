#include "jit/transfer_resolver.h"

#include "jit/transfer_composition.h"

#include <algorithm>
#include <cassert>
#include <optional>
#include <span>

namespace cl::jit
{
    namespace
    {
        using AnyLocation = std::variant<PhysicalLocation, ScratchRegister>;

        struct PendingAssignment
        {
            PhysicalLocation destination;
            AnyLocation source;
            bool ready;
        };

        struct Save
        {
            PhysicalLocation source;
        };

        struct ReuseLoad
        {
            StackLocation source;
            PhysicalRegister destination;
        };

        using Substitution = std::variant<Save, ReuseLoad>;

        bool has_reader(std::span<const PendingAssignment> pending,
                        const AnyLocation &location)
        {
            return std::ranges::find(pending, location,
                                     &PendingAssignment::source) !=
                   pending.end();
        }

        enum class Priority
        {
            Register,
            Store,
            StackToStack,
            Blocked,
        };

        Priority priority(const PendingAssignment &assignment)
        {
            if(!assignment.ready)
            {
                return Priority::Blocked;
            }
            if(assignment.destination.is_register())
            {
                return Priority::Register;
            }
            auto *source = std::get_if<PhysicalLocation>(&assignment.source);
            return source && source->is_stack() ? Priority::StackToStack
                                                : Priority::Store;
        }

        void emit_register_copy(std::vector<InsertedCopy> &copies,
                                AnyRegister destination,
                                const AnyLocation &source)
        {
            if(auto *scratch = std::get_if<ScratchRegister>(&source))
            {
                copies.emplace_back(Mov{destination, *scratch});
                return;
            }
            PhysicalLocation location = std::get<PhysicalLocation>(source);
            if(location.is_register())
            {
                copies.emplace_back(Mov{destination, location.reg()});
            }
            else
            {
                copies.emplace_back(LoadStack{destination, location.stack()});
            }
        }

        void emit(std::vector<InsertedCopy> &copies,
                  const PendingAssignment &assignment)
        {
            PhysicalLocation destination = assignment.destination;
            if(destination.is_register())
            {
                emit_register_copy(copies, destination.reg(),
                                   assignment.source);
                return;
            }

            if(auto *scratch = std::get_if<ScratchRegister>(&assignment.source))
            {
                copies.emplace_back(StoreStack{destination.stack(), *scratch});
                return;
            }
            PhysicalLocation source =
                std::get<PhysicalLocation>(assignment.source);
            if(source.is_register())
            {
                copies.emplace_back(
                    StoreStack{destination.stack(), source.reg()});
                return;
            }
            copies.emplace_back(
                LoadStack{ScratchRegister::Temporary, source.stack()});
            copies.emplace_back(
                StoreStack{destination.stack(), ScratchRegister::Temporary});
        }

        std::optional<Substitution>
        substitution(const PendingAssignment &assignment)
        {
            // A cycle-breaking load must preserve the old destination.
            if(!assignment.ready)
            {
                return Save{assignment.destination};
            }
            auto *source = std::get_if<PhysicalLocation>(&assignment.source);
            if(assignment.destination.is_register() && source &&
               source->is_stack())
            {
                return ReuseLoad{source->stack(), assignment.destination.reg()};
            }
            return std::nullopt;
        }

        void redirect(std::span<PendingAssignment> pending,
                      const Substitution &sub)
        {
            auto replace = [&](AnyLocation source, AnyLocation replacement) {
                for(auto &assignment: pending)
                {
                    if(assignment.source == source)
                    {
                        assignment.source = replacement;
                    }
                }
            };
            if(auto *save = std::get_if<Save>(&sub))
            {
                replace(save->source, ScratchRegister::Saved);
                return;
            }
            const auto &load = std::get<ReuseLoad>(sub);
            replace(PhysicalLocation::stack(load.source),
                    PhysicalLocation::reg(load.destination));
        }

        void step(std::vector<PendingAssignment> &pending,
                  std::vector<InsertedCopy> &copies)
        {
            // First minimum and stable removal preserve Lean's tie breaking.
            auto selected = std::ranges::min_element(pending, {}, priority);
            PendingAssignment assignment = *selected;
            if(!assignment.ready)
            {
                assert(!has_reader(pending, ScratchRegister::Saved));
                emit_register_copy(copies, ScratchRegister::Saved,
                                   assignment.destination);
            }
            emit(copies, assignment);
            pending.erase(selected);
            if(auto sub = substitution(assignment))
            {
                redirect(pending, *sub);
            }

            // Only the writer of the consumed source can become ready.
            auto *source = std::get_if<PhysicalLocation>(&assignment.source);
            if(source && !has_reader(pending, assignment.source))
            {
                auto writer = std::ranges::find(
                    pending, *source, &PendingAssignment::destination);
                if(writer != pending.end())
                {
                    writer->ready = true;
                }
            }
        }

        std::vector<InsertedCopy> resolve(ParallelTransfer normalized)
        {
            std::vector<PendingAssignment> pending;
            pending.reserve(normalized.size());
            for(const Transfer &transfer: normalized)
            {
                pending.push_back(
                    {transfer.destination, transfer.source, false});
            }
            for(auto &assignment: pending)
            {
                assignment.ready = !has_reader(pending, assignment.destination);
            }

            std::vector<InsertedCopy> copies;
            copies.reserve(pending.size());
            while(!pending.empty())
            {
                step(pending, copies);
                assert(std::ranges::all_of(
                    pending, [&](const PendingAssignment &a) {
                        return a.ready == !has_reader(pending, a.destination);
                    }));
            }
            return copies;
        }
    }  // namespace

    Copies lower_transfers(const TransferSequence &phases)
    {
#ifndef NDEBUG
        for(ParallelTransfer phase: phases)
        {
            for(const Transfer &transfer: phase)
            {
                assert(transfer.register_class < RegisterClass::Count);
                assert(transfer.source.is_stack() ||
                       transfer.source.reg().register_class() ==
                           transfer.register_class);
                assert(transfer.destination.is_stack() ||
                       transfer.destination.reg().register_class() ==
                           transfer.register_class);
            }
        }
#endif
        return {resolve(compose_transfers(RegisterClass::GPR, phases)),
                resolve(compose_transfers(RegisterClass::SIMD, phases))};
    }
}  // namespace cl::jit
