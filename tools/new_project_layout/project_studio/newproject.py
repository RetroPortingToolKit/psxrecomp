"""Create titles through the engine's shared title entry."""

from __future__ import annotations

import os
import platform
import shutil
import subprocess
import sys
import threading
from collections.abc import Callable
from dataclasses import dataclass
from pathlib import Path

from .gitops import CmdResult, switch_modules
from .paths import psxrecomp_root_from_toolkit


@dataclass
class NewProjectOptions:
    """Project metadata plus retained Studio option compatibility."""

    name: str = ""
    disc: str = ""
    parent_dir: str = ""
    bios: str = ""
    boot_exe: str = ""
    players: int = 2
    zip_prefix: str = ""
    github_owner: str = ""
    github_repo: str = ""
    description: str = ""
    publisher: str = ""
    year: str = ""
    region: str = "USA"

    enable_recomp_ui: bool = True
    enable_wizard: bool = True
    # GUI defaults: all on except GitHub; netplay follows players (≥2).
    enable_netplay: bool = False
    lobby_url: str = "netplay.retcomm.net"
    enable_ci: bool = True
    fetch_boxart: bool = True
    # OFF, matching setup_project.sh's own STAGE_DISC=0 default: the project
    # references the dump where the user already keeps it (game.toml gets the
    # absolute --disc path) and only the small boot EXE is written into disc/.
    # Staging copies every track into the repo, so a 3-disc PS1 set duplicates
    # ~2 GB of the user's ROM library per project. Opt in with --stage-disc
    # when a self-contained tree is actually wanted.
    stage_disc: bool = False
    do_generate: bool = True
    do_build: bool = True
    create_github: bool = False
    github_visibility: str = "private"  # public | private | internal

    psxrecomp_ref: str = "master"
    recomp_ui_ref: str = "master"
    recomp_net_ref: str = ""  # empty = keep psxrecomp pin
    rbengine_ref: str = ""  # post-setup switch only (script has no flag)

    dry_run: bool = False


def title_script_path() -> Path:
    """Use the same title entry as source builds and release packaging."""
    root = psxrecomp_root_from_toolkit()
    path = root / "tools" / "title.py" if root is not None else None
    if path is None or not path.is_file():
        raise FileNotFoundError("The shared psxrecomp tools/title.py entry is missing")
    return path


def is_windows() -> bool:
    return platform.system().lower().startswith("win") or os.name == "nt"


def project_folder_name(opts: NewProjectOptions) -> str:
    """Checkout folder = GitHub/catalog install_dir slug (not display name with spaces)."""
    from fill_tokens import install_dir_name, sanitize_github_name

    repo = (opts.github_repo or "").strip()
    if repo:
        return sanitize_github_name(repo)
    return install_dir_name(opts.name or "")


def project_root_for(opts: NewProjectOptions) -> Path:
    parent = Path(opts.parent_dir or ".").expanduser()
    if not parent.is_absolute():
        parent = parent.resolve()
    else:
        parent = parent.resolve()
    folder = project_folder_name(opts)
    if not folder:
        folder = (opts.name or "").strip() or "repo"
    return (parent / folder).resolve()


def validate_options(opts: NewProjectOptions) -> list[str]:
    errs: list[str] = []
    name = (opts.name or "").strip()
    disc = (opts.disc or "").strip()
    if not name:
        errs.append("Project name is required")
    if not disc:
        errs.append("Disc .cue path is required")
    else:
        p = Path(disc).expanduser()
        if not p.is_file():
            errs.append(f"Disc not found: {disc}")
    if opts.bios:
        bp = Path(opts.bios).expanduser()
        if not bp.is_file():
            errs.append(f"BIOS not found: {opts.bios}")
    if opts.players < 1 or opts.players > 8:
        errs.append("Players must be 1–8")
    if opts.do_build and not opts.do_generate:
        errs.append("Build requires Generate")
    # Wizard/netplay without UI (and 1P netplay) are auto-corrected at run time.
    vis = (opts.github_visibility or "private").strip().lower()
    if vis not in ("public", "private", "internal"):
        errs.append("GitHub visibility must be public/private/internal")
    dest = project_root_for(opts)
    if dest.exists():
        if dest.is_file() or (dest.is_dir() and any(dest.iterdir())):
            errs.append(f"Destination already exists: {dest}")
    return errs


def build_command(opts: NewProjectOptions) -> tuple[list[str], dict[str, str]]:
    """Build the supported shared add-title command on every host."""
    cmd = [sys.executable, str(title_script_path()), "add",
           "--project-root", str(project_root_for(opts)),
           "--disc", str(Path(opts.disc).expanduser().resolve()),
           "--mode", "release"]
    if opts.bios:
        cmd.extend(["--bios", str(Path(opts.bios).expanduser().resolve())])
    return cmd, os.environ.copy()


def run_new_project(
    opts: NewProjectOptions,
    *,
    on_line: Callable[[str], None] | None = None,
    cancel_event: threading.Event | None = None,
) -> CmdResult:
    """Run the shared title entry; stream lines via ``on_line``."""
    errs = validate_options(opts)
    if errs:
        return CmdResult(False, "Invalid new-project options", "\n".join(errs))

    # Match script policy: no UI ⇒ no wizard/netplay; 1P ⇒ no netplay.
    if not opts.enable_recomp_ui:
        opts.enable_wizard = False
        opts.enable_netplay = False
    if opts.players < 2:
        opts.enable_netplay = False

    try:
        cmd, env = build_command(opts)
    except FileNotFoundError as exc:
        return CmdResult(False, str(exc))

    if opts.dry_run:
        preview = " ".join(cmd)
        if on_line:
            on_line(f"[dry-run] {preview}")
        return CmdResult(True, "dry-run: would run title.py add", preview)

    if on_line:
        on_line(f"$ {' '.join(cmd)}")

    try:
        proc = subprocess.Popen(
            cmd,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            encoding="utf-8",
            errors="replace",
            env=env,
            cwd=str(Path(opts.parent_dir or ".").expanduser().resolve()),
        )
    except OSError as exc:
        return CmdResult(False, f"Failed to start setup: {exc}")

    assert proc.stdout is not None
    for line in proc.stdout:
        if cancel_event is not None and cancel_event.is_set():
            proc.terminate()
            return CmdResult(False, "New project cancelled")
        text = line.rstrip("\n")
        if on_line:
            on_line(text)
    code = proc.wait()
    root = project_root_for(opts)
    if code != 0:
        return CmdResult(
            False,
            f"title.py add failed (exit {code})",
            str(root),
        )

    # Legacy setup-only toggles are not parameters of the shared title API.
    # Keep old saved Studio options loadable, but report their retirement.
    post_notes = [
        "Shared title creation derives metadata from the original disc and always "
        "generates code. Legacy wizard, staging, GitHub, pin and scaffold toggles "
        "are not forwarded; edit title.toml or use the separate Studio Git tools."
    ]
    if opts.do_build:
        build_cmd = list(cmd)
        build_cmd[2] = "build"
        if on_line:
            on_line(f"$ {' '.join(build_cmd)}")
        built = subprocess.Popen(
            build_cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
            text=True, encoding="utf-8", errors="replace", env=env,
            cwd=str(root),
        )
        assert built.stdout is not None
        for line in built.stdout:
            if cancel_event is not None and cancel_event.is_set():
                built.terminate()
                return CmdResult(False, "New project build cancelled")
            if on_line:
                on_line(line.rstrip("\n"))
        code = built.wait()
        if code:
            return CmdResult(False, f"title.py build failed (exit {code})", str(root))

    # Optional nested dependency branch updates use the existing Studio Git op.
    if root.is_dir():
        nested_branches: dict[str, str] = {}
        net = (opts.recomp_net_ref or "").strip()
        rb = (opts.rbengine_ref or "").strip()
        if net and is_windows():
            nested_branches["lib/recomp-net"] = net
        if rb:
            nested_branches["lib/retcomm-rbengine"] = rb
        if nested_branches:
            if on_line:
                on_line("== Post-setup nested lib branch switch ==")
            for r in switch_modules(
                root,
                nested=True,
                branch_by_path=nested_branches,
                paths=list(nested_branches.keys()),
                set_tracking=True,
                dry_run=False,
            ):
                post_notes.append(r.message)
                if on_line:
                    on_line(f"  [{'OK' if r.ok else 'FAIL'}] {r.message}")

    detail = str(root)
    if post_notes:
        detail += "\n" + "\n".join(post_notes)
    return CmdResult(True, f"Created project at {root}", detail)


def index_new_project(
    root: Path,
    *,
    name: str = "",
    cue: str = "",
) -> CmdResult:
    """Add/update the Studio repo index for a freshly created project."""
    from .bulkops import (
        catalog_title_id_for_root,
        upsert_studio_toml_title,
    )
    from .repo_index import add_repo, load_index

    if not root.is_dir():
        return CmdResult(False, f"Project root missing: {root}")
    idx = load_index()
    entry = add_repo(idx, root, name=name or root.name, cue=cue)
    notes: list[str] = [entry.path]
    tid = catalog_title_id_for_root(root)
    if tid:
        note = upsert_studio_toml_title(tid, root)
        if note:
            notes.append(note)
    return CmdResult(True, f"Indexed {entry.label()}", "\n".join(notes))
