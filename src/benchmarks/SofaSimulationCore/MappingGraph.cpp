#include <benchmark/benchmark.h>

#include <sofa/simpleapi/SimpleApi.h>
#include <sofa/simulation/MappingGraph.h>
#include <sofa/simulation/Node.h>
#include <sofa/simulation/Simulation.h>

#include <map>
#include <utility>
#include <string>

/**
 * Benchmarks of sofa::simulation::MappingGraph: construction from scratch and traversals.
 *
 * The scene is made of N rigid bodies (first benchmark argument). Each body contributes:
 *  - body_i:                 Rigid3 MechanicalObject, UniformMass, FixedProjectiveConstraint
 *  - body_i/points:          Vec3 MechanicalObject, RigidMapping, UniformMass
 *  - body_i/points/level_1/.../level_D: a chain of D mapped levels (second benchmark argument),
 *                            each one with a Vec3 MechanicalObject, IdentityMapping (input is the
 *                            previous level), RestShapeSpringsForceField
 * and, between two consecutive bodies (diamond in the mapping graph):
 *  - coupling_i:             Vec3 MechanicalObject, SubsetMultiMapping (2 inputs), RestShapeSpringsForceField
 *  - root:                   SpringForceField interaction between body_i/points and body_{i+1}/points
 *
 * That is ~11 + 3*D graph-relevant components per body. Small/medium/large scenes are 10/100/1000
 * bodies, and the depth D of the mapping chains is 1, 4 or 16 (depth of the mapping graph is D+2).
 *
 * Scenes are created and initialized once per (size, depth) and cached: only the graph operations are timed.
 */
namespace
{

void loadRequiredPlugins()
{
    static const bool loaded = []
    {
        sofa::simpleapi::importPlugin("Sofa.Component.AnimationLoop");
        sofa::simpleapi::importPlugin("Sofa.Component.StateContainer");
        sofa::simpleapi::importPlugin("Sofa.Component.Mass");
        sofa::simpleapi::importPlugin("Sofa.Component.Mapping.Linear");
        sofa::simpleapi::importPlugin("Sofa.Component.Mapping.NonLinear");
        sofa::simpleapi::importPlugin("Sofa.Component.SolidMechanics.Spring");
        sofa::simpleapi::importPlugin("Sofa.Component.Constraint.Projective");
        return true;
    }();
    (void)loaded;
}

sofa::simulation::Node::SPtr createMappingGraphScene(const int nbBodies, const int depth)
{
    loadRequiredPlugins();

    const sofa::simulation::Node::SPtr root = sofa::simpleapi::createRootNode(
        sofa::simulation::MainSimulation::getSimulation(), "root");
    sofa::simpleapi::createObject(root, "DefaultAnimationLoop");

    for (int i = 0; i < nbBodies; ++i)
    {
        const std::string x = std::to_string(i);

        const auto body = sofa::simpleapi::createChild(root, "body_" + x);
        sofa::simpleapi::createObject(body, "MechanicalObject",
            {{"name", "dofs"}, {"template", "Rigid3d"}, {"position", x + " 0 0 0 0 0 1"}});
        sofa::simpleapi::createObject(body, "UniformMass", {{"totalMass", "1"}});
        sofa::simpleapi::createObject(body, "FixedProjectiveConstraint", {{"indices", "0"}});

        const auto points = sofa::simpleapi::createChild(body, "points");
        sofa::simpleapi::createObject(points, "MechanicalObject",
            {{"name", "dofs"}, {"template", "Vec3d"},
             {"position", "0 0 0  1 0 0  0 1 0  0 0 1"}});
        sofa::simpleapi::createObject(points, "RigidMapping",
            {{"input", "@../dofs"}, {"output", "@dofs"}, {"globalToLocalCoords", "false"}});
        sofa::simpleapi::createObject(points, "UniformMass", {{"totalMass", "1"}});

        auto parent = points;
        for (int level = 1; level <= depth; ++level)
        {
            const auto child = sofa::simpleapi::createChild(parent, "level_" + std::to_string(level));
            sofa::simpleapi::createObject(child, "MechanicalObject", {{"name", "dofs"}, {"template", "Vec3d"}});
            sofa::simpleapi::createObject(child, "IdentityMapping", {{"input", "@../dofs"}, {"output", "@dofs"}});
            sofa::simpleapi::createObject(child, "RestShapeSpringsForceField", {{"points", "0"}, {"stiffness", "10"}});
            parent = child;
        }
    }

    for (int i = 0; i + 1 < nbBodies; ++i)
    {
        const std::string a = "@/body_" + std::to_string(i) + "/points/dofs";
        const std::string b = "@/body_" + std::to_string(i + 1) + "/points/dofs";

        const auto coupling = sofa::simpleapi::createChild(root, "coupling_" + std::to_string(i));
        sofa::simpleapi::createObject(coupling, "MechanicalObject", {{"name", "dofs"}, {"template", "Vec3d"}});
        sofa::simpleapi::createObject(coupling, "SubsetMultiMapping",
            {{"template", "Vec3d,Vec3d"}, {"input", a + " " + b}, {"output", "@dofs"}, {"indexPairs", "0 1  1 0"}});
        sofa::simpleapi::createObject(coupling, "RestShapeSpringsForceField", {{"points", "0 1"}, {"stiffness", "10"}});

        sofa::simpleapi::createObject(root, "SpringForceField",
            {{"template", "Vec3d"}, {"object1", a}, {"object2", b},
             {"indices1", "1"}, {"indices2", "2"}, {"stiffness", "10"}, {"lengths", "1"}});
    }

    sofa::simulation::node::initRoot(root.get());
    return root;
}

/// Scenes are built once per (size, depth). They are intentionally leaked to avoid destroying SOFA
/// objects after sofa::simulation::core::cleanup() is called in main.
sofa::simulation::Node* getMappingGraphScene(const benchmark::State& state)
{
    static auto* scenes = new std::map<std::pair<int, int>, sofa::simulation::Node::SPtr>();
    const int nbBodies = static_cast<int>(state.range(0));
    const int depth = static_cast<int>(state.range(1));
    auto& scene = (*scenes)[{nbBodies, depth}];
    if (!scene)
    {
        scene = createMappingGraphScene(nbBodies, depth);
    }
    return scene.get();
}

void setGraphCounters(benchmark::State& state, const sofa::simulation::MappingGraph& graph)
{
    state.counters["graphNodes"] = static_cast<double>(graph.getAllNodes().size());
    state.counters["mainStates"] = static_cast<double>(graph.getMainMechanicalStates().size());
}

/// Visitor doing the minimum work, so that the traversal overhead itself is measured.
struct CountingVisitor final : public sofa::simulation::MappingGraphVisitor
{
    void visit(sofa::core::behavior::BaseMechanicalState&) override { ++count; }
    void visit(sofa::core::BaseMapping&) override { ++count; }
    void visit(sofa::core::behavior::BaseForceField&) override { ++count; }
    void visit(sofa::core::behavior::BaseMass&) override { ++count; }
    void visit(sofa::core::behavior::BaseProjectiveConstraintSet&) override { ++count; }

    std::size_t count {};
};

void sceneSizes(benchmark::Benchmark* b)
{
    b->ArgNames({"bodies", "depth"})
     ->ArgsProduct({{10, 100, 1000}, {1, 4, 16}})
     ->Unit(benchmark::kMicrosecond);
}

} // namespace

// ---------------------------------------------------------------------------
// Construction
// ---------------------------------------------------------------------------

/// Collect the components from the scene graph (search down from the root node)
static void BM_MappingGraph_MakeInputLists(benchmark::State& state)
{
    auto* root = getMappingGraphScene(state);
    for (auto _ : state)
    {
        auto inputs = sofa::simulation::MappingGraph::InputLists::makeFromNode(root);
        benchmark::DoNotOptimize(inputs);
    }
}
BENCHMARK(BM_MappingGraph_MakeInputLists)->Apply(sceneSizes);

/// Build the graph from already-collected components (graph construction only)
static void BM_MappingGraph_BuildFromInputLists(benchmark::State& state)
{
    auto* root = getMappingGraphScene(state);
    const auto inputs = sofa::simulation::MappingGraph::InputLists::makeFromNode(root);

    sofa::simulation::MappingGraph graph;
    for (auto _ : state)
    {
        graph.build(inputs);
        benchmark::ClobberMemory();
    }
    setGraphCounters(state, graph);
}
BENCHMARK(BM_MappingGraph_BuildFromInputLists)->Apply(sceneSizes);

/// Build a graph from scratch: new MappingGraph object, components collection and graph construction
static void BM_MappingGraph_BuildFromScratch(benchmark::State& state)
{
    auto* root = getMappingGraphScene(state);
    std::size_t nbNodes {};
    for (auto _ : state)
    {
        sofa::simulation::MappingGraph graph(root);
        nbNodes = graph.getAllNodes().size();
        benchmark::DoNotOptimize(nbNodes);
        // the destruction of the graph is included in the timing
    }
    state.counters["graphNodes"] = static_cast<double>(nbNodes);
}
BENCHMARK(BM_MappingGraph_BuildFromScratch)->Apply(sceneSizes);

/// Rebuild an existing graph from the root node (reuses the MappingGraph object)
static void BM_MappingGraph_RebuildFromNode(benchmark::State& state)
{
    auto* root = getMappingGraphScene(state);
    sofa::simulation::MappingGraph graph;
    for (auto _ : state)
    {
        graph.build(root);
        benchmark::ClobberMemory();
    }
    setGraphCounters(state, graph);
}
BENCHMARK(BM_MappingGraph_RebuildFromNode)->Apply(sceneSizes);

// ---------------------------------------------------------------------------
// Traversals
// ---------------------------------------------------------------------------

template<class TraversalFunction>
static void runTraversalBenchmark(benchmark::State& state, TraversalFunction&& traversal)
{
    auto* root = getMappingGraphScene(state);
    const sofa::simulation::MappingGraph graph(root);

    std::size_t visited {};
    for (auto _ : state)
    {
        CountingVisitor visitor;
        traversal(graph, visitor);
        visited = visitor.count;
        benchmark::DoNotOptimize(visited);
    }
    setGraphCounters(state, graph);
    state.counters["visited"] = static_cast<double>(visited);
    state.SetItemsProcessed(static_cast<int64_t>(state.iterations() * visited));
}

static void BM_MappingGraph_Traverse(benchmark::State& state)
{
    runTraversalBenchmark(state, [](const auto& graph, auto& visitor) { graph.algorithms.traverse(visitor); });
}
BENCHMARK(BM_MappingGraph_Traverse)->Apply(sceneSizes);

static void BM_MappingGraph_TraverseTopDown(benchmark::State& state)
{
    runTraversalBenchmark(state, [](const auto& graph, auto& visitor) { graph.algorithms.traverseTopDown(visitor); });
}
BENCHMARK(BM_MappingGraph_TraverseTopDown)->Apply(sceneSizes);

static void BM_MappingGraph_TraverseBottomUp(benchmark::State& state)
{
    runTraversalBenchmark(state, [](const auto& graph, auto& visitor) { graph.algorithms.traverseBottomUp(visitor); });
}
BENCHMARK(BM_MappingGraph_TraverseBottomUp)->Apply(sceneSizes);

static void BM_MappingGraph_TraverseComponentGroups(benchmark::State& state)
{
    runTraversalBenchmark(state, [](const auto& graph, auto& visitor) { graph.algorithms.traverseComponentGroups(visitor); });
}
BENCHMARK(BM_MappingGraph_TraverseComponentGroups)->Apply(sceneSizes);

static void BM_MappingGraph_TraverseTopDown_OnlyMapped(benchmark::State& state)
{
    runTraversalBenchmark(state, [](const auto& graph, auto& visitor)
    {
        graph.algorithms.traverseTopDown(visitor, sofa::simulation::VisitorApplication::ONLY_MAPPED_NODES);
    });
}
BENCHMARK(BM_MappingGraph_TraverseTopDown_OnlyMapped)->Apply(sceneSizes);

// ---------------------------------------------------------------------------
// Queries
// ---------------------------------------------------------------------------

/// getTopMostMechanicalStates and getBottomUpMappingsFrom for every mechanical state of the scene
static void BM_MappingGraph_QueryAncestorsOfAllStates(benchmark::State& state)
{
    auto* root = getMappingGraphScene(state);
    const auto inputs = sofa::simulation::MappingGraph::InputLists::makeFromNode(root);
    const sofa::simulation::MappingGraph graph(root);

    for (auto _ : state)
    {
        for (auto* mstate : inputs.mechanicalStates)
        {
            auto topMost = graph.getTopMostMechanicalStates(mstate);
            auto mappings = graph.getBottomUpMappingsFrom(mstate);
            benchmark::DoNotOptimize(topMost);
            benchmark::DoNotOptimize(mappings);
        }
    }
    setGraphCounters(state, graph);
    state.SetItemsProcessed(static_cast<int64_t>(state.iterations() * inputs.mechanicalStates.size()));
}
BENCHMARK(BM_MappingGraph_QueryAncestorsOfAllStates)->Apply(sceneSizes);
