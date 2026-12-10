# Developer source builds

Player-side SDK and setup-host distribution has been removed. Player packages
ship compiled game and BIOS backends; players select their original disc image
in the normal launcher. BIOS selection belongs in Settings and never compiles
code on the player's machine.

For developer generation and compilation, use the engine's shared title entry
and the source-build workflow in [Releasing a title](RELEASING_A_TITLE.md).
New titles use [the shared project entry](GAME_PROJECT_SETUP.md).
