"""Match the value layouts and signatures in quorumkit/sharding.h."""

import ctypes as c

from quorumkit._native import library

INVALID = 1
NO_MEMORY = 2


class Range(c.Structure):
    _fields_ = [("start", c.c_uint64), ("stop", c.c_uint64)]


class Count(c.Structure):
    _fields_ = [("low", c.c_uint64), ("full", c.c_bool)]


class Row(c.Structure):
    _fields_ = [
        ("range", Range),
        ("group", c.c_uint64),
        ("generation", c.c_uint64),
    ]


class Route(c.Structure):
    _fields_ = [
        ("group", c.c_uint64),
        ("generation", c.c_uint64),
        ("term", c.c_uint64),
    ]


allows = library.quorumkit_row_allows
allows.argtypes = [Row, c.c_uint64, c.c_bool, c.c_uint64, Route]
allows.restype = c.c_bool

contains = library.quorumkit_range_contains
contains.argtypes = [Range, c.c_uint64]
contains.restype = c.c_bool

overlaps = library.quorumkit_range_overlaps
overlaps.argtypes = [Range, Range]
overlaps.restype = c.c_bool

within = library.quorumkit_range_within
within.argtypes = [Range, Range]
within.restype = c.c_bool

width = library.quorumkit_range_width
width.argtypes = [Range]
width.restype = Count

split = library.quorumkit_range_split
split.argtypes = [Range, c.c_uint64, c.POINTER(Range)]
split.restype = c.c_bool

join = library.quorumkit_range_join
join.argtypes = [Range, Range, c.POINTER(Range)]
join.restype = c.c_bool

partition = library.quorumkit_range_partition
partition.argtypes = [Count, c.c_uint64, c.POINTER(Range)]
partition.restype = c.c_int

create = library.quorumkit_ring_create
create.argtypes = [c.POINTER(Row), c.c_size_t, c.c_bool, c.POINTER(c.c_void_p)]
create.restype = c.c_int

reassign = library.quorumkit_ring_reassign
reassign.argtypes = [
    c.c_void_p,
    Row,
    c.c_uint64,
    c.c_uint64,
    c.POINTER(c.c_void_p),
]
reassign.restype = c.c_int

split_row = library.quorumkit_ring_split
merge_rows = library.quorumkit_ring_merge
for edit in (split_row, merge_rows):
    edit.argtypes = [c.c_void_p, Row, Row, Row, c.POINTER(c.c_void_p)]
    edit.restype = c.c_int

destroy = library.quorumkit_ring_destroy
destroy.argtypes = [c.c_void_p]
destroy.restype = None

lookup = library.quorumkit_ring_lookup
lookup.argtypes = [c.c_void_p, c.c_uint64]
lookup.restype = c.POINTER(Row)

query = library.quorumkit_ring_overlaps
query.argtypes = [c.c_void_p, Range, c.POINTER(Row), c.c_size_t]
query.restype = c.c_size_t
