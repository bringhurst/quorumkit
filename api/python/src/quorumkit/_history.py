"""Borrow immutable byte strings for the log comparison in history.h."""

import ctypes as c

from quorumkit._native import library


class Record(c.Structure):
    _fields_ = [("data", c.c_char_p), ("size", c.c_size_t)]


class Records(c.Structure):
    _fields_ = [("data", c.POINTER(Record)), ("count", c.c_size_t)]

    @classmethod
    def of(cls, records: tuple[bytes, ...]) -> "Records":
        # ctypes keeps the strings and descriptors alive. C reads the
        # recorded lengths, including bytes after a zero byte.
        array = (Record * len(records))()
        for index, record in enumerate(records):
            array[index] = Record(record, len(record))

        return cls(array, len(records))


class Reading(c.Structure):
    _fields_ = [
        ("log", c.c_uint64),
        ("reader", c.c_uint64),
        ("base", c.c_uint64),
        ("prior", Records),
        ("records", Records),
    ]


check_log = library.quorumkit_check_log
check_log.argtypes = [
    c.POINTER(Reading),
    c.POINTER(Reading),
    c.POINTER(c.c_uint64),
]
check_log.restype = c.c_int
