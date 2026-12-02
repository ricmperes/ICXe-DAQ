from pathlib import Path

import numpy as np
import pytest
from hypothesis import given, settings
from hypothesis import strategies as st

from icxe_daq import HEADER_BYTES, Waveforms, decode_chunk, read_chunk
from tests.icx3_encoder import Record, encode_record, encode_records

CPP_FIXTURE = Path(__file__).parent / "data" / "cpp_encoder_icx3.bin"


def assert_matches(waveforms: Waveforms, records: list) -> None:
    assert len(waveforms) == len(records)
    for index, record in enumerate(records):
        header = waveforms.headers[index]
        assert header["time"] == record.time
        assert header["endtime"] == record.time + 2 * len(record.samples)
        assert header["board_index"] == record.board_index
        assert header["global_channel"] == record.global_channel
        assert header["board_channel"] == record.board_channel
        assert header["event_counter"] == record.event_counter
        assert header["trigger_time_ticks"] == record.trigger_time_ticks
        assert header["n_samples"] == len(record.samples)
        assert header["n_events"] == record.n_events
        np.testing.assert_array_equal(waveforms.waveform(index), record.samples)
    assert len(waveforms.samples) == sum(len(record.samples) for record in records)
    assert waveforms.samples.dtype == np.int16


def test_empty_chunk():
    waveforms = decode_chunk(b"")
    assert len(waveforms) == 0
    assert len(waveforms.samples) == 0


def test_one_record():
    record = Record(
        time=1795958468131200000,
        board_index=2,
        global_channel=32,
        board_channel=0,
        event_counter=41,
        trigger_time_ticks=5_000_000_000,
        n_events=1,
        samples=[8000, 7990, 6000, 8001],
    )
    data = encode_record(record)
    assert len(data) == HEADER_BYTES + 8
    waveforms = decode_chunk(data)
    assert_matches(waveforms, [record])
    assert waveforms.headers["sample_start"][0] == 0


def test_joined_waveform_and_negative_values():
    records = [
        Record(time=-16, global_channel=-5, samples=[-8192, -1, 16383]),
        Record(time=100, global_channel=200, n_events=3, event_counter=2**32 - 1, samples=[1]),
    ]
    waveforms = decode_chunk(encode_records(records))
    assert_matches(waveforms, records)
    np.testing.assert_array_equal(waveforms.headers["sample_start"], [0, 3])


def test_longer_header_is_skipped():
    records = [
        Record(time=10, samples=[1, 2], extra_header_bytes=b"\xff" * 6),
        Record(time=20, samples=[3]),
    ]
    assert_matches(decode_chunk(encode_records(records)), records)


def test_written_by_cpp_encoder():
    waveforms = read_chunk(CPP_FIXTURE)
    expected = [
        Record(
            time=1795958468131200000,
            board_index=0,
            global_channel=0,
            board_channel=0,
            event_counter=7,
            trigger_time_ticks=5000000000,
            n_events=1,
            samples=[8191, 8190, -1, -8192, 16383],
        ),
        Record(
            time=1795958468131200016,
            board_index=3,
            global_channel=200,
            board_channel=15,
            event_counter=4294967295,
            trigger_time_ticks=1,
            n_events=3,
            samples=[1],
        ),
        Record(
            time=-16,
            board_index=1,
            global_channel=-5,
            board_channel=2,
            event_counter=0,
            trigger_time_ticks=0,
            n_events=1,
            samples=[100, 200, 300],
        ),
    ]
    assert_matches(waveforms, expected)


def test_wrong_magic():
    data = b"ICX2" + encode_record(Record())[4:]
    with pytest.raises(ValueError, match="no ICX3 magic at byte 0"):
        decode_chunk(data)


def test_header_size_too_small():
    data = bytearray(encode_record(Record()))
    data[4:6] = (39).to_bytes(2, "little")
    with pytest.raises(ValueError, match="ICX3 header size 39 at byte 0"):
        decode_chunk(bytes(data))


def test_truncated_header_names_the_record():
    first = encode_record(Record(samples=[1, 2]))
    with pytest.raises(ValueError, match=f"truncated ICX3 header at byte {len(first)}"):
        decode_chunk(first + encode_record(Record())[:39])


def test_truncated_samples():
    data = encode_record(Record(samples=[1, 2, 3]))
    with pytest.raises(ValueError, match="truncated ICX3 samples at byte 0"):
        decode_chunk(data[:-1])


def test_error_message_names_the_file(tmp_path):
    path = tmp_path / "wf_00000.bin"
    path.write_bytes(b"ICX3")
    with pytest.raises(ValueError, match="wf_00000.bin: truncated ICX3 header"):
        read_chunk(path)


def test_concatenate_shifts_sample_starts():
    first = decode_chunk(encode_records([Record(samples=[1, 2]), Record(samples=[3])]))
    second = decode_chunk(encode_records([Record(samples=[4, 5, 6])]))
    joined = Waveforms.concatenate([first, second, Waveforms.empty()])
    np.testing.assert_array_equal(joined.headers["sample_start"], [0, 2, 3])
    np.testing.assert_array_equal(joined.waveform(2), [4, 5, 6])
    np.testing.assert_array_equal(first.headers["sample_start"], [0, 2])
    assert len(Waveforms.concatenate([])) == 0


records_strategy = st.builds(
    Record,
    time=st.integers(-(2**63), 2**63 - 2**20),
    board_index=st.integers(0, 2**16 - 1),
    global_channel=st.integers(-(2**15), 2**15 - 1),
    board_channel=st.integers(0, 2**16 - 1),
    event_counter=st.integers(0, 2**32 - 1),
    trigger_time_ticks=st.integers(0, 2**64 - 1),
    n_events=st.integers(0, 2**32 - 1),
    samples=st.lists(st.integers(-(2**15), 2**15 - 1), min_size=0, max_size=300),
    extra_header_bytes=st.binary(max_size=8),
)


@settings(max_examples=300, deadline=None, derandomize=True)
@given(st.lists(records_strategy, max_size=20))
def test_round_trip(records):
    assert_matches(decode_chunk(encode_records(records)), records)


@settings(max_examples=300, deadline=None, derandomize=True)
@given(st.lists(records_strategy, min_size=1, max_size=5), st.data())
def test_any_truncation_raises(records, data):
    encoded = encode_records(records)
    cut = data.draw(st.integers(1, len(encoded) - 1)) if len(encoded) > 1 else 0
    record_ends = np.cumsum([len(encode_record(record)) for record in records])
    if cut in record_ends or cut == 0:
        assert len(decode_chunk(encoded[:cut])) == int(np.sum(record_ends <= cut))
        return
    with pytest.raises(ValueError, match="truncated ICX3"):
        decode_chunk(encoded[:cut])
