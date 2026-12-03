#include <benchmark/benchmark.h>
#include <sofa/config.h>
#include <sofa/core/MechanicalParams.h>
#include <sofa/core/behavior/BaseLocalForceFieldMatrix.h>
#include <sofa/core/behavior/ForceField.h>
#include <sofa/core/topology/BaseMeshTopology.h>
#include <sofa/defaulttype/VecTypes.h>
#include <sofa/simpleapi/SimpleApi.h>
#include <sofa/simulation/Node.h>
#include <sofa/simulation/Simulation.h>

#include <iostream>
#include <random>

/**
 * Compare the element-based force fields with TetrahedronFEMForceField, configured to compute the same thing:
 *  - CorotationalFEMForceField<Vec3, Tetrahedron> (rotation method "triangle", no consistent tangent)
 *    vs TetrahedronFEMForceField with method="large"
 *  - LinearSmallStrainFEMForceField<Vec3, Tetrahedron> vs TetrahedronFEMForceField with method="small"
 *
 * The scene is a tetrahedral cantilever beam. A few time steps are performed so that the element
 * rotations are non-trivial, then addForce and addDForce are benchmarked in isolation.
 */
namespace
{
using Vec3Types = sofa::defaulttype::Vec3Types;
using ForceField = sofa::core::behavior::ForceField<Vec3Types>;

enum class FF { Tetrahedron, Corotational, CorotationalParallel, CorotationalTangent, TetrahedronSmall, Linear, LinearParallel };

const char* strategy(FF type)
{
    return (type == FF::CorotationalParallel || type == FF::LinearParallel) ? "parallel" : "sequenced";
}

struct Scene
{
    sofa::simulation::NodeSPtr root;
    ForceField* forcefield { nullptr };
};

Scene createScene(FF type, int multiplier, int nbSteps = 1)
{
    Scene scene;
    scene.root = sofa::core::objectmodel::New<sofa::simulation::Node>();
    auto& root = scene.root;
    sofa::simpleapi::createObject(root, "DefaultAnimationLoop");
    root->setGravity({0, -9.81, 0});

    sofa::simpleapi::importPlugin("Sofa.Component.ODESolver.Backward");
    sofa::simpleapi::createObject(root, "EulerImplicitSolver", {{"rayleighStiffness", "0.1"}, {"rayleighMass", "0.1"}});

    sofa::simpleapi::importPlugin("Sofa.Component.LinearSolver.Iterative");
    sofa::simpleapi::createObject(root, "CGLinearSolver", {{"iterations", "25"}, {"tolerance", "1e-12"}, {"threshold", "1e-12"}});

    sofa::simpleapi::importPlugin("Sofa.Component.Topology.Container.Grid");
    sofa::simpleapi::createObject(root, "RegularGridTopology",
        {
            {"name", "grid"},
            {"nx", std::to_string(2 * multiplier)}, {"ny", std::to_string(2 * multiplier)}, {"nz", std::to_string(10 * multiplier)},
            {"xmin", "-9"}, {"xmax", "-6"}, {"ymin", "0"}, {"ymax", "3"}, {"zmin", "0"}, {"zmax", "19"}
        });

    sofa::simpleapi::importPlugin("Sofa.Component.StateContainer");
    sofa::simpleapi::createObject(root, "MechanicalObject");

    sofa::simpleapi::importPlugin("Sofa.Component.Topology.Container.Dynamic");
    sofa::simpleapi::createObject(root, "TetrahedronSetTopologyContainer", {{"name", "topo"}});
    sofa::simpleapi::createObject(root, "TetrahedronSetTopologyModifier");
    sofa::simpleapi::createObject(root, "TetrahedronSetGeometryAlgorithms");

    sofa::simpleapi::importPlugin("Sofa.Component.Topology.Mapping");
    sofa::simpleapi::createObject(root, "Hexa2TetraTopologicalMapping", {{"input", "@grid"}, {"output", "@topo"}});

    sofa::simpleapi::importPlugin("Sofa.Component.Mass");
    sofa::simpleapi::createObject(root, "UniformMass", {{"totalMass", "320"}});

    sofa::simpleapi::importPlugin("Sofa.Component.Engine.Select");
    sofa::simpleapi::createObject(root, "BoxROI", {{"name", "box"}, {"box", "-10 -1 -0.0001  -5 4 0.0001"}});

    sofa::simpleapi::importPlugin("Sofa.Component.Constraint.Projective");
    sofa::simpleapi::createObject(root, "FixedProjectiveConstraint", {{"indices", "@box.indices"}});

    sofa::simpleapi::importPlugin("Sofa.Component.SolidMechanics.FEM.Elastic");
    sofa::core::objectmodel::BaseObject::SPtr ff;
    if (type == FF::Tetrahedron || type == FF::TetrahedronSmall)
    {
        ff = sofa::simpleapi::createObject(root, "TetrahedronFEMForceField",
            {{"youngModulus", "4000"}, {"poissonRatio", "0.3"}, {"method", type == FF::Tetrahedron ? "large" : "small"},
             {"topology", "@topo"}});
    }
    else if (type == FF::Corotational || type == FF::CorotationalParallel || type == FF::CorotationalTangent)
    {
        // the default rotation method for tetrahedra is "triangle", as TetrahedronFEMForceField
        ff = sofa::simpleapi::createObject(root, "CorotationalFEMForceField",
            {{"template", "Vec3,Tetrahedron"}, {"youngModulus", "4000"}, {"poissonRatio", "0.3"},
             {"consistentTangent", type == FF::CorotationalTangent ? "true" : "false"},
             {"computeForceStrategy", strategy(type)}, {"computeForceDerivStrategy", strategy(type)},
             {"topology", "@topo"}});
    }
    else
    {
        ff = sofa::simpleapi::createObject(root, "LinearSmallStrainFEMForceField",
            {{"template", "Vec3,Tetrahedron"}, {"youngModulus", "4000"}, {"poissonRatio", "0.3"},
             {"computeForceStrategy", strategy(type)}, {"computeForceDerivStrategy", strategy(type)},
             {"topology", "@topo"}});
    }

    sofa::simulation::node::initRoot(root.get());
    // a time step so that the rotations are not trivial
    for (int i = 0; i < nbSteps; ++i)
        sofa::simulation::node::animate(root.get(), 0.1_sreal);

    scene.forcefield = dynamic_cast<ForceField*>(ff.get());
    return scene;
}

sofa::VecDeriv_t<Vec3Types> randomVector(std::size_t n)
{
    std::mt19937 gen(42);
    std::uniform_real_distribution<SReal> dist(-1, 1);
    sofa::VecDeriv_t<Vec3Types> v(n);
    for (auto& d : v)
        d = {dist(gen), dist(gen), dist(gen)};
    return v;
}

template<FF type>
void BM_addDForce(benchmark::State& state)
{
    const auto scene = createScene(type, static_cast<int>(state.range(0)));
    auto* ff = scene.forcefield;
    if (!ff) { state.SkipWithError("no force field"); return; }

    const auto n = ff->getMState()->getSize();
    sofa::Data<sofa::VecDeriv_t<Vec3Types>> dx, df;
    dx.setValue(randomVector(n));
    df.setValue(sofa::VecDeriv_t<Vec3Types>(n));

    sofa::core::MechanicalParams mparams;
    mparams.setKFactor(1.);

    for (auto _ : state)
    {
        ff->addDForce(&mparams, df, dx);
        benchmark::ClobberMemory();
    }
    state.counters["elements"] = static_cast<double>(dynamic_cast<sofa::core::topology::BaseMeshTopology*>(scene.root->getObject("topo"))->getNbTetrahedra());
    state.counters["ns/element"] = benchmark::Counter(state.counters["elements"],
        benchmark::Counter::kIsIterationInvariantRate | benchmark::Counter::kInvert);
}

template<FF type>
void BM_addForce(benchmark::State& state)
{
    const auto scene = createScene(type, static_cast<int>(state.range(0)));
    auto* ff = scene.forcefield;
    if (!ff) { state.SkipWithError("no force field"); return; }

    const auto n = ff->getMState()->getSize();
    sofa::Data<sofa::VecDeriv_t<Vec3Types>> f, v;
    f.setValue(sofa::VecDeriv_t<Vec3Types>(n));
    v.setValue(sofa::VecDeriv_t<Vec3Types>(n));
    const auto* x = ff->getMState()->read(sofa::core::vec_id::read_access::position);

    sofa::core::MechanicalParams mparams;

    for (auto _ : state)
    {
        ff->addForce(&mparams, f, *x, v);
        benchmark::ClobberMemory();
    }
    state.counters["elements"] = static_cast<double>(dynamic_cast<sofa::core::topology::BaseMeshTopology*>(scene.root->getObject("topo"))->getNbTetrahedra());
    state.counters["ns/element"] = benchmark::Counter(state.counters["elements"],
        benchmark::Counter::kIsIterationInvariantRate | benchmark::Counter::kInvert);
}

/// Element part of the assembly: the accumulator discards the values, so the insertion in a sparse
/// matrix is not measured
template<FF type>
void BM_buildStiffnessMatrix(benchmark::State& state)
{
    const auto scene = createScene(type, static_cast<int>(state.range(0)));
    auto* ff = scene.forcefield;
    if (!ff) { state.SkipWithError("no force field"); return; }

    sofa::core::behavior::StiffnessMatrixAccumulator accumulator;
    sofa::core::behavior::StiffnessMatrix matrix;
    matrix.setMatrixAccumulator(&accumulator, ff->getMState(), ff->getMState());

    for (auto _ : state)
    {
        ff->buildStiffnessMatrix(&matrix);
    }
    state.counters["elements"] = static_cast<double>(dynamic_cast<sofa::core::topology::BaseMeshTopology*>(scene.root->getObject("topo"))->getNbTetrahedra());
}

/// Not a timing: checks that both force fields compute the same force and force derivative.
template<FF typeA, FF typeB>
void BM_checkEquivalence(benchmark::State& state)
{
    const auto a = createScene(typeA, static_cast<int>(state.range(0)), static_cast<int>(state.range(1)));
    const auto b = createScene(typeB, static_cast<int>(state.range(0)), static_cast<int>(state.range(1)));

    const auto n = a.forcefield->getMState()->getSize();
    const auto dxv = randomVector(n);

    double maxDiffDf = 0, maxDf = 0, maxDiffF = 0, maxF = 0;
    for (auto _ : state)
    {
        sofa::core::MechanicalParams mparams;
        mparams.setKFactor(1.);
        sofa::Data<sofa::VecDeriv_t<Vec3Types>> dx, dfA, dfB, fA, fB, v;
        dx.setValue(dxv);
        dfA.setValue(sofa::VecDeriv_t<Vec3Types>(n));
        dfB.setValue(sofa::VecDeriv_t<Vec3Types>(n));
        fA.setValue(sofa::VecDeriv_t<Vec3Types>(n));
        fB.setValue(sofa::VecDeriv_t<Vec3Types>(n));
        v.setValue(sofa::VecDeriv_t<Vec3Types>(n));

        // same positions for both
        const auto& xA = *a.forcefield->getMState()->read(sofa::core::vec_id::read_access::position);
        a.forcefield->addForce(&mparams, fA, xA, v);
        b.forcefield->addForce(&mparams, fB, xA, v);
        a.forcefield->addDForce(&mparams, dfA, dx);
        b.forcefield->addDForce(&mparams, dfB, dx);

        for (std::size_t i = 0; i < n; ++i)
        {
            maxDiffDf = std::max(maxDiffDf, (double)(dfA.getValue()[i] - dfB.getValue()[i]).norm());
            maxDf = std::max(maxDf, (double)dfA.getValue()[i].norm());
            maxDiffF = std::max(maxDiffF, (double)(fA.getValue()[i] - fB.getValue()[i]).norm());
            maxF = std::max(maxF, (double)fA.getValue()[i].norm());
        }
    }
    state.counters["relDiff_df"] = maxDiffDf / maxDf;
    state.counters["relDiff_f"] = maxDiffF / maxF;
}
}

BENCHMARK(BM_checkEquivalence<FF::Tetrahedron, FF::Corotational>)->Args({1, 0})->Args({2, 1})->Iterations(1)->Unit(benchmark::kMillisecond);
BENCHMARK(BM_checkEquivalence<FF::TetrahedronSmall, FF::Linear>)->Args({1, 0})->Args({2, 1})->Iterations(1)->Unit(benchmark::kMillisecond);

BENCHMARK(BM_addDForce<FF::Tetrahedron>)->Arg(2)->Arg(6)->Unit(benchmark::kMicrosecond);
BENCHMARK(BM_addDForce<FF::Corotational>)->Arg(2)->Arg(6)->Unit(benchmark::kMicrosecond);
BENCHMARK(BM_addDForce<FF::CorotationalParallel>)->Arg(2)->Arg(6)->Unit(benchmark::kMicrosecond);
BENCHMARK(BM_addDForce<FF::TetrahedronSmall>)->Arg(2)->Arg(6)->Unit(benchmark::kMicrosecond);
BENCHMARK(BM_addDForce<FF::Linear>)->Arg(2)->Arg(6)->Unit(benchmark::kMicrosecond);
BENCHMARK(BM_addDForce<FF::LinearParallel>)->Arg(2)->Arg(6)->Unit(benchmark::kMicrosecond);
BENCHMARK(BM_addForce<FF::Tetrahedron>)->Arg(2)->Arg(6)->Unit(benchmark::kMicrosecond);
BENCHMARK(BM_addForce<FF::Corotational>)->Arg(2)->Arg(6)->Unit(benchmark::kMicrosecond);
BENCHMARK(BM_addForce<FF::CorotationalParallel>)->Arg(2)->Arg(6)->Unit(benchmark::kMicrosecond);
BENCHMARK(BM_addForce<FF::TetrahedronSmall>)->Arg(2)->Arg(6)->Unit(benchmark::kMicrosecond);
BENCHMARK(BM_addForce<FF::Linear>)->Arg(2)->Arg(6)->Unit(benchmark::kMicrosecond);
BENCHMARK(BM_addForce<FF::LinearParallel>)->Arg(2)->Arg(6)->Unit(benchmark::kMicrosecond);
BENCHMARK(BM_buildStiffnessMatrix<FF::Tetrahedron>)->Arg(2)->Arg(6)->Unit(benchmark::kMicrosecond);
BENCHMARK(BM_buildStiffnessMatrix<FF::Corotational>)->Arg(2)->Arg(6)->Unit(benchmark::kMicrosecond);
BENCHMARK(BM_buildStiffnessMatrix<FF::TetrahedronSmall>)->Arg(2)->Arg(6)->Unit(benchmark::kMicrosecond);
BENCHMARK(BM_buildStiffnessMatrix<FF::Linear>)->Arg(2)->Arg(6)->Unit(benchmark::kMicrosecond);
BENCHMARK(BM_addForce<FF::CorotationalTangent>)->Arg(2)->Arg(6)->Unit(benchmark::kMicrosecond);
