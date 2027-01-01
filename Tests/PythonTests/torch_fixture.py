# Copyright (c) 2026 Chris Ohk

from contextlib import contextmanager

import torch


@contextmanager
def unchanged_torch_state():
    original_threads = torch.get_num_threads()
    original_rng = torch.get_rng_state()
    original_dtype = torch.get_default_dtype()

    try:
        torch.set_num_threads(2)
        torch.default_generator.manual_seed(1337)
        torch.set_default_dtype(torch.float64)
        rng = torch.get_rng_state()
        yield
        assert torch.get_num_threads() == 2
        assert torch.equal(torch.get_rng_state(), rng)
        assert torch.get_default_dtype() == torch.float64
    finally:
        torch.set_num_threads(original_threads)
        torch.set_rng_state(original_rng)
        torch.set_default_dtype(original_dtype)
