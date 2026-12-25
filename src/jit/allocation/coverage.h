#ifndef CL_JIT_ALLOCATION_COVERAGE_H
#define CL_JIT_ALLOCATION_COVERAGE_H

#include "jit/allocation/packing.h"
#include "jit/allocation/slice_bounds.h"

#include <cassert>

namespace cl::jit::allocation
{
    struct SliceCoverage
    {
        // Inclusive indices into Bundle::coverage. Positions are half-open.
        IntervalIndex first_interval;
        IntervalIndex last_interval;
        Position start;
        Position stop;

        Position length(const Bundle &bundle) const
        {
            return (stop - start) -
                   (bundle.gaps[last_interval] - bundle.gaps[first_interval]);
        }

        Interval interval(const Bundle &bundle, IntervalIndex index) const
        {
            assert(first_interval <= index && index <= last_interval);
            Interval result = bundle.coverage[index];
            if(index == first_interval)
                result.start = start;
            if(index == last_interval)
                result.stop = stop;
            return result;
        }
    };

    // Requires a valid slice of the finalized bundle.
    SliceCoverage slice_coverage(const Bundle &bundle,
                                 const SliceBounds &bounds);
}  // namespace cl::jit::allocation

#endif  // CL_JIT_ALLOCATION_COVERAGE_H
