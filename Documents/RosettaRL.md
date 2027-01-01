# Reinforcement learning with RosettaRL

RosettaRL trains a policy-value model from self-play search visits and final game outcomes. Start with the build below, then run the [complete MVP workflow](RosettaRLMVP.md). Run commands from the repository root.

## Build with LibTorch

`BUILD_RL` and `BUILD_RL_PYTHON` default to `OFF`; the simulator and `pyRosetta` need no Torch. The optional build needs the [normal prerequisites](../README.md#prerequisites), a compatible LibTorch/compiler ABI, and matching Torch/pybind11 headers. A CPU is sufficient.

This is the common build recipe for both trainers on Linux or Apple Silicon macOS. Use the selected Python interpreter's Torch installation for both C++ and Python:

```bash
python3 -m venv build/rl-venv
source build/rl-venv/bin/activate
python -m pip install -r requirements.txt
python -m pip install pybind11==3.0.4 numpy==2.4.4
# Linux: install CPU wheels so no CUDA toolkit is required.
python -m pip install torch==2.15.0 --index-url https://download.pytorch.org/whl/cpu
# On Apple Silicon macOS 14+, replace the preceding command with:
# python -m pip install torch==2.15.0

cmake -S . -B build/rl-python \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE="$VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake" \
  -DBUILD_RL=ON -DBUILD_RL_PYTHON=ON \
  -DPython_EXECUTABLE="$(python -c 'import sys; print(sys.executable)')" \
  -Dpybind11_DIR="$(python -m pybind11 --cmakedir)" \
  -DCMAKE_PREFIX_PATH="$(python -c 'import torch; print(torch.utils.cmake_prefix_path)')"
cmake --build build/rl-python --config Release --parallel 2 \
  --target UnitTests RosettaRL RosettaRLTests pyRosetta pyRosettaRL \
           RosettaRLWeightInterop RosettaRLTrainingReference RosettaRLSelfPlaySmoke
export PYTHONPATH="$PWD/build/rl-python/lib"
ctest --test-dir build/rl-python -C Release -L '^rl$' --no-tests=error --output-on-failure
```

For **native-only training**, use that configure command with `BUILD_RL_PYTHON=OFF` and `CMAKE_PREFIX_PATH=/absolute/path/to/libtorch` (or `Torch_DIR` pointing to its `share/cmake/Torch`). Build only `UnitTests`, `RosettaRL` and `RosettaRLTests`; omit the Python package installation, pybind11 override and `PYTHONPATH` export. Python remains a build/test prerequisite, but the C++ MVP validator uses only its standard library. Use a CPU LibTorch distribution with the C++11 ABI on Linux. CMake does not download Torch or configure CUDA.

On **Windows**, activate the virtual environment through `Scripts`, install CPU wheels, and supply explicit interpreter, pybind11 and Torch paths instead of POSIX shell substitutions. For a multi-configuration Release build, use `build/rl-python/bin/Release/RosettaRL.exe` and set `$env:PYTHONPATH` to the absolute `build/rl-python/lib/Release` directory. Match the LibTorch distribution to Debug/Release and the compiler ABI; CMake copies Torch DLLs beside the runtime targets. Do not mix unrelated Python/LibTorch binaries or incompatible pybind11 headers.

## Responsibilities

| Layer                                 | Owns                                                                                                       | Source API                                                                                                                                                                                                                                                        |
| ------------------------------------- | ---------------------------------------------------------------------------------------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Core `RosettaStone`, base `pyRosetta` | Game execution, observations/actions, information-set search, self-play, arena and replay codecs; no Torch | [Agents](../Includes/Rosetta/PlayMode/Agents/), [observation v1](ObservationSchema.md), [policy v1](PolicyActions.md)                                                                                                                                             |
| Optional `RosettaRLModel`             | C++ network, weight format, shared loss/target validation, tensor loading and checkpoint publication       | [PolicyValueNetwork.hpp](../Extensions/RosettaRL/Includes/RosettaRL/PolicyValueNetwork.hpp), [Training.hpp](../Extensions/RosettaRL/Includes/RosettaRL/Training.hpp)                                                                                              |
| Training frontends                    | Batch iteration, optimizer updates and reporting; both call the shared C++ operations                      | [NativeTrainer.hpp](../Extensions/RosettaRL/Includes/RosettaRL/NativeTrainer.hpp), [rosetta_rl_trainer.py](../Extensions/RosettaRL/Python/rosetta_rl_trainer.py)                                                                                                  |
| Workflow orchestration                | JSON/path validation, seeds, replay assembly, candidate validation, arena and promotion                    | [TrainingIteration.hpp](../Extensions/RosettaRL/Includes/RosettaRL/TrainingIteration.hpp), [ArtifactUtils.hpp](../Extensions/RosettaRL/Includes/RosettaRL/ArtifactUtils.hpp), [ModelPromotion.hpp](../Extensions/RosettaRL/Includes/RosettaRL/ModelPromotion.hpp) |

The optional library also packages the native frontend and orchestration. Torch dependencies stay in `Extensions/RosettaRL`; no optional library is linked back into the core. Deck/game rules belong in the core, tensor/model rules in the shared C++ model, and run configuration in orchestration. Existing C++ callers may continue including `NativeTrainer.hpp` for the shared training operations.

## Policy-value model

`PolicyValueNetwork` is one C++ `torch::nn::Module`, also exposed as a Python `torch.nn.Module`. `EncodeObservationBatch` produces owning CPU `int32[B,444]` tensors in [observation v1](ObservationSchema.md) order, including the schema version. `forward` checks shape, dtype, version and device; inputs must otherwise come from the observation encoder. Empty inference batches are supported.

The fixed architecture applies signed `log1p` in float32, converts to the parameter dtype, then uses `Linear(444,128)`, ReLU and two linear heads. Outputs are unmasked [policy v1](PolicyActions.md) logits `[B,4846]` and tanh values `[B]` in `[-1,1]`, relative to the acting player. IDs and flags are scalar features in this baseline. Legal masking and softmax belong outside the network: [ModelEvaluator](../Extensions/RosettaRL/Includes/RosettaRL/ModelEvaluator.hpp) adapts CPU float32 inference to the core evaluator's nonnegative policy weights.

Use `torch::manual_seed` / `torch.manual_seed` before construction. CPU/CUDA moves require input tensors on the model's device. Python `to`, `cpu`, `cuda`, dtype conversions, `train` and `eval` retain the same bound model; `parameters` and `named_parameters` expose its C++ parameters and gradients.

## Supported deck manifests

The core [DeckManifest](../Includes/Rosetta/PlayMode/Decks/DeckManifest.hpp) pairs a lowercase deck `id` (`a-z`, `0-9`, `_`, `-`) with a [Deck](../Includes/Rosetta/PlayMode/Decks/Deck.hpp). The deck owns the class, format and card counts. `GetSupportedDeckManifests()` lists the curated pool. `GetSupportedDeckManifest(id)` looks up a built-in identity and rejects unknown IDs. Base `pyRosetta` exposes copies through `supported_deck_manifests()` and `supported_deck_manifest(id)` without Torch. Editing the returned deck's entries leaves the pool unchanged. The underlying card objects are shared across decks.

| Built-in ID               | Class / format | Composition                                                          | Fingerprint                |
| ------------------------- | -------------- | -------------------------------------------------------------------- | -------------------------- |
| `fixed_deck_mirror_v1`    | Mage / Wild    | Original 15 cards, two copies each                                   | `fnv1a64:062677ca83ef7642` |
| `wild_warrior_minions_v1` | Warrior / Wild | Original 13 neutral minions, plus two Wisps and two Frostwolf Grunts | `fnv1a64:c54e787a7c3eea3a` |

### Construction and RL support

| Check             | C++                           | Python                         | Rules                                                                                                                              |
| ----------------- | ----------------------------- | ------------------------------ | ---------------------------------------------------------------------------------------------------------------------------------- |
| Current cards     | `deck.GetCards()`             | `deck.cards()`                 | One card per copy in the same order as `card_ids()`, including incomplete lists.                                                   |
| Current size      | `deck.GetNumOfCards()`        | `deck.num_of_cards()`          | Sum of the current copy counts, even after edits or a C++ move.                                                                    |
| Required size     | `deck.GetRequiredSize()`      | `deck.required_size()`         | 30 by default. All `DECK_RULE_MOD_DECK_SIZE` tags must agree on a positive total.                                                  |
| Deck construction | `deck.ValidateConstruction()` | `deck.validate_construction()` | Valid class and format, collectible cards allowed for both, copy limits and exactly the required size.                             |
| RL support        | `manifest.Validate()`         | `manifest.validate()`          | Valid ID and deck, then 30 cards and a reviewed class, format and [card pool](../Sources/Rosetta/PlayMode/Decks/DeckManifest.cpp). |

Wild decks can include Core-only cards such as Nozdormu the Eternal (`CS3_035`) and Core reprints. For example, one `CS2_029` and one `CORE_CS2_029` fill the two-copy limit for Fireball. `GetNumCardInDeck(id)` / `num_card_in_deck(id)` and deletion use the exact printing ID. RL still requires each exact ID to be in the reviewed pool.

The [card loader](../Sources/Rosetta/PlayMode/Loaders/CardLoader.cpp) restores the numeric size tags missing from the pinned card data. Prince Renathal (`REV_018`) requires 40 cards. Whizbang the Wonderful (`BOT_914`) and Zayle, Shadow Cloak (`DAL_800`) each require a single card. Their deck codes can use the `WHIZBANG` placeholder hero. Matching tags do not stack. Two cards requiring one slot still exceed the one-card limit. Conflicting requirements fail both size lookup and construction validation.

Both validators throw `std::invalid_argument` (Python `ValueError`) on failure. Revalidate after editing. A 30-card deck containing Prince Renathal fails construction because it needs 40 cards. A legal 40-card deck passes construction and fails manifest validation with `Unsupported RL deck size: 40`. The one-card decks also pass construction and fail RL validation.

`Deck::GetCards()` now returns `std::vector<Card*>`. Python `deck.cards()` returns a list of references to the same database cards. Neither API validates, pads or truncates the list. A 29-card draft returns 29 entries, and a 40-card deck returns all 40. For a fixed simulation array, replace `config.player1Deck = deck.GetCards()` with `config.player1Deck = GameConfig::MakeStartingDeck(deck)`. This checks construction and accepts exactly 30 cards before copying. Generating a playable deck from a single card remains unsupported. [#1152](https://github.com/utilForever/RosettaStone/issues/1152) tracks simulation of 40-card decks and the starting Health effect.

The support list covers the engine, observation v1, policy v1 and ordinary-draw information-set search together. It permits vanilla minions, Taunt, Charge, Fireball, Flamestrike, Mage/Warrior default hero powers and the startup Coin. Extra draws, secrets, choices, generation, transformations and unreviewed cards/classes remain rejected. Expanding the pool requires reviewing those layers and their regression tests. Formats follow the repository's pinned card data.

Manifest validation and [fixed-deck search](../Sources/Rosetta/PlayMode/Games/Determinization.cpp) check the same live card metadata. Each card must have a positive DBF ID that resolves to that card in the database. Validation and fingerprinting reject unsupported mechanics before search. These include secrets and effects that [observation v1](../Sources/Rosetta/PlayMode/Games/Observation.cpp) cannot encode. The latter checks reject nonzero `REBORN` or `UNTOUCHABLE`, `DORMANT` equal to 1, and nonzero `SPELLPOWER_NATURE` on minions. These restrictions apply only to RL.

`Fingerprint()` / `fingerprint()` validates the manifest first, then hashes compact JSON `[id,formatType,deckClass,sortedCards]` using numeric enum values and card-ID-sorted `[id,count]` pairs. FNV-1a-64 uses offset `14695981039346656037`, prime `1099511628211`, unsigned 64-bit wraparound and 16 lowercase hexadecimal digits after `fnv1a64:`. The fingerprint identifies the manifest. Keep separate hashes for card data and engine versions. Reordering entries preserves the fingerprint, but seeded shuffles depend on the insertion order returned by `Deck::GetCards()`.

```python
import pyRosetta

manifest = pyRosetta.supported_deck_manifest("fixed_deck_mirror_v1")
deck = manifest.deck
assert len(deck.cards()) == deck.num_of_cards() == deck.required_size() == 30
deck.validate_construction()  # Standalone check, also run by manifest.validate()
manifest.validate()
print(manifest.fingerprint())

preset = pyRosetta.DeckCode.decode("AAEBAb+RAwGtigMAAA==")
preset.validate_construction()
assert preset.required_size() == 1
assert [card.id for card in preset.cards()] == ["BOT_914"]
```

The editor and decoder share a 40-card capacity (`MAX_EDITABLE_DECK_SIZE` in C++, `pyRosetta.MAX_EDITABLE_DECK_SIZE` in Python) so the size modifier can be added last. `AddCard` / `add_card` rejects unknown IDs, zero counts, class or copy-limit violations and totals above 40 without changing the deck. Repeated additions update the count. `DeleteCard` / `delete_card` removes up to the available count and returns false for zero or missing cards. Removing the last size modifier leaves the other cards intact and restores the 30-card requirement.

`DeckCode::Decode` / `DeckCode.decode` requires one starting hero. It accepts collectible `HERO_SKINS` portraits, including default heroes, and the two preset heroes `BOT_914h` and `DAL_800h`. Adventure bosses and playable hero cards such as Frost Lich Jaina raise `Invalid hero` even though their type is `HERO`.

The decoder rejects truncated variable-length integers and values outside the nonnegative C++ `int` range. Each card group must fit in the remaining capacity. For example, after one single card, at most 19 pairs can follow. The decoder checks explicit copy counts as it reads them and checks the final list for excess cards and conflicting size modifiers. Incomplete lists are allowed. Invalid imports raise `std::runtime_error` (Python `RuntimeError`).

The console checks each deck through `GameConfig::MakeStartingDeck()`.

## Selecting a matchup

The C++ CLI and Python runners accept the same optional `matchup` field in [iteration](#one-alphazero-training-iteration) and [arena](#paired-seat-arena-evaluation) configs. For example, add this field to either config to give player 1 the Mage deck and player 2 the Warrior deck.

```json
{
  "matchup": {
    "player1": "fixed_deck_mirror_v1",
    "player2": "wild_warrior_minions_v1"
  }
}
```

Supply exactly two [built-in IDs](#supported-deck-manifests), one per seat. Swap the IDs to reverse the matchup or repeat either ID for a mirror. The iteration and arena runners reject unknown IDs before changing Torch settings or creating output directories. Both manifests must pass validation and share a format. Each deck stays in its assigned seat even when the starting player changes or the arena swaps evaluators.

Omit both `matchup` and `matchup_sampling` or set them to `null` to keep the original Mage mirror. Explicit choices appear in `config.matchup` in the iteration manifest and arena report.

In C++, [SelfPlayEpisodeConfig](../Includes/Rosetta/PlayMode/Agents/SelfPlayEpisode.hpp) and [ArenaConfig](../Includes/Rosetta/PlayMode/Agents/Arena.hpp) share the same `DeckMatchup`.

```cpp
using namespace RosettaStone::PlayMode;
const DeckMatchup decks{ "fixed_deck_mirror_v1", "wild_warrior_minions_v1" };
SelfPlayEpisodeConfig episode;
episode.matchup = decks;
ArenaConfig arena;
arena.matchup = decks;
arena.seeds = { { 1082, 42 } };
```

To replay an episode, initialize `ReplayGame` with `decks.MakeGameConfig(episode.startPlayer)` and `episode.gameSeed`, then apply the [recorded decisions](../Tests/UnitTests/PlayMode/Agents/SelfPlayEpisodeTests.cpp) in order. To reproduce the decisions from search, keep the seat order, starting player, seeds, search settings and deterministic evaluator fixed within the [same runtime](#c-and-python-training-parity).

### Sampling matchups

Use `matchup_sampling` in an iteration or arena config to sample a uniform ordered pair of decks. A run accepts only one of `matchup` and `matchup_sampling` with a non-null value.

```json
{
  "matchup_sampling": {
    "seed": 1132,
    "deck_ids": ["fixed_deck_mirror_v1", "wild_warrior_minions_v1"],
    "allow_mirrors": false
  }
}
```

The uint32 `seed` is required. Omitting `deck_ids` selects all curated decks in registry order. IDs must be unique, supported and share one format. By default, `allow_mirrors` is true and both seats draw independently. When false, the second seat draws from the remaining decks, so the pool needs at least two IDs. Resolved configs record the full ordered list and mirror setting.

The zero-based index counts newly generated episodes or arena seed pairs. Imported replay never advances it. Both games in an arena pair use the same decks. Each index initializes a local `std::mt19937` from `std::seed_seq{seed, index}`. For a draw from `n` decks, discard values at or above the largest multiple of `n` no greater than 2³², then take the remainder modulo `n`. This keeps deck selection independent of game length, shuffles, search and training.

In C++, assign `MatchupSampling{ deckIDs, 1132, false }` to `matchupSampling` on either config. Set `matchupIndex` on individual self-play calls. Inspect `result.provenance` or `arena.games[i].provenance` for the resolved pair.

Python can verify a recorded selection without Torch. Pass `deck_ids` as an ordered sequence such as a list or tuple. `sample_matchup` rejects sets and frozensets because their iteration order can change across processes. Both `seed` and `index` must be integers in the uint32 range. Booleans are invalid for either field.

```python
from pathlib import Path
import pyRosetta

replay = pyRosetta.SelfPlayReplay(4096)
record = replay.append_episode(Path("episode-0.rsep").read_bytes())
if record["sampling"] is not None:
    assert pyRosetta.sample_matchup(**record["sampling"]) == (
        record["player1"]["id"], record["player2"]["id"]
    )
```

## Training and held-out evaluation suites

The CLI and Python runners share the [v1 suite manifest](../Resources/RLSuites/v1.json). CMake embeds it in the build. Before using a suite, the runner checks the FNV-1a-64 checksum of the compact, sorted JSON against the fixed v1 value. A second checksum covers the two `GetCardIDs()` lists in final matchup seat order, including every copy in insertion order. This preserves seeded shuffles even when a deck edit leaves the composition fingerprint unchanged. Changing either deck's order or the final evaluation settings requires a new suite version.

Each named suite fixes the deck IDs, fingerprints, seat assignment and seeds. The iteration manifest and arena report include the full protocol under `suite_manifest`. Suite iterations also record `schema_versions.suite` so older promotion runners reject them. The runner rejects conflicting settings. Both `1` and `1.0` match the fixed arena `exploration` value. Seeds, counts and other integer settings still require JSON integers. Omitting `suite` keeps the standalone workflow and makes no holdout claim.

| Suite           | Use                                                               | Decks in seat order | Game / search seeds       |
| --------------- | ----------------------------------------------------------------- | ------------------- | ------------------------- |
| `training_v1`   | Self-play and replay for the familiar matchup                     | Mage / Mage         | 41000–41001 / 42000–42001 |
| `validation_v1` | Tune and select on the familiar matchup with new seeds            | Mage / Mage         | 51000–51001 / 52000–52001 |
| `final_v1`      | Report performance on an unseen deck composition and unseen cards | Mage / Warrior      | 61000–61003 / 62000–62003 |

Pair seeds by offset. Training uses initialization seed 43000 and replay seeds 44000–44001 for two updates. Validation and final evaluation run both candidate seats per pair with player 1 starting, four simulations, depth two, exploration 1.0, no root noise or action sampling, and a 512-decision cutoff. The final opponent is `uniform_policy_v1`. The Warrior deck shares 13 card IDs with Mage and adds Wisp (`CS2_231`) and Frostwolf Grunt (`CS2_121`). This small eight-game final measures their combined effect with a change of class and deck. It cannot isolate those effects or establish playing strength.

Use these JSON configs in order. Paths are relative to the configs. Use a fresh output directory for each run.

1. Run `RosettaRL iterate iteration.json` or Python `run_iteration`. The iteration records all three suites before training the candidate. Training search and exploration remain tunable.

   ```json
   {
     "suite": "training_v1",
     "output_dir": "run",
     "simulations": 4,
     "max_depth": 2
   }
   ```

2. Run `RosettaRL promote promotion.json` or `run_model_promotion`. Promotion checks the saved protocol against the build and only accepts `validation_v1` for a suite candidate. Use `arena` with the same validation suite for other tuning runs.

   ```json
   {
     "candidate_manifest": "run/manifest.json",
     "best_model": "best.pt",
     "output_dir": "selection",
     "arena": { "suite": "validation_v1" }
   }
   ```

3. Once selection is complete, run `RosettaRL arena final.json` or `run_arena_evaluation` on the selected weights. A first rejection leaves no `best.pt`. Keep final results out of subsequent tuning and selection.

   ```json
   { "suite": "final_v1", "candidate": "best.pt" }
   ```

The suite checks reject seed reuse across roles, including episode and batch increments. Before replay insertion, `training_v1` requires every episode to declare `"training_suite": "training_v1"` and match a training seed pair, the fixed decks and the starting seat. Promotion rechecks imported provenance even when the files have been archived. Only use starting weights and incumbents with the same holdout history. Weights and standalone batches carry no training history.

## Fixed-deck self-play episodes

[RunSelfPlayEpisode](../Includes/Rosetta/PlayMode/Agents/SelfPlayEpisode.hpp) shuffles each deck in its manifest order. Both players keep every opening card and the player going second receives the Coin. `FixedDeckMirrorConfig(startPlayer)` remains equivalent to `DeckMatchup{}.MakeGameConfig(startPlayer)`. The supported decks use deterministic effects and ordinary turn-start draws. Expanding the pool requires reviewing draw tracking, [observation limitations](ObservationSchema.md) and determinization first.

Both initial deck lists are public. At each `MAIN_ACTION`, [information-set search](../Includes/Rosetta/PlayMode/Agents/InformationSetSearch.hpp) samples the unknown cards from each seat's own list, ignoring list order. It fixes the actor's remembered draws and both seats' public reveals. The actual opponent hand, remaining deck orders and game RNG stay outside search. Evaluators receive the v1 observation and legal mask of the player to act in each sampled state. Episode provenance stays outside the evaluator inputs.

Self-play and arena track draw positions separately for each seat. A play reveals the card in that hand slot. The Coin has no deck position. A turn-start draw into a full hand reveals the newly burned card, and fatigue consumes no draw position. In the reviewed pool, plays, deaths and burns are public. Other mechanics need a visibility review before their graveyard events can be treated as public.

After each real action, the runner checks both seats' hand and deck counts. It also verifies that the actor's remaining cards keep their IDs and order, excluding the played slot. The runner enables the same checks in search with `turnStartDrawsOnly`. An unexpected change stops the search before the evaluator receives that position, even if the action would never be selected for play. The runner also checks turn-start burns and verifies remembered cards when the owner next acts.

Callers constructing [`FixedDeckInformationSet`](../Includes/Rosetta/PlayMode/Games/Determinization.hpp) directly supply the evidence for `knownDraws`. Leave unknown positions zero. The sampler checks consistency with the public lists and history, but cannot establish how a caller learned a card's identity.

Search, root noise and action sampling have separate random streams. The ambient game RNG is preserved.

Self-play mixes Dirichlet noise into legal root priors once. Alpha must be finite in `(0,1000]`, the fraction in `[0,1]`; zero fraction disables noise. During game turns `1..temperatureTurns`, actions use `visits^(1/temperature)`. Zero temperature or later turns choose most visits, then highest prior, then lowest policy index. The schedule counts player turns, not decisions. Training targets retain normalized visit counts. Evaluation disables both noise and sampling. See [InformationSetSearch.hpp](../Includes/Rosetta/PlayMode/Agents/InformationSetSearch.hpp) for search controls.

At least two simulations and positive depth/decision limits are required. A cutoff leaves pending NaN outcomes and cannot enter training; a terminal action exactly at the limit is complete. Each finalized decision is labeled by its saved acting seat: `+1` win, `0` draw, `-1` loss. Execution is single-threaded.

## Self-play sample v1

[SelfPlaySample](../Includes/Rosetta/PlayMode/Agents/SelfPlaySample.hpp) stores one finalized decision as exactly 26,022 little-endian bytes without padding. Python `struct` layout is `<4sII444i4846s4846ff`: `RSSP` magic, sample version 1, policy version 1, int32 observation (starting with observation version 1), uint8 legal mask, float32 visit probabilities, float32 outcome. Slot meanings live in the observation/policy schema documents.

The mask must be binary and nonempty, illegal-action probability exactly zero, and each probability finite in `[0,1]`. The exact stored sum must lie in `[0.99999,1.00001]`. Normalization rounds to float32 with ties to even and preserves the caller's floating-point environment; positive subnormals survive and signed zeros serialize as positive zero. Unknown versions, missing/trailing bytes, invalid targets and pending outcomes are rejected. Lower-precision casts can invalidate normalization.

Base `pyRosetta` exposes `serialize_self_play_sample` and `deserialize_self_play_sample` without Torch. Supply all flat observation/mask integer entries, real probabilities and a final outcome. The codec rejects masked, complex, date/time and object-array inputs; see the [Python codec tests](../Tests/PythonTests/test_self_play_sample.py) for numeric boundary cases and [golden fixture](../Resources/SchemaGolden/v1/self-play.rssp).

## Bounded self-play replay

[SelfPlayReplay](../Includes/Rosetta/PlayMode/Agents/SelfPlayReplay.hpp) is a single-threaded FIFO bounded by sample count. It validates a complete episode before insertion, then evicts oldest samples; an oversized episode retains its newest samples. Invalid appends leave the buffer unchanged. Uniform sampling is **with replacement**, so a batch can exceed the replay size; empty replay cannot be sampled.

Games run with `SelfPlayEpisodeConfig::evaluation = true` cannot declare a training suite, be serialized or enter training replay. For deterministic training, leave evaluation off and set `rootNoise.fraction` and `temperatureTurns` to zero. RSEP v3 files cannot distinguish legacy evaluation games from training games. Regenerate them with the [training suite](#training-and-held-out-evaluation-suites) before using them in `training_v1`, even if their seeds match.

`.rsep` episodes and `.rsbt` batches start with the four-byte magic, a little-endian uint32 version and a positive uint32 count, followed by that many unchanged `RSSP` records. `RSBT` v1 ends after the last record. Both `RSEP` v3 and v4 append a compact UTF-8 JSON object at byte `12 + count * 26022`, with sorted keys and no trailing newline. The final eight bytes store a little-endian FNV-1a-64 checksum of all preceding bytes (header, records and JSON). This detects accidental corruption and swapped provenance. It cannot authenticate the source.

Provenance v1 records `version`, `game_seed`, `search_seed`, `start_player` (1 or 2), and the `id` and `fingerprint` of `player1` and `player2`. The `sampling` field is null for fixed decks or contains the resolved sampling settings plus `index`. Replay checks both fingerprints and reproduces sampled selections before accepting any rows. Missing records, extra bytes, incompatible versions and stale or inconsistent metadata fail.

The iteration manifest records the versions of newly generated episodes in `schema_versions.episode` and `schema_versions.provenance`. Standalone runs write RSEP v3 with provenance v1. Suite runs write RSEP v4 with provenance v2, which adds the required nonempty `training_suite` string. Readers check that each episode header matches its provenance version. Standalone runs can import either format. Regenerate RSEP v1 and v2 episodes and their iteration manifests before reuse. Existing v1 samples, batches and model weights remain compatible.

Base `pyRosetta.SelfPlayReplay` exposes the same buffer. Both trainers load `.rsbt` through the shared C++ `ReadTrainingBatch` / Python `load_training_batch`; masks are validated before converting to tensors. Replay has no durable checkpoint or background writer: retain completed episode files and pass them to the next iteration.

## Native C++ training

[NativeTrainer](../Extensions/RosettaRL/Includes/RosettaRL/NativeTrainer.hpp) owns the C++ optimizer and run-local step count. Both frontends use [Training.cpp](../Extensions/RosettaRL/Training.cpp) for target validation and losses: mean policy cross-entropy over all logits, mean value squared error, and `1e-4 * sum(parameter²)`. Plain SGD uses the shared learning rate `0.01`, zero momentum and no optimizer weight decay.

Training requires a nonempty batch of raw int32 observations `[B,444]`, normalized policy targets `[B,4846]`, and outcomes `[B]` in `{-1,0,+1}`. Targets must match the model's floating dtype/device. Serialized samples/batches load on CPU with float32 targets; cast/move explicitly for other model dtypes/devices.

```bash
build/rl-python/bin/RosettaRL train weights.pt batch-1.rsbt batch-2.rsbt
```

The CLI processes files in order, reports pre-update losses, and saves once all batches succeed. It accepts one `.rssp`, a `.rsbt`, or a native `torch::save` vector of the three tensors per file. A missing weights file starts a CPU float32 model; an existing one resumes it. Checkpoints follow symbolic links and atomically replace the target while preserving the link. For other dtypes, use the C++ API and set the model dtype before loading.

## Python training

```python
import torch  # Load Torch's DLLs before the extension on Windows.
from pyRosettaRL import PolicyValueNetwork, load_training_batch
from rosetta_rl_trainer import train

model = PolicyValueNetwork().cpu().float()
# To resume: model.load_weights("weights.pt")
batches = (load_training_batch(path) for path in ["batch-1.rsbt", "batch-2.rsbt"])
policy_loss, value_loss, total_loss = train(model, batches, "weights.pt")
```

Python owns its `torch.optim.SGD` loop and calls the bound C++ model/loss/checkpoint operations. The returned losses are from the final batch before its update. Empty iterables fail; checkpoints are published only after every batch succeeds. Inference-mode targets can be consumed after leaving inference mode. For CUDA training, move the model and all three tensors to the same device. The complete iteration/arena workflow remains CPU float32.

## Shared model weights

C++ `SaveWeights`/`LoadWeights` and Python `save_weights`/`load_weights` exchange one format, accepting filesystem paths (including Unicode). The LibTorch archive contains `format = "RosettaStone.PolicyValueNetwork"`, `artifact_version`, `model_version`, `observation_version`, `policy_version` (all 1), and a `weights` dictionary of detached CPU tensors. Names/shapes are `shared.weight [128,444]`, `shared.bias [128]`, `policy.weight [4846,128]`, `policy.bias [4846]`, `value.weight [1,128]`, `value.bias [1]`.

Original floating dtypes are preserved; set the destination model to that dtype before loading. Validation and device transfers finish before replacing parameters, so a failed load preserves active weights. Successful loads preserve parameter handles, device, dtype, inference state and train/eval mode. Do not load concurrently with forward/backward or into an outstanding autograd graph.

These are weights-only artifacts: no optimizer, scheduler, gradients or RNG state. Native `torch::save(model, ...)` and Python `state_dict` files are different formats. Use trusted artifacts and matching Torch installations; architecture or library-version migration is unsupported. Plain SGD can resume the next update from shared weights and the same batch.

## One AlphaZero training iteration

Both frontends call [RunTrainingIteration](../Extensions/RosettaRL/Includes/RosettaRL/TrainingIteration.hpp). Save as `iteration.json`:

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

```bash
build/rl-python/bin/RosettaRL iterate iteration.json
# Alternative frontend; use a fresh output_dir for each run:
# python -m rosetta_rl_iteration iteration.json
```

Paths resolve relative to the config file, resolving symlinks before `..`. Unknown fields and invalid types fail. Only `output_dir` is required; it and its `.pending` sibling must be absent. Defaults are:

| Fields                                                                        | Defaults                                                          |
| ----------------------------------------------------------------------------- | ----------------------------------------------------------------- |
| `best_model`, `replay_episodes`                                               | `null` (seeded initialization), `[]` (ordered completed episodes) |
| `matchup`, `matchup_sampling`                                                 | `null`, `null` (Mage mirror)                                      |
| `episodes`, `replay_capacity`, `batch_size`, `training_steps`                 | `1`, `4096`, `32`, `1`                                            |
| `game_seed`, `search_seed`, `replay_seed`, `training_seed`                    | `1081`, `42`, `1081`, `1081`                                      |
| `simulations`, `max_depth`, `max_decisions`, `exploration`                    | `32`, `8`, `512`, `1.0`                                           |
| `root_noise_alpha`, `root_noise_fraction`, `temperature`, `temperature_turns` | `0.3`, `0.25`, `1.0`, `30`                                        |

Counts are positive integers except `temperature_turns`, which may be zero. Seeds and their per-episode/per-batch increments must fit uint32. Exploration and temperature are finite and nonnegative. A supplied missing/invalid `best_model` is an error. Player 1 starts every episode of the [selected matchup](#selecting-a-matchup). The example favors smoke speed. Defaults use deeper search and exploration. Exact validation lives in [TrainingIteration.cpp](../Extensions/RosettaRL/TrainingIteration.cpp).

The runner snapshots `initial.pt`, generates complete episodes, rebuilds bounded replay, samples batches and trains `candidate.pt`. It validates the candidate before publishing `manifest.json` with `status: "candidate_ready"`, resolved paths/config, schema versions, seeds, replay size and final pre-update losses. Custom Python callbacks must leave `initial.pt` unchanged, write the shared candidate format and return finite `(policy, value, total)` losses. The runner aborts publication if the initial weights change.

Use the published manifest to confirm success and validate weights when loading them. New v2 manifests store unsigned FNV-1a-64 checksums of the raw files in `weight_checksums.initial_model` and `weight_checksums.candidate`. Comparison checks each weight file it loads. Promotion checks the staged candidate. These checks detect accidental replacement.

Before using a run with `best_model: null` as the initialization baseline, comparison recreates the CPU float32 model from `training_seed` and checks its parameters against `initial.pt`, even when the file checksum matches. Use the same Torch runtime for this check. For older manifests without checksums, the original candidate bytes cannot be verified retroactively.

The runner validates every imported episode before setting Torch threads, seeding the generator or creating a model. Manifest v2 pairs `episode_provenance[i]` with `episodes[i]`, listing imports in input order before new episodes. The `episode_seeds` list covers only newly generated games.

The runner records `episode_provenance_checksum` as an unsigned 64-bit integer. It computes FNV-1a-64 over the compact UTF-8 JSON array `[episodes, episode_provenance]` with sorted object keys, unescaped Unicode and no trailing newline. This binds each recorded path to its metadata even after the original file is archived.

New files stage in `output_dir.pending`, then publish by directory rename. Exceptions remove owned staging; crashes may leave it behind. Existing best weights, episodes and manifests remain read-only. Carry forward a successful manifest's `episodes` as `replay_episodes` and the separately evaluated best as `best_model`. Iterations never auto-promote.

## Paired-seat arena evaluation

`RosettaRL arena CONFIG.json` and Python `run_arena_evaluation(config_path)` use the same [core arena](../Includes/Rosetta/PlayMode/Agents/Arena.hpp) and return JSON. Save as `arena.json`:

```json
{
  "candidate": "runs/iteration-001/candidate.pt",
  "incumbent": null,
  "seeds": [{ "game_seed": 1082, "search_seed": 42 }],
  "simulations": 32,
  "max_depth": 8,
  "max_decisions": 512,
  "exploration": 1.0,
  "start_player": 1
}
```

```bash
build/rl-python/bin/RosettaRL arena arena.json > arena-result.json
```

`seeds` is required and nonempty; each entry has exactly two uint32 seeds. Other defaults match the example except both models default to `null`, selecting uniform legal priors and zero leaf value. Supplied models must be shared float32 weights. `start_player` is 1 or 2; search limits follow self-play rules. Relative paths use the config directory; unknown fields fail.

Each seed runs the candidate in player 1 then player 2, retaining the [deck assigned to each seat](#selecting-a-matchup), starting player, shuffles and shared search budget. Each actor uses its own evaluator throughout search, including simulated opponent turns. Root noise and action sampling are disabled. Inference uses eval/no-grad with CPU autocast temporarily disabled.

Arena report v2 contains resolved settings, each game's `provenance`, seed, seat and outcome, and candidate-relative `score = (wins + 0.5 * draws) / games`. The `fixture` field gives the shared deck ID for fixed mirrors, `fixed_deck_matchup_v1` for different fixed decks or `sampled_matchup_v1` for sampled pairs. Any cutoff fails the run. Arena never modifies weights.

## Comparing agents

Run `RosettaRL compare compare.json` or `pyRosettaRL.run_agent_comparison(config_path)` to evaluate several agents on the same paired schedule. For example, train two `training_v1` iterations, starting the second from the first candidate. Save this as `compare.json`.

```json
{
  "suite": "validation_v1",
  "candidate_manifest": "second/manifest.json",
  "previous_manifests": ["first/manifest.json"]
}
```

For a single iteration from seeded initialization, omit `previous_manifests`. For resumed training, list the parent iterations from newest to oldest back to the seeded run. The runner checks that each saved `initial.pt` matches the preceding candidate's parameters, even if the live best model has changed. Additional previous checkpoints can follow. The comparison reads the published iteration manifests and weights without promoting a model or adding evaluation games to replay.

Use `validation_v1` for suite runs. Reserve `final_v1` for the selected model. For standalone iterations, omit `suite` and provide the [arena settings](#paired-seat-arena-evaluation) including `seeds`. Both seats keep the same decks, starter and game/search seeds across comparisons. Every search uses the same limits, exploration and information rules. A cutoff or invalid input fails the whole comparison.

Comparison runs with one Torch CPU thread. On success or failure, it restores the caller's thread count, CPU random generator state and default dtype.

Each row in `comparisons` reports games, wins, draws, losses and score from the left agent's perspective.

| `effect`         | Candidate                                               | Incumbent                                                        |
| ---------------- | ------------------------------------------------------- | ---------------------------------------------------------------- |
| `initialization` | Initialized network with MCTS                           | Uniform-policy, zero-value MCTS                                  |
| `search`         | Initialized or trained network with MCTS                | Same weights, highest legal policy probability, zero simulations |
| `learning`       | Trained candidate with MCTS                             | Its original initialized network with MCTS                       |
| `checkpoint`     | Trained candidate with MCTS                             | Each previous candidate with MCTS                                |
| `baseline`       | Trained candidate or each previous checkpoint with MCTS | Uniform-policy, zero-value MCTS                                  |

The `search` rows break policy ties by lowest legal index. Read the other rows at the recorded search budget. Four games per validation row are useful for checking the workflow but cannot establish a strength improvement.

- `agents` records each checkpoint's training config and per-iteration `compute`. `environment_interactions` counts real decisions in new self-play games before replay eviction. Imported games add zero. `training_samples` counts sampled rows including repeats (`training_steps × batch_size`). `training_seconds` covers the trainer call and `elapsed_seconds` covers the iteration through candidate validation. Older v2 manifests need their generated episodes to recover counts and report unavailable times as `null`.
- Each row's `compute` reports arena wall time and real decisions across both seats. Per-agent statistics include simulation budgets and totals, decision count, total decision time and `mean_decision_ms`. Timing starts with observation and ends after action decoding, before applying the action. The top-level `elapsed_seconds` also includes loading and checking artifacts. Wall times vary across runs.

When a manifest includes `compute`, comparison and promotion both require an integer `training_samples` equal to `training_steps × batch_size` and finite times satisfying `0 ≤ training_seconds ≤ elapsed_seconds`. Both checks run before evaluation.

Both runners check the recorded interaction total against the decisions in every available generated episode. With all files present, the total must match exactly. Each missing game adds between 1 and `min(max_decisions, 2^32 - 1)` decisions to the allowed range. The upper bound reflects the RSEP row count limit.

The recorded `replay_size` must also equal `min(replay_capacity, imported rows + environment_interactions)`. Each missing import contributes between 1 and `2^32 - 1` rows to this check. With no imports, a buffer below capacity gives the exact interaction total even if some generated files are missing. A full buffer gives a lower bound.

## Safe model promotion

`RosettaRL promote CONFIG.json` and Python `run_model_promotion(config_path)` evaluate archived candidate/incumbent snapshots. Save as `promotion.json`:

```json
{
  "candidate_manifest": "runs/iteration-001/manifest.json",
  "best_model": "models/best.pt",
  "output_dir": "runs/promotion-001",
  "threshold": 0.55,
  "arena": {
    "seeds": [{ "game_seed": 1082, "search_seed": 42 }],
    "simulations": 32,
    "max_depth": 8
  }
}
```

```bash
build/rl-python/bin/RosettaRL promote promotion.json
```

All fields except `threshold` are required; its default is `0.55` and range `(0.5,1]`. `arena` accepts the evaluation settings above except model paths. The manifest must be published and compatible, with a supported trainer/schema and finite losses. A missing best uses `uniform_policy_v1`; an existing invalid best fails. Paths use the config directory; output and `.pending` must be unused.

Before evaluation, promotion checks the manifest checksum when present, the imported paths against `replay_episodes`, and each newly generated path against the training run's `output_dir/episode-<index>.rsep`. It reconstructs each new matchup from the settings and seeds. For every available episode, promotion verifies the RSEP checksum and compares the file's provenance with the manifest. A missing import requires a valid `episode_provenance_checksum` and valid deck and sampling metadata. Keep the original imports for older v2 manifests that lack the checksum.

The decision directory retains `candidate.pt`, optional `incumbent.pt`, resolved `arena.json`, and `decision.json` with the training manifest, schemas, threshold and all game results. It records revision/dirty status, compiler, platform, Torch version, card-data hashes and CPU float32 execution. Identity is captured at CMake configure time: reconfigure/rebuild after source or card changes and preserve local changes for dirty builds.

Promotion holds `best_model.promotion-lock`, publishes the decision, then stages accepted weights inside that lock and atomically renames them over best. Rejection or failed evaluation preserves best. An `accepted` decision means the score passed; interruption after publishing the decision can still leave the old best. A successful command/API return confirms replacement completed.

Exceptions clean up owned staging/locks. After a crash, **confirm the original process stopped**, inspect the archived decision and best weights, then remove abandoned `.pending`/`.promotion-lock` directories. If a decision was published, retry with a fresh output directory. Other writers must not update best during promotion. Atomic publication protects against incomplete reads, without an `fsync` power-loss guarantee.

## C++ and Python training parity

Within the same engine, card data, standard library and Torch environment, immutable inputs and fixed seeds reproduce episode/batch bytes. Compare candidate parameters and outputs with `rtol=1e-5, atol=1e-6`, not serialized Torch archive bytes. Cross-platform/version or CPU/CUDA bitwise parity is not promised. Iteration sets the process-wide Torch seed and intra-op thread count (one), temporarily selects float32 initialization, and is single-threaded.

The `rl` CTest suite covers configuration/Unicode paths, failure preservation, model/artifact checks, weight exchange, both trainers, iteration/arena/promotion and both MVP smoke loops. Training parity compares seeded weights, outputs, losses, every gradient and one-step weights against a separate native process, then requires both trainers to overfit after 64 steps. See [the parity test](../Tests/PythonTests/test_rl_training_parity.py) for tolerances and thresholds.

The [CPU CI job](../.github/workflows/rl.yml) builds both frontends and runs this suite with required helper/module paths. Plain pytest may skip optional suites when those paths are missing; use CTest for RL verification. Platform-specific checks can still skip where unsupported. The [MVP guide](RosettaRLMVP.md#focused-verification) lists core checks and the separate 200-game strength evaluation.
