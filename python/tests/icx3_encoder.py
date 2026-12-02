"""ICX3 encoder for the tests, written with struct independently of the reader."""

from __future__ import annotations

import struct
from dataclasses import dataclass, field
from typing import List

HEADER_FORMAT = "<4sHHhHIqQII"


@dataclass
class Record:
    """One ICX3 record as the DAQ writes it."""

    time: int = 0
    board_index: int = 0
    global_channel: int = 0
    board_channel: int = 0
    event_counter: int = 0
    trigger_time_ticks: int = 0
    n_events: int = 1
    samples: List[int] = field(default_factory=lambda: [0])
    extra_header_bytes: bytes = b""


def encode_record(record: Record) -> bytes:
    """Bytes of one record.

    :param record: the record.
    :return: header (40 bytes plus extra_header_bytes) and samples.
    """
    header = struct.pack(
        HEADER_FORMAT,
        b"ICX3",
        40 + len(record.extra_header_bytes),
        record.board_index,
        record.global_channel,
        record.board_channel,
        record.event_counter,
        record.time,
        record.trigger_time_ticks,
        len(record.samples),
        record.n_events,
    )
    samples = struct.pack(f"<{len(record.samples)}h", *record.samples)
    return header + record.extra_header_bytes + samples


def encode_records(records: List[Record]) -> bytes:
    """Bytes of a chunk file.

    :param records: records in file order.
    :return: the records one after the other.
    """
    return b"".join(encode_record(record) for record in records)
