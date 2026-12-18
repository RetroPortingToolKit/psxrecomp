# RetroAchievements

The optional shared integration uses RetroAchievements' existing PlayStation
sets in Casual mode. Windows builds include the capability by default;
`PSX_RETROACHIEVEMENTS=OFF` omits it from a developer build. The elective mod
starts disabled. Other platforms build normally without the feature or its
Mods entry, including when the Windows build option is passed to them.

Players enable RetroAchievements on the Mods page and sign in there. The game
remains playable without an account or connection. Passwords are never saved;
session tokens use the current user's Windows Credential Manager. Log out
removes the stored session and disables the active regional mod. All regions
share the signed-in account while retaining their own mod and game settings.

The integration hashes the verified original disc with the official rcheevos
PlayStation algorithm and requests that disc's existing official set unchanged.
It reads canonical 2 MiB PSX RAM and 1 KiB scratchpad once per simulated VBlank.
Interpolated presentation frames do not evaluate achievements. Hardcore mode
is disabled before login, set loading and evaluation; there is no Hardcore
control. Requests identify the player executable, version, Windows version and
rcheevos version in their User-Agent.

Achievement notifications are enabled initially and can be switched off without
stopping achievement evaluation. Shift+F6 opens the official account overview;
Page Up and Page Down browse its entries. Initial login and set loading require
internet access. Failed award requests retry while the loaded session remains
open; there is no persistent offline award queue or bundled offline set. Loading
a save state resets evaluator progress. Native memory-card saves remain
independent. Netplay's existing mod policy leaves this integration inactive.

The host uses rcheevos 12.5.0 under its MIT license. Its exact source and two
game-unload lifecycle guards are pinned to the organisation-owned fork in
`third_party/rcheevos/UPSTREAM.json`. Builds do not modify that dependency.
The redistributable notice is `runtime/licenses/rcheevos-LICENSE.txt`.
