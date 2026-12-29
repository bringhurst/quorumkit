"""Did the name change before Alice lost contact with the disk?"""

from quorumkit import abd


class DoorDisk(abd.MemoryStore):
    fail_next = False

    def save(self, image: abd.Image) -> None:
        # Let the new image reach disk before the caller loses contact.
        super().save(image)

        if self.fail_next:
            self.fail_next = False
            raise OSError("Lost contact after the write")


disk = DoorDisk()
sign = abd.Options(name=b"sign", peers=1, writer=0, initial=b"Gale")

with sign.create(0, disk) as alice:
    disk.fail_next = True
    try:
        alice.begin_write(b"Steve")
    except abd.SaveError as error:
        print(error.__cause__)

# A failed save stops the handle. Only the disk can tell Bob what survived.
with sign.reopen(0, disk) as bob:
    answer = bob.begin_read().completed
    if isinstance(answer, abd.ReadResult):
        print("After restart:", answer.value.decode())
