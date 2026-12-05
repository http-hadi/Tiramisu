from dataclasses import dataclass, asdict, field, fields
from pathlib import Path
import json
import os
import tempfile

HOME = Path(os.environ.get("XDG_CONFIG_HOME", Path.home() / ".config")) / "tiramisu-agent"
KEYS = {
    "ctrl+k": "palette", "ctrl+p": "navigate", "ctrl+l": "logs", "ctrl+g": "games",
    "ctrl+d": "diagnostics", "ctrl+t": "theme", "ctrl+b": "sidebar", "f1": "help",
}
THEMES = {
    # background, surface, text, muted, accent, alternate, success, warning, error
    "midnight": ("#100d17", "#181221", "#eee7f3", "#a79ab1", "#e8abef", "#a995f4", "#67e5ad", "#f0bd77", "#ff8297"),
    "aurora": ("#0c151a", "#132227", "#e4f4f2", "#91aaa9", "#66e3db", "#b09aff", "#7af3b1", "#ffd188", "#ff8797"),
    "obsidian": ("#101012", "#1c1c20", "#f4eeef", "#a6a0a6", "#e4d9df", "#e795a4", "#a1d8b6", "#e7c094", "#ff8692"),
    "y2k": ("#111720", "#1b2632", "#e9f7ff", "#96aabc", "#8aceff", "#c8f782", "#a7ed89", "#f6cf76", "#ff8d9c"),
    "frost": ("#edf1f8", "#f7f9ff", "#202b48", "#526382", "#433fa3", "#225d90", "#006447", "#764408", "#a42f4e"),
    "mono": ("#131313", "#202020", "#efefef", "#ababab", "#dddddd", "#bfbfbf", "#e8e8e8", "#c9c9c9", "#f8f8f8"),
    "synthwave": ("#120b26", "#211239", "#fff0fc", "#b49ec9", "#ff97e8", "#7aeaff", "#77f6c4", "#ffd38c", "#ff8da8"),
}


@dataclass
class Settings:
    custom_clients: dict = field(default_factory=dict)
    engine: str = ""
    transport: str = "legacy"
    workspace: str = "."
    theme: str = "midnight"
    mode: str = "observe"
    model: str = ""
    prompt_route: str = ""
    codex_session: str = ""
    codex_model: str = ""
    provider: str = "openai"
    provider_url: str = "https://api.openai.com/v1"
    sidebar: bool = False
    context: bool = True
    refresh: int = 4
    motion: bool = True
    logo: str = "full"
    border: str = "round"
    density: str = "normal"
    accent: str = ""
    colors: str = "auto"
    keymap: dict = field(default_factory=lambda: KEYS.copy())

    @classmethod
    def load(cls):
        try:
            source = json.loads((HOME / "settings.json").read_text(encoding="utf-8"))
            defaults = cls()
            return cls(**{f.name: source[f.name] for f in fields(cls)
                          if f.name in source and type(source[f.name]) is type(getattr(defaults, f.name))})
        except (OSError, ValueError, AttributeError, TypeError):
            return cls()

    def save(self):
        atomic_json(HOME / "settings.json", asdict(self))


def atomic_json(path, data):
    path.parent.mkdir(parents=True, mode=0o700, exist_ok=True)
    fd, temporary = tempfile.mkstemp(dir=path.parent)
    try:
        with os.fdopen(fd, "w", encoding="utf-8") as handle:
            json.dump(data, handle, indent=2, ensure_ascii=False)
            handle.write("\n")
        os.replace(temporary, path)
    finally:
        Path(temporary).unlink(missing_ok=True)
