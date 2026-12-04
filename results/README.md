# Hot/cold node layout: raw results

The raw output behind the hot/cold split of the order node on this branch, recorded on
3 December 2026. `LOB_LAYOUT=SPLIT` keeps the five fields matching reads in a 24-byte node and
moves `original`, `side` and `tif` to a second array. `SPLIT_SIDE` keeps `side` in the node,
which pads it to 32 bytes, so each order takes 48 bytes instead of 40. `FLAT` is the 40-byte
node the book had. The layout wasn't merged: main dropped `original` instead, for a 32-byte
node in one array (step 18 in main's README).

The files in `rerun/` are a second run of the same scripts, at 20:06 to 20:11 GMT.

## Machine and builds

- Apple M2 Pro: 8 performance cores in two clusters of 4, each cluster sharing a 16 MB L2,
  with 128 KB of L1 data cache per core; 4 efficiency cores sharing 4 MB of L2; 128-byte
  cache lines; 16 KB pages; 16 GB of memory. macOS 26.5.
- AppleClang 21.0.0, Release, thin LTO, `PriceArray` price levels. One build folder per
  layout, which the scripts expect:

  ```sh
  cmake -S . -B build/flat -G Ninja -DCMAKE_BUILD_TYPE=Release -DLOB_LTO=THIN -DLOB_LAYOUT=FLAT
  cmake -S . -B build/split -G Ninja -DCMAKE_BUILD_TYPE=Release -DLOB_LTO=THIN -DLOB_LAYOUT=SPLIT
  cmake -S . -B build/split_side -G Ninja -DCMAKE_BUILD_TYPE=Release -DLOB_LTO=THIN -DLOB_LAYOUT=SPLIT_SIDE
  cmake --build build/flat && cmake --build build/split && cmake --build build/split_side
  ```

- Other apps ran throughout. The one-minute load average was 2.5 to 4.8 (from the replay
  files' `load_avg` and `depth2.progress`). The replay and `depth2` runs fall between 19:54
  and 20:03 GMT; `depth.txt` carries no time.

## Files

The scripts are in the repo root and run from there. Each one empties its output file before
it starts, so rerunning one replaces the file here.

| File | Made by | What it holds |
|---|---|---|
| `depth.txt` | `./run_depth.sh 4 5 results/depth.txt 10000 100000 300000 600000 1000000 1500000 3000000` | 4 rounds. Each round runs every layout once at each depth, 5 repetitions per run, and the layout that goes first rotates from round to round |
| `depth2.txt` | `./run_depth.sh 8 3 results/depth2.txt 300000 600000 1000000 1500000 3000000 > results/depth2.progress` | 8 more rounds of the deeper books, 3 repetitions per run |
| `depth2.progress` | the same run's progress lines | the time and load average after each round |
| `replay/<layout>-r<round>.json` | `./run_replay.sh` | `BM_Replay` in Google Benchmark's JSON: 6 rounds, 5 repetitions per run, the order rotating |
| `flat-baseline.txt` | by hand | FLAT alone at depths 10,000, 100,000, 1M and 3M, 2 repetitions each, with no `round=` prefix |
| `time-flat-<depth>.txt` | by hand | `/usr/bin/time -l` of FLAT runs at those depths. Peak memory, 78 MB at 10,000 up to 1.4 GB at 3M, matches `lob_depth_bench <depth>` with the default 1,000,000 measured messages (the stream takes 64 bytes a message), so these are most likely the runs in `flat-baseline.txt` |

When these ran, `run_depth.sh` had the `depth.txt` settings built in and `run_depth2.sh` the
`depth2.txt` ones. The table gives the same runs with today's single script.

### Line format

In `depth.txt`, `depth2.txt` and `flat-baseline.txt` each process prints:

- one line per repetition: `round= layout= depth= resting= rep= ns_per_msg=`. `ns_per_msg` is
  the mean over 1,000,000 messages timed with one clock read around the loop, and `resting`
  is the book's size when the clock starts. Each repetition replays a warm-up of
  max(100,000, 5 × depth) messages onto a fresh book first.
- one line per message type: `type= share= timed_ns=`, from one more book that reads the
  clock around every message. That includes the clock's own cost, so compare these between
  layouts only. `rest` is a GTC submit, which never crosses in this workload, and `take` an
  IOC submit.
- `fills=`: the fills of every warm-up, repetition and per-type pass in that process added
  together, not the fills of one run.

## Known problems in the benchmark as it ran

`bench/depth_bench.cpp` on this branch is the version that made these files. Main's version
fixes all of these; none of them changed the recorded numbers.

- The first repetition in a process was the slowest one in 129 of 204 processes, by a median
  of 5.8% against the others, and it's in the data. Compare medians, round by round.
- A depth of 0 or a non-number reads out of bounds, and 0 measured messages divides by zero.
  These runs used neither.
- `fills=` adds up across runs (above).
- The book is sized 1.25 × the depth, but the generator never rests more than the depth.

## What they show

Change in mean time per message against FLAT: the median of the per-round changes, with the
rounds in which the layout was faster. `depth.txt` and `depth2.txt` are counted together.

| Resting orders | FLAT nodes | SPLIT | SPLIT_SIDE |
|---|---|---|---|
| ~9,400 (`BM_Replay`) | 0.4 MB | +1.7%, 1 of 6 | −0.2%, 3 of 6 |
| 9,566 | 0.4 MB | −0.3%, 3 of 4 | −2.2%, 3 of 4 |
| 92,826 | 3.7 MB | +0.6%, 1 of 4 | −2.7%, 4 of 4 |
| 278,801 | 11 MB | −0.4%, 7 of 12 | +4.1%, 5 of 12 |
| 559,839 | 22 MB | −3.7%, 7 of 12 | +1.7%, 6 of 12 |
| 932,161 | 37 MB | −14.5%, 12 of 12 | −3.1%, 8 of 12 |
| 1,396,823 | 56 MB | −8.0%, 11 of 12 | +0.1%, 6 of 12 |
| 2,791,428 | 112 MB | −2.5%, 8 of 12 | −1.3%, 8 of 12 |

- Below the 16 MB L2, node size cost nothing: FLAT ran 10.62 ns at 9,566 orders and
  10.68 ns at 92,826. `BM_Replay` and the depth benchmark replay the same stream on the same
  book, yet they disagree on SPLIT's sign there, so differences of about 2% are within the
  noise. Pooling all 30 `BM_Replay` runs instead gives SPLIT +2.0%, the "about 2% slower" in
  main's README.
- At 279,000 and 560,000 orders the same build varied by up to 2× between processes, worst
  where the nodes are about the size of L2, so those rows don't say much.
- At 932,161 orders, per message type (median of 12 rounds): cancels went from 40.8 to
  27.0 ns, modifies from 47.5 to 68.4 ns, resting submits from 18.4 to 18.9 ns and IOC
  takers from 27.4 to 25.9 ns. A modify reads and rewrites three fields in the second array;
  a cancel only reads `side` from it.
