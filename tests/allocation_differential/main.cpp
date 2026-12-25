#include "format.h"

#include "jit/allocation/packing.h"

#include <nlohmann/json.hpp>

#include <cstddef>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>

namespace
{
    using cl::jit::AllocationType;
    using namespace cl::jit::allocation;
    using Json = nlohmann::json;

    const char *type_name(AllocationType type)
    {
        using enum AllocationType;
        switch(type)
        {
            case GPR32:
                return "gpr32";
            case GPR64:
                return "gpr64";
            case TaggedGPR64:
                return "tagged_gpr64";
            case SIMD64:
                return "simd64";
            case SIMD128:
                return "simd128";
        }
        throw std::logic_error("unknown packed allocation type");
    }

    Json anchor(OccurrenceAnchor a)
    {
        using enum OccurrenceAnchor::Kind;
        switch(a.kind())
        {
            case Operand:
                return {"operand", a.instruction_id().value(), a.index()};
            case Result:
                return {"result", a.instruction_id().value()};
            case Temporary:
                return {"temporary", a.instruction_id().value(), a.index()};
            case Clobber:
                return {"clobber", a.instruction_id().value(), a.index()};
            case EdgeArgument:
                return {"edge_argument", a.edge_id().value(), a.index()};
        }
        throw std::logic_error("unknown packed occurrence anchor");
    }

    void verify_connections(const LiveRangeScan &scan,
                            const PackedProblem &packed)
    {
        if(scan.connections.size() != packed.connections.size())
            throw std::logic_error("packing changed connection count");
        const auto resolved = [&](BundleOccurrence ref) {
            return packed.bundles.at(ref.bundle.value())
                .occurrences.at(ref.index)
                .anchor;
        };
        for(size_t i = 0; i < scan.connections.size(); ++i)
        {
            const auto &before = scan.connections[i];
            const auto &after = packed.connections[i];
            if(scan.occurrence(before.source).anchor !=
                   resolved(after.source) ||
               scan.occurrence(before.destination).anchor !=
                   resolved(after.destination))
                throw std::logic_error("packing changed connection " +
                                       std::to_string(i));
        }
    }

    Json inspect(const differential::Problem &problem)
    {
        const auto &scan = problem.scan;
        const PackedProblem packed =
            finalize(problem.target, scan, pack(scan), problem.frequencies);
        verify_connections(scan, packed);
        Json bundles = Json::array();
        Json assignment = Json::array();
        for(const Bundle &bundle: packed.bundles)
        {
            Json anchors = Json::array();
            IntervalIndex definitions = 0;
            for(OccurrenceIndex i = 0; i < bundle.occurrences.size(); ++i)
            {
                const Occurrence &o = bundle.occurrences[i];
                if(o.kind == OccurrenceKind::Def)
                    ++definitions;
                if(definitions == 0 ||
                   bundle.interval_by_occurrence.at(i) != definitions - 1)
                    throw std::logic_error("incorrect occurrence interval");
                anchors.push_back(anchor(o.anchor));
            }
            if(definitions != bundle.coverage.size() ||
               bundle.interval_by_occurrence.size() !=
                   bundle.occurrences.size())
                throw std::logic_error("incorrect bundle coverage table size");
            bundles.push_back({{"type", type_name(bundle.type)},
                               {"anchors", std::move(anchors)}});
            // Lean reports whole-bundle coverage on the single initial slice.
            Json coverage = Json::array();
            for(const Interval interval: bundle.coverage)
                coverage.push_back({interval.start, interval.stop});
            assignment.push_back(
                Json::array({Json{{"coverage", std::move(coverage)}}}));
        }
        return {{"feasible", feasible(problem.target, scan)},
                {"assignment", std::move(assignment)},
                {"bundles", std::move(bundles)}};
    }
}  // namespace

int main(int argc, char **argv)
{
    using namespace cl::jit::allocation::differential;
    try
    {
        if(argc != 2)
            throw std::runtime_error("expected one allocation problem file");
        std::ifstream file(argv[1], std::ios::binary);
        if(!file)
            throw std::runtime_error("cannot open input file");
        std::string text;
        char buffer[8192];
        while(file.read(buffer, sizeof(buffer)) || file.gcount())
            text.append(buffer, static_cast<size_t>(file.gcount()));
        if(file.bad() || !file.eof())
            throw std::runtime_error("cannot read input file");

        const Problem problem = parse_problem(text);
        std::cout << inspect(problem) << std::endl;
        if(!std::cout)
            throw std::runtime_error("cannot write result");
        return 0;
    }
    catch(const FormatError &e)
    {
        std::cerr << "allocator_cpp: " << e.what() << '\n';
        return 1;
    }
    catch(const std::exception &e)
    {
        std::cerr << "allocator_cpp: " << e.what() << '\n';
        return 2;
    }
}
