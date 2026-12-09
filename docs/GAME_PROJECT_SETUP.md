# Game project setup

Create titles through the engine's `tools/title.py add` entry. Titles contain
their own configuration, data and hook bodies; the engine
owns the launcher, developer build and packaging mechanisms.

Use [Releasing a title](RELEASING_A_TITLE.md) for the current developer workflow
and `packaging/release.toml` contract. Generated game and BIOS code belongs in
the build tree and is never committed. Keep the original disc image read-only.

Player packages ship optimized compiled code and the required notices. The
normal launcher validates the selected original disc image and extracts required
data automatically. Ship the compiled stable OpenBIOS backend and its permitted
image/data with the MIT notice. A retail BIOS path accepts only matching data
for a backend already compiled by the developer.

Retired setup hosts, player-side BIOS compilation, bundled compiler SDKs,
Generate/Rebuild screens, tracked-generated-code CI templates and per-title
build or packaging scripts are not supported.
