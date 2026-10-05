"""SDK paths and metadata; no native lifecycle operations."""
import json
from dataclasses import dataclass
from pathlib import Path

@dataclass(frozen=True)
class RuntimeInfo:
    root: Path
    qml_import_path: Path
    module_path: Path
    package_version: str
    qt_version: str


def _package_root() -> Path:
    return Path(__file__).resolve().parents[2]


def qml_import_path() -> Path:
    return _package_root() / "qml"


def _metadata(root: Path) -> dict[str, str]:
    path = root / "player-plugin.json"
    if not path.is_file():
        raise RuntimeError(f"Player plugin metadata is missing: {path}")
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
        if not isinstance(data, dict):
            raise ValueError("metadata must be an object")
        return data
    except (OSError, ValueError) as exc:
        raise RuntimeError(f"Invalid Player plugin metadata: {path}: {exc}") from exc



# Compatibility name for existing SDK clients.
PlayerRuntime = RuntimeInfo
