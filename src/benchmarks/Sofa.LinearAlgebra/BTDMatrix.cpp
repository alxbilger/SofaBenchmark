#include <benchmark/benchmark.h>

#include <sofa/linearalgebra/BTDMatrix.h>
#include <utils/RandomValuePool.h>

constexpr int64_t maxSubIterations = 8 << 7;


template <std::size_t N, typename T>
static void prepareData(benchmark::State& state, sofa::linearalgebra::BTDMatrix<N, T>& matrix, std::vector<sofa::type::Mat<N, N, T>>& matricesToAdd, std::vector<std::pair<sofa::Index, sofa::Index>>& indices)
{
    constexpr auto totalsize = maxSubIterations * N * N;
    const std::array<T, totalsize>& values = RandomValuePool<T, totalsize>::get();

    matricesToAdd.resize(state.range(0));
    for (int64_t i = 0; i < state.range(0); i++)
    {
        for (sofa::Index j = 0; j < N; ++j)
        {
            for (sofa::Index k = 0; k < N; ++k)
            {
                matricesToAdd[i][j][k] = values[i * N * N + j * N + k];
            }
        }
    }

    // Only the blocks in the tridiagonal band are stored in the matrix: the block column is chosen
    // among the neighbors of the block row, otherwise most of the contributions would be ignored.
    const auto& randIndices = RandomValuePool<sofa::Index, maxSubIterations * 2>::get();
    indices.reserve(state.range(0));
    for (int64_t i = 0; i < state.range(0) * 2; i += 2)
    {
        const sofa::Index blockRow = randIndices[i] + 1;
        const sofa::Index blockCol = blockRow - 1 + randIndices[i + 1] % 3;
        indices.emplace_back(static_cast<sofa::Index>(blockRow * N), static_cast<sofa::Index>(blockCol * N));
    }

    const auto max = *std::max_element(randIndices.begin(), randIndices.end());
    const auto nbBlocks = max + 3; // blockCol is at most max + 2
    matrix.resize(N * nbBlocks, N * nbBlocks);
}

template<std::size_t N, typename T>
static void BM_BTDMatrix_add(benchmark::State& state)
{
    sofa::linearalgebra::BTDMatrix<N, T> matrix;
    std::vector<sofa::type::Mat<N, N, T>> matricesToAdd;
    std::vector<std::pair<sofa::Index, sofa::Index>> indices;
    prepareData<N, T>(state, matrix, matricesToAdd, indices);

    for (auto _ : state)
    {
        for (int64_t i = 0; i < state.range(0); ++i)
        {
            for (sofa::Index j = 0; j < N; ++j)
            {
                for (sofa::Index k = 0; k < N; ++k)
                {
                    matrix.add(indices[i].first + j, indices[i].second + k, matricesToAdd[i](j, k));
                }
            }
        }
    }
}

template<std::size_t N, typename T>
static void BM_BTDMatrix_addBlock(benchmark::State& state)
{
    sofa::linearalgebra::BTDMatrix<N, T> matrix;
    std::vector<sofa::type::Mat<N, N, T>> matricesToAdd;
    std::vector<std::pair<sofa::Index, sofa::Index>> indices;
    prepareData<N, T>(state, matrix, matricesToAdd, indices);

    for (auto _ : state)
    {
        for (int64_t i = 0; i < state.range(0); ++i)
        {
            matrix.add(indices[i].first, indices[i].second, matricesToAdd[i]);
        }
    }
}

BENCHMARK_TEMPLATE(BM_BTDMatrix_add, 6, SReal)->Range(8 << 3, maxSubIterations);
BENCHMARK_TEMPLATE(BM_BTDMatrix_addBlock, 6, SReal)->Range(8 << 3, maxSubIterations);
