# Validate the AlphaZero MVP

This workflow exercises the fixed Wild Mage mirror match through self-play, bounded replay, training, paired-seat evaluation and best-model promotion. It implements the acceptance workflow for [issue #1084](https://github.com/utilForever/RosettaStone/issues/1084). The [RosettaRL guide](RosettaRL.md) specifies the deck, model, schemas and each entry point. Run these commands from the repository root.

## Requirements and build

Use the [canonical RosettaRL build recipe](RosettaRL.md#build-with-libtorch), including its native-only and Windows notes. Both trainers share the same C++ model, artifact formats and workflow; the Python frontend additionally needs `BUILD_RL_PYTHON=ON` and the built modules on `PYTHONPATH`. The commands below use the Python-enabled build directory.

## Complete smoke loops

The same [validation script](../Scripts/validate_rl_mvp.py) runs either production trainer frontend, then the production native `promote` command. Promotion calls
the shared C++ arena. Each output directory must be new.

```bash
python Scripts/validate_rl_mvp.py build/rl-python/bin/RosettaRL \
  --trainer cpp --output build/mvp-smoke-cpp
python Scripts/validate_rl_mvp.py build/rl-python/bin/RosettaRL \
  --trainer python --output build/mvp-smoke-python
```

Native-only builds use the same `build/rl-python/bin/RosettaRL` path; run the `--trainer cpp` command above. CTest runs these same checks in temporary directories without retaining artifacts:

```bash
ctest --test-dir build/rl-python -C Release -R '^RosettaRLMVP' --output-on-failure
```

Each loop starts from seeded random weights, completes one self-play episode, samples two replay batches of four records, and performs two SGD updates. It evaluates the trained candidate against uniform-policy, zero-value MCTS over two paired seeds (game seeds 1082–1083, search seeds 42–43; four games) with two
simulations and depth one. These smoke seeds are separate from the acceptance suite. The script checks the real episode/batch artifacts, manifest, finite losses, seat pairing, score calculation, archived candidate, promotion decision and resulting best weights. It does not fabricate training manifests or hand-edit model parameters.

A smoke run verifies the pipeline, not playing strength: acceptance or rejection is valid if it agrees with the 0.55 threshold. Rejection leaves `best.pt` absent on this fresh run. The 200-game check below separately enforces playing strength. Failures exit nonzero; output directories are never silently reused or deleted. Run without `-O` or `-OO` and unset `PYTHONOPTIMIZE`: the validator rejects Python optimization before creating artifacts or launching training, since optimization would disable its assertion checks.

To run the generated configs directly, copy both input configs from the C++ smoke run above into a new directory. Artifact paths in these configs are relative to the config directory, so the copied configs use fresh output paths:

```bash
mkdir build/mvp-direct
cp build/mvp-smoke-cpp/iteration.json build/mvp-smoke-cpp/promotion.json build/mvp-direct/

build/rl-python/bin/RosettaRL iterate build/mvp-direct/iteration.json
# To use Python instead, replace the iterate command above with:
# python -m rosetta_rl_iteration build/mvp-direct/iteration.json
build/rl-python/bin/RosettaRL promote build/mvp-direct/promotion.json
```

## Fixed 200-game baseline evaluation

```bash
python Scripts/validate_rl_mvp.py build/rl-python/bin/RosettaRL \
  --trainer cpp --baseline --output build/mvp-baseline
```

`--trainer python` selects the other training frontend. This mode uses the same short training recipe as smoke and the following fixed evaluation suite. Both competitors receive exactly the same search settings. No evaluation episodes enter replay. This is a reproducible acceptance suite, not a sealed test set or evidence of generalization to unseen seeds.

| Setting                              | Value                                                               |
| ------------------------------------ | ------------------------------------------------------------------- |
| Training game/search seeds           | 1084 / 42                                                           |
| Training initialization/replay seeds | 1084 / 1084 (batch seeds 1084, 1085)                                |
| Self-play                            | 1 episode, 2 simulations, depth 1, no noise or temperature sampling |
| Replay/training                      | Capacity 4096, batch size 4, 2 SGD updates at learning rate 0.01    |
| Evaluation game seeds                | 20000 through 20099                                                 |
| Evaluation search seeds              | 30000 through 30099, paired by offset with game seeds               |
| Seat order                           | Candidate in player 1, then player 2 for each seed; player 1 starts |
| Evaluation search                    | 32 simulations, depth 8, exploration 1.0 for both competitors       |
| Evaluation exploration               | No root noise, no temperature sampling                              |
| Safety cutoff                        | 512 decisions; any unfinished game fails the run                    |
| Baseline                             | `uniform_policy_v1`: legal uniform priors and zero leaf value       |
| Pass criterion                       | `(wins + 0.5 * draws) / 200 >= 0.55`                                |

The script retains the report before exiting nonzero when the score misses the threshold. A four-game smoke score cannot satisfy this check. Keep all 200 games, including draws and losses; cutoffs cannot be counted as draws or discarded.

## Artifacts and reproduction

| Path under the chosen output directory           | Contents                                                                   |
| ------------------------------------------------ | -------------------------------------------------------------------------- |
| `iteration.json`, `promotion.json`               | Exact input settings, written before training/evaluation                   |
| `iteration/initial.pt`, `iteration/candidate.pt` | Initial and trained shared model weights                                   |
| `iteration/episode-0.rsep`                       | Completed self-play samples with actor-relative outcomes                   |
| `iteration/batch-*.rsbt`                         | The two sampled training batches                                           |
| `iteration/manifest.json`                        | Resolved configuration, schemas, seeds, losses and artifact paths          |
| `promotion/candidate.pt`, `promotion/arena.json` | Immutable evaluation snapshot and resolved arena config                    |
| `promotion/decision.json`                        | All game results, score, threshold, decision and runtime identity          |
| `best.pt`                                        | Published candidate, present only after acceptance                         |
| `validation.json`                                | Smoke/baseline mode, counts, decision, acceptance result and elapsed times |

The decision records engine revision/dirty status, compiler, platform, Torch version, card-data hashes and CPU float32 execution. Preserve the source changes for a dirty build. Reconfigure/rebuild after source or card-data changes. Retain the runtime environment and the artifact tree at its original location: manifests contain absolute resolved paths. Replay an archived evaluation without retraining:

```bash
build/rl-python/bin/RosettaRL arena build/mvp-baseline/promotion/arena.json \
  > build/mvp-baseline/repeated-arena.json
```

A completed report and a zero process exit status are both required. Interrupted runs may leave `.pending` directories or a promotion lock; inspect them before retrying, or choose a fresh output path. See [safe promotion](RosettaRL.md#safe-model-promotion) for failure recovery and preservation of an existing incumbent.

## Focused verification

```bash
build/rl-python/bin/UnitTests \
  --test-case='[Deck]*,[DeckManifest]*,[DeckString]*,[PlayerAction]*,[PolicyActions]*,[Observation]*,[SchemaGolden]*,[ReplayGame]*,[Determinization]*,[BatchedEvaluator]*,[PUCTSearch]*,[InformationSetSearch]*,[SelfPlaySample]*,[SelfPlayReplay]*,[SelfPlayEpisode]*,[Arena]*'
python -m pytest -q Tests/PythonTests/test_player_action.py \
  Tests/PythonTests/test_self_play_sample.py Tests/PythonTests/test_self_play_replay.py \
  Tests/PythonTests/test_deck.py Tests/PythonTests/test_deck_manifest.py \
  Tests/PythonTests/test_deck_code.py
ctest --test-dir build/rl-python -C Release -L '^rl$' --no-tests=error --output-on-failure
```

The [CPU CI job](../.github/workflows/rl.yml) runs these focused checks. CTest supplies the required binary/module paths for both trainers, parity, weight exchange and MVP smoke; plain pytest can skip optional integration suites without them. The 200-game evaluation stays separate from routine CTest runs.
