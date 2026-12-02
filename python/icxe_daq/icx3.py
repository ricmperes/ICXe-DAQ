"""Read ICX3 waveform chunks written by icxe-daq (docs/data_format.md, "ICX3 waveform records").

A chunk file is a sequence of records without a file header. Each record is one channel
waveform: a little-endian header (40 bytes in this version, its size stored in the header)
followed by the int16 samples.
"""

from __future__ import annotations

import struct
from dataclasses import dataclass
from pathlib import Path
from typing import Sequence, Union

import numpy as np

MAGIC = b"ICX3"
HEADER_BYTES = 40
SAMPLE_PERIOD_NS = 2

RECORD_HEADER_DTYPE = np.dtype(
    [
        ("magic", "S4"),
        ("header_bytes", "<u2"),
        ("board_index", "<u2"),
        ("global_channel", "<i2"),
        ("board_channel", "<u2"),
        ("event_counter", "<u4"),
        ("time", "<i8"),
        ("trigger_time_ticks", "<u8"),
        ("n_samples", "<u4"),
        ("n_events", "<u4"),
    ]
)

WAVEFORM_DTYPE = np.dtype(
    [
        ("time", np.int64),
        ("endtime", np.int64),
        ("global_channel", np.int16),
        ("board_index", np.uint16),
        ("board_channel", np.uint16),
        ("event_counter", np.uint32),
        ("trigger_time_ticks", np.uint64),
        ("n_samples", np.uint32),
        ("n_events", np.uint32),
        ("sample_start", np.int64),
    ]
)

_COPIED_FIELDS = (
    "time",
    "global_channel",
    "board_index",
    "board_channel",
    "event_counter",
    "trigger_time_ticks",
    "n_samples",
    "n_events",
)

PathLike = Union[str, Path]


@dataclass(frozen=True)
class Waveforms:
    """Waveforms of one or more chunks.

    :param headers: one row per waveform (WAVEFORM_DTYPE), in file order. ``time`` is the Unix
        time of the first sample in ns, ``endtime`` the time just after the last sample,
        ``sample_start`` the index of the first sample in ``samples``.
    :param samples: the samples of all waveforms one after the other (int16 ADC codes).
    """

    headers: np.ndarray
    samples: np.ndarray

    def __len__(self) -> int:
        return len(self.headers)

    def waveform(self, index: int) -> np.ndarray:
        """Samples of one waveform.

        :param index: row in ``headers``.
        :return: view into ``samples``.
        """
        header = self.headers[index]
        first_sample = int(header["sample_start"])
        return self.samples[first_sample : first_sample + int(header["n_samples"])]

    @classmethod
    def empty(cls) -> "Waveforms":
        """No waveforms.

        :return: Waveforms with zero rows and zero samples.
        """
        return cls(np.zeros(0, dtype=WAVEFORM_DTYPE), np.zeros(0, dtype=np.int16))

    @classmethod
    def concatenate(cls, parts: Sequence["Waveforms"]) -> "Waveforms":
        """Join several Waveforms (e.g. consecutive chunks) in the given order.

        :param parts: Waveforms to join.
        :return: one Waveforms; ``sample_start`` refers to the joined ``samples``.
        """
        if not parts:
            return cls.empty()
        headers = np.concatenate([part.headers for part in parts])
        sample_counts = [len(part.samples) for part in parts]
        part_sample_starts = np.cumsum([0] + sample_counts[:-1])
        headers["sample_start"] += np.repeat(part_sample_starts, [len(part) for part in parts])
        return cls(headers, np.concatenate([part.samples for part in parts]))


def _record_layout(data: bytes, source: str) -> tuple[np.ndarray, np.ndarray]:
    """Walk the records and check their framing.

    :param data: content of a chunk file.
    :param source: name used in error messages.
    :return: byte offset of each record and its header size.
    """
    record_offsets = []
    header_sizes = []
    offset = 0
    while offset < len(data):
        if len(data) - offset < HEADER_BYTES:
            raise ValueError(f"{source}: truncated ICX3 header at byte {offset}")
        magic, header_bytes = struct.unpack_from("<4sH", data, offset)
        if magic != MAGIC:
            raise ValueError(f"{source}: no ICX3 magic at byte {offset}")
        if header_bytes < HEADER_BYTES:
            raise ValueError(f"{source}: ICX3 header size {header_bytes} at byte {offset}")
        (n_samples,) = struct.unpack_from("<I", data, offset + 32)
        record_bytes = header_bytes + 2 * n_samples
        if len(data) - offset < record_bytes:
            raise ValueError(f"{source}: truncated ICX3 samples at byte {offset}")
        record_offsets.append(offset)
        header_sizes.append(header_bytes)
        offset += record_bytes
    return np.array(record_offsets, dtype=np.int64), np.array(header_sizes, dtype=np.int64)


def decode_chunk(data: bytes, source: str = "ICX3 data") -> Waveforms:
    """Decode the bytes of one ICX3 chunk.

    :param data: content of a chunk file.
    :param source: name used in error messages (e.g. the file path).
    :return: the waveforms in file order.
    :raises ValueError: on a wrong magic, a header size below 40 bytes or a truncated record.
    """
    record_offsets, header_sizes = _record_layout(data, source)
    if len(record_offsets) == 0:
        return Waveforms.empty()
    raw = np.frombuffer(data, dtype=np.uint8)
    header_bytes = raw[record_offsets[:, np.newaxis] + np.arange(HEADER_BYTES)]
    record_headers = header_bytes.view(RECORD_HEADER_DTYPE)[:, 0]

    headers = np.zeros(len(record_headers), dtype=WAVEFORM_DTYPE)
    for field in _COPIED_FIELDS:
        headers[field] = record_headers[field]
    n_samples = headers["n_samples"].astype(np.int64)
    headers["endtime"] = headers["time"] + SAMPLE_PERIOD_NS * n_samples
    headers["sample_start"] = np.cumsum(n_samples) - n_samples

    sample_byte_starts = record_offsets + header_sizes
    sample_byte_ends = sample_byte_starts + 2 * n_samples
    sample_bytes = np.concatenate(
        [raw[start:end] for start, end in zip(sample_byte_starts, sample_byte_ends)]
    )
    samples = sample_bytes.view("<i2").astype(np.int16)
    return Waveforms(headers, samples)


def read_chunk(path: PathLike) -> Waveforms:
    """Read one ICX3 chunk file (``wf_NNNNN.bin``).

    :param path: path of the file.
    :return: the waveforms in file order (sorted by time, then global channel).
    :raises ValueError: if the file is not valid ICX3 (see decode_chunk).
    """
    path = Path(path)
    return decode_chunk(path.read_bytes(), source=str(path))
