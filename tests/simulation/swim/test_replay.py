"""Which clock ran the timeout before the queued ACK?"""

import pytest
from measure import check
from reference import Network

PAUSE = "swim2 pause 2 0 0 0"


@pytest.fixture
def trace() -> str:
    events = Network("pause", [2, 0, 0, 0]).run()
    return "\n".join([PAUSE, *events, ""])


def test_pause(trace: str) -> None:
    stats = check([PAUSE], trace, trace, trace)
    assert stats["pause"]["false deaths"] == {4: 1}
    assert stats["pause"]["probes"] == {45: 1}


def test_first_difference(trace: str) -> None:
    # The timer was due at 3 ms. Replacing its deadline with the wake
    # time hides the pause even if the miss and all later counts agree.
    timeout = "36 0 timeout 1 3\n"
    index = trace.splitlines(keepends=True).index(timeout)
    changed = trace.replace(timeout, "36 0 timeout 1 36\n")
    mismatch = f"{PAUSE}, event {index}:"

    with pytest.raises(ValueError, match=f"^{mismatch}"):
        check([PAUSE], changed, trace)
    with pytest.raises(ValueError, match=f"^Lean {mismatch}"):
        check([PAUSE], trace, changed)
    with pytest.raises(ValueError, match=f"^replay {mismatch}"):
        check([PAUSE], trace, trace, changed)


def test_incomplete_replay(trace: str) -> None:
    before, _, _ = trace.partition("36 0 receive 4\n")
    with pytest.raises(ValueError, match="36 0 receive 4.*<end>"):
        check([PAUSE], trace, trace, before)

    with pytest.raises(ValueError, match="replay: extra events"):
        check([PAUSE], trace, trace, trace + PAUSE + "\n")
