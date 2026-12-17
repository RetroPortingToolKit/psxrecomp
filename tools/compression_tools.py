"""Host-only bindings for source preparation. Never imported by the player."""
from functools import lru_cache
from pathlib import Path
import sys

@lru_cache(maxsize=1)
def decoder(work=None):
    core = Path(__file__).resolve().parents[1] / "external/shared-cores/recomp-compression-core"
    sys.path.insert(0, str(core / "tools"))
    try:
        from build_decoder import load_host
        return load_host((work or Path.cwd() / "build") / "compression-host")
    finally:
        sys.path.pop(0)
