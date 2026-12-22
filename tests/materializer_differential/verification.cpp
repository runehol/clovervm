#include "verification.h"

#include "format.h"

#include <algorithm>

namespace cl::jit::differential
{
    Storage Summary::origin(const Storage &location) const
    {
        auto it = std::ranges::find(origins, location, &Origin::destination);
        return it == origins.end() ? location : it->source;
    }

    namespace
    {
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

    Summary summarize(const Sequence &first, const Sequence &second)
    {
        Summary summary;
        std::vector<Origin> writes;
        for(const Sequence *part: {&first, &second})
        {
            for(const Phase &phase: *part)
            {
                // All reads see the same pre-phase origins. Every copy of an
                // incoming value must agree on its allocation type.
                writes.clear();
                for(const materializer::Transfer &transfer: phase)
                {
                    const Storage source =
                        summary.origin(storage(transfer.type, transfer.source));
                    require(summary, source, transfer.type);
                    writes.push_back(
                        {storage(transfer.type, transfer.destination), source});
                }
                for(const Origin &update: writes)
                    write(summary.origins, update);
            }
        }
        return summary;
    }
}  // namespace cl::jit::differential
