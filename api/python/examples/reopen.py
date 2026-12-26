"""Did the name change before Ada lost contact with the disk?"""

from quorumkit import abd


class DoorDisk(abd.MemoryStore):
    fail_next = False

    def save(self, image: abd.Image) -> None:
        super().save(image)

        if self.fail_next:
            self.fail_next = False
            raise OSError("Lost contact after the write")


disk = DoorDisk()
sign = abd.Options(name=b"sign", peers=1, writer=0, initial=b"Moon")

with sign.create(0, disk) as ada:
    disk.fail_next = True
    try:
        ada.begin_write(b"Steve")
    except abd.SaveError as error:
        print(error.__cause__)

with sign.reopen(0, disk) as bo:
    answer = bo.begin_read().completed
    if isinstance(answer, abd.ReadResult):
        print("After restart:", answer.value.decode())
