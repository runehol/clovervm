#ifndef CL_MATERIALIZER_DIFFERENTIAL_VERIFICATION_H
#define CL_MATERIALIZER_DIFFERENTIAL_VERIFICATION_H

#include "jit/materializer_composition.h"
#include "jit/transfer_storage.h"

#include <cstddef>
#include <vector>

namespace cl::jit::differential
{
    using Phase = std::vector<materializer::Transfer>;
    using Sequence = std::vector<Phase>;

    struct Origin
    {
        Storage destination;
        Storage source;
    };

    struct Requirement
    {
        Storage source;
        AllocationType type;
    };

    struct Summary
    {
        // Missing origins denote identity. Requirements include reads whose
        // results are later overwritten, even if the whole sequence cancels.
        std::vector<Origin> origins;
        std::vector<Requirement> requirements;

        Storage origin(const Storage &location) const;
    };

    // The decoder has checked unique destinations and restricts accesses
    // to aligned, eight-byte slots. Storage equality therefore covers aliases.
    Summary summarize(const Sequence &first, const Sequence &second);

    // One complete position. The validated input summary must outlive the
    // verifier.
    class JointVerifier
    {
    public:
        JointVerifier(const Summary &input, MaterializationScratch scratch)
            : input_(input), scratch_(scratch)
        {
        }
        JointVerifier(Summary &&, MaterializationScratch) = delete;

        void move(PhysicalRegister dst, PhysicalRegister src);
        void load(PhysicalRegister dst, StackLocation src);
        void store(StackLocation dst, PhysicalRegister src);
        void finish() const;

    private:
        void copy(AllocationType type, const Storage &dst, const Storage &src);

        const Summary &input_;
        MaterializationScratch scratch_;
        std::vector<Origin> origins_;
        size_t program_writes_ = 0;
    };
}  // namespace cl::jit::differential

#endif  // CL_MATERIALIZER_DIFFERENTIAL_VERIFICATION_H
