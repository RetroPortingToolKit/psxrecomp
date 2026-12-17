#!/usr/bin/env python3
"""Protocol v1 adapter for PSX developer builds with the JSON debug service.

Use recomp-qa-panel's "review" endpoint and launch
[python, "-B", "/absolute/tools/review_bridge.py", "/private/psx.json"].
Supply the PSX launch settings described in docs/NATIVE_QA_PANEL.md. Each
gameplay case ID selects a scenario with the same ID there. Use an isolated
profile and expected_executable_sha256. The panel owns all instructions and
results. No panel UI, player-side code or listener is installed by this tool.
"""
import argparse
import json
import os
from pathlib import Path
import socketserver
import threading

from native_qa_panel import Cancelled, ReviewSession, atomic_json


class Player(ReviewSession):
    """Reuse the PSX launcher, verified state restore and host-pause ownership."""

    def connect(self):
        # PSX Play runs in the launched executable. Cancel even a pending
        # connection or restore when that exact process exits.
        def watch():
            self.process.wait()
            self.cancel.set()

        threading.Thread(target=watch, daemon=True).start()
        super().connect()

    def prepare(self):
        # start() calls this before endpoint publication. The panel requests
        # actual preparation after hello, also on an in-place Restart.
        self.pause()

    def restore(self):
        super().prepare()
        self.client.command({"cmd": "clear_input"})
        # Snapshots restore native VRAM. Some renderers need the next game
        # draw to reconstruct wider margins or an upscaled framebuffer.
        frames = int(self.config(self.case).get("settle_frames", 0))
        if frames > 0:
            first = self.client.command({"cmd": "frame"})["frame"]
            self.resume()
            try:
                while self.client.command({"cmd": "frame"})["frame"] - first < frames:
                    if self.cancel.wait(0.01):
                        raise Cancelled("Player closed during scene preparation.")
            finally:
                if not self.cancel.is_set():
                    self.pause()


class Bridge:
    def __init__(self, player, case, port):
        self.player = player
        self.case = case
        self.directory = Path(os.environ["RECOMP_REVIEW_CAPTURE_DIR"]).resolve()
        self.identity = dict(protocol=1, engine="psxrecomp", port=port,
                             pid=player.process.pid, session=os.environ["RECOMP_REVIEW_SESSION"])
        self.config = player.config(player.case)
        self.has_state = self.config.get("state_slot") is not None
        self.phase, self.scene, self.frame = "starting", "none", 0
        self.lock = threading.Lock()
        self.closing = False

    def restore(self):
        # The shared state helper waits for an actual completion generation.
        # Do not tie the restore to the lifetime of the panel TCP connection.
        try:
            self.player.restore()
        except Exception as error:
            print(f"PSX preparation failed: {error}", flush=True)
            try:
                self.player.pause()
            except (RuntimeError, OSError) as failure:
                print(f"PSX pause failed: {failure}", flush=True)
            with self.lock:
                self.scene = "failed"
                self.phase = "paused" if self.player.owned_pause else "running"
        else:
            with self.lock:
                self.scene = "restored" if self.has_state else "cold_start"
                self.phase = "ready"

    def command(self, cmd, args):
        player = self.player
        if self.closing or player.process.poll() is not None:
            raise RuntimeError("Player is closing")
        if cmd == "hello":
            restart = "relaunch" if self.config.get("auto_play", True) else "relaunch_owner_play"
            return dict(**self.identity, build={"sha256": player.session["binary_sha256"]},
                        capabilities=dict(run_control=True, capture=True, prepare="in_process",
                                          restart="reprepare" if self.has_state else restart))
        if cmd == "status":
            busy = self.phase == "preparing"
            if not busy:
                self.frame = player.client.command({"cmd": "frame"})["frame"]
            return dict(phase=self.phase, scene=self.scene, frame=self.frame,
                        paused=player.owned_pause, input="scripted" if busy else "live")
        if self.phase == "preparing":
            raise RuntimeError("Scene preparation is still in progress")
        if cmd == "prepare":
            # Privileged TCP commands and the state slot come solely from
            # the local launch manifest. Clients cannot inject new commands.
            if (args.get("case") != self.case["case"] or
                    args.get("mode") != self.case.get("mode") or
                    args.get("args", {}) != self.case.get("args", {})):
                raise ValueError("This process belongs to another review case")
            self.phase, self.scene = "preparing", "pending"
            threading.Thread(target=self.restore, daemon=True).start()
        elif cmd == "pause":
            player.pause()
            self.phase = "paused"
        elif cmd == "resume":
            player.client.command({"cmd": "clear_input"})
            player.resume()
            self.phase = "running"
        elif cmd == "capture":
            path = Path(args["path"]).resolve()
            if (args.get("view", "presented") != "presented" or path.parent != self.directory
                    or path.suffix.lower() != ".png" or path.exists()):
                raise ValueError("Expected a new PNG in this session's capture folder")
            # Use the presented surface, including native widescreen margins.
            player.client.command({"cmd": "screenshot", "path": str(path)})
            if not path.is_file():
                raise RuntimeError("Player did not write the requested screenshot")
            return {"path": str(path)}
        elif cmd == "quit":
            self.closing = True
        else:
            raise ValueError("Unsupported review command")
        return {}


class Handler(socketserver.StreamRequestHandler):
    def handle(self):
        bridge = self.server.bridge
        while True:
            line = self.rfile.readline(65536)
            if not line.endswith(b"\n"):
                return
            rid = None
            try:
                request = json.loads(line)
                rid = request["id"]
                args = request.get("args", {})
                if type(rid) is not int or not isinstance(args, dict):
                    raise ValueError("Expected a numeric ID and an arguments object")
                with bridge.lock:
                    reply = dict(id=rid, ok=True, **bridge.command(request["cmd"], args))
            except (ValueError, TypeError, KeyError, RuntimeError, OSError) as error:
                reply = dict(id=rid, ok=False, error=str(error))
            try:
                self.wfile.write((json.dumps(reply) + "\n").encode())
            except OSError:
                # A disconnect during the acknowledgement must not leave
                # an otherwise running player permanently marked closing.
                if reply["ok"] and request["cmd"] == "quit":
                    with bridge.lock:
                        bridge.closing = False
                return
            if reply["ok"] and request["cmd"] == "quit":
                # Acknowledge first. Never terminate a player on a failed TCP call.
                try:
                    bridge.player.resume()
                    bridge.player.client.command({"cmd": "quit"})
                except (RuntimeError, OSError) as error:
                    print(f"PSX close: {error}", flush=True)
                    with bridge.lock:
                        bridge.closing = False
                return


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("settings", type=Path)
    settings = parser.parse_args().settings
    endpoint = os.environ.pop("RECOMP_REVIEW_ENDPOINT_FILE", "")
    if not endpoint or not os.environ.get("RECOMP_REVIEW_SESSION"):
        parser.error("Start this tool from recomp-qa-panel")
    case = json.loads(os.environ["RECOMP_REVIEW_CASE"])
    player = Player(settings, print)
    scenario = next((s for s in player.manifest["scenarios"] if s["id"] == case["case"]), None)
    if not scenario or case.get("kind") != "gameplay":
        parser.error("Expected a matching PSX gameplay scenario")
    try:
        player.start(scenario)
        with socketserver.ThreadingTCPServer(("127.0.0.1", 0), Handler) as server:
            server.daemon_threads = True
            server.timeout = 0.5  # Wake on player exit even with no panel attached.
            server.bridge = Bridge(player, case, server.server_address[1])
            atomic_json(Path(endpoint), server.bridge.identity)
            while not player.cancel.is_set():
                server.handle_request()
    except Cancelled:
        if not player.process or player.process.poll() is None:
            raise
    finally:
        player.save_tails()


if __name__ == "__main__":
    main()
