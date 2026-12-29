"""Can a voter reopen the listener after a failed apply?"""

import os
import subprocess
import sys
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory

from quorumkit import raft
from quorumkit._native import path

LAUNCHER = Path(__file__).with_name("voters.py")
if not LAUNCHER.exists():
    LAUNCHER = LAUNCHER.parents[3] / "tests" / "interop" / "raft" / "voters.py"

SUFFIX = "dylib" if sys.platform == "darwin" else "so"
TLS = path.with_name(f"libquorumkit_transport.{SUFFIX}").is_file()
LIVE = path.with_name(f"libquorumkit_raft_peer.{SUFFIX}").is_file()


def reopen(local: str, directory: str, keys: str, running: str) -> None:
    """Make each voter its own group. Break the sign on the first correction."""

    def fail(entry: raft.Entry) -> None:
        raise ValueError("broken sign")

    # Jump to the election deadline between wait and step.
    check = unittest.TestCase()
    clock = iter([0, 0, 10000, 10000])
    with raft.Peer(
        local,
        local,
        directory,
        bootstrap=[local],
        apply=fail,
        clock_ms=lambda: next(clock),
    ) as voter:
        other = Path(keys).with_name("a" if local != "a" else "b")
        with check.assertRaisesRegex(OSError, "roster"):
            voter.connect(other, timeout_ms=100)

        voter.connect(keys, timeout_ms=100)
        other_log = directory + "-copy"
        with (
            raft.Peer(
                local, local, other_log, bootstrap=[local], apply=fail
            ) as copy,
            check.assertRaisesRegex(OSError, "bind"),
        ):
            copy.connect(keys, timeout_ms=100)

        voter.step(0)
        check.assertTrue(voter.status.leader_ready)
        with check.assertRaises(raft.ApplicationError):
            voter.propose(voter.status.term, b"Steve")

        # The failed apply must release both the listener and the disk.
        entries: list[raft.Entry] = []
        with raft.Peer(
            local, local, directory, apply=entries.append
        ) as reopened:
            reopened.connect(keys, timeout_ms=100)
            while not entries:
                reopened.step()

            print(f"{local}: {entries[0].data.decode()}", flush=True)
            while Path(running).exists():
                reopened.step(50)


@unittest.skipUnless(TLS and LIVE, "SDK has no Raft over TLS")
class VoterTest(unittest.TestCase):
    def launch(self, *args):
        with TemporaryDirectory() as root:
            python = [sys.executable, "-I", "-Werror"]
            result = subprocess.run(
                [*python, LAUNCHER, *python, *args],
                env=dict(os.environ, TMPDIR=root),
                capture_output=True,
                check=False,
                text=True,
                timeout=15,
            )
            self.assertEqual(list(Path(root).iterdir()), [])
            return result

    def test_reopen(self):
        result = self.launch(__file__)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, "a: Steve\nb: Steve\nc: Steve\n")

    def test_stop_siblings_on_failure(self):
        for failure in (
            "sys.exit(1)",
            "print('partial', end='')",
            r"sys.stdout.buffer.write(b'\xff\n')",
            "print('x' * 500000)",
        ):
            with self.subTest(failure=failure):
                result = self.launch(
                    "-c",
                    "import sys, threading\n"
                    "if sys.argv[1] != 'b': threading.Event().wait()\n"
                    + failure,
                )
                self.assertNotEqual(result.returncode, 0)
                self.assertEqual(result.stdout, "")
                self.assertNotIn("ResourceWarning", result.stderr)

    def test_wait_for_clean_exit_after_the_reports(self):
        for failure in ("sys.exit(1)", "print('twice')"):
            with self.subTest(failure=failure):
                result = self.launch(
                    "-c",
                    "import sys\n"
                    "print('Steve', flush=True)\n"
                    "if sys.argv[1] == 'c': " + failure,
                )
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("Voter c failed", result.stderr)
                self.assertEqual(result.stdout, "")
                self.assertNotIn("ResourceWarning", result.stderr)


if __name__ == "__main__":
    reopen(*sys.argv[1:])
