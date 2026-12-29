"""Check the marker that tells type checkers to read the SDK's annotations."""

from importlib.resources import files


def test_inline_types() -> None:
    assert files("quorumkit").joinpath("py.typed").is_file()
