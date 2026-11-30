# SnaxShell's rule

The rule of `snax/snax_shell.hpp`, the code `SnaxShell` (`snax/snax_shell.cpp`) runs for one group of an accelerator, against hand-worked cases, with g++ only. `make regress` runs it after `unit`, as `shell`.

- **What it covers:** START (a strobe that reads 0), JOBS, the units' R/W CSRs at their widths, STATUS and BUSY_COUNTER; a start, a write held while busy, the empty run, the sticky done bit, and the counter saturating at its width.
- **Shared with Chisel.** snax-forge's Chisel specs drive their shell through the same files, from the folder `SNAX_GVSOC_SHELL_CASES` names, so both sides read one set of cases and the format below is the contract between them.

- `tb.cpp` steps `SnaxShellRule` with `snax_group.hpp`'s `SnaxGroupRule` (one unit, no links), wired as GVSoC wires them: the shell's accepted start, but the empty run, starts the unit with JOBS and JOB_BEATS as they stand, and the unit's busy feeds the shell (rising in the start's cycle, falling in the run's last cycle E). Every cycle it takes a held write in E + 1, then the cycle's CSR access, then the unit's step, and compares each access's result and STATUS.
- **A halo** (D211): a case with a `halo` line is the row blur's group, snax-forge's `blur_rows_v1`: one SimdLanes axpbypcz unit of W uint8 lanes, `(a + 2 b + c) >> 2` at uint16, whose one outer input feeds a HaloLink of T taps (H = ⌈(T − 1)/W⌉ beats held). The tb runs the rule's halo (H fill loads, a load and a firing per source beat, H flush loads of zeros) and the group's datapaths on the case's `data`, through a slicer with `din`, and checks every element pushed against `outs`. `halo.py` writes these cases (numpy's seeded data, each element's blur, the valid ones checked against the kernel's; the cycles from `snax/snax_group_rule.py`); every other case is worked by hand.
- `run.sh [OBJ_DIR]` builds it into `OBJ_DIR` (default `build/shell`) and runs it on every `cases/*.txt`; exit 1 on any difference.

## A case file

Plain text; `#` starts a comment, blank lines are skipped. Header lines, then `cycles` and one line per cycle from cycle 0:

| Line | What |
|---|---|
| `csrs START JOBS [NAME[:W]...]` | the group's read-write CSRs in CSR order (default `START JOBS`); `JOB_BEATS` among them is the fold's job_beats, otherwise 1; any other name is a unit's scalar (`K1`, `K1_LO`, `K1_HI`), `:W` its width (default `job_width`), sent with every start after the JOB_BEATS |
| `words W...` | the words a started run (not the empty run) sends the unit, one line per run in order: JOBS, each JOB_BEATS (or 1), then each scalar CSR as it stands |
| `latency`, `ii`, `inputs` | the unit, as `tests/snax/unit/`'s cases give it (defaults 0, 1, 2) |
| `halo T W` | the unit is the row blur of W lanes (`inputs 1`), its input the source of a halo link of T taps; JOBS is the source's beats, N, and a run takes N + H cycles with every input there and the output ready |
| `din D` | with `halo`: the source through a slicer of D pops a word, its valid column the reader's |
| `data V...`, `outs V...` | with `halo`: the source's elements in stream order (the reader's beats, or its words, low element first), and each pushed beat's W elements in order |
| `job_width`, `busy_counter_width` | the widths, 1 to 32 (default 32 each): JOBS and JOB_BEATS keep a write's low `job_width` bits, BUSY_COUNTER saturates at 2^`busy_counter_width` − 1; START is 1 bit and reads 0 |
| `cycles` | the cycle lines follow |

The offsets follow from `csrs`: its names from 0 in order, then STATUS, then BUSY_COUNTER (the default: `0` START, `1` JOBS, `2` STATUS, `3` BUSY_COUNTER, vecadd's group; with `JOB_BEATS`: `2` JOB_BEATS, `3` STATUS, `4` BUSY_COUNTER, vsum's).

A cycle line: each input's valid and the output's ready (0 or 1), then the cycle's CSR access, its expected result and the expected STATUS:

| Access | Result |
|---|---|
| `w OFFSET VALUE` | the cycle the write is answered in: its own cycle, or for a write held while busy E + 1 |
| `r OFFSET` | the value read in that cycle |
| `-` | none: `-` |
| `.` | the write of an earlier line, still held (or answered in this cycle): `-` |

- Values may be decimal or `0x` hex.
- One access per cycle: the core issues CSR accesses one at a time. A held write takes every cycle from the one it is offered in to the one it is answered in, each after the first written `.`.
- The STATUS column is what STATUS would read in that cycle, whether or not the line reads it: bit 0 busy (from the cycle after the accepted start to E), bit 1 done (from E + 1, an empty run's from a + 1, until the cycle after the next accepted start), so 0, 1 or 2.
- The expected values are worked by hand from the rules in `snax_shell.hpp`; each case says how in its comments.

| Case | What |
|---|---|
| `field_read_back` | JOBS read back as written (all 32 bits); START written with bit 0 clear starts nothing and reads 0 |
| `start_bit0_clear` | START with bit 0 clear: no run, the counter never reset (0), START reads 0 |
| `start_reads_0` | START, a strobe, reads 0 before a run, while busy and after |
| `start_held` | a start while busy held through E and answered in E + 1, then its run |
| `read_busy` | STATUS 0 before the start, 1 from the cycle after it to E, 2 (done) after |
| `counter` | the counter reset by an accepted start, counting busy cycles, holding after the run, reset by the next |
| `count_zero` | a start with JOBS 0 after a run: the empty run, no busy cycle, the counter reset, done still set |
| `start_in_last_cycle` | a start offered exactly in E: held one cycle, answered in E + 1 |
| `counter_after_start` | the counter read in the first cycle after an accepted start, taken at once and held: 0 whatever the last run counted (a read in the start's own cycle cannot happen: its write is that cycle's access) |
| `status_sticky` | done set at E + 1, kept through writes to JOBS and to START with bit 0 clear, cleared by the next accepted start |
| `jobs_zero` | a fold group (with JOB_BEATS): a start with JOBS 0, then one with JOB_BEATS 0 after a run: STATUS 2 from a + 1, BUSY_COUNTER 0 |
| `scalar_k1` | axpy's K1 (32 bits) after JOBS at 2, so STATUS 3 and BUSY_COUNTER 4: read back as written, sent with the start (2 1 3); K1 0 is a value, the next start runs (2 1 0) |
| `scalar_k1_int64` | a 64-bit scalar as K1_LO at 2 and K1_HI at 3, and an 8-bit K2 at 4 keeping a write's low 8 bits (0x1fe reads 0xfe): STATUS 5, BUSY_COUNTER 6; the start sends JOBS, 1, K1_LO, K1_HI, K2 |
| `settings_held` | a fold group with K1: while busy, writes to JOBS, JOB_BEATS, K1 and START with bit 0 clear each held until E + 1 and then taken (the next run's words and length show it), a read of JOBS answered at once |
| `counter_saturates` | at `job_width` 8 a JOBS write of 0x105 keeps 5 and runs 5 jobs; at `busy_counter_width` 2 BUSY_COUNTER reads 0, 1, 2, 3, then 3 held |
| `halo_w8` | the row blur at W = 8 (H = 1), 3 rows of 13 pixels padded to 16, JOBS 6: a fill load, the firings with their loads, a flush load, the writer not ready three cycles; BUSY_COUNTER 10 |
| `halo_w1_slice` | the row blur at W = 1 (H = 2) through a slicer of 8 pops a word, 2 rows of 6 pixels padded to 8, JOBS 16: the slicer pops on the halo's pops, none in the flush; BUSY_COUNTER 19 (N + H + the slicer's first take) |
| `three_inputs` | a unit of three inputs (axpbypcz's): a firing waits for all three valids and the output's ready; STATUS and BUSY_COUNTER as for two |

## Running

From snax-gvsoc's root (in the image or on any host with g++ and C++17):

    tests/snax/shell/run.sh

It prints `PASS` per case and ends with `18 passed, 0 failed`.
