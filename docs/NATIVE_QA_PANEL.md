# Native feature review panel

`tools/native_qa_panel.py` is a small Tk scenario selector for owner review.
It starts no game until **Start** or an explicitly requested `--start` handoff, uses the normal launcher,
and controls only its test-owned process and loopback TCP connection. It never
drives desktop controls or opens a file picker.

Prepare an optimized player and isolated settings, memory cards and current-build
states outside the source repository. Keep an owner's real saves and settings
separate. Launch with a Python installation that provides Tk:

```text
python tools/native_qa_panel.py /absolute/path/to/review.json
```

When the owner asks to leave a preconfigured player open, add `--start`.
It opens the first scenario through the same normal launcher path;
`auto_play: false` leaves Play under the owner's control.


The manifest has this shape. Scenario launch fields override `defaults`; environment
maps merge, and a null environment value removes an inherited variable.

```json
{
  "title": "Game feature review",
  "runtime_root": "/absolute/private/review-runtime",
  "defaults": {
    "argv": ["/absolute/player/Game.exe", "--debug-port", "{port}"],
    "cwd": "/absolute/private/review-profile",
    "env": {"LNG_SCRIPT": "wait-ready;play"},
    "expected_executable_sha256": "SHA256_OF_LAUNCHED_EXECUTABLE",
    "auto_play": true
  },
  "scenarios": [
    {
      "id": "feature-one",
      "name": "Feature one",
      "steps": ["Press Resume.", "Try the feature."],
      "expected": ["Describe the visible or audible result."],
      "state_slot": 0,
      "preparation_commands": [
        {"request": {"cmd": "frame"}, "expect": {"ok": true}}
      ]
    }
  ]
}
```

Use the player's supported TCP-port argument or environment variable; the example
argument is illustrative. Launch fields and environment strings can contain
`{port}`, `{runtime}`, `{run_dir}`, `{case_id}` and `{manifest_dir}`. Relative manifest
paths resolve beside the manifest. `argv[0]` must be an existing absolute executable
path. A supplied SHA-256 must match before launch. `state_slot` requires that hash;
the preparer must place the matching state into the isolated profile first.

`steps` and `expected` accept a string or an array of strings. `preparation_commands`
accept raw JSON TCP requests or the `{request, expect}` form above. Expected keys
are compared with the response's top-level fields. The panel owns `host_pause` and
`quit`, so preparation commands cannot issue them. Save-state load/save requests
wait for `savestate_status` to report a changed completion generation, correct
slot/operation and success. State preparation and any scene-identity checks are
the preparer's responsibility; a load acknowledgement alone is not completion.

The panel pauses with `host_pause on=1` after TCP becomes available. It releases
only its own pause with `on=0`; opening recomp-ui is never used to pause gameplay.
For state restore it releases its pause, waits for the safe-boundary completion,
then pauses again. **Restart** restores the prepared state when available;
otherwise it closes the test-owned player and launches the selected scenario again.

For an account-login scenario set `auto_play` to false. This removes inherited
`LNG_SCRIPT`, leaving the owner in the normal launcher to sign in and press Play.
Other scenarios may supply the existing `wait-ready;play` launcher script. Do not
use `--no-launcher`. The manifest supplies normal window and audio settings.

There is no startup, state-completion or no-progress kill deadline. **Cancel
waiting** leaves the player running; **Reconnect** attaches again. Individual
transport requests have a configurable `transport_timeout` (default 15 seconds).
A transport error reports the failure without killing the player. Explicit
Start/Restart/Close can terminate only the panel's own still-running launcher when
no TCP connection exists; a connected player receives its normal `quit` command.

Each **Pass**, **Bug found** and **Deferred** click appends an individual observation
to `runtime_root/results.json`. Notes save only when changed. Previous notes and
results, including Passes on earlier builds, remain in history. Observations record
their session and executable hash; no result is inferred from another scenario.
**Capture** stores a PNG in the current session and records its path. This TCP
capture is the native game surface; use notes for high-refresh motion and host
overlays that it cannot show.

Session metadata and the latest session pointer live under `runtime_root`. Child
stdout/stderr are continuously drained into bounded 64 KiB memory tails and saved
at captures, closure or errors; no per-frame log is written. No account credentials,
launch environment or complete TCP responses are stored in the session metadata.
Keep review manifests, profiles, results, captures and logs private and outside
source control. Configure the panel and player process TEMP/cache paths for the
selected scratch drive before launch.
