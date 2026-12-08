#!/usr/bin/env python3
"""Native, owner-operated scenario review for a PSX player and its JSON TCP API.

The manifest supplies isolated player profiles and launch commands. This tool
never drives desktop controls, opens native pickers, or starts a game on its own.
See docs/NATIVE_QA_PANEL.md for the manifest and result formats.
"""
from __future__ import annotations

import argparse
from collections import deque
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import queue
import re
import socket
import subprocess
import threading
import time


def stamp():
    return datetime.now(timezone.utc).isoformat(timespec="milliseconds")


def atomic_json(path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    temporary = path.with_suffix(path.suffix + ".tmp")
    temporary.write_text(json.dumps(value, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    temporary.replace(path)


def file_sha256(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


class Cancelled(Exception):
    pass


class Tail:
    """Drain a child's pipe continuously while retaining at most 64 KiB."""
    def __init__(self, stream):
        self.chunks = deque()
        self.size = 0
        self.lock = threading.Lock()
        self.thread = threading.Thread(target=self._read, args=(stream,), daemon=True)
        self.thread.start()

    def _read(self, stream):
        try:
            while chunk := stream.read(4096):
                with self.lock:
                    self.chunks.append(chunk)
                    self.size += len(chunk)
                    while self.size > 65536:
                        self.size -= len(self.chunks.popleft())
        finally:
            stream.close()

    def bytes(self):
        with self.lock:
            return b"".join(self.chunks)


class JsonTCP:
    def __init__(self, sock, cancel, timeout):
        self.sock, self.cancel, self.timeout = sock, cancel, timeout
        self.buffer = b""
        self.next_id = 0
        sock.settimeout(0.25)

    def close(self):
        self.sock.close()

    def command(self, request):
        if self.cancel.is_set():
            raise Cancelled("Waiting cancelled. The test player was left running.")
        self.next_id += 1
        request = {**request, "id": self.next_id}
        self.sock.sendall((json.dumps(request) + "\n").encode("utf-8"))
        started = time.monotonic()
        while True:
            if self.cancel.is_set():
                raise Cancelled("Waiting cancelled. The test player was left running.")
            while b"\n" in self.buffer:
                line, self.buffer = self.buffer.split(b"\n", 1)
                if not line.strip():
                    continue
                reply = json.loads(line)
                if reply.get("id") != self.next_id:
                    continue  # Greeting or an asynchronous/previous response.
                if reply.get("ok") is False or "error" in reply:
                    raise RuntimeError(f"{request['cmd']}: {reply.get('error', 'request refused')}")
                return reply
            if time.monotonic() - started >= self.timeout:
                raise RuntimeError(f"{request['cmd']}: transport response timed out; player left running")
            try:
                chunk = self.sock.recv(65536)
            except socket.timeout:
                continue
            if not chunk:
                raise RuntimeError("The player closed its TCP connection.")
            self.buffer += chunk
            if len(self.buffer) > 8 * 1024 * 1024:
                raise RuntimeError("TCP response exceeded the 8 MiB response limit.")


class ReviewSession:
    def __init__(self, manifest_path, notify):
        self.manifest_path = manifest_path.resolve()
        self.manifest = json.loads(self.manifest_path.read_text(encoding="utf-8-sig"))
        self.runtime = self.path(self.manifest["runtime_root"])
        source = Path(__file__).resolve().parents[1]
        if self.runtime == source or source in self.runtime.parents:
            raise ValueError("runtime_root must be outside the source repository")
        self.runtime.mkdir(parents=True, exist_ok=True)
        ids = [case["id"] for case in self.manifest["scenarios"]]
        if not ids or len(ids) != len(set(ids)):
            raise ValueError("scenarios must have unique IDs")
        if any(not re.fullmatch(r"[A-Za-z0-9_.-]+", item) for item in ids):
            raise ValueError("scenario IDs may contain letters, numbers, dots, dashes and underscores")
        self.notify = notify
        self.cancel = threading.Event()
        self.client = self.process = self.case = self.run_dir = None
        self.tails = []
        self.owned_pause = False
        self.session = {}

    def path(self, value):
        result = Path(value)
        return (result if result.is_absolute() else self.manifest_path.parent / result).resolve()

    def config(self, case):
        defaults = self.manifest.get("defaults", {})
        return {**defaults, **case, "env": {**defaults.get("env", {}), **case.get("env", {})}}

    def expand(self, value):
        values = {"port": str(self.session["port"]), "runtime": str(self.runtime),
                  "run_dir": str(self.run_dir), "case_id": self.case["id"],
                  "manifest_dir": str(self.manifest_path.parent)}
        for key, replacement in values.items():
            value = value.replace("{" + key + "}", replacement)
        return value

    def save_session(self, stage):
        self.session.update(stage=stage, updated=stamp(), paused_by_panel=self.owned_pause)
        atomic_json(self.run_dir / "session.json", self.session)
        atomic_json(self.runtime / "session.json", self.session)

    def save_tails(self):
        if self.run_dir:
            for name, tail in self.tails:
                (self.run_dir / (name + "-tail.log")).write_bytes(tail.bytes())

    def disconnect(self):
        if self.client:
            self.client.close()
            self.client = None

    def connect(self):
        """Cancellable connection wait; no startup or no-progress deadline."""
        self.notify("Waiting for the player. Use its normal launcher Play button when ready.")
        reported_exit = False
        while not self.cancel.is_set():
            try:
                sock = socket.create_connection(("127.0.0.1", self.session["port"]), timeout=0.5)
                self.client = JsonTCP(sock, self.cancel, self.config(self.case).get("transport_timeout", 15))
                return
            except OSError:
                if not reported_exit and self.process and self.process.poll() is not None:
                    # A shared launcher may hand off to a child. Keep waiting;
                    # its exit alone is not evidence that the player failed.
                    self.notify("Launcher ended; waiting for its player. Cancel waiting if no game opened.")
                    self.save_tails()
                    reported_exit = True
                self.cancel.wait(0.25)
        raise Cancelled("Waiting cancelled. The test player was left running.")

    def pause(self):
        if not self.client:
            raise RuntimeError("Start or reconnect the selected scenario first.")
        if not self.owned_pause:
            self.client.command({"cmd": "host_pause", "on": 1})
            self.owned_pause = True
        self.save_session("paused")

    def resume(self):
        if not self.client:
            raise RuntimeError("Start or reconnect the selected scenario first.")
        if self.owned_pause:
            reply = self.client.command({"cmd": "host_pause", "on": 0})
            self.owned_pause = False
            if reply.get("depth", 0):
                self.notify("Panel pause released; a game menu or another host pause remains active.")
        self.save_session("playing")

    def savestate(self, operation, slot):
        # Restores execute at a safe guest boundary, which cannot be reached
        # while our host pause is held. Pause again only after completion.
        self.resume()
        before = self.client.command({"cmd": "savestate_status"})
        self.client.command({"cmd": "savestate", "op": operation, "slot": slot})
        while not self.cancel.is_set():
            result = self.client.command({"cmd": "savestate_status"})
            if result.get("generation") != before.get("generation") and not result.get("pending"):
                if not result.get("last_ok") or result.get("last_op") != operation or result.get("last_slot") != slot:
                    raise RuntimeError(f"Save-state {operation} did not complete successfully for slot {slot}.")
                self.pause()
                return result
            self.cancel.wait(0.1)
        raise Cancelled("State wait cancelled. The test player was left running.")

    def prepare(self):
        self.pause()
        config = self.config(self.case)
        if config.get("state_slot") is not None:
            self.savestate("load", int(config["state_slot"]))
        for item in config.get("preparation_commands", []):
            request = item.get("request", item)
            if request.get("cmd") in ("host_pause", "quit"):
                raise ValueError("preparation_commands cannot change panel pause/process ownership")
            if request.get("cmd") == "savestate":
                reply = self.savestate(request["op"], int(request["slot"]))
            else:
                reply = self.client.command(request)
            for key, expected in item.get("expect", {}).items():
                if reply.get(key) != expected:
                    raise RuntimeError(f"Scenario check {request['cmd']}.{key} did not match its expected value.")
        self.pause()
        self.save_session("ready")

    def start(self, case):
        if self.client or (self.process and self.process.poll() is None):
            self.stop()
        self.case = case
        with socket.socket() as reservation:
            reservation.bind(("127.0.0.1", 0))
            port = reservation.getsockname()[1]
        run_id = datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%S.%fZ") + "-" + case["id"]
        self.run_dir = self.runtime / "sessions" / run_id
        self.run_dir.mkdir(parents=True)
        self.session = {"id": run_id, "scenario": case["id"], "port": port, "started": stamp(),
                        "manifest_sha256": file_sha256(self.manifest_path)}
        config = self.config(case)
        argv = [self.expand(str(value)) for value in config["argv"]]
        executable = Path(argv[0])
        if not executable.is_absolute() or not executable.is_file():
            raise ValueError("argv[0] must name an existing absolute executable path")
        binary = file_sha256(executable)
        expected = config.get("expected_executable_sha256")
        if config.get("state_slot") is not None and not expected:
            raise ValueError("Prepared save states require expected_executable_sha256")
        if expected and binary.lower() != expected.lower():
            raise ValueError("Player differs from the executable identity prepared for this review.")
        cwd = self.path(self.expand(config["cwd"]))
        if not cwd.is_dir():
            raise ValueError("The isolated scenario cwd does not exist")
        env = os.environ.copy()
        for key, value in config.get("env", {}).items():
            if value is None:
                env.pop(key, None)
            else:
                env[key] = self.expand(str(value))
        if not config.get("auto_play", True):
            env.pop("LNG_SCRIPT", None)
        self.process = subprocess.Popen(argv, cwd=cwd, env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                        creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        self.tails = [("stdout", Tail(self.process.stdout)), ("stderr", Tail(self.process.stderr))]
        self.owned_pause = False
        self.session.update(pid=self.process.pid, executable=str(executable), binary_sha256=binary, cwd=str(cwd))
        self.save_session("waiting")
        self.connect()
        self.prepare()
        return "Paused and ready. Use Resume, then click the game to play."

    def reconnect(self):
        if not self.case:
            raise RuntimeError("Start a scenario first.")
        self.disconnect()
        self.connect()
        self.pause()
        return "Reconnected and paused. Resume when ready."

    def restart(self, case):
        if self.case and self.case["id"] == case["id"] and self.client and self.config(case).get("state_slot") is not None:
            self.prepare()
            return "Scenario restored and paused."
        return self.start(case)

    def capture(self):
        if not self.client:
            raise RuntimeError("No game connection for this capture.")
        path = self.run_dir / (datetime.now(timezone.utc).strftime("%H%M%S.%f") + ".png")
        self.client.command({"cmd": "screenshot_file", "path": str(path)})
        if not path.is_file():
            raise RuntimeError("The player acknowledged the capture but no file appeared.")
        self.save_tails()
        return str(path)

    def stop(self):
        if self.client:
            # Never turn a failed transport request into a forced termination.
            self.resume()
            try:
                self.client.command({"cmd": "quit"})
            except RuntimeError:
                # The normal shutdown can close TCP before its reply arrives.
                # Accept that only when this exact owned player has exited.
                if not self.process or self.process.poll() is None:
                    raise
            self.disconnect()
        elif self.process and self.process.poll() is None:
            # Only an explicit Start/Restart/Close reaches this branch: the
            # test-owned launcher has no live TCP connection yet.
            self.process.terminate()
        while self.process and self.process.poll() is None:
            if self.cancel.wait(0.1):
                raise Cancelled("Close wait cancelled. The test player was left running.")
        self.save_tails()
        if self.run_dir:
            self.owned_pause = False
            self.save_session("closed")
        self.process = None


def lines(value):
    return "\n".join(value) if isinstance(value, list) else str(value or "")


def run_ui(manifest_path):
    import tkinter as tk
    from tkinter import ttk

    events = queue.Queue()
    game = ReviewSession(manifest_path, lambda message: events.put(("status", message)))
    results_path = game.runtime / "results.json"
    results = json.loads(results_path.read_text(encoding="utf-8")) if results_path.exists() else {"version": 1, "cases": {}}
    results.setdefault("cases", {})
    window = tk.Tk()
    window.title(game.manifest.get("title", "Game feature review"))
    window.geometry("820x770")
    window.minsize(680, 620)
    body = ttk.Frame(window, padding=16)
    body.pack(fill="both", expand=True)
    ttk.Label(body, text=game.manifest.get("title", "Game feature review"), font=("Segoe UI", 15, "bold")).pack(anchor="w")
    ttk.Label(body, text="Choose a scenario, then Start. Your individual observations and earlier results are retained.", wraplength=770).pack(anchor="w", pady=(4, 8))
    listing = tk.Listbox(body, height=7, exportselection=False, font=("Segoe UI", 11))
    listing.pack(fill="x")
    cases = game.manifest["scenarios"]
    for case in cases:
        listing.insert("end", case["id"] + "  " + case["name"])
    current = [None]
    busy = [False]
    closing = [False]
    status = tk.StringVar(value="No game has been launched. Select a scenario and click Start.")
    description, expected, history = tk.StringVar(), tk.StringVar(), tk.StringVar()
    ttk.Label(body, textvariable=description, wraplength=770, justify="left").pack(anchor="w", pady=(10, 4))
    ttk.Label(body, textvariable=expected, wraplength=770, justify="left").pack(anchor="w", pady=4)
    controls = ttk.Frame(body)
    controls.pack(fill="x", pady=10)
    buttons = []
    ttk.Label(body, text="Your notes:").pack(anchor="w")
    note = tk.Text(body, height=7, wrap="word", undo=True, font=("Segoe UI", 11))
    note.pack(fill="both", expand=True, pady=5)
    verdicts = ttk.Frame(body)
    verdicts.pack(fill="x", pady=6)
    ttk.Label(body, textvariable=history, wraplength=770).pack(anchor="w", pady=3)
    ttk.Label(body, textvariable=status, foreground="#174e7a", wraplength=770).pack(anchor="w", pady=5)
    ttk.Label(body, text="Pause uses the game's dedicated host-pause control. Cancel waiting leaves the game running.\nScreenshots contain the native game surface; describe host overlays or high-refresh motion in your notes.", wraplength=770).pack(anchor="w")

    def persist():
        results["updated"] = stamp()
        atomic_json(results_path, results)

    def save_draft():
        if current[0]:
            row = results["cases"].setdefault(current[0]["id"], {"observations": []})
            value = note.get("1.0", "end-1c")
            if row.get("draft", "") != value:
                row["draft"] = value
                persist()

    def describe():
        case = current[0]
        description.set("Steps:\n" + lines(case.get("steps")))
        expected.set("Expected:\n" + lines(case.get("expected")))
        observations = results["cases"].get(case["id"], {}).get("observations", [])
        history.set("Not reviewed yet." if not observations else
                    f"Latest: {observations[-1]['status']} | {len(observations)} saved observations; earlier results remain in history.")

    def select(_event=None):
        if not listing.curselection():
            return
        save_draft()
        current[0] = cases[listing.curselection()[0]]
        note.delete("1.0", "end")
        note.insert("1.0", results["cases"].get(current[0]["id"], {}).get("draft", ""))
        describe()

    def launch_action(action, finished=None):
        if busy[0]:
            status.set("An action is still running. Cancel waiting if needed.")
            return
        save_draft()
        busy[0] = True
        game.cancel.clear()
        for button in buttons:
            button.configure(state="disabled")
        def work():
            try:
                result = action()
                events.put(("done", (result, finished)))
            except Exception as exc:
                if game.client and not game.cancel.is_set():
                    try:
                        game.pause()
                    except Exception:
                        pass  # Preserve the original error; never kill on failure.
                game.save_tails()
                events.put(("error", str(exc)))
        threading.Thread(target=work, daemon=True).start()

    def selected_action(method):
        case = current[0]
        launch_action(lambda: method(case))

    def record(verdict):
        save_draft()
        case = current[0]
        if verdict != "Deferred" and (not game.case or game.case["id"] != case["id"]):
            status.set("Start this scenario before recording its result.")
            return
        event = {"at": stamp(), "status": verdict, "note": note.get("1.0", "end-1c")}
        if game.case and game.case["id"] == case["id"]:
            event.update(session=game.session.get("id"), binary_sha256=game.session.get("binary_sha256"))
        results["cases"].setdefault(case["id"], {"observations": []})["observations"].append(event)
        persist()
        describe()
        status.set(f"Saved {verdict}. Existing observations are preserved.")

    def capture():
        if not game.case or game.case["id"] != current[0]["id"]:
            status.set("Start the selected scenario before capturing it.")
            return
        case_id = current[0]["id"]
        def saved(path):
            row = results["cases"].setdefault(case_id, {"observations": []})
            row.setdefault("captures", []).append({"at": stamp(), "path": path, "session": game.session.get("id")})
            persist()
        launch_action(game.capture, saved)

    for label, callback in (("Start", lambda: selected_action(game.start)),
                            ("Resume", lambda: launch_action(lambda: (game.resume(), "Playing.")[1])),
                            ("Pause", lambda: launch_action(lambda: (game.pause(), "Paused.")[1])),
                            ("Restart", lambda: selected_action(game.restart)),
                            ("Capture", capture),
                            ("Reconnect", lambda: launch_action(game.reconnect))):
        button = ttk.Button(controls, text=label, command=callback)
        button.pack(side="left", padx=(0, 5))
        buttons.append(button)
    ttk.Button(controls, text="Cancel waiting", command=game.cancel.set).pack(side="left")
    for verdict in ("Pass", "Bug found", "Deferred"):
        button = ttk.Button(verdicts, text=verdict, command=lambda value=verdict: record(value))
        button.pack(side="left", padx=(0, 8))
        buttons.append(button)

    def close():
        save_draft()
        if busy[0]:
            game.cancel.set()
            status.set("Waiting cancelled. Close again after the current action returns.")
            return
        closing[0] = True
        launch_action(lambda: (game.stop(), "Closed.")[1], lambda _result: window.destroy())

    def pump():
        try:
            while True:
                kind, value = events.get_nowait()
                if kind == "status":
                    status.set(value)
                else:
                    busy[0] = False
                    for button in buttons:
                        button.configure(state="normal")
                    if kind == "error":
                        closing[0] = False
                        status.set(value + " Use Reconnect or close the test window if needed.")
                    else:
                        result, finished = value
                        status.set(str(result or "Done."))
                        if finished:
                            finished(result)
                        if closing[0]:
                            return
        except queue.Empty:
            pass
        save_draft()
        window.after(250, pump)

    listing.bind("<<ListboxSelect>>", select)
    listing.selection_set(0)
    select()
    window.protocol("WM_DELETE_WINDOW", close)
    window.after(250, pump)
    try:
        window.mainloop()
    finally:
        game.save_tails()
        game.disconnect()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("manifest", type=Path)
    args = parser.parse_args()
    run_ui(args.manifest)


if __name__ == "__main__":
    main()
