# Waveform file format

Reference for the directory `icxe-daq run` writes. One format for any number of boards and for overlap acceptance on or off: `ICX3`, one record per channel waveform (`src/icx3.cpp`), written in time order (`src/merge.cpp`). Runs written before 2026-12-02 use the one-board event formats `ICX1` / `ICX2`; they are described in the git history of this file (commit before the ICX3 change).

## Run directory

```text
<output_directory>/
  last_run_number             counter of the run IDs
  run_metadata/
    000042-metadata.json      strax run metadata of run 000042
  000042/
    config.json
    metadata.json
    wf_00000.bin
    wf_00001.bin
```

**Run ID.** Every run gets the next run number of its output directory, printed with at least 6 digits (`000042`), and its folder is `<output_directory>/<run_id>`. The last used number is in `<output_directory>/last_run_number`; it is read and written under a file lock, so two programs started at the same time get different numbers. The next number is above the counter and above every numeric run folder in the directory, so a deleted counter file does not reuse a number. Numbers are never reused, also not for failed runs. Known limit: a new, empty output directory starts again at `000001`, so a run ID is unique only within its output directory. Runs written before 2026-11-27 have folders named `<name>_<UTC>`, e.g. `data/overlap_on_20261127T093731Z/`.

| File | Contents |
| --- | --- |
| `config.json` | Copy of the JSON loaded for the run. |
| `metadata.json` | DAQ metadata: run, boards, channels, chunks, checks (sections below). Rewritten during the run (every second and at every new file) and at the end. |
| `wf_NNNNN.bin` | One chunk of ICX3 waveforms. The index is zero-based, five digits. A file is written as `wf_NNNNN.bin.tmp` and renamed when it is complete, so a file with the final name never changes again. |

## strax run metadata

`run_metadata/<run_id>-metadata.json` is the file strax's `DataDirectory(..., provide_run_metadata=True)` reads, so `st.run_metadata` and `st.select_runs` work on that folder without a run database (checked with strax on 2026-11-27). It is written when the run starts (with `end` `null`) and again when it ends:

| Field | Example | Role |
| --- | --- | --- |
| `name`, `number` | `"000042"`, `42` | Run ID and run number. |
| `start`, `end` | `{"$date": 1795779707385}` | Run start rounded down and run end rounded up to the ms, in the form strax reads as a datetime. They cover every chunk. `end` is `null` while the run is going. |
| `start_utc`, `end_utc` | `"2026-11-27T11:41:47.385123456Z"` | Exact run start and end as UTC text, to the ns. |
| `start_unix_time_ns`, `end_unix_time_ns` | `1795779707385123456` | The same instants in Unix ns. |
| `mode`, `tags`, `comments` | `"bench_2_boards"`, `["bench"]`, `[]` | Config keys `run_mode`, `tags`, `comments` (plain strings). |
| `daq` | object | `run_directory` (folder name next to `run_metadata/`), `is_finished`, `stop_reason` (`null` while running), `boards` (names), `channels_enabled` (global channel numbers of all boards), `waveform_format` (`"ICX3"`). |

The DAQ does not touch this file after the run; tags or comments added later (e.g. "bad") are edits on the analysis side.

## ICX3 waveform records

A file is a sequence of records, little-endian, no file header. A record is **one channel** of one board:

| Offset | Bytes | Type | Field |
| --- | --- | --- | --- |
| 0 | 4 | ASCII | magic `ICX3` |
| 4 | 2 | `uint16` | header size in bytes (40); a reader skips this many bytes to the samples, so later versions can append fields |
| 6 | 2 | `uint16` | board index (position in the config's `boards` list, `boards[].board_index` in the metadata) |
| 8 | 2 | `int16` | global channel number (config `global_channel`, channel map) |
| 10 | 2 | `uint16` | channel on the board (0–15) |
| 12 | 4 | `uint32` | event counter of the board's first event in this waveform |
| 16 | 8 | `int64` | `time`: Unix time of the first sample, ns |
| 24 | 8 | `uint64` | `trigger_time_ticks` of that first event: 8 ns ticks since the acquisition start, unwrapped |
| 32 | 4 | `uint32` | sample count `Ns` |
| 36 | 4 | `uint32` | `n_events`: board events joined into this waveform (1, or more with overlapping triggers) |
| 40 | `2 * Ns` | `int16` | samples, sample 0 first; the 14-bit ADC code as the board sends it |

Rules:

* Records are sorted by `time`, then by global channel. This holds over all boards of the run.
* A waveform ends at `time + 2 ns * Ns`. No waveform crosses a chunk boundary.
* A disabled channel has no records. An enabled channel has one record per (joined) board event.
* **Overlapping triggers** (config `accept_overlapping_triggers`, 0x8000 bit 1): the board stores one full event and, for each trigger inside it, a shortened event that starts exactly where the previous one ends. The DAQ joins these channel by channel into one waveform with one header; `event_counter` and `trigger_time_ticks` are those of the first event, `n_events` says how many were joined. The next waveform of that board starts with event counter `event_counter + n_events` unless the board missed a trigger.
* Size: 40 bytes of header per channel and waveform, 0.8 % for a 2500-sample window.

## Time of a waveform

Each board counts its trigger time tag in 8 ns ticks from its acquisition start; the tag wraps every 2^31 ticks (17.18 s). The DAQ unwraps it with the PC clock into `trigger_time_ticks` (the number of wraps whose result is nearest the PC time that passed since the previous event; works for any gap between triggers as long as readout lag and clock drift stay well below 8.6 s). Then

```text
trigger_unix_ns = acquisition_start_unix_time_ns + trigger_time_ticks * 8
waveform_end    = trigger_unix_ns + post_trigger_samples_actual * 2
time            = waveform_end - sample_count * 2 - start_offset_ns(board)   (first sample)
```

A full event starts `pre_trigger_samples_actual * 2` ns before its trigger. A shortened event (overlap) is cut at the front and starts where the previous event of the board ends (overlap bench test, [overlap_test.md](overlap_test.md)).

All boards of a run share `acquisition_start_unix_time_ns`, and the S-IN start resets their time tags together. The level from the bridge arrives at a random moment relative to the board clock, though, and the clock reaches the boards with small delays along the daisy chain; when the level lands between the clock edges of two boards, they start one 16 ns step apart, and the whole time axis of one board is shifted by 16 ns for that run (bench runs 2026-12-02: B2 +16 ns in one run of three).

**Start offset correction.** With a common external trigger (every board sees the same TRG-IN pulses, e.g. the AFG or the summed MON/Σ 2-fold trigger), the DAQ measures this shift: for each board, the most common trigger time difference to the first board over the first 10 common triggers (`start_offsets`). It subtracts that offset from the `time` of every waveform of the board before writing; the waveforms are held back until it is known. `trigger_time_ticks` stays the board's own counter. After the correction the same pulse has the same time on every board to well below 1 ns (bench: 0.04 ns spread). Separately, about 3 % of triggers are latched one step later on one board; that shifts only that event's window, and the pulse time stays right, so it is not corrected.

Without a common trigger (one board, or channels that trigger on their own threshold) the offset cannot be measured and stays uncorrected: times of different boards can then differ by 16 ns in a run. For self-triggered channels this is accepted (decided 2026-12-02). The absolute time is only as good as the PC clock (NTP, about a millisecond); the boards start a little after `acquisition_start_unix_time_ns` (at most `start_signal.running_seen_after_ns`), so absolute times can be early by that much.

## Readout and joining (how the order is guaranteed)

The program reads the boards in turn, one block transfer each (up to `max_events_blt` events). Events go into the merger, which joins overlapping events and releases a waveform only when no board can still deliver an earlier one:

* A block with fewer events than `max_events_blt` emptied the board memory when the read started (PC time `P`). An event is stored only after its post-trigger window, so a trigger the board can still deliver lies after `P - post-trigger - 1 ms - offset`. `offset` bounds how far the board's time axis lags the PC clock: it starts at the measured start delay, is tightened by every event (an event is read after its trigger) and widened by 100 ppm clock drift.
* A waveform is written when its start is before that limit for every board (minus the pre-trigger window), and an open chain of overlapping events is closed when the limit has passed its end.
* Until the start offsets are known (first 10 common triggers, see Time of a waveform), the events are held back, then passed on corrected.
* At the stop every board is read empty, then everything left is written.

## metadata.json

Run-level fields:

| Field | Example | Role |
| --- | --- | --- |
| `run_id`, `run_number` | `"000042"`, `42` | Run ID (folder name) and run number. |
| `run_mode`, `tags`, `comments` | `"bench_2_boards"`, `["bench"]`, `[]` | Config keys. |
| `channel_map` | `{"tpc": [0, 99], ...}` | Config key `channel_map`: detector name → inclusive range of global channel numbers. |
| `waveform_format`, `waveform_header_bytes` | `"ICX3"`, `40` | Record layout of the files. |
| `sample_period_ns` | `2` | 500 MS/s. |
| `trigger_time_tag_tick_ns`, `trigger_time_tag_wrap_ticks` | `8`, `2147483648` | Tick of the board time tag and its wrap period (2^31). |
| `chunk_duration_s`, `chunk_max_mb` | `5`, `500` | Config keys: time span and size limit of one file (see Chunks). |
| `is_finished` | `true` | `false` while the run is going; `true` once the last file is closed and the end recorded. |
| `files` | `["wf_00000.bin"]` | Files of the run. |
| `chunks` | list | One entry per file (see Chunks). |
| `boards` | list | One entry per board (see below). |
| `channels` | list | Every channel of every board, enabled or not (see below). |
| `summary` | object | `waveforms_written`, `events_read` per board name, `events_joined` (events appended to an open waveform), `waveforms_held` (still in the merger; 0 at the end). |
| `trigger_check` | object | Comparison of the boards' triggers (see below). |
| `start_offsets` | object | `is_measured`, `triggers_used`, `decided_by` (`first common triggers`, `time limit` (10 s), `memory limit` (256 MB held), `end of run`, or `no common trigger ...`), `offset_ns` per board name (subtracted from that board's `time`). `null` until decided. |

`boards[]` (settings and readbacks of one board):

| Field | Role |
| --- | --- |
| `name`, `board_index` | Board name and its index in the ICX3 header. |
| `board` | Model, serial (and `expected_serial`), firmware (ROC, AMC), `expected_clock_source`, 0x8140. All boards of a run must have the same firmware. |
| `link` | Optical link, CONET node, VME base address. |
| `buffer` | Memory organisation (`k`, `nb`, samples per buffer). |
| `record_length`, `record_length_requested`, `pre_trigger_samples_requested`, `pre_trigger_samples_actual`, `post_trigger_samples_actual`, `post_trigger_percent_set`, `post_trigger_percent_readback` | Window as requested and as the board took it. |
| `max_events_blt` | Events per block transfer. |
| `channel_mask`, `enabled_channels` | Recorded channels of this board (`"0x1"`, `[0]`). |
| `trigger`, `trigger_requests`, `analog_monitor`, `register_writes`, `accept_overlapping_triggers` | Trigger setup with register readbacks, as programmed. |
| `events_read` | Events read from this board during the run, including after the stop. |
| `events_read_after_stop` | Events read from the board memory after the stop (included in `events_read`). `null` until the stop. |
| `sample_counts` | Smallest and largest event sample count, and how many events were shorter or longer than `record_length` (shorter = overlapping triggers). |
| `board_health` | `start` and `end`: 0x8104 (decoded: running, event ready, memory full, external clock, PLL lock kept, board ready, S-IN level, channels shut down, overheated channels), 0x8178 (PLL lock loss, temperature failure, ADC power down) and the 16 ADC temperatures; `status_checks_during_run`; `problems` (one sentence each, empty for a normal run). |

`channels[]`: `board`, `board_index`, `board_channel`, `global_channel`, `detector` (from `channel_map`), `enabled`, `polarity`, `dynamic_range`, `target_percent`, `threshold_counts`, `threshold_adc`, `dac`, and the measured `baseline_mean`, `baseline_rms`, `baseline_within_tolerance` (`null` when not measured). The baseline is only here; ICX3 has no baseline field.

`trigger_check` (only with an external trigger and several boards; else `{"enabled": false}`): every board sees the same TRG-IN pulses, so the events of all boards are matched by trigger time (within `tolerance_ns`, 100 ns).

| Field | Role |
| --- | --- |
| `triggers_matched` | Triggers recorded by every board. |
| `triggers_mismatched` | Triggers that some boards did not record. Each one is also printed as a warning with its UTC time and the event counters (the first 20). |
| `triggers_missing` | Per board: how many of the mismatched triggers it does not have. |
| `trigger_offset_to_first_board_ns` | Per board: `count`, `minimum`, `maximum`, `mean` of its trigger time minus that of the first board, over the matched triggers, from the uncorrected time tags. Expected: the start offset of the board (0 or 16 ns), plus 16 ns for the few late-latched triggers. |
| `mismatches` | The first 100 mismatches: `trigger_utc`, `trigger_unix_time_ns`, `missing_on` (board names), `event_counters` (per board, `null` when missing). |

A missed trigger usually means a full board memory (a busy board refuses triggers; step 3 adds the busy veto).

## Run timestamps

| Field | Example | Role |
| --- | --- | --- |
| `started_utc`, `started_utc_unix_time_ns` | `"2026-12-02T13:21:08.123456789Z"` | Run start (run directory created), UTC to the ns, and the same instant in Unix ns. |
| `acquisition_start_utc`, `acquisition_start_unix_time_ns` | `"2026-12-02T13:21:08.131000000Z"` | PC time just before the start level went high (S-IN) or before `CAEN_DGTZ_SWStartAcquisition` (software start). Origin of `trigger_time_ticks` of every board. `null` until the acquisition starts. |
| `ended_utc`, `ended_utc_unix_time_ns` | `"2026-12-02T13:25:41.987654321Z"` | Run end. Not earlier than the end of the last chunk. `null` while the run is going. |

Each string and its `_unix_time_ns` partner are the same instant (ISO 8601, readable by `numpy.datetime64` and pandas).

## Stop reason, start and board health

| Field | Example | Role |
| --- | --- | --- |
| `stop_reason` | `"duration"` | Why the run ended: `duration`, `max_events`, `sigint`, `sigterm`, `board_status` (a status check of some board found a problem, see its `board_health.problems`; the program then exits with an error), `start_failed` (the acquisition could not be started, e.g. a board did not start after the S-IN level went high; no waveforms are written, see `start_error`), or `error` (an exception; files are closed as far as possible). |
| `start_error` | `null` | The error message when `stop_reason` is `start_failed`, else `null`. |
| `start_signal.mode` | `"s_in"` | How the acquisition was started: `software` (one board only) or `s_in` (config key `start_signal`). |
| `start_signal.bridge_output` | `3` | V4718 output that drove S-IN; `null` for a software start. |
| `start_signal.running_seen_after_ns` | `162065` | Time from setting the S-IN level high until the last board was read back as running (0x8104 bit 2): an upper bound for the start delay (PC and optical link included). `null` for a software start. |
| `stop_conditions.duration_s` | `10.0` | Time limit in seconds, counted from the start of acquisition. `null` when there was none. |
| `stop_conditions.duration_s_source` | `"command line --duration"` | `"command line --duration"` (it replaced `duration_s` of the config) or `"config duration_s"`. |
| `stop_conditions.max_events` | `null` | `--max-events N`: the run stops once one board has read N events. The boards are then read empty like for any other stop, so the run holds a few more. `null` when not given. |

The board protects itself above 85 °C (V1730S): it turns off the channels of the hot 4-channel group and stops its acquisition (UM5118, 0x8104 bits 23:20 and 19). The status checks (every board, once per second) stop the run with `stop_reason` `board_status` when that happens, when the clock source differs from `boards[].clock_source`, or when the PLL loses lock.

## Chunks

Each `wf_NNNNN.bin` is one chunk. `chunks` lists them in order:

```json
"chunks": [
  {
    "index": 0,
    "file": "wf_00000.bin",
    "n_waveforms": 1500,
    "bytes": 7560000,
    "start_utc": "2026-12-02T13:21:08.131000000Z",
    "start_unix_time_ns": 1795958468131000000,
    "end_utc": "2026-12-02T13:21:13.140000000Z",
    "end_unix_time_ns": 1795958473140000000,
    "first_waveform_start_unix_time_ns": 1795958468131200000,
    "last_waveform_end_unix_time_ns": 1795958473131005000,
    "event_counters": {"B1": {"first": 0, "last": 499}, "B2": {"first": 0, "last": 499}}
  }
]
```

`event_counters` gives, per board, the first and last event counter in the chunk (`null` when the board has no waveform in it). The chunk times obey the strax chunk rules:

* No gaps: `chunks[i].end_unix_time_ns == chunks[i+1].start_unix_time_ns`.
* Every waveform lies inside its chunk: `start_unix_time_ns <= first_waveform_start_unix_time_ns` and `last_waveform_end_unix_time_ns <= end_unix_time_ns`.
* `started_utc_unix_time_ns <= chunks[0].start_unix_time_ns` and `chunks[-1].end_unix_time_ns <= ended_utc_unix_time_ns`.

How the edges are chosen:

* The first chunk starts at `acquisition_start_unix_time_ns`, or at its first waveform if that is earlier (a trigger within the pre-trigger window of the start), but never before the run start.
* A new chunk starts with a waveform when the current chunk is full — that waveform starts `chunk_duration_s` or more after the first waveform of the chunk, or its bytes would make the file larger than `chunk_max_mb` (10^6 bytes) — **and** it starts after the end of every waveform so far (of all channels and boards). The boundary is that waveform's start, so it always lies in a gap. Without such a gap the chunk goes on.
* The last chunk ends at the PC time of the stop, or at its last waveform end if that is later. The boards are read empty after the stop (`events_read_after_stop`), so the chunk holds every event up to the stop.
* After an error the last chunk ends at its last waveform, since events still in the boards are lost.

The open chunk has `end_unix_time_ns` `null` while the run is going. A run without waveforms has an empty `chunks` list.

## Read the data in Python

The package `icxe_daq` in `python/` reads runs and chunks (numpy only, Python 3.9 or later; tests in `python/tests`, among them a file written by the C++ encoder):

```python
from icxe_daq import chunk_paths, load_metadata, read_chunk, read_run, run_directory

run_dir = run_directory("daq_benchmark_tests", 14)   # daq_benchmark_tests/000014
metadata = load_metadata(run_dir)                    # metadata.json as a dict
waveforms = read_run(run_dir)                        # all finished chunks, in order
first_chunk = read_chunk(chunk_paths(run_dir)[0])    # one wf_NNNNN.bin
```

A `Waveforms` object holds:

* `headers`: structured array, one row per waveform in file order, fields `time`, `endtime` (`time + 2 ns * n_samples`), `global_channel`, `board_index`, `board_channel`, `event_counter`, `trigger_time_ticks`, `n_samples`, `n_events`, and `sample_start` (index of the first sample in `samples`);
* `samples`: the `int16` samples of all waveforms one after the other;
* `waveform(i)`: the samples of waveform `i` (a view into `samples`).

Rules of the reader:

* Only chunks with an end time in `metadata.json` are read, so a run can be read while the DAQ is still writing it (the open `.tmp` chunk is skipped).
* Runs in another format than ICX3 (runs before 2026-12-02) are refused with a `ValueError`.
* A wrong magic, a header size below 40 bytes, a truncated record, or a chunk whose waveform count differs from its `n_waveforms` raises a `ValueError` that names the file (and the byte offset of the bad record). A longer header (a later version that appends fields) is skipped by its stored size.

Speed: decoding a 10 MB chunk takes about 10 ms; reading the file from disk usually takes longer. Checked against the bench runs 000006 to 000014 (2026-12-02).

The conversion to strax `raw_records` (abstrax `DAQReader`) is a later step; it builds on this reader.
