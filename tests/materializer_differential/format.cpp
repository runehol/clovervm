#include "format.h"

#include <absl/container/flat_hash_set.h>
#include <nlohmann/json.hpp>

#include <charconv>
#include <cstddef>
#include <initializer_list>
#include <map>
#include <set>
#include <string>
#include <system_error>
#include <utility>

namespace cl::jit::differential
{
    namespace
    {
        using Json = nlohmann::json;

        void fields(const Json &value,
                    std::initializer_list<const char *> names)
        {
            if(!value.is_object())
                throw FormatError("expected object");
            for(auto name: names)
                if(!value.contains(name))
                    throw FormatError(std::string("missing field: ") + name);
            if(value.size() != names.size())
                throw FormatError("unexpected field");
        }

        const Json &array(const Json &value)
        {
            if(!value.is_array())
                throw FormatError("expected array");
            return value;
        }

        uint64_t natural(const Json &value)
        {
            if(!value.is_number_unsigned())
                throw FormatError("expected nonnegative integer");
            return value.get<uint64_t>();
        }

        PhysicalRegister reg(RegisterClass cls, uint64_t number)
        {
            if(number >= PhysicalRegister::MaxRegistersPerClass)
                throw FormatError("register out of range");
            return {cls, static_cast<uint8_t>(number)};
        }

        ScratchPair scratch_pair(const Json &value, RegisterClass cls)
        {
            fields(value, {"saved", "temporary"});
            ScratchPair pair{reg(cls, natural(value.at("saved"))),
                             reg(cls, natural(value.at("temporary")))};
            if(pair.saved == pair.temporary)
                throw FormatError("expected distinct scratch registers");
            return pair;
        }

        StackLocationKind stack_kind(const Json &value)
        {
            if(value == "incoming_parameter")
                return StackLocationKind::IncomingParameter;
            if(value == "local_or_temporary")
                return StackLocationKind::LocalOrTemporary;
            if(value == "outgoing_call_argument")
                return StackLocationKind::OutgoingCallArgument;
            if(value == "spill_slot")
                return StackLocationKind::SpillSlot;
            throw FormatError("unknown stack kind");
        }

        std::vector<StackLocation> stack_slots(const Json &value)
        {
            std::vector<StackLocation> slots;
            std::set<int32_t> offsets;
            for(const auto &slot: array(value))
            {
                fields(slot, {"kind", "offset"});
                const auto &offset = slot.at("offset");
                if(!offset.is_number_integer() ||
                   (offset.is_number_unsigned()
                        ? !std::in_range<int32_t>(offset.get<uint64_t>())
                        : !std::in_range<int32_t>(offset.get<int64_t>())))
                    throw FormatError("stack offset outside int32");
                const auto n = offset.get<int32_t>();
                if(!offsets.insert(n).second)
                    throw FormatError("duplicate stack offset");
                slots.emplace_back(stack_kind(slot.at("kind")), n);
            }
            return slots;
        }

        struct Endpoint
        {
            RegisterClass cls;
            PhysicalLocation location;
        };

        Endpoint endpoint(const Json &value, const Fixture &fixture)
        {
            if(!value.is_string())
                throw FormatError("expected location string");
            std::string_view name = value.get_ref<const std::string &>();
            if(name.empty() || (name.front() != 'x' && name.front() != 'v'))
                throw FormatError("invalid location class");
            auto cls =
                name.front() == 'x' ? RegisterClass::GPR : RegisterClass::SIMD;
            name.remove_prefix(1);
            bool stack = name.starts_with("stack");
            if(stack)
                name.remove_prefix(5);
            uint64_t n;
            auto [end, error] =
                std::from_chars(name.data(), name.data() + name.size(), n);
            if(error != std::errc{} || end != name.data() + name.size() ||
               (name.size() > 1 && name.front() == '0'))
                throw FormatError("invalid location index");
            if(stack)
            {
                if(n >= fixture.slots.size())
                    throw FormatError("unknown stack slot");
                return {cls, PhysicalLocation::stack(fixture.slots[n])};
            }
            auto r = reg(cls, n);
            const auto &pair = cls == RegisterClass::GPR ? fixture.scratch.gpr
                                                         : fixture.scratch.simd;
            if(r == pair.saved || r == pair.temporary)
                throw FormatError("reserved scratch register");
            return {cls, PhysicalLocation::reg(r)};
        }

        Phase phase(const Json &value, const Fixture &fixture)
        {
            Phase result;
            absl::flat_hash_set<PhysicalLocation> destinations;
            for(const auto &assignment: array(value))
            {
                if(!assignment.is_array() || assignment.size() != 2)
                    throw FormatError("expected [destination, source]");
                auto dst = endpoint(assignment[0], fixture);
                auto src = endpoint(assignment[1], fixture);
                if(dst.cls != src.cls)
                    throw FormatError("cross-class transfer");
                if(!destinations.insert(dst.location).second)
                    throw FormatError("duplicate destination");
                result.push_back({dst.cls, src.location, dst.location});
            }
            return result;
        }

        Sequence sequence(const Json &object, const char *name,
                          const Fixture &fixture)
        {
            Sequence result;
            try
            {
                for(const auto &p: array(object.at(name)))
                    result.push_back(phase(p, fixture));
            }
            catch(const FormatError &e)
            {
                throw FormatError(std::string(name) + ": " + e.what());
            }
            return result;
        }

        FixtureEdge edge(const Json &value, const Fixture &fixture)
        {
            return {natural(value.at("target")),
                    sequence(value, "transfers", fixture)};
        }

        FixtureTerminator terminator(const Json &value, const Fixture &fixture)
        {
            const auto &kind = value.at("kind");
            if(kind == "terminal")
                fields(value, {"kind", "id", "before"});
            else if(kind == "unconditional_branch")
                fields(value,
                       {"kind", "id", "before", "exit", "target", "transfers"});
            else if(kind == "conditional_branch")
                fields(value,
                       {"kind", "id", "before", "exit", "true", "false"});
            else
                throw FormatError("unknown terminator kind");
            FixtureTerminator result{natural(value.at("id")),
                                     sequence(value, "before", fixture),
                                     {},
                                     {}};
            if(kind == "terminal")
                return result;
            result.exit = sequence(value, "exit", fixture);
            if(kind == "unconditional_branch")
                result.edges.push_back(edge(value, fixture));
            else
            {
                for(auto name: {"true", "false"})
                {
                    const auto &arm = value.at(name);
                    fields(arm, {"target", "transfers"});
                    result.edges.push_back(edge(arm, fixture));
                }
            }
            return result;
        }

        FixtureBlock block(const Json &value, const Fixture &fixture)
        {
            fields(value, {"id", "entry", "body", "terminator"});
            FixtureBlock result{natural(value.at("id")),
                                sequence(value, "entry", fixture),
                                {},
                                terminator(value.at("terminator"), fixture)};
            for(const auto &instruction: array(value.at("body")))
            {
                fields(instruction, {"id", "before"});
                result.body.push_back(
                    {natural(instruction.at("id")),
                     sequence(instruction, "before", fixture)});
            }
            return result;
        }

        void check_classes(const Sequence &first, const Sequence &second)
        {
            std::map<int32_t, RegisterClass> classes;
            auto check = [&](PhysicalLocation loc, RegisterClass cls) {
                if(!loc.is_stack())
                    return;
                auto [it, inserted] =
                    classes.emplace(loc.stack().frame_offset(), cls);
                if(!inserted && it->second != cls)
                    throw FormatError("conflicting stack slot classes");
            };
            for(auto *part: {&first, &second})
            {
                for(const auto &p: *part)
                {
                    for(const auto &t: p)
                    {
                        check(t.source, t.register_class);
                        check(t.destination, t.register_class);
                    }
                }
            }
        }

        void validate(const Fixture &fixture)
        {
            if(fixture.blocks.empty())
                throw FormatError("expected at least one block");
            std::set<uint64_t> blocks;
            std::set<uint64_t> instructions;
            for(const auto &b: fixture.blocks)
                if(!blocks.insert(b.id).second)
                    throw FormatError("duplicate block ID");

            for(const auto &b: fixture.blocks)
            {
                // Entry combines only with the first original, which can
                // be the terminator. Exit combines separately with each arm.
                const Sequence empty;
                const Sequence *entry = &b.entry;
                for(const auto &i: b.body)
                {
                    if(!instructions.insert(i.id).second)
                        throw FormatError("duplicate instruction ID");
                    check_classes(*entry, i.before);
                    entry = &empty;
                }
                const auto &term = b.terminator;
                if(!instructions.insert(term.id).second)
                    throw FormatError("duplicate instruction ID");
                check_classes(*entry, term.before);
                for(const auto &arm: term.edges)
                {
                    if(!blocks.contains(arm.target))
                        throw FormatError("unknown branch target");
                    check_classes(term.exit, arm.transfers);
                }
            }
        }
    }  // namespace

    Fixture parse_fixture(std::string_view text)
    {
        try
        {
            auto input = Json::parse(text);
            fields(input, {"version", "scratch", "stack_slots", "blocks"});
            if(natural(input.at("version")) != 1)
                throw FormatError("unsupported version");
            const auto &scratch = input.at("scratch");
            fields(scratch, {"gpr", "simd"});
            Fixture fixture{
                {scratch_pair(scratch.at("gpr"), RegisterClass::GPR),
                 scratch_pair(scratch.at("simd"), RegisterClass::SIMD)},
                stack_slots(input.at("stack_slots")),
                {}};
            for(const auto &b: array(input.at("blocks")))
            {
                try
                {
                    fixture.blocks.push_back(block(b, fixture));
                }
                catch(const FormatError &e)
                {
                    throw FormatError("blocks[" +
                                      std::to_string(fixture.blocks.size()) +
                                      "]: " + e.what());
                }
            }
            validate(fixture);
            return fixture;
        }
        catch(const Json::exception &e)
        {
            throw FormatError(e.what());
        }
    }
}  // namespace cl::jit::differential
