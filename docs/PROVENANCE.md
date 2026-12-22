# Where runtime code and its facts come from

This note is for anyone who writes or reviews runtime code (`runtime/src`,
`runtime/include`). It explains which outside sources we use and how, and lists
the places that still need work. Issue #443 tracks the series of changes that
removes the remaining passages.

## The rules

1. **Hardware facts are cited to documentation.** When a comment states how the
   PlayStation behaves (a register bit, a table, a timing, a quirk), it names
   PSX-SPX and the page and section where the fact is written. PSX-SPX is
   published at <https://psx-spx.consoledev.net/>. A page is cited by its name
   in the address, for example `graphicsprocessingunitgpu` for
   <https://psx-spx.consoledev.net/graphicsprocessingunitgpu/>, followed by
   the section heading in quotes.
2. **Emulators are black-box references.** We run Beetle PSX, DuckStation,
   Mednafen or PCSX-Redux and compare what they output with what we output.
   That is how the oracle tools (`psx-beetle`, the trace and diff commands) are
   used, and comments may say "the Beetle reference gives the same result".
3. **We do not copy from emulator source.** Do not copy code, tables, constants,
   identifiers or the structure of a routine from an emulator's source, and do
   not quote emulator source in a comment. Their licences (GPL for Beetle,
   Mednafen and PCSX-Redux, CC BY-NC-ND for DuckStation) differ from this
   project's, and [`CONTRIBUTING.md`](../CONTRIBUTING.md) already rules out
   copying from incompatible licences.
4. **When documentation is silent, measure.** If PSX-SPX does not state a fact,
   write a small test program, run it on hardware or on the references, and
   record what it shows. Say in the comment that the value was measured and
   where the measurement lives.
5. **When PSX-SPX and the code disagree, say so.** Write both in the comment and
   leave the behaviour as it is. Changing it is a separate change with its own
   evidence.

## What the first change of the series did

It changed comments and documentation only; no code changed.

- Comments that named an emulator's source file, function or line as the
  authority for a hardware fact now cite PSX-SPX, where PSX-SPX states the
  fact. Each new citation was checked against the PSX-SPX text.
- Two comments quoted emulator source: the I-cache store rule in
  `psx_icache.c` and the interrupt line rule in `interrupts.c`. The quotes are
  removed. The comments now describe the behaviour and cite PSX-SPX.
- Where PSX-SPX says something different from the code, the comment now says
  so (GP0 commands 03h and FFh in `gpu.c`, the I-cache tag value in
  `psx_icache.c`).

## What the DuckStation cleanup did

It removed the retired DuckStation oracle tools and changed comments and
documentation; no runtime or recompiler code changed.

- The DuckStation debug-server patch, its build scripts and the tools that
  needed it are deleted. The oracle is `psx-beetle`.
- Quotes of DuckStation source, and names from it, are removed from the
  comments on sector notification, repeated reads and command cancellation in
  `cdrom.c` and on key-on addresses in `spu.c`. The code still follows
  DuckStation there, so each comment says so and the site is listed below.
- The Gaussian table (`spu_gauss.h`), the pitch 0 rule (`spu.c`) and the 24-bit
  display width (`gpu.c`) now cite PSX-SPX. All 512 Gaussian values were
  compared with the PSX-SPX table and match.
- Where PSX-SPX differs from the code or does not settle the point, the comment
  now says so (repeated reads and dropped second responses in `cdrom.c`,
  rounding in `spu_gauss.h`).

## What is still to do

These passages say that code follows an emulator's source, or they name a
source file, function or line. Rewording would hide that, so the attribution
stays until the code itself is replaced. The order is the one agreed on #443.

| Change | Files | What the comments say today |
|---|---|---|
| 2. spu | `spu.c` | The envelope rate decoder is "ported verbatim" from Beetle's `CalcVCDelta`; envelope steps follow `RunEnvelope`; several Beetle `spu.cpp` line references; ignoring bit 0 of the start and repeat addresses at key-on follows DuckStation (PSX-SPX does not say what an odd address does). |
| 3. cpu/icache and memory/cycles | `psx_icache.c`, `psx_icache.h`, `psx_instr_cost.h`, `psx_cyc.h`, `psx_cycles.c`, `memory.c`, `cpu_state.h`, `dirty_ram_interp.c`, `main.cpp`, `docs/internal/CYCLE_MODEL_BEETLE.md` | The fetch, load-timing and I-cache models are "transcribed" from Beetle `cpu.cpp`; MULT/DIV and GTE latencies are transcribed from Beetle; `ReadAbsorb`/`LDWhich` names; the MTC0 software-interrupt check is labelled with a PCSX-Redux function name. |
| 4. mdec | `mdec.c` | The zig-zag table, IDCT matrix load and passes, dequantisation and RGB packing follow Beetle `mdec.cpp` with line references. |
| 5. cdrom | `cdrom.c`, `cdrom.h` | Command latencies (ID, ReadTOC, Pause, Init) and the data-ready notification follow Beetle `PS_CDC` functions. Three behaviours follow DuckStation: a waiting data-ready interrupt is always scheduled after the acknowledge (`CDROM_PEND_PRESENT_DELAY`); a Read whose Setloc names the sector due next does not restart the stream; a new command cancels the previous command's second response. |

Passages found in areas the agreed series does not cover yet:

| Area | Files | What the comments say today |
|---|---|---|
| GPU rasteriser | `gpu.c` | The triangle edge stepping cites DuckStation `gpu_sw_rasterizer.inl` (`makefp_xy`, `makestep_xy`). |
| GPU display crop | `gpu.c`, `display_scanout.h` | The vertical crop follows DuckStation `GetFullDisplayResolution`. PSX-SPX `graphicsprocessingunitgpu`, "GP1(07h) - Vertical Display range (on Screen)", says the register "Specifies the vertical range within which the display area is displayed" and that "The number of lines is Y2-Y1", so Y2 is an exclusive end. Its fullscreen values are NTSC 88h-(240/2) to 88h+(240/2), which is 16 to 256, and PAL A3h-(288/2) to A3h+(288/2), which is 19 to 307. The code clamps Y1 and Y2 to 16 to 256 for NTSC and 20 to 308 for PAL, also with an exclusive end: the same 288 PAL lines, one line later. |
| Texture sampling | `gpu_uv.h`, `gpu_sw_renderer.c`, `gpu_gl_renderer.c` | The UV offset model and bilinear filter are described as the Beetle / parallel-psx formulation (`Calc_UVOffsets_Adjust_Verts`). |
| SPU DMA cost | `dma.c` | The 48-cycle per-word cost cites Beetle `dma.cpp` lines. |
| PGXP cache | `gte.cpp` | The vertex cache layout names Beetle `pgxp_gpu.c` and DuckStation `cpu_pgxp.cpp`. |
| PGXP depth buffer | `gpu_gl_renderer.c`, `gpu_gl_renderer.h` | The depth clear threshold (4096), the clear conditions and the choice of opaque 3D polygons only follow DuckStation. `docs/ENHANCEMENTS.md` G1.14 records that its source was read for this. |
| PGXP provenance statement | `pgxp.cpp`, `pgxp_hooks.h` | They call the emulators black-box oracles, but `docs/ENHANCEMENTS.md` G1.2 and G1.14 describe behaviour read from emulator source. The two need to be reconciled. |

Comparisons with the references (what the oracle showed, which emulator agrees),
the oracle tools (`psx-beetle` and its clients), and the DuckStation texture-pack file format
(`duckstation_texture_pack.*`, `docs/DUCKSTATION_TEXTURE_FORMAT.md`) are not on
these lists: they compare outputs or read a published file format, which the
rules allow.
