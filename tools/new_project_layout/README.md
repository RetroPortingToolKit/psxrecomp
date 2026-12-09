# Title setup and Project Studio

Create titles through the engine's shared entry:

```bash
python tools/title.py add --project-root /path/to/NewTitle --disc /path/to/original.cue
python tools/title.py build --project-root /path/to/NewTitle --mode release --disc /path/to/original.cue --bios /path/to/original-SCPH1001.bin
```

The title declares its data in `title.toml` and uses `cmake/PsxTitle.cmake`.
Generated code stays in the ignored build tree. Player packages contain compiled
code and open the normal disc picker. Developer generation, compilation and
packaging are outside the player application. See
[GAME_PROJECT_SETUP.md](../../docs/GAME_PROJECT_SETUP.md) and
[RELEASING_A_TITLE.md](../../docs/RELEASING_A_TITLE.md).

Project Studio keeps metadata, disc probing, shared dependency, Git, build and
release-workflow tools:

```bash
python tools/new_project_layout/migrate_project.py audit --root /path/to/Title
python tools/new_project_layout/migrate_project.py plan --root /path/to/Title
python tools/new_project_layout/migrate_project.py apply --root /path/to/Title --dry-run
python tools/new_project_layout/migrate_project.py git status --root /path/to/Title
python tools/new_project_layout/migrate_project.py git release --root /path/to/Title --bump patch
```

Studio's New Project route uses `title.py add`; its optional Build uses
`title.py build --mode release`. The project name selects the folder; title
metadata comes from the disc and can be edited in `title.toml`. Legacy setup
wizard, staging, GitHub, engine-pin and scaffold switches are not forwarded to
the shared title API. Retained saved options remain loadable. Submodule and
GitHub work uses the separate Studio Git tools.

Retired setup-host/codegen templates, bundled-source migration and per-title
CI/packager installation commands have been removed. Existing release workflows
can still be dispatched; packaging uses the engine's `package_title_release.py`.
