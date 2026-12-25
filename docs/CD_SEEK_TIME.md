# CD seek time: the model and where its numbers come from

`runtime/include/cdrom_seek_time.h` says how long the drive needs to bring the
pickup to a sector. `runtime/src/cdrom.c` uses it for the first sector of a
ReadN/ReadS and for SeekL/SeekP. There is one method and no option; only a load
that a mod shortens has no seek time ([MOD_PACKAGES.md](MOD_PACKAGES.md)). This note is the record that
[PROVENANCE.md](PROVENANCE.md) asks for: the source of every constant, and what
is assumed because no public source gives it.

PSX-SPX (`cdromdrive`, "CDROM - Response Timings") says the seek timings are
"still unknown", and no published measurement of the console's long seeks was
found. So this is a simple physical model with figures from drives of the same
maker and years. A measurement on a console is welcome and wins over it.

## Sources

- **[CDU535]** Sony, "CD-ROM Drive Unit CDU535 Series, Operating Instructions"
  (3-753-362-13, 1991), "Specifications", as archived by bitsavers.org.
- **[KSS213]** Sony, service sheet of the CD pickup KSS-213C, page 4,
  "Objective lens movable distance".
- **[CXD2510]** Sony, CXD2510Q data sheet, "Track jump", as archived by
  bitsavers.org. PSX-SPX names this chip as the console's CD signal processor.
- **[ECMA]** ECMA-130, "Data interchange on read-only 120 mm optical data
  disks (CD-ROM)", clauses 8.6, 11.3, 11.4 and 21.
- **[LOG]** `cdrom/timing/psx.log` of <https://github.com/JaCzekanski/ps1-tests>
  (commit `0efeaae1e`), the recorded output of that test program. The
  repository does not name the console. Only the log and the test program's own
  steps were used.
- **[SPX]** PSX-SPX, page `cdromdrive`.

Only facts were taken from these. No emulator source was opened for the model,
and no constant was fitted to an emulator or to the function it replaces.

## Constants

| Constant | Value | Source |
|---|---|---|
| Track pitch | 1.6 um | [ECMA] 11.3 |
| Radius of sector 0 | 25 mm | [ECMA] 8.6: the user data zone starts at 50.0 mm diameter |
| Sectors a second | 75 | [ECMA] 21 |
| Linear speed | 1.2 m/s | [ECMA] 11.4 allows 1.2 to 1.4. Only 1.2 fits a 74 minute disc inside the 116 mm limit of 8.6 (it ends at 57.8 mm) |
| Lens reach | 0.5 mm | [KSS213]: +/-0.5 mm or more from the neutral position. [CXD2510]: the actuator limits a jump that does not move the sled |
| Lens seek, 1x | 337,973 cycles (10 ms) | [LOG] mean first sector 784,104 less one sector of 446,131 |
| Lens seek, 2x | 642,956 cycles (19 ms) | [LOG] mean first sector 865,245 less one sector of 222,289 |
| Sled, a third of the stroke | 0.34 s | [CDU535] access time, average (1/3 stroke) |
| Sled, full stroke | 0.53 s | [CDU535] access time, full stroke |
| Length of the stroke | 33 mm | [ECMA] 8.6: from 50.0 to 116 mm diameter |
| Spin-up, 1x / 2x | 0D38ACAh / 18A6076h cycles (0.41 / 0.76 s) | assumed equal to the measured second response of Stop, [SPX] "Response Timings" |
| Pickup after Stop | sector 0 | [SPX] "Stop - Command 08h" |

The radius of sector `n` is `sqrt(r0^2 + n * v * p / (75 * pi))`. Beyond the
lens reach the time is a straight line in radius through the two [CDU535]
points: about 250 ms for the shortest sled move.

## Assumptions

No public source was found for these. Each one is the simplest choice that
agrees with the text we have.

1. The console's sled moves like the one in Sony's computer drive of 1991. The
   console's own sled may well be slower.
2. The console's lens reaches as far as the KSS-213C's, starts a jump from its
   neutral position, and can use the whole reach. That is about 3,100 sectors at
   the inner edge and 7,100 at the outer one.
3. Sled time grows in a straight line with the distance the sled travels, so a
   stretch of play time further out, being shorter on the disc, takes less.
4. Sled time does not depend on the read speed.
5. [LOG] measures reads that follow a Pause and jump back about 100 sectors.
   Every seek inside the lens reach costs the same, paused or not.
6. A drive that is reading or holding a sector and is told to go to that same
   sector does not seek. The wait for the exact sector ([SPX]: a seek ends up
   to eight sectors early) is part of the seek times above.
7. Speeding the disc up takes as long as braking it. [SPX] only says that a
   seek or spin-up may take more than a second in some cases; spin-up plus a
   long sled move gives that.

The spread of up to 34,892 cycles that `cdrom.c` adds is separate: it is the
range of the double-speed INT1 rate in [SPX] "Response Timings". When a load runs
faster than the drive, the spread is sped up by the same factor.
