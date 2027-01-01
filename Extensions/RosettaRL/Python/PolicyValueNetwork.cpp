// Copyright (c) 2026 Chris Ohk

#include <torch/python.h>

#include <pybind11/functional.h>
#include <pybind11/stl/filesystem.h>

#include <RosettaRL/ArenaEvaluation.hpp>
#include <RosettaRL/ModelPromotion.hpp>
#include <RosettaRL/Training.hpp>
#include <RosettaRL/TrainingIteration.hpp>

#include <fstream>

namespace py = pybind11;
using namespace RosettaStone::RL;

PYBIND11_MODULE(pyRosettaRL, module)
{
    py::module_::import("torch");

    module.attr("TRAINING_LEARNING_RATE") = TRAINING_LEARNING_RATE;

    torch::python::bind_module<PolicyValueNetworkImpl>(module,
                                                       "PolicyValueNetwork")
        .def(py::init<>())
        .def("save_weights", &PolicyValueNetworkImpl::SaveWeights,
             py::arg("filename"))
        .def("load_weights", &PolicyValueNetworkImpl::LoadWeights,
             py::arg("filename"))
        .def("training_losses", &ComputeTrainingLosses, py::arg("predictions"),
             py::arg("policy_targets"), py::arg("outcomes"))
        .def("save_checkpoint", &SaveTrainingCheckpoint, py::arg("filename"));

    const py::object modelType = module.attr("PolicyValueNetwork");
    const py::object init = modelType.attr("__init__");

    modelType.attr("__init__") = py::cpp_function(
        [init](const py::object& self, py::args args, py::kwargs kwargs) {
            init(self, *args, **kwargs);

            // ModuleWrapper shadows nn.Module methods on each instance.
            const py::object pop = self.attr("__dict__").attr("pop");

            for (const char* name :
                 { "to", "cpu", "cuda", "float", "double", "half", "train",
                   "eval", "zero_grad", "parameters", "named_parameters" })
            {
                pop(name, py::none());
            }
        },
        py::is_method(modelType));

    const py::object namedParameters = modelType.attr("named_parameters");

    modelType.attr("named_parameters") = py::cpp_function(
        [namedParameters](const py::object& self, py::args args,
                          py::kwargs kwargs) {
            // The C++ binding accepted recurse as a lone positional flag.
            if (args.size() == 1 && kwargs.empty() &&
                py::isinstance<py::bool_>(args[0]))
            {
                return namedParameters(self, py::arg("recurse") = args[0]);
            }

            return namedParameters(self, *args, **kwargs);
        },
        py::name("named_parameters"), py::is_method(modelType));

    const py::object moduleTo = modelType.attr("to");
    // Retain the C++ (dtype_or_device, non_blocking) overload.
    const py::cpp_function nativeTo(
        [moduleTo](const py::object& self, const py::object& destination,
                   bool nonBlocking) {
            return moduleTo(self, destination,
                            py::arg("non_blocking") = nonBlocking);
        },
        py::name("to"), py::is_method(modelType), py::arg("dtype_or_device"),
        py::arg("non_blocking") = false);

        modelType.attr("to") = py::cpp_function(
        [moduleTo](const py::object& self, py::args args, py::kwargs kwargs) {
            return moduleTo(self, *args, **kwargs);
        },
        py::name("to"), py::is_method(modelType), py::sibling(nativeTo));

    module.def(
        "load_training_batch",
        [](const std::filesystem::path& filename) {
            std::ifstream input(filename, std::ios::binary);
            TORCH_CHECK(input.is_open(),
                        "Cannot open training batch: ", filename);

            return ReadTrainingBatch(input);
        },
        py::arg("filename"));

    // Native autograd needs the GIL released. Python callbacks reacquire it.
    module.def("run_training_iteration", &RunTrainingIteration,
               py::arg("config_path"), py::arg("trainer_name"),
               py::arg("trainer_callback") = py::none(),
               py::call_guard<py::gil_scoped_release>());

    module.def("run_arena_evaluation", &RunArenaEvaluation,
               py::arg("config_path"));

    module.def("run_agent_comparison", &RunAgentComparison,
               py::arg("config_path"));

    module.def("run_model_promotion", &RunModelPromotion,
               py::arg("config_path"));
}
