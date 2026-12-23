// C++ translation of workloads/fannkuch.py.
// See that file for upstream attribution and license references.
#include "cpp_benchmarks.h"

#include <algorithm>
#include <cstddef>
#include <numeric>
#include <utility>
#include <vector>

namespace benchmark_cpp
{
    int64_t fannkuch_run(int64_t n)
    {
        if(n < 2)
        {
            return 0;
        }

        const size_t size = static_cast<size_t>(n);
        std::vector<size_t> rotations_left(size);
        std::iota(rotations_left.begin(), rotations_left.end(), size_t{1});
        std::vector<size_t> permutation(size);
        std::iota(permutation.begin(), permutation.end(), size_t{0});
        std::vector<size_t> scratch(size);
        int64_t max_flips = 0;
        size_t width = size;

        for(;;)
        {
            while(width != 1)
            {
                rotations_left[width - 1] = width;
                --width;
            }
            if(permutation.front() != 0 && permutation.back() != size - 1)
            {
                std::copy(permutation.begin(), permutation.end(),
                          scratch.begin());
                int64_t flips = 0;
                for(size_t last = scratch.front(); last != 0;
                    last = scratch.front())
                {
                    for(size_t left = 0, right = last; left < right;
                        ++left, --right)
                    {
                        std::swap(scratch[left], scratch[right]);
                    }
                    ++flips;
                }
                max_flips = std::max(max_flips, flips);
            }
            while(width != size)
            {
                const size_t first = permutation.front();
                permutation.erase(permutation.begin());
                permutation.insert(
                    permutation.begin() + static_cast<ptrdiff_t>(width), first);
                if(--rotations_left[width] != 0)
                {
                    break;
                }
                ++width;
            }
            if(width == size)
            {
                return max_flips;
            }
        }
    }
}  // namespace benchmark_cpp
