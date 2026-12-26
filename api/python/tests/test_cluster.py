"""Check the local launcher with three small programs that know no Raft."""

import subprocess
import sys
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory

LAUNCHER = Path(__file__).with_name("cluster.py")
if not LAUNCHER.exists():
    LAUNCHER = LAUNCHER.parent.parent / "examples" / "cluster.py"

# A sends to B, B sends to C and C sends to A. Every voter uses call 7.
# Check the sender the launcher put on the request and the reply.
RING = """
import os, struct, sys
from pathlib import Path

peer = sys.argv[1].encode()
path = Path(sys.argv[2])
assert path.name == peer.decode()
path.mkdir()

write = sys.stdout.buffer.write
read = sys.stdin.buffer.read
header = struct.Struct('!ccQI')
next_peer = {b'a': b'b', b'b': b'c', b'c': b'a'}
write(header.pack(b'Q', next_peer[peer], 7, 3) + peer + b'\\x00!')
sys.stdout.buffer.flush()

seen = set()
for _ in range(2):
    kind, sender, call, size = header.unpack(read(14))
    assert call == 7 and size == 3
    data = read(size)
    if kind == b'Q':
        assert next_peer[sender] == peer and data == sender + b'\\x00!'
        write(header.pack(b'R', sender, 7, 3) + data)
        sys.stdout.buffer.flush()
    else:
        assert sender == next_peer[peer] and data == peer + b'\\x00!'
    seen.add(kind)

assert seen == {b'Q', b'R'}
result = f'{os.getpid()} {path}'.encode()
write(header.pack(b'D', peer, 0, len(result)) + result)
sys.stdout.buffer.flush()
assert read(14) == header.pack(b'S', b'-', 0, 0)
"""


class ClusterTest(unittest.TestCase):
    def launch(self, program):
        with TemporaryDirectory() as root:
            result = subprocess.run(
                [
                    sys.executable,
                    "-I",
                    "-Werror",
                    LAUNCHER,
                    sys.executable,
                    "-I",
                    "-c",
                    program,
                ],
                env={"TMPDIR": root},
                check=False,
                capture_output=True,
                text=True,
                timeout=10,
            )
            self.assertEqual(list(Path(root).iterdir()), [])
            return result

    def test_route_by_pipe(self):
        result = self.launch(RING)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stderr, "")

        lines = [line.split(maxsplit=2) for line in result.stdout.splitlines()]
        self.assertEqual([row[0] for row in lines], ["a:", "b:", "c:"])
        self.assertEqual(len({int(row[1]) for row in lines}), 3)
        self.assertEqual(len({row[2] for row in lines}), 3)

    def test_stop_siblings_on_failure(self):
        for failure, error in [
            ("sys.exit(1)", "IncompleteReadError"),
            ("write(b'Qd' + bytes(12))", "Invalid route"),
            ("write(b'Db' + bytes(12))", "Unexpected result"),
            (
                "write(b'Qb' + bytes(8) + bytes([255]) * 4 + bytes(500000))",
                "Packet too large",
            ),
        ]:
            with self.subTest(error=error):
                result = self.launch(
                    "import sys\n"
                    "if sys.argv[1] != 'a': sys.stdin.read()\n"
                    "write = sys.stdout.buffer.write\n" + failure
                )
                self.assertNotEqual(result.returncode, 0)
                self.assertIn(error, result.stderr)
                self.assertEqual(result.stdout, "")
