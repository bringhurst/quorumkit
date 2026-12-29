"""When will each desk stop waiting for the printer?"""

from quorumkit import swim

settings = swim.Settings(wait=3, period=10, grace=20, copies=3, room=2)
front = swim.Report(1, 0, swim.Health.ALIVE)
back = swim.Report(2, 0, swim.Health.ALIVE)
printer = swim.Report(3, 7, swim.Health.ALIVE)

with (
    swim.Detector(
        1, boot=4, now=0, others=[back, printer], settings=settings
    ) as a,
    swim.Detector(
        2, boot=5, now=0, others=[front, printer], settings=settings
    ) as b,
):
    # Drop the ping. Only the front desk has seen a miss at 10 ms.
    lost = a.probe(0, 3)
    waiting = a.timeout(3, lost.timers[0])
    miss = a.timeout(10, waiting.timers[0])
    print("A suspects C at", miss.changes[0].observed_at)

    # B starts its own 20 ms wait when the news reaches it on this ping.
    ping = a.probe(10, 2)
    reply = b.receive(16, 1, ping.outgoing[0].data)
    answer = a.receive(17, 2, reply.outgoing[0].data)
    print("B suspects C at", reply.changes[0].observed_at)

    print("A's alarm:", answer.timers[0].due)
    print("B's alarm:", reply.timers[0].due)
