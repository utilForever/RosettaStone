# Dependencies
find_package(Torch CONFIG QUIET)

if (NOT Torch_FOUND)
    message(FATAL_ERROR
        "BUILD_RL=ON requires LibTorch. Set CMAKE_PREFIX_PATH to the LibTorch "
        "installation, or Torch_DIR to its share/cmake/Torch directory. "
        "Use -DBUILD_RL=OFF to build without LibTorch.")
endif()

# Python interpreter for CLI tests
if (NOT TARGET Python::Interpreter)
    find_package(Python REQUIRED COMPONENTS Interpreter)
endif()

# LibTorch compile options
separate_arguments(torch_compile_options NATIVE_COMMAND "${TORCH_CXX_FLAGS}")

# Optional model, shared training operations and workflow orchestration.
# Simulation, search and replay remain in the Torch-free RosettaStone target.
add_library(RosettaRLModel STATIC
    PolicyValueNetwork.cpp Training.cpp NativeTrainer.cpp ModelEvaluator.cpp
    TrainingIteration.cpp ArtifactUtils.cpp ArenaEvaluation.cpp ModelPromotion.cpp
    Suites.cpp)

# Embed the same versioned protocol in the CLI and Python runners.
set(rl_suites "${RESOURCES_DIR}/RLSuites/v1.json")
file(READ "${rl_suites}" rl_suites_json)
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/SuiteManifest.hpp"
    CONTENT [[constexpr char SUITE_MANIFEST[] = R"json(@rl_suites_json@)json";]]
    @ONLY)
target_include_directories(RosettaRLModel PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")

# Identify the environment needed to repeat an archived arena decision.
get_target_property(rl_engine_sources RosettaStone SOURCES)
file(GLOB_RECURSE rl_build_inputs
    "${PROJECT_SOURCE_DIR}/Includes/Rosetta/*.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/*.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Python/*.py")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    ${rl_engine_sources} ${rl_build_inputs} ${RESOURCES_JSONS} "${rl_suites}"
    "${PROJECT_SOURCE_DIR}/.git/HEAD" "${PROJECT_SOURCE_DIR}/.git/index")
execute_process(COMMAND git rev-parse HEAD
    WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
    OUTPUT_VARIABLE rl_revision OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET)
execute_process(COMMAND git diff --quiet HEAD
    WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
    RESULT_VARIABLE rl_dirty ERROR_QUIET)
if (NOT rl_revision)
    set(rl_revision "unknown")
endif()
if (rl_dirty STREQUAL "0")
    set(rl_dirty 0)
else()
    set(rl_dirty 1)
endif()
file(SHA256 "${RESOURCES_DIR}/cards.json" rl_cards_sha256)
file(SHA256 "${RESOURCES_DIR}/cards.collectible.json" rl_collectible_sha256)
set_property(SOURCE ModelPromotion.cpp PROPERTY COMPILE_DEFINITIONS
    ROSETTA_RL_REVISION="${rl_revision}"
    ROSETTA_RL_DIRTY=${rl_dirty}
    ROSETTA_RL_CARDS_SHA256="${rl_cards_sha256}"
    ROSETTA_RL_COLLECTIBLE_SHA256="${rl_collectible_sha256}"
    ROSETTA_RL_COMPILER="${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}"
    ROSETTA_RL_PLATFORM="${CMAKE_SYSTEM_NAME}-${CMAKE_SYSTEM_PROCESSOR}")

target_include_directories(RosettaRLModel PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/Includes")
target_compile_options(RosettaRLModel PUBLIC ${torch_compile_options})
target_link_libraries(RosettaRLModel PUBLIC RosettaStone ${TORCH_LIBRARIES})

# RosettaRL executable
add_executable(RosettaRL main.cpp)
target_link_libraries(RosettaRL PRIVATE RosettaRLModel)

# Use wmain for Unicode paths
if (MINGW)
    target_link_options(RosettaRL PRIVATE -municode)
endif()

# RosettaRL tests
add_executable(RosettaRLTests
    Tests/ArtifactUtilsTests.cpp
    Tests/NativeTrainerTests.cpp
    Tests/PolicyValueNetworkTests.cpp
    Tests/WeightArtifactTests.cpp
)

target_link_libraries(RosettaRLTests PRIVATE RosettaRLModel doctest::doctest)

set(rl_runtime_targets RosettaRL RosettaRLTests)

# Python bindings
if (BUILD_RL_PYTHON)
    # Match PyTorch's pybind11 ABI
    execute_process(
        COMMAND "${Python_EXECUTABLE}" -c [[
import torch

definitions = []
for name in ("COMPILER_TYPE", "STDLIB", "BUILD_ABI"):
    value = getattr(torch._C, f"_PYBIND11_{name}", None)
    if value is not None:
        definitions.append(f'PYBIND11_{name}="{value}"')
print(";".join(definitions))
        ]]
        OUTPUT_VARIABLE torch_python_abi
        OUTPUT_STRIP_TRAILING_WHITESPACE
        COMMAND_ERROR_IS_FATAL ANY
    )

    find_library(TORCH_PYTHON_LIBRARY torch_python
        PATHS "${TORCH_INSTALL_PREFIX}/lib" NO_DEFAULT_PATH REQUIRED)

    pybind11_add_module(pyRosettaRL Python/PolicyValueNetwork.cpp)

    target_include_directories(pyRosettaRL BEFORE PRIVATE "${TORCH_INSTALL_PREFIX}/include")
    target_compile_definitions(pyRosettaRL PRIVATE ${torch_python_abi})
    target_link_libraries(pyRosettaRL PRIVATE RosettaRLModel ${TORCH_PYTHON_LIBRARY})

    file(GENERATE OUTPUT "$<TARGET_FILE_DIR:pyRosettaRL>/rosetta_rl_trainer.py"
        INPUT "${CMAKE_CURRENT_SOURCE_DIR}/Python/rosetta_rl_trainer.py")
    file(GENERATE OUTPUT "$<TARGET_FILE_DIR:pyRosettaRL>/rosetta_rl_iteration.py"
        INPUT "${CMAKE_CURRENT_SOURCE_DIR}/Python/rosetta_rl_iteration.py")

    # Native helper for Python weight tests
    add_executable(RosettaRLWeightInterop Tests/WeightArtifactInterop.cpp)
    target_link_libraries(RosettaRLWeightInterop PRIVATE RosettaRLModel)

    add_executable(RosettaRLTrainingReference Tests/TrainingReference.cpp)
    target_link_libraries(RosettaRLTrainingReference PRIVATE RosettaRLModel)

    add_executable(RosettaRLSelfPlaySmoke Tests/SelfPlaySmoke.cpp)
    target_link_libraries(RosettaRLSelfPlaySmoke PRIVATE RosettaRLModel)

    list(APPEND rl_runtime_targets pyRosettaRL RosettaRLWeightInterop
        RosettaRLTrainingReference RosettaRLSelfPlaySmoke)
endif()

# Project options
foreach(target RosettaRLModel ${rl_runtime_targets})
    set_target_properties(${target} PROPERTIES ${DEFAULT_PROJECT_OPTIONS})
    target_compile_options(${target} PRIVATE ${DEFAULT_COMPILE_OPTIONS})
endforeach()

# Copy LibTorch DLLs beside runtime targets
if (MSVC)
    file(GLOB torch_dlls "${TORCH_INSTALL_PREFIX}/lib/*.dll")

    if (torch_dlls)
        foreach(target IN LISTS rl_runtime_targets)
            add_custom_command(TARGET ${target} POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    ${torch_dlls} $<TARGET_FILE_DIR:${target}>
                VERBATIM
            )
        endforeach()
    endif()
endif()

# Register tests
add_test(NAME RosettaRL COMMAND RosettaRL)
add_test(NAME RosettaRLTests COMMAND RosettaRLTests)

# CLI training and checkpoint tests
add_test(NAME RosettaRLTrainCLI
    COMMAND Python::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/Tests/test_train_cli.py"
        $<TARGET_FILE:RosettaRL> $<TARGET_FILE:RosettaRLTests>
)

add_test(NAME RosettaRLIterationCLI
    COMMAND Python::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/Tests/test_iteration_cli.py"
        $<TARGET_FILE:RosettaRL>
)

add_test(NAME RosettaRLArenaCLI
    COMMAND Python::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/Tests/test_arena_cli.py"
        $<TARGET_FILE:RosettaRL>
)

add_test(NAME RosettaRLMVPCpp
    COMMAND Python::Interpreter "${PROJECT_SOURCE_DIR}/Scripts/validate_rl_mvp.py"
        $<TARGET_FILE:RosettaRL>
)

add_test(NAME RosettaRLMVPValidation
    COMMAND Python::Interpreter
        "${PROJECT_SOURCE_DIR}/Tests/PythonTests/test_rl_mvp_validation.py"
)

if (BUILD_RL_PYTHON)
    add_test(NAME RosettaRLMVPPython
        COMMAND ${CMAKE_COMMAND} -E env
            "PYTHONPATH=$<TARGET_FILE_DIR:pyRosettaRL>"
            "${Python_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/Scripts/validate_rl_mvp.py"
            $<TARGET_FILE:RosettaRL> --trainer python
    )

    add_test(NAME RosettaRLPromotion
        COMMAND ${CMAKE_COMMAND} -E env
            "PYTHONPATH=$<TARGET_FILE_DIR:pyRosettaRL>"
            "ROSETTA_RL_CLI=$<TARGET_FILE:RosettaRL>"
            "${Python_EXECUTABLE}" -m pytest -q
            "${PROJECT_SOURCE_DIR}/Tests/PythonTests/test_rl_promotion.py"
    )

    add_test(NAME RosettaRLArena
        COMMAND ${CMAKE_COMMAND} -E env
            "PYTHONPATH=$<TARGET_FILE_DIR:pyRosettaRL>"
            "ROSETTA_RL_CLI=$<TARGET_FILE:RosettaRL>"
            "${Python_EXECUTABLE}" -m pytest -q
            "${PROJECT_SOURCE_DIR}/Tests/PythonTests/test_rl_arena.py"
    )

    add_test(NAME RosettaRLIteration
        COMMAND ${CMAKE_COMMAND} -E env
            "PYTHONPATH=$<TARGET_FILE_DIR:pyRosettaRL>"
            "ROSETTA_RL_CLI=$<TARGET_FILE:RosettaRL>"
            "${Python_EXECUTABLE}" -m pytest -q
            "${PROJECT_SOURCE_DIR}/Tests/PythonTests/test_rl_iteration.py"
    )

    # C++/Python weight round-trip
    add_test(NAME RosettaRLWeightInterop
        COMMAND ${CMAKE_COMMAND} -E env
            "PYTHONPATH=$<TARGET_FILE_DIR:pyRosettaRL>"
            "ROSETTA_RL_INTEROP=$<TARGET_FILE:RosettaRLWeightInterop>"
            "${Python_EXECUTABLE}" -m pytest -q
            "${PROJECT_SOURCE_DIR}/Tests/PythonTests/test_rl_weights.py"
    )

    add_test(NAME RosettaRLPythonTrainer
        COMMAND ${CMAKE_COMMAND} -E env
            "PYTHONPATH=$<TARGET_FILE_DIR:pyRosettaRL>"
            "ROSETTA_RL_CLI=$<TARGET_FILE:RosettaRL>"
            "ROSETTA_RL_TESTS=$<TARGET_FILE:RosettaRLTests>"
            "ROSETTA_RL_INTEROP=$<TARGET_FILE:RosettaRLWeightInterop>"
            "${Python_EXECUTABLE}" -m pytest -q
            "${PROJECT_SOURCE_DIR}/Tests/PythonTests/test_rl_trainer.py"
    )

    add_test(NAME RosettaRLTrainingParity
        COMMAND ${CMAKE_COMMAND} -E env
            "PYTHONPATH=$<TARGET_FILE_DIR:pyRosettaRL>"
            "ROSETTA_RL_TRAINING_REFERENCE=$<TARGET_FILE:RosettaRLTrainingReference>"
            "${Python_EXECUTABLE}" -m pytest -q
            "${PROJECT_SOURCE_DIR}/Tests/PythonTests/test_rl_training_parity.py"
    )

    add_test(NAME RosettaRLSelfPlaySmoke
        COMMAND ${CMAKE_COMMAND} -E env
            "PYTHONPATH=$<TARGET_FILE_DIR:pyRosettaRL>"
            "ROSETTA_RL_SELF_PLAY_SMOKE=$<TARGET_FILE:RosettaRLSelfPlaySmoke>"
            "${Python_EXECUTABLE}" -m pytest -q
            "${PROJECT_SOURCE_DIR}/Tests/PythonTests/test_rl_self_play_smoke.py"
    )
endif()

# Keep the optional CPU regression suite selectable without the long baseline.
get_property(rl_tests DIRECTORY PROPERTY TESTS)
set_tests_properties(${rl_tests} PROPERTIES LABELS rl)
