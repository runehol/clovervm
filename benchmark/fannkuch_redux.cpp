// C++ translation of workloads/fannkuch_redux.py.
// See workloads/BenchmarksGame-LICENSE and the attribution in the Python file.
#include "cpp_benchmarks.h"

#include <cstddef>
#include <utility>
#include <vector>

namespace benchmark_cpp
{
    int64_t fannkuch_redux_run(int64_t n)
    {
        if(n < 2)
        {
            return 0;
        }

        const size_t size = static_cast<size_t>(n);
        std::vector<size_t> permutation(size);
        for(size_t i = 0; i < size; ++i)
        {
            permutation[i] = i;
        }
        std::vector<size_t> scratch(size);
        std::vector<size_t> rotations_left(size);
        int64_t max_flips = 0;
        int64_t permutation_index = 0;
        int64_t checksum = 0;
        size_t width = size;

        for(;;)
        {
            while(width != 1)
            {
                rotations_left[width - 1] = width;
                --width;
            }
            for(size_t i = 0; i < size; ++i)
            {
                scratch[i] = permutation[i];
            }

            int64_t flips = 0;
            for(size_t last = scratch[0]; last != 0; last = scratch[0])
            {
                for(size_t i = 0; 2 * i < last; ++i)
                {
                    std::swap(scratch[i], scratch[last - i]);
                }
                ++flips;
            }

            if(flips > max_flips)
            {
                max_flips = flips;
            }
            checksum += (permutation_index & 1) == 0 ? flips : -flips;

            for(;;)
            {
                if(width == size)
                {
                    return checksum * 128 + max_flips;
                }
                const size_t first = permutation[0];
                for(size_t i = 0; i < width; ++i)
                {
                    permutation[i] = permutation[i + 1];
                }
                permutation[width] = first;
                if(--rotations_left[width] != 0)
                {
                    break;
                }
                ++width;
            }
            ++permutation_index;
        }
    }
}  // namespace benchmark_cpp
