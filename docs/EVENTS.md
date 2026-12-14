# SNAX-GVSoC's events

What the SNAX components write about a run, line by line, for snax-forge's converter (`snax_forge/run/`) and for reading a run by hand. snax-forge renames this grammar and never recounts.

## Traces and levels

Each SNAX component has four GVSoC traces (`vp::Trace`, `snax/snax_events.hpp`), named:

| Trace | Holds | On at |
|---|---|---|
| `summary` | counters: per run of a unit or streamer at its end, the others' at the end of the simulation; the snapshots (section Snapshots) | every level, `off` included |
| `events` | what happens once per task: starts, dones, CSR accesses, waits, function entries, DMA copies | `task` |
| `beats` | one line per beat: grants, DMA beats and bursts, firings, pushes; one per change of a unit's or mover's cycle class | `beat` |
| `stalls` | one line per refused request and per change of a queue's count | `stall` |

The levels are cumulative: `off` (`summary`) < `task` (+ `events`) < `beat` (+ `beats`) < `stall` (+ `stalls`) < `finegrained` (+ GVSoC's own `pe<i>/insn`, the instruction trace).

- A level is the set of trace names that are on, one `gvrun` `--trace` regex per name, all naming one file, so every component's lines come in simulation order:

    gvrun ... --trace='/summary$:RUN/events.log' --trace='/events$:RUN/events.log' run

- Every line is written at GVSoC's default level (no `--trace-level`). With these traces off, a run is the same as without them.

**Sources.** A path regex cannot tell the streamer's L1 accesses from the cores' on the crossbar, so its property `trace_inputs` picks the inputs:

- a gvrun parameter (`--param chip/soc/cluster_0/tcdm/snax_xbar/trace_inputs=...`), nothing rebuilt;
- a list joined by `,`: input names as the summary's `input` lines give them (or indices), and `dma` for the DMA port. `default`, the value when none is given, is the SNAX ports and the DMA; an unknown name is fatal. The cores and AXI are written only when named;
- it filters only the `beats` and `stalls` lines and the `insn` traces (one regex per core); `summary` and `events` are always whole;
- a run's window (its `main`) is not known ahead of time, so boot's lines are written too; the converter drops them.

**Ids, not order.** Every line has its own `<cycle>`, and ids link it to other lines, never their order or rate:

- a streamer beat is (mover, `b`): a reader's beats numbered in its AGU's order from 0 in each run, a writer's in the order the unit hands them over; a reader with a repeat (temporal stride 0 on loop 0) hands a beat out T times, several firings naming one `b`;
- a firing is `n`, its index in the run; a result is `n`, its index among the run's results, equal to the writer's `b` it becomes;
- a DMA beat on L1 is (copy `id`, `i`), `i` its index within the copy.

The ids travel with the request: the iDMA's TCDM backend puts the copy's `id`, `i` and `l2` in `IoReq` argument slots for the crossbar's `dma` line, under one of two tags: `SNAX_TAG_DMA`, or `SNAX_TAG_DMA_L1L1` for a beat of a copy with its source and destination both in L1 (the crossbar counts its beats in `copies`); the streamer puts `b` on its requests and returns it to the unit with the beat it hands over.

## Lines

GVSoC writes a header before each line, `<ps>: <cycles>: [<path>] `, with ANSI colour codes around the path; `<path>` is the component's path, then `/` and the trace's name. The converter keeps the component's path and ignores the rest of the header. The line itself is

    <cycle> <kind> <key>=<value> ...

- `<cycle>` is the cycle of the component's own clock the line is about (below, per kind).
- Most lines are written in that cycle. A `poll`, a `barrier`, a held `csr` write, a single `csr` read, a `fifo` and a mover's `class` for cycles the streamer slept through are written later, once known, so sort by `<cycle>` for time order. Lines of one cycle are in simulation order.
- A value is a decimal integer; a hexadecimal one with `0x` (addresses, `pc`, `csr`, and every `value`: bank words, each the bytes it covers, little-endian); a list of integers joined by `,`; or a name. Every line ends in a newline.

## Components

Paths are those of `snax_hjson`'s cluster (`/chip/soc/cluster_0/...`); `snax_acc<i>` is core `i`'s accelerator, one `SnaxGroup` per group of its `accelerator.json`, named by `snax_accelerator.py`'s `component_names`:

| Accelerator | Group | Its shell |
|---|---|---|
| one group of one unit (most `forge/` fixtures) | `snax_acc<i>/unit` | `snax_acc<i>/shell` |
| several groups of one unit each | `snax_acc<i>/unit_<unit>` | `snax_acc<i>/shell_<group>` |
| a linked group (units joined by links) | `snax_acc<i>/group_<group>` | `snax_acc<i>/shell_<group>` |

Each group has the traces below, at its boundary; the shell has none.

### Group (`snax_acc<i>/unit`, `snax_acc<i>/unit_<unit>`, `snax_acc<i>/group_<group>`; `snax/snax_group.cpp`)

For a linked group, `fire` lines are its head unit's firings, with the head's outer inputs; `push` lines are the last unit's results, `first` and `last` the head's firings each folds; `count` and `firings` are the head's, `rate` the head's firings per result of the last unit.

A group of several chains on a forked input (D189) has an output per chain, each its sink's: its `push` lines carry `unit`, the sink's name, and `n` counts that output's results; `rate` is a list, one per output in unit order (the order of the group's `JOBS_<SINK>` CSRs). Its `fire` lines are the head's, the first unit, whose outer inputs include the forked one, read once for all its units. A group of one output writes neither.

- **Packed output** (D174, d_out results to a word): one `push` line per result; the writer writes a word every d_out pushes and on the run's last push, so the writer's `b` counts words: the grant of word w follows the push of result (w + 1) · d_out − 1, or the last one.
- **Sliced input** (D180, d_in to a word): one slice per firing (a seed input: per firing that takes the seed); the reader moves one word every d_in pops, taken when the slicer is empty or on its last pop, so its `b` counts words: in a `fire` line that input's `b` is the beat id of the word the slice came from, the same for d_in firings, and its `value` the slice, its lanes in the low bits of one word.
- **Broadcast input** (D186): one lane a beat, given to all the unit's lanes by wires; its `value` is that one lane, as its reader or slicer gave it.
- **Held input** (D190, D227): its beat moves on a bank row's first firing only (a unit's without a bank on every HOLD_BEATS-th firing), as a seed on its job's first; its `b` is -1 on the other firings, its `value` the beat it keeps.
- **Bank** (D191): ROWS results a job, so its output's `rate` and a `push`'s `first` and `last` divide the head's firings evenly among the results; they are not the firings a bank row folds.
- **Carried seed** (D192): taken every job; its `value` is the beat as read, the datapath given 0 in its place while the job is below CARRY.
- **Held seed** (D226): its reader moves the seed's beat in P parts, one a beat, into a register, before the first of every SEED_JOBS jobs; the cycles of those P pops write no `fire` line (the unit waits for its load, busy). Every job's first firing takes the seed from the register, so a `fire` line's `b` for the seed is -1 and its `value` the register (the whole beat); the reader's own beats are its parts.
- **Held seed loaded ahead** (D236): the parts go into a second register while the jobs before the load run, and the load's first job's first firing swaps it in, so only the run's first load's pops come before a `fire` line; a job whose load is not whole waits (stall_in while a part is missing, busy while it pops).
- **Drained output** (D237): a `push` line loads the output's register and writes nothing to the writer; each part it sends from the next cycle, one a cycle while the writer has room, writes a `drain` line, `<cycle> drain part=<p> value=<words>`, its B words. A unit whose drain still has parts at its job's end waits (stall_out), as does a part the writer has no room for, and the run's `done` comes after the last part.
- **Held link** (D197): a link into a bank's held input is popped into its hold register on a row's first firing only, its one lane given to all the unit's lanes; a link writes no line.
- **Fork link** (D196): a forked input's beat is taken when its units fire and the fork's buffer has room, so a `fire` line's `b` for it is the beat that buffer also takes; the buffer writes no line.
- **Copies** (D217): a copied unit's datapaths fire together under the group's one rule, so its `fire` and `push` lines, `count`, `rate`, `firings` and classes are one copy's, the same as without copies; a `fire` line's `value` is each outer input's whole beat (every copy's lanes, in the beat map's order: a sliced input's slices one a channel), a `push` line's the whole output beat (a packed one's before packing).
- **Typed port** (D231): a port of several types moves its streamer's beat at the run's type (its `<PORT>_TYPE`), all its words; the unit works on its widest beat, through the port's retyper. A `fire` line's `value` for such an input is the beat as read, its words past the type's own those of its channels off (0); a `push` line's `value` is the beat given to the writer, the unit's beat retyped, the words past the type's own 0. At type 0 both are the beats as without types.
- **Halo** (D211): the stream of a unit's taps moves on the halo's loads, not on its firings: its first H beats in fill loads with no `fire` line, then one a firing, and none in the H flushing firings at the run's end. So a `fire` line's `b` for the halo's input is the beat that firing's load took (-1 in the flush) and its `value` that beat as read; the unit fires `count` times while the stream gives `count` beats over `count` + H busy cycles. The halo writes no line.

| Trace | Kind | Cycle | Fields |
|---|---|---|---|
| `events` | `start` | the cycle `s` a start is taken (busy from `s + 1`) | `count` (the run's firings, JOBS * JOB_BEATS; a linked group's head's), `rate` (its JOB_BEATS: a result every `rate`-th firing; 1 without one) |
| `events` | `done` | the run's last busy cycle `E` (idle from `E + 1`) | `firings`; `first` and `last`, the cycles of its first and last firing |
| `summary` | `run` | `E` | `index` (from 0), `firings`, `busy`, `stall_in`, `stall_out`, `flush` (they add up to `E - s`) |
| `beats` | `fire` | the firing | `n` (its index in the run), `b` (the beat taken from each input port, port order; a fold's or a Mac's seed, taken on its job's first firing only (a seeded bank's on its job's first ROWS, a beat a row, D194), -1 on the others), `value` (each input port's beat words, port order, flat; a seed not taken, its last) |
| `beats` | `push` | the push | `n` (its index among the run's results), `first`, `last` (the firings it folds; equal at rate 1), `value` (the output beat's words) |
| `beats` | `class` | the first cycle of a run of one class, from `s + 1` to `E` | `mode` (`busy`, `stall_in`, `stall_out`, `flush`: the class the `run` line counts the cycle in) |

A linked group's run line (`SnaxGroupRule` in `snax/snax_group.hpp`) gives each busy cycle the first class that holds, in this order:

1. `stall_out`: the last unit of a chain (an output's unit) has a result and no room;
2. `busy`: any unit fires, reads a lane in place, or is in its II gap, or a halo fills (D211);
3. `stall_in`: a unit with outer inputs wants to fire and one of them has no beat (a forked input's member waiting for its fork counts through the member without its beat, D189; a unit waiting for a fork link's beat, or a fork waiting for that buffer's room, does not), or a halo's fill waits for its reader's beat (a fill waiting for its link's does not);
4. `flush`: otherwise (results in flight, beats in a buffer or a fork link).

For one unit these are the unit's own classes. A linked group's per-unit events are snax-forge's open item 96.

### Streamer (`snax_acc<i>/streamer_<set>`, `snax/snax_streamer.cpp`)

One streamer per streamer set of the slot, named after the set (`streamer_acc` for a one-accelerator design, `streamer_vmul` and `streamer_vsum` for dot 1). Per mover (`reader<i>`, `writer<j>`, as `snax_streamer.py` names them):

| Trace | Kind | Cycle | Fields |
|---|---|---|---|
| `events` | `start` | the cycle `s` the start is taken, one line per mover | `mover` |
| `events` | `done` | the mover's last busy cycle: the commit in which its last address leaves (a mover with nothing to move: the first commit after the start) | `mover` |
| `summary` | `mover` | the streamer's end, one line per mover and run | `mover`, `run` (from 0), `busy`, `stall_xbar`, `stall_fifo`, `idle`, `qmax` (the highest count of each lane's queue, lane 0 first) |
| `beats` | `class` | the first cycle of a run of one class, from `s + 1` to the streamer's end `e` (the `mover` line's cycle) | `mover`, `mode` (`busy`, `stall_xbar`, `stall_fifo`, `idle`: the class the `mover` line counts the cycle in) |
| `stalls` | `fifo` | the first cycle a lane's queue count holds (written once it is known: at the lane's next change or the streamer's end) | `mover`, `lane`, `count` |

- **Classes add up.** Per class, the lengths of a run's `class` lines add up to its `mover` line's count (`tests/snax/classes.py`). No line covers the idle time between runs.
- **Queue count.** A lane's count in a cycle is the RTL queue's, the one the priority hint reads: the words in the queue at the end of the cycle before. A push and a pop in one cycle (a writer's) leave it as it was. `qmax` is its highest value in the run.

### Crossbar (`tcdm/snax_xbar`, `snax/snax_tcdm_xbar.cpp`)

Both arbiters. Counted over the whole simulation, written at its end:

| Trace | Kind | Fields |
|---|---|---|
| `summary` | `input` | `index`, `name` (its owner: `snax_acc<i>.streamer_<set>.<mover>.lane<l>`, `core<i>`, `axi`), `grants`, `stalls` (cycles it requested and was not granted), `stalls_dma` (the part refused or lost on a bank the DMA's superbank took), `whole_run` (1 for the cores and AXI, whose traffic starts at boot) |
| `summary` | `bank` | `index`, `reads`, `writes` (a SNAX input's grant, or a DMA beat on the bank's superbank: a beat reads or writes every bank of the superbank line it touches, whatever bytes it covers, as the RTL's wide port does), `conflicts` (cycles with two or more of those requests on the bank) |
| `summary` | `copies` | `copy_reads`, `copy_writes`: the DMA's beats of copies inside L1 that read and write, one per superbank line a beat touches, its access on the superbank port (each also a read or a write on every bank of that line in the `bank` lines) |

The banks count the SNAX inputs and the DMA only; the cores' and AXI's accesses are in their own `input` lines. A copy inside L1 is told by its beats' tag (`SNAX_TAG_DMA_L1L1`), so a beat the iDMA did not tag counts in the banks only.

Per access, for the inputs `trace_inputs` names (section Sources):

| Trace | Kind | Cycle | Fields |
|---|---|---|---|
| `beats` | `grant` | the grant (the bank access happens then) | `in` (the input's index, as in the `input` lines), `op` (`r`, `w`, `a`), `addr` (as the crossbar receives it: the TCDM offset), `bank`, `row`, `value` (the word read or written), `back` (the cycle the response arrives), `b` on a SNAX port only, `size` only when less than a word |
| `beats` | `dma` | the DMA beat (`dma_req`) | `id`, `i` (its index among the copy's beats on L1 of its `op`), `op`, `addr`, `size`, `bank` (its first), `row`, `value` (one word per bank it covers), `l2` (the address of the beat's first byte on the copy's other side), `back` for a read; a beat the iDMA did not send (none yet) has `id`, `i` and `l2` -1 |
| `stalls` | `stall` | each cycle a request is refused | `in`, `addr`, `bank`, `row`, `by` (the input the bank granted, or `-1` when the DMA's superbank took it), `by_addr` (the winner's address), `b` on a SNAX port only |

There is no request line (every requesting cycle ends in a grant or a stall) and no response line (`back` is known at the grant).

### Core (`pe<i>`, `core/models/cpu/iss/src/snitch/snitch.cpp`)

The `snitch` core only (`CONFIG_GVSOC_ISS_SNAX_EVENTS`, set in `pulp/pulp/snitch/snitch_core.py`).

| Trace | Kind | Cycle | Fields |
|---|---|---|---|
| `events` | `csr` | the access | `pc`, `csr`, `op` (`r`, `w`), `value`; `held`, the cycles the block held a write |
| `events` | `poll` | its first read | `pc`, `csr`, `value`, `first`, `last`, `count` |
| `events` | `barrier` | the read of CSR `0x7c2` | `first`, `last` (the cycle it is released) |
| `events` | `state` | the first cycle in it | `mode` (`run`, `sleep`) |
| `events` | `func` | the function's first instruction | `name`, `pc` |
| `events` | `mcycle` | the read of CSR `mcycle` (`0xb00`) | `pc`, `value` (what the read returns) |
| `events` | `mcycleh` | the read of CSR `mcycleh` (`0xb80`), which SNAX-GVSoC does not model (it warns) | `pc`, `value` |
| `summary` | `csrs` | the end of the simulation | `writes`, `reads` (SNAX CSRs, every read of a poll counted) |

- `csr` and `poll` are the SNAX CSR accesses. Consecutive reads of one CSR that return one value are one `poll`, written when the next access differs; a single read is a `csr` with `op=r`.
- A barrier stalls the core without leaving `run`, so its own line says when it waits (`first` equal to `last` if reached at once).
- `sleep` is `wfi`.
- `func` is written when the PC enters another function, by the ELF's symbols (`-` where none covers the PC), and only while the core's `events` trace is on.

### iDMA (`idma/fe`, `pulp/pulp/idma/fe/idma_fe_xdma.cpp`)

| Trace | Kind | Cycle | Fields |
|---|---|---|---|
| `events` | `issue` | the cycle the core's copy is taken (`enqueue_copy`) | `id`, `src`, `dst`, `size`, `src_stride`, `dst_stride`, `reps` (its rows, 1 for a 1D copy) |
| `events` | `done` | the cycle the copy completes (`ack_transfer`) | `id` |
| `summary` | `dma` | the end of the simulation | `transfers`, `busy` (cycles its busy signal is high, what `DMA_BUSY` counts), `r_beats`, `w_beats` (what the beat wires carry), `bytes_l2_to_l1`, `bytes_l1_to_l2`, `bytes_l1_to_l1` |

A copy's bytes are `size` times its rows. They count in `bytes_l2_to_l1` when only its `dst` is in the iDMA's local area (`loc_base`, `loc_size`: the cluster's L1), in `bytes_l1_to_l2` when only its `src` is, and in `bytes_l1_to_l1` when both are; a copy with neither in L1 is not counted.

The AXI backend (`idma/axi_read`, `idma/axi_write`, `pulp/pulp/idma/be/idma_be_axi.cpp`), the DMA's side outside L1:

| Trace | Kind | Cycle | Fields |
|---|---|---|---|
| `beats` | `burst` | the request to AXI, written when `back` is known | `id`, `op`, `addr`, `size`, `back` (a read's data back: the request plus its latency and `read_latency`; a write's acknowledgement, which the backend takes in the request's cycle); no values (the same bytes are on the `dma` lines) |

### VCD signals

For gtkwave only (snax-forge never reads them): `vp::Signal`s under the tag `snax`, which gvrun's `--vcd` writes to `all.vcd` and lists in `view.gtkw` (with `--event-tags=snax`, or `--event` regexes naming the components). A value holds from the cycle it is true in, as the RTL's register would.

| Component | Signals |
|---|---|
| unit | `busy` (from `s + 1` to `E`), `fire`, `push` (1 in a cycle it fires, pushes), `cycle_class` (0 idle, 1 busy, 2 `stall_in`, 3 `stall_out`, 4 `flush`) |
| streamer | `streamer_busy` (the RTL's, from `s + 1` to its end), `<mover>_busy`, `<mover>_lane<l>_count` (the queue count, as the `fifo` lines) |
| crossbar | per input `in<i>_q_valid` (it requests), `in<i>_q_ready` (it is granted), `in<i>_stall` (it is refused), the RTL's TCDM handshake; per bank `bank<b>_grant`, the input it granted plus one (0 none, the input count plus one for the DMA) |
| iDMA | `fe/dma_busy` (`snitch_cc.sv`'s `dma_busy`: the busy wire `DMA_BUSY` counts) |

### Instructions (`pe<i>/insn`)

GVSoC's own instruction trace, on at `finegrained`, one `--trace` regex per core the sources name; its lines are not this grammar.

## Snapshots

The SNAX components count from boot and never reset. A snapshot writes every counter as a running total since boot, `snap` lines on the component's `summary` trace; snax-forge subtracts consecutive snapshots to price a window of the program.

**Trigger.** Every write to CSR `0x7C5` (`csr_obs`) by core 0 (`csrw`, `csrrw`, `csrrs`, `csrrc` and their immediate forms) takes one, in the cycle of the write: `mark` is the value written (the quiet build, `forge_quiet.elf`, writes each section's mark, `obs_marks.json`). Core 0's wire `obs_mark` is bound to the `mark` wire of the crossbar, every group and every streamer; the other cores' writes take none. The end of the simulation takes the last one, `mark=-1`.

| Component | Line, one per | Fields |
|---|---|---|
| crossbar | input, in index order | `mark`, `input` (its index, as in the `input` lines), `grants`, `stalls` |
| crossbar | bank, in index order | `mark`, `bank` (its index), `reads`, `writes`, `conflicts` |
| crossbar | its copies, one line | `mark`, `copy_reads`, `copy_writes` |
| group | group | `mark`, `busy`, `stall_in`, `stall_out`, `flush` (its `run` lines' classes added up over its runs) |
| group | unit, in `accelerator.json`'s order | `mark`, `unit` (its name in `accelerator.json`), `firings` (once per span, as the rule's `fire`), `pushes` (results given to its link or its outer output), `copies` (its datapaths, the product of its copy levels; 1 without) |
| streamer | mover, in mover order | `mark`, `mover` (`reader<i>`, `writer<j>`), `busy`, `stall_xbar`, `stall_fifo`, `idle` (its `mover` lines' classes added up over its runs) |

A linked group writes every unit's line (`dot_v4`: `mac` and `sum`); a group of one unit, that unit's.

**Copies** (D217). A copied unit's `firings` and `pushes` count it once: its copies fire and push together. Every copy is active on each of them, so its datapaths' activity is `firings` × `copies` firings and `pushes` × `copies` pushes, and the same for what its pushes load: its links' buffers (one per copy) and its outer output's packers (one per channel); a sliced input's slicers (one per channel) pop on its firings. snax-forge's energy run takes the counts as they are and prices them per copy: a copied unit's, link's or slicer's energy per fire is its copies' (its estimate's `copies`, `estimate/cost.py`).

**Order.** Within a component the lines come in the table's order: the crossbar's inputs, its banks then its copies, a group's own line then its units'. At the end the crossbar writes its snapshot after its `input`, `bank` and `copies` lines; a group or streamer writes no other line then.

**Windows.** Number the snapshots from 1 in the order they are taken, snapshot 0 being boot's (every counter 0). Window k is snapshot k + 1 minus snapshot k, field by field: window 0 runs from boot to the first mark's write, window k from the k-th snapshot's write to the next one's, the last to the end (`mark=-1`).

- Every cycle a component counts lands in exactly one window, so the windows add up to the `mark=-1` snapshot, which equals the whole-run counters: the crossbar's `input`, `bank` and `copies` lines, the sums of a group's `run` lines and of a mover's `mover` lines.
- A snapshot counts what the component has counted when the write reaches it: a cycle the component handles after the write, in the write's own cycle, falls in the next window.
- A snapshot taken while a streamer sleeps counts the cycles slept so far in the class the mover slept in, as its wake will.
- `tests/snax/snapshots.py` checks these on `make regress`'s runs.
