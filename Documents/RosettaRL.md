# Reinforcement learning with RosettaRL

RosettaRL trains a policy-value model on PlayMode observations using Monte Carlo tree search (MCTS) visit distributions and final game outcomes. Run the commands below from the repository root after setting up the [Quick Start prerequisites](../README.md#prerequisites).

For the complete self-play → replay → training → arena → promotion workflow,
both trainer smoke loops and the fixed 200-game acceptance check, start with
[Validate the AlphaZero MVP](RosettaRLMVP.md).

## Build with LibTorch

`BUILD_RL` and `BUILD_RL_PYTHON` default to `OFF`. The core simulator and `pyRosetta` do not require LibTorch. To build the shared policy-value model and its tests, provide an existing [LibTorch installation](https://docs.pytorch.org/cppdocs/installing.html).

```bash
cmake -S . -B build/rl \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE="$VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake" \
  -DBUILD_RL=ON \
  -DCMAKE_PREFIX_PATH=/absolute/path/to/libtorch
cmake --build build/rl --config Release --target RosettaRL RosettaRLTests
ctest --test-dir build/rl -C Release -R '^RosettaRL(Tests|TrainCLI)?$' --output-on-failure
```

Alternatively, set `Torch_DIR` to `/absolute/path/to/libtorch/share/cmake/Torch`. Use a LibTorch build compatible with your compiler and C++ ABI. On Windows,
match Debug or Release with the LibTorch distribution; the RL targets copy their runtime DLLs beside the executables. On Linux, use the C++11 ABI distribution
with the default GCC ABI. A CPU-only distribution is sufficient; CMake does not download LibTorch or configure CUDA for you.

Torch headers, compiler options, and libraries are confined to `Extensions/RosettaRL`. `RosettaRLModel` provides the C++ model and trainer. Running `RosettaRL` without arguments runs the CPU tensor smoke test. `RosettaRLTests` checks observation packing, batched outputs, value bounds, gradients, seeded initialization, native archives, tiny-batch training, and device moves (CUDA checks run only when available).

## Policy-value model

`RosettaStone::RL::PolicyValueNetwork` is defined once as a `torch::nn::Module` in `<RosettaRL/PolicyValueNetwork.hpp>`. `EncodeObservationBatch` copies a span of [observation v1](ObservationSchema.md) records into an owning CPU `int32[B,444]` tensor, including `schemaVersion`, in canonical member/row-major order. `forward` accepts that tensor on the model's device and rejects incorrect shapes, dtypes, or versions. Empty batches are supported. Inputs must come from the observation encoder; the model does not revalidate game-state semantics.

The fixed MVP architecture applies `sign(x) * log1p(abs(x))` in float32, then converts the normalized features to the parameter dtype. This keeps large IDs and flags from dominating and avoids overflow with float16 parameters. A shared `Linear(444,128)` + ReLU feeds two registered linear heads. IDs and flags remain scalar features for this fixed-deck baseline. Outputs are a pair of unmasked [policy v1](PolicyActions.md) logits `[B,4846]` and tanh values `[B]` in `[-1,1]`, relative to the observation's acting player (`+1` win, `0` draw, `-1` loss). Both outputs are float32 by default. Apply legal-action masking and softmax outside the model; `BatchedEvaluator` expects nonnegative weights, not logits.

Call `torch::manual_seed(seed)` before construction for reproducible CPU initialization. Fixed seeds reproduce parameters and outputs for the same CPU batch and LibTorch environment; cross-version or CPU/CUDA bitwise parity is not promised. Use normal `model->to(torch::kCUDA)` and move the input tensor to the same device. All layers participate in `parameters()` and native LibTorch archives.

## Fixed-deck self-play episodes

The core C++ API in `<Rosetta/PlayMode/Agents/SelfPlayEpisode.hpp>` runs one complete mirror match without LibTorch. `FixedDeckMirrorConfig` initializes card data on first use and supplies both seats with the same Wild Mage deck: two copies of each card below. Shuffling uses the game seed. The fixed mulligan policy keeps every opening card (`skipMulligan = true`), with the normal Coin for the second player.

| Card ID   | Card                |
| --------- | ------------------- |
| `CS2_168` | Murloc Raider       |
| `CS2_171` | Stonetusk Boar      |
| `CS2_172` | Bloodfen Raptor     |
| `CS2_120` | River Crocolisk     |
| `CS2_173` | Bluegill Warrior    |
| `CS2_125` | Ironfur Grizzly     |
| `CS2_118` | Magma Rager         |
| `CS2_182` | Chillwind Yeti      |
| `CS2_179` | Sen'jin Shieldmasta |
| `CS2_119` | Oasis Snapjaw       |
| `CS2_200` | Boulderfist Ogre    |
| `CS2_201` | Core Hound          |
| `CS2_131` | Stormwind Knight    |
| `CS2_029` | Fireball            |
| `CS2_032` | Flamestrike         |

These cards use deterministic effects and ordinary turn-start draws. The fixture has no secrets, choices, generated cards, extra draws or hand/deck transformations. Its draw tracking relies on these restrictions; changing the deck requires reviewing them and the observation/determinization contracts.

```cpp
using namespace RosettaStone::PlayMode;
SelfPlayEpisodeConfig config;
config.gameSeed = 1078;
config.searchSeed = 42;
config.startPlayer = PlayerType::PLAYER1;
config.searchLimits = { 32, 8 };
config.maxDecisions = 512;
config.rootNoise = { 0.3, 0.25 }; // Dirichlet alpha and mixing fraction
config.temperature = 1.0;
config.temperatureTurns = 30;
UniformEvaluator evaluator;
const auto episode = RunSelfPlayEpisode(config, evaluator);
if (!episode.truncated)
{
    for (const auto& decision : episode.decisions)
    {
        const std::string bytes = decision.sample.Serialize();
        // Write bytes as one .rssp file for either trainer.
    }
}
```

Every `MAIN_ACTION` decision runs fresh information-set PUCT. Self-play mixes `(1 - fraction) * prior + fraction * Dirichlet(alpha)` into the legal root priors once, before action visits. Deeper nodes keep the evaluator's priors. Alpha must be finite and in `(0, 1000]` (`RootNoiseConfig::MAX_ALPHA`); larger values are rejected before search to avoid overflow in standard-library gamma samplers. The mixing fraction must be finite and in `[0, 1]`. A zero fraction disables noise. Gamma samples are normalized in log space to support small alpha; a single legal action keeps probability one.

During game turns `1..temperatureTurns` (inclusive), actions are sampled with weights `visits^(1 / temperature)`. Unvisited actions have zero probability. After that turn, or with zero temperature, the most-visited action wins, followed by highest prior and lowest policy index. Temperature must be finite and nonnegative. The schedule counts the game's alternating player turns, starting at one, rather than decisions: multiple actions within a turn use the same temperature. Setting `temperatureTurns = 0` disables sampling. Policy targets retain the normalized visit counts, regardless of the action-selection temperature.

Set `config.evaluation = true` to disable both noise and sampling and retain the existing deterministic visit/prior/index selection. Direct `SearchInformationSet` calls also remain noise-free unless given a `RootNoiseConfig`; `GetRootAction()` retains its deterministic behavior. `SampleRootAction(temperature, random)` exposes visit-count sampling and rejects a positive temperature when the root has no action visits.

The search seed advances independently of the game's RNG. Noise and action sampling use separate streams derived from the search seed without advancing the simulation seed stream. At least two simulations are required so a root action receives a visit. Depth and decision limits must be positive; PUCT exploration must be finite and nonnegative.

Each seat remembers its own draws. Search receives only that actor's remembered cards, public plays/burns, and public action checkpoints, never the other seat's private knowledge or either remaining deck order. The Coin has no initial-deck draw index. Public reveals remain known after cards leave the hand.

The result contains one decision/sample per applied action and absolute-seat outcomes in `[PLAYER1, PLAYER2]` order. Completed games label each sample using the seat saved before its action: +1 for a win, −1 for a loss, or 0 for a draw. Reaching `maxDecisions` while the game is still running returns `truncated = true` with `PLAYING` outcomes. Those samples retain pending NaN outcomes and the codec rejects them; do not train on an unfinished episode. A terminal action exactly at the limit still produces a completed episode.

The runner and evaluator API are C++ only, matching the existing search API. Finalized `.rssp` samples use the unchanged codec and can be consumed by both the C++ and Python trainers. Execution is single-threaded. Fixed game/search seeds and a deterministic evaluator reproduce actions and sample bytes within the same engine build, standard library and card data; the ambient RNG is preserved.

Run the focused smoke, noise, temperature and boundary tests with `UnitTests --test-case="[SelfPlayEpisode]*,[InformationSetSearch]*"`.

## Self-play sample v1

One sample records one decision. The observation belongs to the player who made that decision. Save that player's seat alongside the pending sample until the game ends. Label every decision by that seat with +1 for a win, 0 for a draw or −1 for a loss. A player can make several consecutive decisions in one turn.

Given a `ReplayGame replay` and its `InformationSetSearchResult search` at the same decision, capture the inputs before applying the next action.

```cpp
using namespace RosettaStone::PlayMode;
const auto seat = replay.GetCurrentPlayer()->playerType;
const auto mask = PolicyActions(replay.GetGame()).GetLegalMask();
SelfPlaySample sample{ FlattenObservation(EncodeObservation(replay.GetGame())),
                       mask, NormalizeVisitCounts(mask, search.actions) };
// After the episode finishes, use the seat saved with this decision.
sample.outcome = SelfPlayOutcome(replay, seat);
const std::string bytes = sample.Serialize();
```

`NormalizeVisitCounts` divides each action's visits by the sum of the root **action** visits. It rounds the exact integer ratio to the nearest float32, with ties to even, and restores the caller's floating-point environment. The initial root evaluation contributes no action visit. Unvisited legal moves retain mask value 1 and probability 0. A search with zero action visits has no training target. A pending sample requires a final outcome before serialization.

The file contains exactly 26,022 bytes, in the following order. All multibyte scalars are little-endian, with no padding. The versions fix each field's shape. Python's standard-library `struct` layout is `<4sII444i4846s4846ff`.

| Byte offset | Field               | Dtype and shape                                                                          |
| ----------: | ------------------- | ---------------------------------------------------------------------------------------- |
|           0 | Magic               | Four ASCII bytes `RSSP`                                                                  |
|           4 | Sample version      | uint32, value 1                                                                          |
|           8 | Policy version      | uint32, value 1                                                                          |
|          12 | Observation         | int32[444], starting with observation version 1, in canonical member and row-major order |
|       1,788 | Legal mask          | uint8[4846], in ascending policy-index order                                             |
|       6,634 | Visit-policy target | IEEE 754 float32[4846], in the same index order                                          |
|      26,018 | Outcome             | IEEE 754 float32 scalar, relative to the observation player                              |

Readers and writers require a binary mask with at least one legal action. Each probability must be finite and in [0, 1], and each masked action must have exactly zero probability. The exact sum of the stored float32 probabilities must be in [0.99999, 1.00001], inclusive. Both trainers apply the same bounds to the values in float16, bfloat16, float32 and float64 targets. Casting a sample to a lower precision can move its sum outside these bounds. Serialization preserves positive subnormal probabilities and writes either sign of zero as positive zero. The reader rejects unknown versions, truncated records and trailing bytes. The observation and policy specifications define the meaning of individual slots. [Observation v1](ObservationSchema.md) · [Policy v1](PolicyActions.md)

`SelfPlaySample::Deserialize(bytes)` reads the record in C++. Python's `pyRosetta` exposes the same codec without a Torch dependency. Supply flat rows with integer observation and mask entries, real-valued probabilities and a scalar outcome of −1, 0 or +1. Every entry must be present. The writer rejects masked NumPy entries, dates, time intervals, complex values and zero-dimensional object arrays. It checks ranges and illegal-action probabilities before rounding to the nearest float32, with ties to even. This rounding also applies to `Decimal` and `Fraction` inputs. Passing an `array.array` or `memoryview` through `iter()` preserves its stored probabilities, including subnormals. A generator computes each entry using the caller's floating-point settings. The shared golden file records the normal-turn fixture with 1 End Turn visit, 3 River Crocolisk visits and a loss for the acting Mage.

```python
from pathlib import Path
from pyRosetta import deserialize_self_play_sample, serialize_self_play_sample

data = Path("Resources/SchemaGolden/v1/self-play.rssp").read_bytes()
observation, legal_mask, policy, outcome = deserialize_self_play_sample(data)
assert serialize_self_play_sample(observation, legal_mask, policy, outcome) == data
```

For repeated writes from unmasked NumPy arrays, use a `memoryview` when each row has the native-endian dtype shown below (`int32` for the observation, `uint8` for the legal mask and `float32` for the policy target). This avoids creating a NumPy scalar for every entry. Pass `np.longdouble` policy arrays directly. For masked arrays, direct iteration lets the writer detect missing values.

```python
import numpy as np

obs = np.asarray(observation, dtype=np.int32)
mask = np.asarray(legal_mask, dtype=np.uint8)
target = np.asarray(policy, dtype=np.float32)
assert serialize_self_play_sample(
    memoryview(obs), memoryview(mask), memoryview(target), outcome
) == data
```

## Bounded self-play replay

`SelfPlayReplay` in `<Rosetta/PlayMode/Agents/SelfPlayReplay.hpp>` is an in-memory, single-threaded FIFO buffer with a positive capacity measured in samples. It accepts complete episodes atomically. When capacity is exceeded, it removes the oldest samples; an episode larger than capacity keeps only its newest samples. It validates every incoming record, including records that will be discarded, before replacing the buffer. An invalid or interrupted append leaves both its contents and size unchanged.

```cpp
const auto episode = RunSelfPlayEpisode(config, evaluator);
SelfPlayReplay replay(4096);
replay.AppendEpisode(episode);
const auto episodeBytes = SelfPlayReplay::SerializeEpisode(episode); // .rsep
const auto batchBytes = replay.SampleBatch(32, 1080);                // .rsbt
std::istringstream input(batchBytes);
const auto tensors = RosettaStone::RL::ReadTrainingBatch(input);
```

`SerializeEpisode` requires a nonempty completed result, consistent terminal outcomes and acting-player labels, and legal decision indices. Cutoffs and pending samples are rejected. The returned bytes contain only the finalized training samples, in decision order. Save those bytes in binary mode, or pass them directly to another buffer's `AppendEpisode(bytes)`.

Episode (`RSEP`) and batch (`RSBT`) envelopes have the same layout: four ASCII magic bytes, a little-endian uint32 envelope version (`1`), a little-endian uint32 positive record count, then exactly that many unchanged 26,022-byte `RSSP` records. Each record retains its sample, observation and policy versions and legal mask. Readers reject unknown versions, invalid samples, missing bytes (including a whole missing record), zero counts and trailing bytes. A batch cannot be inserted as an episode. The episode writer checks completion; the envelope is a training-data transport, not a saved game or proof that an arbitrary producer actually played a game.

`SampleBatch(batchSize, seed)` samples uniformly **with replacement**, so a positive batch size may exceed replay size. Empty replay cannot be sampled. A local `std::mt19937` and `std::uniform_int_distribution` reproduce the same ordered batch for the same buffer contents and seed within the same standard-library implementation. Sampling leaves replay and the ambient game RNG unchanged. `DeserializeBatch` validates a batch and returns its samples without LibTorch.

Python's base `pyRosetta` module exposes the same buffer without requiring Torch:

```python
from pathlib import Path
from pyRosetta import SelfPlayReplay
from pyRosettaRL import load_training_batch

replay = SelfPlayReplay(capacity=4096)
replay.append_episode(Path("episode.rsep").read_bytes())
assert len(replay) <= replay.capacity
Path("batch.rsbt").write_bytes(replay.sample_batch(batch_size=32, seed=1080))
observations, policy, outcomes = load_training_batch("batch.rsbt")
```

Both trainers read `.rsbt` through the same C++ loader, returning int32 observations, float32 policies and float32 outcomes in sampled order. The legal mask remains in the serialized records and is validated before tensor conversion. Replay itself has no database, background writer or durable checkpoint; retain completed episode files separately if needed.

Run core checks with `UnitTests --test-case="[SelfPlayReplay]*"` and `pytest Tests/PythonTests/test_self_play_replay.py` with the built `pyRosetta` on `PYTHONPATH`. With `BUILD_RL=ON` and `BUILD_RL_PYTHON=ON`, build `pyRosetta`, `pyRosettaRL` and `RosettaRLSelfPlaySmoke`, then run `ctest --test-dir build/rl-python -C Release -R '^RosettaRLSelfPlaySmoke$' --output-on-failure`. The smoke test generates a complete fixed-deck mirror match with deterministic evaluation settings, writes and reloads its episode, inserts it into replay, samples a batch and trains once in each frontend. It checks exact C++/Python batch values, identical seeded samples, schema preservation and rejection of interrupted batch writes.

## Native C++ training

`NativeTrainer` in `<RosettaRL/NativeTrainer.hpp>` updates the supplied model once per nonempty mini-batch. Pass the three tensors in replay row order.

| Tensor         | Shape and values for the default CPU model                                                                                                                                 |
| -------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Observations   | Raw `int32[B,444]` from `EncodeObservationBatch`                                                                                                                           |
| Policy targets | `float32[B,4846]` normalized MCTS visit probabilities in policy-index order. Each row sums to one within `1e-5`. The producer assigns zero probability to illegal actions. |
| Outcomes       | `float32[B]` final results from the acting player's perspective. Each entry must be +1 for a win, 0 for a draw or −1 for a loss.                                           |

The policy loss is mean cross-entropy against the visit distribution, using log-softmax over all 4,846 logits. The value loss is mean squared error. The total adds both losses and `1e-4 * sum(parameter²)` over every weight and bias. Each step uses plain SGD with learning rate `0.01` and zero momentum.

```cpp
using namespace RosettaStone::RL;
PolicyValueNetwork model;
NativeTrainer trainer(model);
const auto batch = EncodeObservationBatch(observations);
const auto result = trainer.TrainBatch(batch, policyTargets, outcomes);
trainer.SaveCheckpoint("weights.pt");
```

The CPU command reads one file per step, in argument order. A self-play sample feeds a batch of one after its legal mask and targets pass validation; a `.rsbt` replay batch supplies all its sampled rows. For pre-batched tensors, use LibTorch's `torch::save(std::vector<torch::Tensor>{batch, policyTargets, outcomes}, "batch.pt")`.

```bash
./build/rl/bin/RosettaRL train weights.pt batch-1.pt batch-2.pt
```

The CLI starts a new `float32` model if the weights file is missing or resumes an existing `float32` checkpoint. To resume another dtype through the C++ API, call `model->to(dtype)` with the checkpoint's dtype, then `model->LoadWeights(path)` before constructing `NativeTrainer`.

When resuming through a symbolic link, the command loads and updates the target file and preserves the link. The command reports the run-local step count and pre-update policy, value and total losses. It writes the checkpoint once all supplied batches succeed. Plain SGD needs only those weights to reproduce the next update on the same batch.

## Shared model weights

Use `model->SaveWeights("weights.pt")` and `model->LoadWeights("weights.pt")` for weight exchange. Both operations live in the shared C++ model. C++ accepts `std::filesystem::path`. Python accepts strings and `pathlib.Path` objects, including Korean filenames and directories on Windows. The LibTorch `OutputArchive` stores the following attributes.

| Attribute             | Version 1 value                                              |
| --------------------- | ------------------------------------------------------------ |
| `format`              | String `RosettaStone.PolicyValueNetwork`                     |
| `artifact_version`    | Integer `1`                                                  |
| `model_version`       | Integer `1` (the fixed architecture and normalization above) |
| `observation_version` | Integer `1`                                                  |
| `policy_version`      | Integer `1`                                                  |
| `weights`             | Dictionary from parameter name to detached CPU tensor        |

The six tensor names/shapes are `shared.weight [128,444]`, `shared.bias [128]`, `policy.weight [4846,128]`, `policy.bias [4846]`, `value.weight [1,128]`, and `value.bias [1]`. Their original floating-point dtypes are preserved. Set the destination model to the same dtype before loading; dtype conversion is deliberately explicit. Saved device placement is always CPU, so the file can move between CPU and CUDA runtimes.

Loading checks metadata, the complete parameter set, shapes, dtypes, dense layouts, and finite values before changing any parameter. Device transfers and allocations finish before parameter storage is replaced. A failed load preserves the active weights and outputs; a successful load preserves parameter handles, device, dtype, inference state, and training/evaluation mode. Loading inside `torch.inference_mode()` leaves an existing trainable model trainable. Do not load concurrently with forward/backward or in the middle of an outstanding autograd graph. Optimizer/scheduler state, gradients, RNG state, and experiment data are not stored or restored. Native `torch::save(model, ...)` archives and Python `state_dict` files are not this versioned format. Use trusted artifacts and matching PyTorch/LibTorch installations; arbitrary future architectures and library-version migration are outside this contract.

## Python bindings

To expose the same model and weight operations to Python, opt into `BUILD_RL_PYTHON` using the installed PyTorch package as the LibTorch source (PyTorch and pytest must already be installed in the selected interpreter):

```bash
cmake -S . -B build/rl-python \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE="$VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake" \
  -DBUILD_RL=ON -DBUILD_RL_PYTHON=ON \
  -DPython_EXECUTABLE="$(python -c 'import sys; print(sys.executable)')" \
  -DCMAKE_PREFIX_PATH="$(python -c 'import torch; print(torch.utils.cmake_prefix_path)')"
cmake --build build/rl-python --config Release \
  --target RosettaRL RosettaRLTests pyRosetta pyRosettaRL RosettaRLWeightInterop RosettaRLTrainingReference RosettaRLSelfPlaySmoke
ctest --test-dir build/rl-python -C Release \
  -R '^RosettaRL(Tests|WeightInterop|PythonTrainer|TrainingParity|SelfPlaySmoke)$' --output-on-failure
```

Add the directory containing the built `pyRosettaRL` module to `PYTHONPATH` (`build/rl-python/lib` for a single-configuration build; append `Release` for a multi-configuration build). On Windows, use explicit paths for the interpreter and its Torch CMake prefix. The optional binding uses PyTorch's C++ module wrapper, so the model is a `torch.nn.Module` backed by the same C++ parameters and forward implementation:

```python
import torch
from pyRosettaRL import PolicyValueNetwork

model = PolicyValueNetwork().eval()
model.load_weights("weights.pt")
batch = torch.zeros((2, 444), dtype=torch.int32)
batch[:, 0] = 1  # Observation schema version; real batches use the encoder.
logits, values = model(batch)
model.save_weights("python-weights.pt")
```

If PyTorch's bundled pybind11 headers and the installed development headers have different versions, select a matching package with `-Dpybind11_DIR=/path/to/pybind11/share/cmake/pybind11`. Mixing versions can fail in `pybind11/stl/filesystem.h`; the Windows CPU parity check uses PyTorch `2.7.0` with pybind11 `2.13.6`.

`cpu()`, `cuda(device)`, `eval()`, and `train()` return the same model. `float()`, `double()`, and `half()` also return the model and convert its parameters and existing gradients together.

`named_parameters()` yields names paired with the original C++ parameters. Use `dict(model.named_parameters())["policy.weight"]` to look up a parameter by name. `zero_grad(set_to_none=False)` zeros existing gradients in place. Passing `set_to_none=True` clears them to `None`.

The cross-runtime test saves in a separate native C++ process, loads and changes weights through Python, then loads the Python result in C++. Fixed CPU batch outputs are compared with `rtol=1e-5, atol=1e-6`. Corrupt, incomplete, and incompatible artifact tests also check that rejected loads leave every parameter unchanged.

## Python training

`rosetta_rl_trainer.train` takes the bound model, an iterable of replay batches and a checkpoint path. It updates the model once per batch with `torch.optim.SGD`. Both trainers use the same C++ target validation, policy and value losses, and L2 penalty.

```python
from pyRosettaRL import PolicyValueNetwork, load_training_batch
from rosetta_rl_trainer import train

model = PolicyValueNetwork()
paths = ["batch-1.pt", "batch-2.pt"]
batches = (load_training_batch(path) for path in paths)
policy_loss, value_loss, total_loss = train(model, batches, "weights.pt")
```

`load_training_batch` accepts the same self-play samples, replay batches and CPU tensor archives as the native trainer. In-memory batches use the same three tensors in observation, policy target and outcome order. You can prepare batches inside `torch.inference_mode()` and train on them after leaving that context. To train on CUDA, use `model = model.to("cuda")` and move all three batch tensors to the device reported by `next(model.parameters()).device`.

The returned losses describe the final batch before its update. After all batches succeed, the trainer atomically saves the updated weights in the shared format. To resume in Python, call `model.load_weights("weights.pt")` before `train`. The native trainer can resume from the same file.

## One AlphaZero training iteration

Both frontends consume the same JSON configuration and use the same C++ self-play,
replay and artifact validation code. The iteration runs on CPU float32 with one
Torch intra-op thread. It generates the requested number of complete fixed-deck
episodes, appends them to bounded replay, samples one batch per training step,
and trains a candidate. Self-play uses the initial model's values and a softmax
over **legal** policy logits. The candidate is never promoted automatically;
arena evaluation and best-model promotion are separate steps.

Save this small example as `iteration.json`:

```json
{
  "output_dir": "runs/iteration-001",
  "episodes": 1,
  "replay_capacity": 4096,
  "batch_size": 16,
  "training_steps": 2,
  "game_seed": 1081,
  "search_seed": 42,
  "replay_seed": 1081,
  "training_seed": 1081,
  "simulations": 2,
  "max_depth": 1,
  "max_decisions": 512,
  "root_noise_fraction": 0,
  "temperature": 0
}
```

Run either frontend with a fresh `output_dir` for each run:

```bash
./build/rl-python/bin/RosettaRL iterate iteration.json
PYTHONPATH=build/rl-python/lib python -m rosetta_rl_iteration iteration.json
```

Python also exposes `rosetta_rl_iteration.run_iteration(config_path)`. Each command
returns the published `manifest.json` path. The native command only needs
`BUILD_RL=ON`; the Python frontend additionally needs `BUILD_RL_PYTHON=ON`.

Paths are relative to the configuration file's directory. Existing path components,
including symbolic links, are resolved before normalizing `..`; the manifest stores
the resolved absolute paths. `output_dir` is required and must not exist. All
remaining fields are optional:

| Field                                     | Default       | Meaning                                                                                                                                                         |
| ----------------------------------------- | ------------- | --------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `best_model`                              | `null`        | Existing shared weights for self-play and training; omission or `null` bootstraps a model with `training_seed`. A supplied missing or invalid file is an error. |
| `replay_episodes`                         | `[]`          | Ordered paths to previously completed `.rsep` files. Rebuilds bounded FIFO replay before adding this run's episodes.                                            |
| `episodes`                                | `1`           | Number of new complete games; any cutoff fails the iteration.                                                                                                   |
| `replay_capacity`                         | `4096`        | Maximum number of retained samples.                                                                                                                             |
| `batch_size`                              | `32`          | Samples per batch, drawn with replacement.                                                                                                                      |
| `training_steps`                          | `1`           | Number of sampled batches and SGD updates.                                                                                                                      |
| `game_seed`, `search_seed`                | `1081`, `42`  | First episode's game and search seeds; each increments by the episode index.                                                                                    |
| `replay_seed`                             | `1081`        | First batch's sampling seed; increments by the batch index.                                                                                                     |
| `training_seed`                           | `1081`        | Torch seed for model initialization and training.                                                                                                               |
| `simulations`, `max_depth`                | `32`, `8`     | PUCT limits per decision; at least two simulations and positive depth.                                                                                          |
| `max_decisions`                           | `512`         | Episode safety cutoff.                                                                                                                                          |
| `exploration`                             | `1.0`         | Nonnegative PUCT exploration factor.                                                                                                                            |
| `root_noise_alpha`, `root_noise_fraction` | `0.3`, `0.25` | Root Dirichlet noise parameters.                                                                                                                                |
| `temperature`, `temperature_turns`        | `1.0`, `30`   | Self-play action sampling schedule.                                                                                                                             |

Counts must be positive integers, except `temperature_turns`, which may be zero.
Seeds are unsigned 32-bit integers; the full episode/batch seed sequence must fit.
Unknown fields and invalid types are rejected. Both seats use the fixed Mage deck,
with player 1 starting. The smoke settings above favor a short reproducibility
check; the defaults use deeper search and exploration.

The manifest records the resolved configuration, frontend, episode and batch
seeds, replay sample count, and artifact locations. `schema_versions` records
the artifact, model, observation, policy, sample and replay versions. `losses`
contains the final batch's pre-update `policy`, `value` and regularized `total`
losses, with `step` equal to the number of training updates. All losses must be
finite. A custom `run_training_iteration` callback must write the candidate and
return those three losses in policy/value/total order (`std::array<double, 3>`
in C++, or a three-element sequence in Python).

`initial.pt` snapshots the model that generated self-play and initialized
training. `.rsep` episodes and
`.rsbt` batches preserve the common replay format. `candidate.pt` is reloaded by
the shared weights validator before publishing `status: "candidate_ready"`.
Consumers must use a published manifest and revalidate the candidate when loading
it; the presence of a weights file alone does not mean an iteration succeeded.

All new files are staged in `output_dir.pending`, then published together by
renaming that sibling directory. Exceptions remove the owned staging directory.
A process crash may leave `.pending` behind; inspect or remove it before retrying
with that output path. Existing output or staging paths are rejected. The current
best weights, previous episode files and previous manifests are only read, so a
failed step cannot overwrite them. Keep input artifacts immutable for reproducible
reruns. To carry replay forward, pass a successful manifest's `episodes` array as
the next configuration's `replay_episodes`; supply the separately evaluated best
model as `best_model`.

Within the same engine build, card data, standard library and Torch environment,
fixed inputs/configuration/seeds reproduce episode and sampled batch bytes exactly.
Compare candidate parameters and outputs with `rtol=1e-5, atol=1e-6`; serialized
Torch archive bytes are not a reproducibility guarantee. Cross-platform or
cross-version equality is not promised. The runner sets the process-wide Torch
seed and intra-op thread count, temporarily selects float32 initialization while
preserving the caller's default dtype, and is intended for single-threaded execution.

Build `RosettaRL` and, for Python, `pyRosettaRL`, then run
`ctest --test-dir build/rl-python -C Release -R '^RosettaRLIteration(CLI)?$' --output-on-failure`.
The tests cover both trainer frontends, shared replay and candidate parity,
repeated seeded runs, and preservation of previous artifacts after failures.

## Paired-seat arena evaluation

Evaluate candidate weights against an incumbent with `RosettaRL arena CONFIG.json`
or Python's `pyRosettaRL.run_arena_evaluation(config_path)`. Both entry points call
the same C++ arena and return the same JSON report. A `null` model selects the
uniform-policy, zero-value MCTS baseline through the same search path.

```json
{
  "candidate": "iteration/candidate.pt",
  "incumbent": null,
  "seeds": [
    { "game_seed": 1082, "search_seed": 42 },
    { "game_seed": 1083, "search_seed": 43 }
  ],
  "simulations": 32,
  "max_depth": 8,
  "max_decisions": 512,
  "exploration": 1.0,
  "start_player": 1
}
```

```bash
build/rl/bin/RosettaRL arena arena.json > arena-result.json
```

```python
import json
from pyRosettaRL import run_arena_evaluation

result = json.loads(run_arena_evaluation("arena.json"))
print(result["wins"], result["draws"], result["losses"], result["score"])
```

Each seed entry runs two games in order: candidate in player 1, then candidate in
player 2. Both games reuse that entry's exact game and search seeds, keep the same
starting player, and shuffle the same fixed Mage mirror fixture. Only the agents'
seats swap. Search uses one shared simulation budget, depth and exploration
factor. Each real actor uses its own evaluator throughout its search, including
simulated opponent turns. Both agents see the same player-relative observation
and information-set rules; neither receives the opponent's actual hidden cards.
Root Dirichlet noise and temperature sampling are always disabled.

The report records the complete effective configuration with resolved model
paths, fixture identifier, seed and candidate seat for every game, decision
counts, and candidate-relative wins/draws/losses. `score` is
`(wins + 0.5 * draws) / games`, in `[0, 1]`. A safety cutoff fails the whole run;
unfinished games are never scored as draws or omitted from the denominator.
The API returns a report only after all games complete and never modifies model
weights or promotes a candidate.

`candidate` and `incumbent` default to `null`. Relative model paths resolve from
the config file's directory and must name valid shared float32 weights. `seeds`
must be a nonempty array of objects containing exactly `game_seed` and
`search_seed`, each an unsigned 32-bit integer. The remaining defaults are shown
above. `start_player` accepts only 1 or 2; simulations must be at least 2, depth
and decision limits positive, and exploration finite and nonnegative. Unknown
fields and invalid types are rejected. For a quick deterministic smoke run, use
two simulations, depth one and both models `null`.

The Torch-free C++ API is `<Rosetta/PlayMode/Agents/Arena.hpp>`:

```cpp
using namespace RosettaStone::PlayMode;
ArenaConfig config;
config.seeds = {{1082, 42}, {1083, 43}};
UniformEvaluator candidate;
UniformEvaluator incumbent;
const auto result = RunArena(config, candidate, incumbent);
const double score = result.GetScore();
```

Use `RosettaStone::RL::ModelEvaluator` with loaded CPU float32 models for the
same C++ path. Model inference runs in evaluation mode without gradients.
CPU autocast is disabled during inference, preserving float32 evaluation even
inside a Python autocast context; the caller's setting is restored on return or
error.
The file-based frontend sets Torch intra-op threads to one. Fixed immutable
weights, configuration and seeds reproduce reports within the same engine build,
card data, standard library and Torch environment; cross-platform or
cross-version equality is not promised. Keep the referenced weights alongside
the report because paths alone do not preserve their contents.

Run `UnitTests --test-case="[Arena]*,[SelfPlayEpisode]*"` for the core checks.
Build `RosettaRL` and, for Python, `pyRosettaRL`, then run
`ctest --test-dir build/rl-python -C Release -R '^RosettaRLArena(CLI)?$' --output-on-failure`
for frontend parity, baseline/model evaluation and invalid-config checks.

## Safe model promotion

`RosettaRL promote CONFIG.json` and
`pyRosettaRL.run_model_promotion(config_path)` run the same arena on archived
candidate/incumbent weights, save the decision, and replace the current best
only when `score >= threshold`. The default threshold is `0.55`; supplied
thresholds must be finite numbers in `(0.5, 1]`. The score includes draws as
half a win and uses all paired-seat games.

```json
{
  "candidate_manifest": "runs/iteration-001/manifest.json",
  "best_model": "models/best.pt",
  "output_dir": "runs/promotion-001",
  "threshold": 0.55,
  "arena": {
    "seeds": [
      { "game_seed": 1082, "search_seed": 42 },
      { "game_seed": 1083, "search_seed": 43 }
    ],
    "simulations": 32,
    "max_depth": 8
  }
}
```

```bash
build/rl/bin/RosettaRL promote promotion.json
```

```python
import json
from pyRosettaRL import run_model_promotion

decision = json.loads(run_model_promotion("promotion.json"))
print(decision["decision"], decision["arena"]["score"])
```

All fields except `threshold` are required. Paths resolve relative to the
promotion config; `output_dir` and its `.pending` sibling must be unused.
`candidate_manifest` must be a published `candidate_ready` iteration manifest
with supported schema versions, trainer and finite losses. Both weight
artifacts pass the shared model/version validator before evaluation. A missing
`best_model` uses the uniform-policy baseline; an existing invalid file fails
the run. `arena` accepts the evaluation settings above except `candidate` and
`incumbent`, which promotion supplies from its snapshots.

Each decision directory retains `candidate.pt`, `incumbent.pt` when one exists,
`arena.json` with the fully resolved evaluation settings, and `decision.json`.
Candidate and incumbent IDs identify these archived snapshots; the initial
baseline ID is `uniform_policy_v1`. The decision also records the original
paths, threshold, complete training manifest, schema versions, and arena
result, including each game's seeds, seats and outcome. Keep these snapshots
immutable. To repeat the arena decision, run `RosettaRL arena` on the archived
`arena.json` using the same engine build, card data and Torch environment.

The `runtime` record includes the engine revision and dirty flag, compiler,
platform, Torch version, card-file SHA-256 hashes and CPU float32 execution mode.
Build identity and card hashes are captured at CMake configuration time;
reconfigure and rebuild after source or card-data changes. Preserve the source
tree, including local changes for a dirty build, alongside the matching runtime
environment when retaining a reproducible experiment.

The runner holds `best_model.promotion-lock` to serialize promotions targeting
the same best path. It publishes the decision directory before staging accepted
weights at `best_model.promotion-lock/best.pt` and atomically renaming that file
over `best_model` on the same filesystem. Consumers using C++ `LoadWeights` or
Python `load_weights` therefore see a complete old or new shared artifact.
Rejected candidates and failed evaluation leave the incumbent unchanged.
`accepted` records a passing evaluation; an interruption after archiving the
decision can still leave the previous best in place. A successful command/API
return means the accepted replacement completed.

Exceptions clean up owned staging files and the lock. A process interruption
may leave `.pending` or `.promotion-lock` behind and blocks reuse of those paths.
After confirming the original process has stopped, inspect the archived decision
and best weights before removing abandoned staging/lock directories. Retry with
a fresh decision directory if one was already published. Atomic replacement
protects readers from incomplete files; it does not provide an `fsync` guarantee
against power loss. Other writers must not update the best path during promotion.

Build `RosettaRL` and `pyRosettaRL`, then run
`ctest --test-dir build/rl-python -C Release -R '^RosettaRLPromotion$' --output-on-failure`
for accepted/rejected decisions, incompatible versions, C++/Python loading and
interrupted-write checks.

## C++ and Python training parity

`RosettaRLTrainingParity` runs `RosettaRLTrainingReference` in a separate native process and compares it with `rosetta_rl_trainer.train`, using the same C++ model and loss implementation. Both construct a CPU float32 model with seed `1074` and use one intra-op thread. The native helper serializes the existing two-row `ReplayTrainingBatch`: consecutive acting-player observations from a fixed Mage replay, an End Turn target followed by a 25% End Turn / 75% Coin target, and outcomes `[+1,-1]`.

The test compares seeded parameters, both forward outputs, policy/value/regularized total losses, every named gradient, and every weight after one SGD step (`lr=0.01`, zero momentum and optimizer weight decay; L2 is included in the loss). All parity comparisons use `rtol=1e-5, atol=1e-6`, meaning `abs(python - native) <= 1e-6 + 1e-5 * abs(native)` elementwise. Shapes, dtypes, devices and parameter names must also match; non-finite values fail. Losses are computed in float32 and transported as float64 scalars. Comparison stops at the first mismatch and reports its stage and tensor name, such as `gradients.shared.weight`, together with numerical error details.

Both frontends must overfit the same batch after 64 steps. The final pre-update policy loss must be below `0.35`, value loss below `0.02`, and total loss below 15% of its initial value. The soft policy target has a minimum mean cross-entropy of about `0.2812`. After the final update, every policy probability and value must be within `0.1` absolute error of its target. The final pre-update component losses are also compared across frontends.

For a clean check, configure the Python-enabled build above in a new build directory, build `pyRosettaRL` and `RosettaRLTrainingReference`, then run:

```bash
ctest --test-dir build/rl-python -C Release -R '^RosettaRLTrainingParity$' --output-on-failure
```

The CTest supplies the module and helper paths. Ordinary pytest runs skip this cross-runtime test when the helper is not configured; a missing module or helper in the configured CTest is a failure. Use matching PyTorch/LibTorch installations. These are CPU tolerances within one build environment, not a promise of bitwise equality across platforms or GPUs, optimizer-state interchange, or frontend speed.
