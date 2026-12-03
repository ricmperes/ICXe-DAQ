"""Find and read the chunks of an icxe-daq run directory (docs/data_format.md, "Run directory").

Only finished chunks are read: those with an end time in ``metadata.json``. A chunk being
written is ``wf_NNNNN.bin.tmp`` and has no end time yet, so a run can be read while the DAQ
is still writing it; the result then holds the chunks finished so far.
"""

from __future__ import annotations

import json
from pathlib import Path
from typing import Optional, Union

from icxe_daq.icx3 import PathLike, Waveforms, read_chunk

RUN_ID_DIGITS = 6
WAVEFORM_FORMAT = "ICX3"


def run_directory(output_directory: PathLike, run_id: Union[int, str]) -> Path:
    """Folder of a run.

    :param output_directory: config key ``output_directory`` of the run.
    :param run_id: run number (42) or run ID as written by the DAQ ("000042").
    :return: ``<output_directory>/<run_id>``, the number printed with at least 6 digits.
    """
    if isinstance(run_id, int):
        run_id = f"{run_id:0{RUN_ID_DIGITS}d}"
    return Path(output_directory) / run_id


def load_metadata(run_dir: PathLike) -> dict:
    """DAQ metadata of a run (``metadata.json``).

    :param run_dir: run directory.
    :return: the parsed JSON.
    """
    return json.loads((Path(run_dir) / "metadata.json").read_text())


def finished_chunks(metadata: dict) -> list:
    """Chunk entries of the metadata whose file is closed.

    :param metadata: DAQ metadata of the run (load_metadata).
    :return: entries of ``metadata["chunks"]`` with an end time, in chunk order.
    :raises ValueError: if the run is not written in ICX3.
    """
    waveform_format = metadata.get("waveform_format")
    if waveform_format != WAVEFORM_FORMAT:
        raise ValueError(
            f"run {metadata.get('run_id')} has waveform format {waveform_format!r}, "
            f"this reader reads {WAVEFORM_FORMAT!r}"
        )
    return [chunk for chunk in metadata["chunks"] if chunk["end_unix_time_ns"] is not None]


def chunk_paths(run_dir: PathLike, metadata: Optional[dict] = None) -> list:
    """Paths of the finished chunk files of a run, in chunk order.

    :param run_dir: run directory.
    :param metadata: DAQ metadata of the run; read from ``run_dir`` when not given.
    :return: one path per finished chunk.
    """
    if metadata is None:
        metadata = load_metadata(run_dir)
    return [Path(run_dir) / chunk["file"] for chunk in finished_chunks(metadata)]


def read_run(run_dir: PathLike, metadata: Optional[dict] = None) -> Waveforms:
    """All waveforms of the finished chunks of a run.

    :param run_dir: run directory.
    :param metadata: DAQ metadata of the run; read from ``run_dir`` when not given.
    :return: the waveforms of all finished chunks, in chunk and file order.
    :raises ValueError: if a chunk holds another number of waveforms than its metadata says.
    """
    if metadata is None:
        metadata = load_metadata(run_dir)
    parts = []
    for chunk in finished_chunks(metadata):
        waveforms = read_chunk(Path(run_dir) / chunk["file"])
        if len(waveforms) != chunk["n_waveforms"]:
            raise ValueError(
                f"{chunk['file']}: {len(waveforms)} waveforms, metadata says "
                f"{chunk['n_waveforms']}"
            )
        parts.append(waveforms)
    return Waveforms.concatenate(parts)
