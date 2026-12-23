// C++ translation of workloads/spectral_norm.py.
// See workloads/PYPerformance-LICENSE, workloads/BenchmarksGame-LICENSE
// and the attribution in the Python file.
#include "cpp_benchmarks.h"

#include <cmath>
#include <cstddef>
#include <stdexcept>
#include <vector>

namespace benchmark_cpp
{
    namespace
    {
        enum class Matrix
        {
            Normal,
            Transposed
        };

        double matrix_entry(size_t i, size_t j)
        {
            const size_t sum = i + j;
            return 1.0 / static_cast<double>(sum * (sum + 1) / 2 + i + 1);
        }

        template <Matrix matrix>
        std::vector<double> multiply_vector(const std::vector<double> &vector)
        {
            std::vector<double> result;
            result.reserve(vector.size());
            for(size_t i = 0; i < vector.size(); ++i)
            {
                double partial_sum = 0;
                for(size_t j = 0; j < vector.size(); ++j)
                {
                    const double element = matrix == Matrix::Normal
                                               ? matrix_entry(i, j)
                                               : matrix_entry(j, i);
                    partial_sum += element * vector[j];
                }
                result.push_back(partial_sum);
            }
            return result;
        }

        std::vector<double> multiply_ata(const std::vector<double> &vector)
        {
            return multiply_vector<Matrix::Transposed>(
                multiply_vector<Matrix::Normal>(vector));
        }

        struct SpectralSums
        {
            double v_b_v;
            double vv;
        };

        SpectralSums spectral_norm_sums(size_t n)
        {
            std::vector<double> u(n, 1.0);
            std::vector<double> v;
            for(int i = 0; i < 10; ++i)
            {
                v = multiply_ata(u);
                u = multiply_ata(v);
            }

            SpectralSums sums{0.0, 0.0};
            for(size_t i = 0; i < n; ++i)
            {
                sums.v_b_v += u[i] * v[i];
                sums.vv += v[i] * v[i];
            }
            return sums;
        }
    }  // namespace

    void validate_spectral_norm()
    {
        const SpectralSums sums = spectral_norm_sums(130);
        if(!(std::abs(sums.v_b_v - 783450668.5017612) < 0.00001 &&
             std::abs(sums.vv - 482526660.9208582) < 0.00001))
        {
            throw std::runtime_error("C++ spectral norm reductions differ from "
                                     "the upstream reference");
        }
    }

    int64_t spectral_norm_run(int64_t n)
    {
        const SpectralSums sums = spectral_norm_sums(static_cast<size_t>(n));
        return static_cast<int64_t>(sums.v_b_v + sums.vv);
    }
}  // namespace benchmark_cpp
