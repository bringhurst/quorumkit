"""Which tag does Bob take home? Keep the reply with its request number."""

from dataclasses import dataclass
from typing import Generic, Literal, TypeVar

from quorumkit._native import uint64
from quorumkit.abd import _native as native
from quorumkit.abd._rules import Request, Tag

T = TypeVar("T")


class BusyError(RuntimeError):
    """This door refused a second call. Wait for its first call to finish."""


@dataclass(frozen=True, slots=True)
class ReadResult(Generic[T]):
    """The pair chosen by the query. A server can already have a later tag."""

    request: Request
    tag: Tag
    value: T


@dataclass(frozen=True, slots=True)
class WriteReceipt:
    """A majority saved this tag or a later one."""

    request: Request
    tag: Tag


def writer_id(writer: int | Literal["all"], peers: int) -> int:
    if not isinstance(writer, int):
        if type(writer) is str and writer == "all":
            return native.ALL_WRITERS
        raise TypeError('Choose a writer by number or use "all"')

    if uint64(writer) >= peers:
        raise ValueError("Choose a writer in the group")

    return writer
