# Building a speedrun edition

A title opts in with packaging/speedrun.cmake and packaging/SPEEDRUN.md.
Declare PSX_RUN_ID (the title's existing diagnostics package), PSX_RUN_SERIAL,
PSX_RUN_PLUGINS (a list of fixed, reviewed native hooks) and
PSX_RUN_SAMPLE_SOURCE (a relative C source implementing speedrun_sample).
The normal title must already provide diagnostics and support power-on replays.
See the FFVII title for a field-counter example. Choose a single-player title
whose automatic disc changes are controlled by game state.

Use -DPSX_SPEEDRUN=ON for an optimized development build. For distribution
add --speedrun to the engine's normal package and verify commands. Use a
distinct output and work directory. The suffix distinguishes editions with
the same VERSION. The package pins the one generated manifest, requires live
recording, supports the Player 1 replay picker and exits after replay review.
The optional Show inputs checkbox belongs to the selected file source.
Only the resolution and interpolation choices appear as mods.
Use a recomp-ui revision with RECOMP_LAUNCHER_HAS_REPLAY_INPUT.

Record and replay a short representative sequence before distribution.
Review recorded version and executable hash, card isolation, final frame
count and synchronization. Replays are reproducibility aids. The build
does not attest to the provenance of input or certify leaderboard rules.
