import json
from pathlib import Path
from typing import Optional

import numpy as np
import pytest
from hypothesis import given, settings
from hypothesis import strategies as st

from icxe_daq import chunk_paths, load_metadata, read_run, run_directory
from tests.icx3_encoder import Record, encode_records


def write_run(run_dir: Path, chunks: list, open_chunk: Optional[list] = None) -> dict:
    """Write a run directory as the DAQ does: closed chunks and optionally an open one.

    :param run_dir: directory to create.
    :param chunks: records of each closed chunk.
    :param open_chunk: records of the chunk still being written (``.tmp``, no end time).
    :return: the metadata written.
    """
    run_dir.mkdir(parents=True)
    entries = []
    for index, records in enumerate(chunks):
        name = f"wf_{index:05d}.bin"
        (run_dir / name).write_bytes(encode_records(records))
        entries.append(
            {
                "index": index,
                "file": name,
                "n_waveforms": len(records),
                "start_unix_time_ns": index * 1000,
                "end_unix_time_ns": (index + 1) * 1000,
            }
        )
    if open_chunk is not None:
        name = f"wf_{len(chunks):05d}.bin"
        (run_dir / f"{name}.tmp").write_bytes(encode_records(open_chunk))
        entries.append(
            {
                "index": len(chunks),
                "file": name,
                "n_waveforms": None,
                "start_unix_time_ns": len(chunks) * 1000,
                "end_unix_time_ns": None,
            }
        )
    metadata = {
        "run_id": run_dir.name,
        "waveform_format": "ICX3",
        "is_finished": open_chunk is None,
        "chunks": entries,
    }
    (run_dir / "metadata.json").write_text(json.dumps(metadata))
    return metadata


def test_run_directory():
    assert run_directory("data", 42) == Path("data") / "000042"
    assert run_directory("data", 1234567) == Path("data") / "1234567"
    assert run_directory("data", "000042") == Path("data") / "000042"


def test_read_finished_run(tmp_path):
    chunks = [
        [Record(time=10, samples=[1, 2]), Record(time=10, global_channel=16, samples=[3])],
        [Record(time=1500, samples=[4, 5, 6])],
    ]
    run_dir = tmp_path / "000007"
    write_run(run_dir, chunks)
    assert load_metadata(run_dir)["run_id"] == "000007"
    assert chunk_paths(run_dir) == [run_dir / "wf_00000.bin", run_dir / "wf_00001.bin"]
    waveforms = read_run(run_dir)
    np.testing.assert_array_equal(waveforms.headers["time"], [10, 10, 1500])
    np.testing.assert_array_equal(waveforms.headers["global_channel"], [0, 16, 0])
    np.testing.assert_array_equal(waveforms.waveform(2), [4, 5, 6])


def test_run_being_written_reads_closed_chunks_only(tmp_path):
    run_dir = tmp_path / "000008"
    write_run(run_dir, [[Record(time=1, samples=[7])]], open_chunk=[Record(time=1200)])
    assert chunk_paths(run_dir) == [run_dir / "wf_00000.bin"]
    waveforms = read_run(run_dir)
    assert len(waveforms) == 1
    np.testing.assert_array_equal(waveforms.samples, [7])


def test_run_without_waveforms(tmp_path):
    run_dir = tmp_path / "000009"
    write_run(run_dir, [])
    assert len(read_run(run_dir)) == 0


def test_old_format_is_refused(tmp_path):
    run_dir = tmp_path / "overlap_on_20261127T093731Z"
    metadata = write_run(run_dir, [[Record()]])
    metadata["waveform_format"] = "ICX2"
    with pytest.raises(ValueError, match="waveform format 'ICX2'"):
        read_run(run_dir, metadata)


def test_waveform_count_mismatch(tmp_path):
    run_dir = tmp_path / "000010"
    metadata = write_run(run_dir, [[Record(), Record()]])
    metadata["chunks"][0]["n_waveforms"] = 3
    with pytest.raises(ValueError, match="wf_00000.bin: 2 waveforms, metadata says 3"):
        read_run(run_dir, metadata)


chunk_strategy = st.lists(
    st.builds(
        Record,
        time=st.integers(0, 10**12),
        global_channel=st.integers(0, 63),
        samples=st.lists(st.integers(-(2**15), 2**15 - 1), min_size=1, max_size=50),
    ),
    max_size=10,
)


@settings(max_examples=100, deadline=None, derandomize=True)
@given(st.lists(chunk_strategy, max_size=5))
def test_run_is_chunks_in_order(tmp_path_factory, chunks):
    run_dir = tmp_path_factory.mktemp("runs") / "000001"
    write_run(run_dir, chunks)
    waveforms = read_run(run_dir)
    records = [record for records in chunks for record in records]
    assert len(waveforms) == len(records)
    for index, record in enumerate(records):
        assert waveforms.headers["time"][index] == record.time
        np.testing.assert_array_equal(waveforms.waveform(index), record.samples)
