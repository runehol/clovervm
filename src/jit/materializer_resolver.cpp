#include "jit/materializer_resolver.h"

#include "jit/transfer_storage.h"

#include <algorithm>
#include <cassert>
#include <span>
#include <variant>

namespace cl::jit::materializer
{
    namespace
    {
        struct Saved
        {
        };
        using PendingSource = std::variant<PhysicalLocation, Saved>;

        struct PendingAssignment
        {
            AllocationType type;
            PhysicalLocation destination;
            PendingSource source;
            bool ready;

            Storage destination_storage() const
            {
                return storage(type, destination);
            }

            bool reads(const Storage &key) const
            {
                const PhysicalLocation *loc =
                    std::get_if<PhysicalLocation>(&source);
                return loc && storage(type, *loc) == key;
            }
        };

        const PendingAssignment *
        find_reader(std::span<const PendingAssignment> pending,
                    const Storage &key)
        {
            for(const PendingAssignment &a: pending)
            {
                if(a.reads(key))
                {
                    return &a;
                }
            }
            return nullptr;
        }

        enum class Priority
        {
            Register,
            Store,
            StackToStack,
            Blocked,
        };

        Priority priority(const PendingAssignment &a)
        {
            if(!a.ready)
            {
                return Priority::Blocked;
            }
            if(a.destination.is_register())
            {
                return Priority::Register;
            }
            const PhysicalLocation *src =
                std::get_if<PhysicalLocation>(&a.source);
            return src && src->is_stack() ? Priority::StackToStack
                                          : Priority::Store;
        }

        void emit(Copies &copies, const PendingAssignment &a)
        {
            const PhysicalLocation *src =
                std::get_if<PhysicalLocation>(&a.source);
            if(src && src->is_stack())
            {
                if(a.destination.is_register())
                {
                    copies.push_back(
                        {a.type, LoadStack{a.destination.reg(), src->stack()}});
                    return;
                }
                copies.push_back({a.type, LoadStack{ScratchRegister::Temporary,
                                                    src->stack()}});
                copies.push_back(
                    {a.type, StoreStack{a.destination.stack(),
                                        ScratchRegister::Temporary}});
                return;
            }

            const AnyRegister reg = src ? AnyRegister{src->reg()}
                                        : AnyRegister{ScratchRegister::Saved};
            if(a.destination.is_register())
            {
                copies.push_back({a.type, Mov{a.destination.reg(), reg}});
            }
            else
            {
                copies.push_back(
                    {a.type, StoreStack{a.destination.stack(), reg}});
            }
        }

        void redirect(std::span<PendingAssignment> pending, AllocationType type,
                      const Storage &key, PendingSource replacement)
        {
            for(PendingAssignment &a: pending)
            {
                if(a.type == type && a.reads(key))
                {
                    a.source = replacement;
                }
            }
        }

        void break_cycle(std::span<PendingAssignment> rest, const Storage &key,
                         Copies &copies)
        {
            assert(std::ranges::none_of(rest, [](const PendingAssignment &a) {
                return std::holds_alternative<Saved>(a.source);
            }));
            // The reader names the incoming value, including its width and
            // stack kind. The writer may use a different type or alias.
            const PendingAssignment *reader = find_reader(rest, key);
            assert(reader);
            const AllocationType type = reader->type;
            const PhysicalLocation src =
                std::get<PhysicalLocation>(reader->source);
            if(src.is_register())
            {
                copies.push_back(
                    {type, Mov{ScratchRegister::Saved, src.reg()}});
            }
            else
            {
                copies.push_back(
                    {type, LoadStack{ScratchRegister::Saved, src.stack()}});
            }
            redirect(rest, type, key, Saved{});
        }

        void step(std::vector<PendingAssignment> &pending, Copies &copies)
        {
            // Stable selection and removal preserve first-destination ties.
            auto selected = std::ranges::min_element(pending, {}, priority);
            const PendingAssignment a = *selected;
            pending.erase(selected);

            const PhysicalLocation *src =
                std::get_if<PhysicalLocation>(&a.source);
            if(!a.ready)
            {
                assert(src);
                break_cycle(pending, a.destination_storage(), copies);
            }
            else if(a.destination.is_register() && src && src->is_stack())
            {
                redirect(pending, a.type, storage(a.type, *src), a.destination);
            }
            emit(copies, a);

            // After substitution only the consumed source can lose its last
            // reader.
            if(src)
            {
                const Storage key = storage(a.type, *src);
                if(!find_reader(pending, key))
                {
                    auto writer = std::ranges::find(
                        pending, key, &PendingAssignment::destination_storage);
                    if(writer != pending.end())
                    {
                        writer->ready = true;
                    }
                }
            }
        }
    }  // namespace

    Copies lower_transfers(const TransferSequence &phases)
    {
        const std::vector<Transfer> normalized = compose_transfers(phases);
        std::vector<PendingAssignment> pending;
        pending.reserve(normalized.size());
        for(const Transfer &transfer: normalized)
        {
            pending.push_back(
                {transfer.type, transfer.destination, transfer.source, false});
        }
        for(PendingAssignment &a: pending)
        {
            a.ready = !find_reader(pending, a.destination_storage());
        }

        Copies copies;
        copies.reserve(pending.size());
        while(!pending.empty())
        {
            step(pending, copies);
            assert(
                std::ranges::all_of(pending, [&](const PendingAssignment &a) {
                    return a.ready ==
                           !find_reader(pending, a.destination_storage());
                }));
        }
        return copies;
    }
}  // namespace cl::jit::materializer
