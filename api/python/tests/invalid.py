"""Exercise the same runtime checks an untyped Python caller gets."""

from collections.abc import Callable

import pytest


def rejects(
    reason: str, call: Callable[..., object], *args: object, **kwargs: object
) -> None:
    # A misspelled argument can also raise TypeError. Check the SDK's reason.
    with pytest.raises(TypeError, match=reason):
        call(*args, **kwargs)
