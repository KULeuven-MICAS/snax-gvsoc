# forge/

One folder per snax-forge design point, as SNAX-GVSoC reads it. Each folder is snax-forge's generator output, checked in untouched, so this repository's regression can run a design point without snax-forge.

- Never edit a folder by hand: snax-forge's `tests/gen/test_fixture.py` generates each again and compares it byte for byte.
- That test's `DESIGNS` list is the list of folders; it fails when a folder is missing or extra.

## What a folder holds

| File | What it is |
|---|---|
| `snax_forge.hjson` | the cluster file: snax-forge's base cluster with the platform's values, one core holding the slot and the DMA, the slot `snax_forge_<design>` with one streamer set per accelerator |
| `snax_forge_<design>_streamer_<set>.hjson` | a set's streamer: readers for its accelerator's inputs, writers for its outputs, spatial bounds in 64-bit words |
| `accelerator.json` | the accelerators' one description: per accelerator its groups, units, links and CSR offsets; `snax/snax_cfg.py` reads and checks it |
| `include/` | the headers a program drives it with: the streamer CSR map and `<set>_csr.h` per set, and the runtime's cluster headers |
| `main.c` | the program: the design point's task list on snRuntime, then the self-check (`forge cycles`, `forge data`, one `forge counter` per task) |
| `obs_marks.json` | the quiet build's sections (`-DFORGE_QUIET`): the value each section writes to CSR `0x7C5` |
| `data.h` | the inputs (seed 0) and each output's golden, padded to whole DMA beats |
| `manifest.json` | the design, its files, its trace paths, its CSR layout and each task's beats and CSR values |

Every hjson and C file starts with a comment naming the design point.

## The fixtures

One folder per integration feature (snax-forge's D195), each at the smallest size that shows it; types and ops are left to the datapath testbench (`tests/snax/datapath/`).

| Folder | What it carries |
|---|---|
| `vecadd_v1` | one accelerator of one group of one unit (`SimdLanes`, add, int64), at N = 64 so B lies on A's banks; the snax_hjson target's default and the cluster tests' |
| `vecadd_v1_1_w1` | one lane at int32: inputs sliced 2 from a word (`d_in`), the output packed 2 to one (`d_out`) |
| `axpy_v1` | a CSR scalar (`K1`, pinned to the unit's `k1`) and a padded tail |
| `rowsum_v2_padded` | `LaneAccumulate` over the `padded_rows` layout, 4 rows of 8 |
| `dot_v4` | a linked group, `Mac` into `TreeAccumulate` over a wire (depth 0), `JOB_BEATS` |
| `matvec_acc_v2` | two groups in one accelerator, a seeded `SerialAccumulate` fold, two tasks |
| `mvt_v1_2_2` | two groups (`mvt`, a link of depth 1, and `vadd`) on one streamer set whose movers they share, the port mux, four tasks |
| `mvt_v4_1_1_sequential` | A copied transposed by the DMA one element a burst, int8 in and int32 out, every start waited on at once (`sequential`) |
| `mvt_v5_sequential` | two accelerators in two streamer sets, a seeded `Mac` with y2 broadcast, A read a strip of 8 columns at a time |
| `mvt_v6` | the one pass over A: one reader forked to two chains, a seeded `Mac` bank of R = 8 rows (`ROWS`), y2 read once a row and held |
| `bicg_v4_1` | the one pass in two strips of a bank of R = 4 rows, q's seed carried from the first strip to the second (`CARRY`), A and p sliced 2 from a word, q packed 2 to a word |
| `atax_v4` | atax's one group at M = 4, N = 8, W = 4: t = A x from the sum over a held link into the `Mac` bank's broadcast `b` (R = 2 rows, `ROWS`), A read once and forked to `mul.a` and through a fork link of depth 4 to `mac.a` (`fork_links`), y = Aᵀ t; A and x sliced 2 from a word |
| `gesummv_v4` | a join at N = 16, W = 8: x read once and forked to two dot rows (`mul` → `sum` over wires), both sums linked into one `axpby` by buffers of depth 1 (`tmp1_sum` to `axpby.a`, `tmp3_sum` to `axpby.b`), one group with one `JOBS`, α and β from CSRs, y packed 2 to a word |
| `blur_rows_v1_w1` | the row blur alone at 16 × 16, W = 1 (axpbypcz on uint8, one lane): one stream of Y, sliced 8 from a word (`d_in`), cut by a halo link (`halos`, its module `<tag>_Y_halo`) into the taps `rowblur.a`, `b` and `c`, H = 2 beats held, filled at START and its last two windows flushed by the link; the output packed 8 to a word |
| `gray_blur_threshold_v2` | two accelerators of one group each at 16 × 16, W = 8: `rows`, gray (axpbypcz with three k) linked by a buffer of depth 1 into the row blur's halo (`y`, a halo fed by a link, its module `<tag>_y_halo` beside the link's buffer `<tag>_y`), and `cols`, the column blur linked by a buffer of depth 1 into the threshold (k from its CSR `K`); only x and T go through L1 |
| `matmul_v4` | the inner array at 16 × 16 × 16, int8 in, int32 out: `mul` (SimdLanes) over a wire into `sum` (TreeAccumulate, `JOB_BEATS` 2), both copied 8 × 8 (`copies`, over m then n) with 8 lanes along k; A shared over n (`beat {[8, 0], 1}`), B over m (`{[0, 1], 8}`, the copies inside each word), the link one per copy, C's 8 × 8 block 64 lanes of int32 on 32 channels (`{[8, 1], 0}`) |
| `matmul_v4_tiled` | `matmul_v4` with A, B and C stored in 8 × 8 tiles (`memory.passes.layout=tiled`): the same `accelerator.json`, each beat one tile, 8 consecutive words |
| `matmul_v4_interleaved` | `matmul_v4` with A's and B's 8 × 8 tiles interleaved in L1 (`memory.passes.layout=interleaved`): A's tile i at byte 128 i, B's at 128 i + 64, so A reads only the even bank groups and B the odd ones; each copied in by one 2-D DMA copy, a 64-byte tile a row at a destination stride of 128; C as `tiled`; the same `accelerator.json` |
| `matmul_v3` | the outer array at 16 × 16 × 16, R = 2: a bank `Mac` (2 rows, 8 lanes, `ROWS`) copied over 8 rows of C; A one element a copy (`{[1], 0}`), broadcast and held a row, sliced 8 from a word on one channel per copy (8 slicers); B's strip shared (`{[0], 1}`); C 8 strips of 8 int32 (`{[8], 1}`) |
| `conv2d_int_v1` | the conv's column form at 3 × 2 pixels, 1 → 16 channels: a `Mac` of 16 lanes over the output channels, the window's taps folded in time; x int32, one tap broadcast to the lanes (`broadcast`) and sliced 2 from a word (`d_in`); the bias as the `Mac`'s seed, read again each pixel; the requant linked over a wire at 16 lanes |
| `conv2d_int_v2` | the conv's row form at the same size: `mul` (4 lanes over kw) into `sum` (TreeAccumulate) into `requant`, copied 16 times over the output channels; x shared by the copies (`{[0], 1}`), the weights distributed (`{[1], 16}`), the seed b[co] on the copy variable alone (`{[1], 0}`), its streamer at stride 0 over the pixels |
| `dwconv2d_int_v1_padded` | the depthwise 3 × 3 at 4 × 5 × 16 under `padded_rows`: `mul` of 9 lanes over kh and kw (two maps, one set of lanes) into `sum` (9-lane tree) into `requant`, copied 8 times over channels; x and the weights a [8, 3, 3] beat of 9 words, tap t of copy c at element 8 t + c (`{[1], 8}`); the bias per channel as the seed, read again each pixel |
| `pwconv2d_int_v2` | the pointwise on the inner array at 12 pixels, 16 → 16 channels: `mul` → `sum` → `requant` copied 8 × 8 (pixels, then output channels) with 8 lanes along the input channels; 12 pixels on 8 copies, so the last tile's 4 pad copies read pads and write into the padding; the bias a broadcast seed (`{[0, 1], 0}`), the requant linked and copied alike |
| `ds_cnn_v1` | keyword spotting's whole model at 3 × 2 pixels, 16 channels, 12 classes: five accelerators in five streamer sets (`conv` in the column form, `dw1` the depthwise, `pw1` the pointwise copied 2 × 8, `pool` a `LaneAccumulate` int8 → int32 of 8 lanes with its requant linked, `fc` a seeded dot of 8); `dw1` and `pw1` each run four layers in turn (eleven tasks), the activations through L1, the padded buffers `pa` and `pb` loaded before their first write since the depthwise reads their border |
| `ds_cnn_v1_1` | `ds_cnn_v1`'s five groups on one accelerator `kws`, one streamer set whose four movers they share by `PORT_MUX_SEL`: reader 0 is 1 × 3 × 3 words (the depthwise's window), reader 1 1 × 3 × 3, reader 2 4, writer 0 2; a user of other bounds (the conv's seed of 8 words, the pool's 1) is a run of words laid on the mover's dimensions with nested strides and `ENABLED_CHANNEL` on its first channels |
| `conv2d_int_v1_1` | `conv2d_int_v1` with the bias held (D226): the `Mac`'s seed of 16 int32 lanes read in 4 parts of 2 words (`seed_parts`, its reader's 2 channels) into a register, one load for the run's 6 jobs (`SEED_JOBS`) |
| `ds_cnn_v1_2_held` | `ds_cnn_v1_2` at `C_d = 2`, `B_w = 2`: the conv at 8 lanes in two lane tiles, its held bias 2 parts a load, two loads of 6 jobs each (JOBS 12) |
| `ds_cnn_v1_3` | `ds_cnn_v1_1`'s shared set with the conv's bias held: its seed a run of words on a shared mover (D222), 2 parts, one load |
| `mlp_int_v5_1_held` | the MLP's array shared by three layers at 16-16-16-16, N_u = K_u = 8, with its requant linked behind and both copied 8 times: the bias held and loaded a job ahead (`seed_ahead`, D236), 4 parts of a word on jobs of 2 beats, a load a job (`SEED_JOBS` 1), so every load after a task's first waits 2 cycles; the requant's output drained at 4 words a beat, 1 part a type (`drain_parts`, D237) |
| `mlp_int_v5_1_drain` | the same design with the bias in 1 part a load and the requant's output drained a word a beat (D237): 1 part at int8 for layers 1 and 2, 4 at int32 for layer 3's logits (`drain_parts` [4, 1], `OUT_TYPE`), so layer 3's second job of 2 beats waits for the first's drain |
| `softmax_exp_int_v1` | the softmax's row max, exp and row sum at N = 4, M = 16, W = 8: `rowmax` (an adder tree at op max) writes m; `exp` (SimdLanes at iexp, k1, k2, k3 baked) into `sum` (TreeAccumulate, `JOB_BEATS` 2) over a wire, one group; m a broadcast sliced 8 from a word and held for its row's 2 firings (`hold`, the unit's `HOLD_BEATS`, a unit without a bank), so a row's beats reach the sum in order; c packed 2 to a word |
| `mm_tail_int_v2` | GEMM1's inner array at 8 × 8 × 8 with its requant linked behind and copied alike (d, lo, hi from CSRs): x @ w at int8 and e @ v with e int16 share the group, so `mul.a` takes int16 and int8 by task (`dtypes`, `beats`, `A_TYPE`, its mover `configurable_channel`, the int8 task on 8 of its 16 channels); e @ v runs on the chain's first two units and out through the requant at identity, so `requant.out` takes int32 and int8 (`OUT_TYPE`, the int8 task on 8 of its 32 channels) |
| `encoder_int_v1_reuse` | the transformer encoder layer at its check size (L 8, D 32, 4 heads, F 64, W 8), T1: five accelerators, every product on GEMM1's inner array (`mul` → `sum`, copied 8 × 8, `mul.a` at int16 for E V and int8 for the rest, `A_TYPE`) and every requant, softmax step (`rowmax`, `iexp`, `rowsum`, `recip`, `qmul`) and residual add (`rqadd`) a task of its own through L1; the containers placed by `memory.passes.placement=reuse`, a task waiting for those whose bytes it takes over; 20 tasks |
| `encoder_int_v2` | the same layer, T2: six accelerators, the requant linked behind the array over a wire and copied alike, Q, K, V, the scores and W1 through it at int8, E V, Wo and W2 on the array's first two units and out through the requant at identity at int32 (`OUT_TYPE`); `rowsum` linked into `recip` by a buffer of depth 1; 14 tasks |

## Refreshing a folder

snax-forge's `tests/gen/test_fixture.py` makes each folder from its recipe and `--set` values, `FORGE_FIXTURES` in snax-forge's `tests/helpers.py`. By hand, from a snax-forge checkout next to this one, with the folder cleared first (gen-gvsoc leaves a file it no longer writes in place):

    pixi run sandbox recipes/elementwise/vecadd_v1.json
    pixi run design out/sandbox/vecadd_v1/2_bind.snaxdfg --platform platforms/snax_forge.json
    pixi run gen-gvsoc out/design/vecadd_v1/design_point.json --out ../snax-gvsoc/forge/vecadd_v1

- The design step reads the sandbox's last step, `out/sandbox/<design>/<n>_<transform>.snaxdfg`.
- A recipe param (`M=`, `N=`, `W=`, `R=`) goes to the sandbox step, a `memory.` or `design.` path to the design step; the sandbox's `--out out/sandbox/<folder>` names the design point after the folder.
- Commit the folder as written, then bump snax-forge's submodule so its test compares against it.
- `make regress` runs every folder through the generic app, so a new folder needs nothing else.

## How it runs

`make regress` runs every folder twice (`tests/snax/regress.py`):

- `forge.<design>`: the generic app builds `main.c` (`make -C sw/apps/forge DESIGN=<design>`), `snax_hjson` runs it on the folder's cluster file with the traces `manifest.json` names, and each `forge counter` line must equal its unit's run line.
- `forge_quiet.<design>`: the quiet build, `forge_quiet.elf`, a plain run that must exit 0.

No model is compiled for a design point: `vecadd_v1` runs on the build's platform tree, the others on their JSON config, with gvrun's warning that the platform tree does not match.
