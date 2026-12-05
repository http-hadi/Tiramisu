"""Local coding-client discovery and registration of the Tiramisu stdio server."""
from dataclasses import dataclass
import json
import os
import re
from pathlib import Path
import shutil
import subprocess
import sys

from .settings import atomic_json


@dataclass(frozen=True)
class Client:
    name: str
    path: Path
    adapter: str = ""
    icon: str = "◇"


# Aliases are executable names. A leftover settings directory is not an installation.
CATALOG = (
    ("Codex", "codex", "codex", "›_"),
    ("Claude Code", "claude", "claude", "✳"),
    ("Hermes", "hermes hermes-agent", "hermes", "Η"),
    ("Cline", "cline", "cline", "◈"),
    ("OpenCode", "opencode", "opencode", "◧"),
    ("Antigravity CLI", "agy", "agy", "Λ"),
    ("Gemini CLI", "gemini", "gemini", "✦"),
    ("Cursor", "cursor", "cursor", "◩"),
    ("Visual Studio Code", "code code-insiders codium", "vscode", "⌗"),
    ("GitHub Copilot CLI", "copilot github-copilot", "copilot", "⌘"),
    ("Command Code", "commandcode command-code cmdc", "commandcode", "›_"),
    ("Antigravity IDE", "antigravity", "antigravity-ide", "Λ"),
    ("J-Code", "jcode", "jcode", "J"),
    ("ZCode", "zcode", "", "Z"),
    ("MiMo Code", "mimo", "mimo", "Μ"),
    ("Crush", "crush", "crush", "◆"),
    ("Codebuff", "codebuff", "buff", "▧"),
    ("Freebuff", "freebuff", "buff", "▨"),
    ("Pi", "pi", "pi", "π"),
    ("Mochi Agent", "mochi mochi-agent", "mochi", "◉"),
    ("Solus Agent", "solus-agent", "", "S"),
    ("Aider", "aider", "", "A"), ("Goose", "goose", "", "G"),
    ("Kilo Code", "kilo kilocode", "", "Κ"), ("Kimi Code", "kimi", "", "K"),
    ("Qwen Code", "qwen", "", "Q"), ("Factory Droid", "droid", "", "D"),
    ("Windsurf", "windsurf", "windsurf", "≈"), ("Amp", "amp", "", "A"),
    ("Kiro", "kiro-cli kiro", "", "K"), ("Mistral Vibe", "vibe", "", "V"),
    ("OpenHands", "openhands", "", "O"), ("Augment", "auggie", "", "A"),
)
EDITORS = ((".vscode", "Code"), (".vscode-insiders", "Code - Insiders"),
           (".cursor", "Cursor"), (".vscode-oss", "VSCodium"), (".antigravity", "Antigravity"))
EXTENSIONS = {"saoudrizwan.claude-dev": ("Cline", "cline_mcp_settings.json"),
              "rooveterinaryinc.roo-cline": ("Roo Code", "mcp_settings.json")}


def discover(custom=None, *, home=None, search_path=None):
    home = home or Path.home()
    folders = (os.environ.get("PATH", "") if search_path is None else search_path).split(os.pathsep)
    folders += [str(home / p) for p in (".local/bin", ".npm-global/bin", ".opencode/bin", ".mimocode/bin",
               ".bun/bin", ".cargo/bin", ".volta/bin", ".hermes/hermes-agent/venv/bin", ".local/share/pnpm",
               "AppData/Roaming/npm", "AppData/Local/Programs/Microsoft VS Code/bin", "scoop/shims")]
    folders += [str(p) for p in sorted((home / ".nvm/versions/node").glob("*/bin"), reverse=True)]
    if sys.platform == "darwin":
        folders += ["/opt/homebrew/bin", "/usr/local/bin", "/Applications/Visual Studio Code.app/Contents/Resources/app/bin",
                    "/Applications/Cursor.app/Contents/Resources/app/bin"]
    search = os.pathsep.join(dict.fromkeys(p for p in folders if p and Path(p).is_absolute()))
    clients = []
    for name, aliases, adapter, icon in CATALOG:
        path = next((p for alias in aliases.split() if (p := shutil.which(alias, path=search))), None)
        if path:
            clients.append(Client(name, Path(path), adapter, icon))
    # Global npm installs link the public command to the installed package.
    # Read package metadata only, without running an unknown executable.
    known = {c.path.resolve() for c in clients}
    for folder in dict.fromkeys(Path(p) for p in search.split(os.pathsep)):
        if not folder.is_relative_to(home) or not folder.is_dir():
            continue
        for link in folder.glob("*"):
            if not link.is_symlink() or not os.access(link, os.X_OK):
                continue
            try:
                target = link.resolve(strict=True)
                if target in known or "node_modules" not in target.parts:
                    continue
                node = max(i for i, part in enumerate(target.parts) if part == "node_modules")
                package_end = node + (3 if target.parts[node + 1].startswith("@") else 2)
                manifest = Path(*target.parts[:package_end]) / "package.json"
                if manifest.stat().st_size > 256_000:
                    continue
                meta = json.loads(manifest.read_bytes())
                description = str(meta.get("description", ""))
                if not re.search(r"(?:AI|coding|programming|software engineering|agentic) (?:coding |developer )?(?:assistant|agent)\b", description, re.I):
                    continue
                bins = meta.get("bin")
                if isinstance(bins, dict) and link.name not in bins:
                    continue
                clients.append(Client(link.name, link))
                known.add(target)
            except (OSError, ValueError, IndexError, RuntimeError):
                continue
    for folder, editor in EDITORS:
        for identifier in EXTENSIONS:
            for directory in sorted((home / folder / "extensions").glob(identifier + "-*"), reverse=True):
                try:
                    manifest = json.loads((directory / "package.json").read_bytes())
                    actual = manifest["publisher"] + "." + manifest["name"]
                except (OSError, ValueError, TypeError, KeyError):
                    continue
                if actual.lower() == identifier:
                    clients.append(Client(f"{EXTENSIONS[identifier][0]} · {editor}", directory,
                                          f"extension:{editor}:{identifier}", "▣"))
                    break
    for name, value in (custom or {}).items():
        if isinstance(value, str):
            path = Path(value).expanduser()
            if path.is_absolute() and path.is_file() and os.access(path, os.X_OK) and not any(
                    c.path == path or c.name == name for c in clients):
                clients.append(Client(name, path))
    return clients


def server_command():
    name = "tiramisu.exe" if os.name == "nt" else "tiramisu"
    launcher = Path(sys.executable).parent / name
    if not launcher.is_file():
        raise ValueError("Install Tiramisu Agent into this Python environment to register its MCP server.")
    return [str(launcher), "mcp"]


def client_argv(client, command):
    # Each client parses and preserves its native configuration and scope.
    name = "tiramisu"
    prefixes = {
        "codex": ["mcp", "add", name, "--"],
        "claude": ["mcp", "add", "--scope", "user", "--transport", "stdio", name, "--"],
        "cline": ["mcp", "add", "--yes", "--transport", "stdio", name, "--"],
        "opencode": ["mcp", "add", "--global", name, "--"],
        "hermes": ["mcp", "add", name, "--command", command[0], "--args"],
        "agy": ["mcp", "add", name, "--"],
        "gemini": ["mcp", "add", "--scope", "user", name],
        "commandcode": ["mcp", "add-json", "--scope", "user", name],
        "vscode": ["--add-mcp"],
    }
    if client.adapter not in prefixes:
        return None
    args = command
    if client.adapter == "hermes":
        args = command[1:]
    elif client.adapter in {"vscode", "commandcode"}:
        config = {"command": command[0], "args": command[1:]}
        if client.adapter == "vscode":
            config["name"] = name
        args = [json.dumps(config)]
    return [str(client.path), *prefixes[client.adapter], *args]


def config_target(adapter):
    home = Path.home()
    xdg = Path(os.getenv("XDG_CONFIG_HOME", home / ".config"))
    roots = {"buff": (home / ".agents/mcp.json", "mcpServers"),
             "mimo": (xdg / "mimocode/mimocode.json", "mcp"),
             "jcode": (home / ".jcode/mcp.json", "servers"),
             "copilot": (home / ".copilot/mcp-config.json", "mcpServers"),
             "cursor": (home / ".cursor/mcp.json", "mcpServers"),
             "windsurf": (home / ".codeium/windsurf/mcp_config.json", "mcpServers"),
             "antigravity-ide": (home / ".gemini/antigravity/mcp_config.json", "mcpServers"),
             "crush": (Path(os.getenv("XDG_CONFIG_HOME", home / ".config")) / "crush/crush.json", "mcp")}
    if adapter.startswith("extension:"):
        _, editor, identifier = adapter.split(":")
        base = Path(os.getenv("APPDATA", home / ".config")) if sys.platform == "win32" else (
            home / "Library/Application Support" if sys.platform == "darwin" else Path(os.getenv("XDG_CONFIG_HOME", home / ".config")))
        return base / editor / "User/globalStorage" / identifier / "settings" / EXTENSIONS[identifier][1], "mcpServers"
    return roots.get(adapter)


def probe(command, workspace):
    messages = [{"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {
        "protocolVersion": "2025-03-26", "clientInfo": {"name": "tiramisu-picker", "version": "1"}, "capabilities": {}}},
        {"jsonrpc": "2.0", "method": "notifications/initialized"},
        {"jsonrpc": "2.0", "id": 2, "method": "tools/list"}]
    result = subprocess.run(command, input="".join(json.dumps(m) + "\n" for m in messages),
                            capture_output=True, text=True, cwd=workspace, timeout=12)
    replies = {r["id"]: r["result"] for r in map(json.loads, result.stdout.splitlines())}
    if (result.returncode or replies.get(1, {}).get("serverInfo", {}).get("name") != "tiramisu-agent"
            or not any(t.get("name") == "engine_status" for t in replies.get(2, {}).get("tools", []))):
        raise ValueError("Tiramisu MCP did not return its engine tools.")


def configured(client, command, workspace):
    """Read only the selected server to recognize repeated setup."""
    args = {
        "codex": ["mcp", "get", "tiramisu", "--json"],
        "claude": ["mcp", "get", "tiramisu"],
        "commandcode": ["mcp", "get", "tiramisu"],
    }.get(client.adapter)
    if args:
        result = subprocess.run([str(client.path), *args], cwd=workspace, stdin=subprocess.DEVNULL,
                                capture_output=True, text=True, errors="replace", timeout=18)
        if result.returncode == 0 and command[0] in result.stdout and "mcp" in result.stdout:
            return True
    return False


def register(client, workspace):
    command = server_command()
    spec = {"command": command[0], "args": command[1:]}
    argv = client_argv(client, command)
    if client.adapter == "pi":
        from importlib.resources import files
        from .tools import schemas
        probe(command, workspace)
        source = files(__package__).joinpath("pi-extension.js").read_text(encoding="utf-8")
        source = source.replace("__TIRAMISU_COMMAND__", json.dumps(command))
        source = source.replace("__TIRAMISU_TOOLS__", json.dumps(schemas("observe")))
        folder = Path(os.getenv("PI_CODING_AGENT_DIR", Path.home() / ".pi/agent")) / "extensions"
        folder.mkdir(parents=True, exist_ok=True)
        extension = folder / "tiramisu.ts"
        if extension.is_symlink():
            raise ValueError("The existing Pi extension is a symbolic link.")
        try:
            with extension.open("x", encoding="utf-8") as output:
                output.write(source)
        except FileExistsError:
            if extension.read_text(encoding="utf-8") != source:
                raise ValueError("A different tiramisu.ts extension already exists in Pi.")
        return True, "Pi extension installed. Use /reload in Pi to load its Tiramisu MCP tools."
    target = ((Path(workspace).resolve() / ".mcp.json", "mcpServers") if client.adapter == "mochi"
              else config_target(client.adapter))
    if not (argv or target):
        return False, "Paste this server entry into the client's stdio MCP settings:\n" + json.dumps(
            {"mcpServers": {"tiramisu": spec}}, indent=2)
    probe(command, workspace)
    if argv:
        if configured(client, command, workspace):
            return True, f"{client.name} already has the Tiramisu MCP server."
        result = subprocess.run(argv, input="\n" if client.adapter == "hermes" else "",
                                cwd=workspace, capture_output=True, text=True, errors="replace", timeout=40)
        if client.adapter == "hermes" and "already exists" in result.stdout and "Cancelled" in result.stdout:
            test = subprocess.run([str(client.path), "mcp", "test", "tiramisu"], cwd=workspace,
                                  input="", capture_output=True, text=True, timeout=18)
            if not test.returncode and "engine_status" in test.stdout:
                return True, "Hermes already has Tiramisu and discovered its engine tools."
        if result.returncode or (client.adapter == "hermes" and
                                 not re.search(r"Saved 'tiramisu'.*tools enabled", result.stdout)):
            # A failed client can print other configured servers' environment and secrets.
            raise ValueError(f"{client.name} did not confirm registration. Check its MCP settings for an existing tiramisu entry.")
    else:
        path, key = target
        if path.is_symlink():
            raise ValueError(f"Configure the linked {path.name} file in the client.")
        original = path.read_bytes() if path.exists() else None
        data = json.loads(original) if original is not None else {}
        if not isinstance(data, dict) or not isinstance(data.setdefault(key, {}), dict):
            raise ValueError(f"Unexpected {path.name} format.")
        if client.adapter == "mimo":
            spec = {"type": "local", "command": command, "enabled": True}
        if client.adapter == "crush":
            spec["type"] = "stdio"
        if client.adapter == "copilot":
            spec.update(type="local", tools=["*"])
        existing = data[key].get("tiramisu")
        if existing != spec:
            if existing is not None or (path.read_bytes() if path.exists() else None) != original:
                raise ValueError(f"Existing settings in {path.name} conflict. Review the tiramisu entry in the client.")
            data[key]["tiramisu"] = spec
            atomic_json(path, data)
    return True, f"{client.name} MCP registration completed. Open its MCP tools and select tiramisu."


def open_client(client, workspace):
    if client.adapter in {"vscode", "cursor", "antigravity-ide", "windsurf"}:
        subprocess.Popen([str(client.path), str(workspace)], cwd=workspace)
    elif client.adapter.startswith("extension:"):
        raise ValueError(f"Open {client.name.split(' · ')[-1]} to use this extension.")
    elif os.name == "nt":
        subprocess.Popen([str(client.path)], cwd=workspace, creationflags=subprocess.CREATE_NEW_CONSOLE)
    else:
        for program, flag in (("gnome-terminal", "--"), ("konsole", "-e"), ("x-terminal-emulator", "-e"),
                              ("xterm", "-e")):
            terminal = shutil.which(program)
            if terminal:
                subprocess.Popen([terminal, flag, str(client.path)], cwd=workspace, start_new_session=True)
                return
        raise ValueError(f"Start {client.name} in your terminal using {client.path}.")
