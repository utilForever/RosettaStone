# Copyright (c) 2026 Chris Ohk

import argparse

# Load Torch's DLLs before the native extension on Windows.
from rosetta_rl_trainer import train

from pyRosettaRL import (
    PolicyValueNetwork,
    load_training_batch,
    run_training_iteration,
)


def run_iteration(config_path):
    """Run one CPU iteration with the Python trainer and shared JSON config.

    Returns the published manifest path. The current best model is read-only;
    the candidate is ready for a separate evaluation, never auto-promoted.
    """
    def train_candidate(initial_weights, batches, candidate):
        model = PolicyValueNetwork().cpu().float()
        model.load_weights(initial_weights)
        return train(model, (load_training_batch(path) for path in batches), candidate)

    return run_training_iteration(config_path, "python", train_candidate)


def main():
    parser = argparse.ArgumentParser(description="Run one AlphaZero training iteration")
    parser.add_argument("config", help="Path to the shared iteration JSON configuration")
    args = parser.parse_args()
    print(run_iteration(args.config))


if __name__ == "__main__":
    main()
