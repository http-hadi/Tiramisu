import argparse
import json
import os
from pathlib import Path
import sys
import subprocess

from .clients import discover, register
from .engine import Engine, EngineError, serve_gateway
from .settings import Settings
from .tools import Toolset, schemas


def mcp(tools, stream=sys.stdin.buffer, output=sys.stdout):
    """Local MCP stdio transport. The client owns stdin/stdout and its process."""
    while raw := stream.readline(65537):
        if len(raw) > 65536:
            while raw and not raw.endswith(b"\n"):
                raw = stream.readline(65537)
            continue
        identifier = None
        try:
            request = json.loads(raw)
            if not isinstance(request, dict) or request.get("jsonrpc") != "2.0":
                raise ValueError("Invalid JSON-RPC request")
            if "id" not in request:
                continue
            identifier = request["id"]
            name, params = request["method"], request.get("params") or {}
            if not isinstance(params, dict):
                raise ValueError("Invalid parameters")
            if name == "initialize":
                result = {"protocolVersion": "2025-03-26", "capabilities": {"tools": {}},
                          "serverInfo": {"name": "tiramisu-agent", "version": "0.1.5"}}
            elif name == "ping":
                result = {}
            elif name == "tools/list":
                result = {"tools": [{"name": spec["name"], "description": spec["description"],
                                     "inputSchema": spec["parameters"], "annotations": {"readOnlyHint": True}}
                                    for spec in schemas("observe")]}
            elif name == "tools/call":
                try:
                    response = tools.invoke(params["name"], params.get("arguments") or {})
                    result = {"content": [{"type": "text", "text": json.dumps(response, ensure_ascii=False)[:24000]}]}
                except (ValueError, KeyError, OSError, RuntimeError) as exc:
                    result = {"isError": True, "content": [{"type": "text", "text": str(exc)}]}
            else:
                print(json.dumps({"jsonrpc": "2.0", "id": identifier,
                                  "error": {"code": -32601, "message": "Method not found"}}), file=output, flush=True)
                continue
            response = {"jsonrpc": "2.0", "id": identifier, "result": result}
        except (TypeError, ValueError, KeyError):
            response = {"jsonrpc": "2.0", "id": identifier, "error": {"code": -32600, "message": "Invalid request"}}
        print(json.dumps(response), file=output, flush=True)


def terminal_app(config, *, preview=False, setup=False, no_color=False):
    from .console import Console

    previous = os.environ.get("NO_COLOR")
    try:
        if no_color:
            os.environ["NO_COLOR"] = "1"
        elif sys.stdout.isatty() and os.environ.get("TERM", "").lower() not in {"dumb", "unknown"}:
            # Textual reads this during construction. Keep the user's inherited
            # environment intact for subprocesses launched by the agent.
            os.environ.pop("NO_COLOR", None)
        return Console(config, preview=preview, setup=setup)
    finally:
        if previous is None:
            os.environ.pop("NO_COLOR", None)
        else:
            os.environ["NO_COLOR"] = previous


def run_interface(args, config):
    if args.desktop or args.design_reference:
        try:
            import tkinter as tk
            from .desktop import DesktopConsole
        except ImportError as exc:
            if args.desktop or args.design_reference:
                raise ValueError("The desktop interface requires Tk and Pillow") from exc
        else:
            try:
                desktop = DesktopConsole(config, preview=args.preview, setup=args.setup,
                                         reference=args.design_reference)
            except tk.TclError as exc:
                if args.desktop or args.design_reference:
                    raise ValueError(f"Cannot open the desktop interface: {exc}") from exc
            else:
                desktop.run()
                return
    terminal_app(config, preview=args.preview, setup=args.setup, no_color=args.no_color).run()


def main():
    parser = argparse.ArgumentParser(prog="tiramisu", description="Tiramisu Agent for the Xbox compatibility engine")
    parser.add_argument("command", choices=["ui", "gateway", "mcp", "status", "agents"], nargs="?", default="ui")
    parser.add_argument("--register", metavar="CLIENT", help="Register Tiramisu MCP with a detected coding client")
    parser.add_argument("--add-client", nargs=2, metavar=("NAME", "EXECUTABLE"), help="Remember a custom coding client")
    parser.add_argument("--engine", help="Xbox IP address by default, or an authenticated gateway URL in gateway mode")
    transport = parser.add_mutually_exclusive_group()
    transport.add_argument("--direct-lan", action="store_true", help="Use the console's existing LAN interface")
    transport.add_argument("--use-gateway", action="store_true", help="Use an authenticated gateway for --engine")
    parser.add_argument("--no-color", action="store_true", help="Render the terminal interface in monochrome")
    parser.add_argument("--workspace", type=Path, help="Tiramisu repository checkout")
    parser.add_argument("--preview", action="store_true", help="Open the visibly labeled offline preview")
    view = parser.add_mutually_exclusive_group()
    view.add_argument("--terminal", action="store_true", help="Use the character-cell terminal interface")
    view.add_argument("--desktop", action="store_true", help="Use the pixel-based reference interface")
    view.add_argument("--design-reference", choices=["connect", "provider", "console"],
                      help="Show the original artwork at its native resolution when the display allows")
    parser.add_argument("--setup", action="store_true", help="Open the Xbox connection wizard")
    parser.add_argument("--model", help="API model name, or Model ID for --agent codex")
    parser.add_argument("--agent", choices=["codex"], help="Send prompts to the installed Codex CLI")
    parser.add_argument("--session-id", help="Resume this local Codex session UUID")
    parser.add_argument("--provider", choices=["openai", "compatible", "ollama"])
    parser.add_argument("--provider-url", help="Inference provider URL ending in /v1")
    parser.add_argument("--listen", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=8791)
    parser.add_argument("--tls-cert")
    parser.add_argument("--tls-key")
    parser.add_argument("--enable-actions", action="store_true", help="Authorize gateway launch, stop and rescan endpoints")
    args = parser.parse_args()
    config = Settings.load()
    if args.engine:
        config.engine = args.engine
    if args.use_gateway:
        config.transport = "gateway"
    elif args.direct_lan or (args.engine and "://" not in args.engine):
        config.transport = "legacy"
    if args.workspace:
        config.workspace = str(args.workspace.resolve())
    if args.agent:
        config.prompt_route = args.agent
        if args.model:
            config.codex_model = args.model
    elif args.model:
        config.model = args.model
        config.prompt_route = "provider"
    if args.session_id:
        if args.agent != "codex":
            parser.error("--session-id requires --agent codex")
        from .codex_session import session_id
        try:
            config.codex_session = session_id(args.session_id)
        except ValueError as exc:
            parser.error(str(exc))
    if args.provider:
        if args.agent:
            parser.error("Choose either --agent or --provider")
        config.prompt_route = "provider"
        config.provider = args.provider
        config.provider_url = "http://127.0.0.1:11434/v1" if args.provider == "ollama" else "https://api.openai.com/v1"
    if args.provider_url:
        if args.agent:
            parser.error("Choose either --agent or --provider-url")
        from .engine import endpoint
        try:
            config.provider_url = endpoint(args.provider_url, secure=True)
        except EngineError as exc:
            parser.error(str(exc))
        config.prompt_route = "provider"
    token = os.environ.get("TIRAMISU_ENGINE_TOKEN", "")
    try:
        if args.command == "agents":
            if args.add_client:
                name, raw_path = args.add_client
                path = Path(raw_path).expanduser().resolve()
                if not name.strip() or not path.is_file() or not os.access(path, os.X_OK):
                    raise ValueError("Supply a name and an installed executable")
                config.custom_clients[name] = str(path)
                config.save()
            clients = discover(config.custom_clients)
            if args.register:
                client = next((c for c in clients if c.name.casefold() == args.register.casefold()), None)
                if not client:
                    raise ValueError("Client not detected. Run tiramisu agents to list installed clients.")
                print(register(client, config.workspace)[1])
            else:
                for client in clients:
                    print(f"{client.name:<23} {client.path}")
        elif args.command == "gateway":
            serve_gateway(config.engine, args.listen, args.port, token, args.enable_actions, args.tls_cert, args.tls_key)
        elif args.command == "mcp":
            mcp(Toolset(config.workspace, Engine(config.engine, config.transport, token), "observe"))
        elif args.command == "status":
            print(json.dumps(Engine(config.engine, config.transport, token).call("status"), indent=2))
        else:
            run_interface(args, config)
    except (EngineError, ValueError, OSError, subprocess.SubprocessError) as exc:
        parser.exit(1, f"tiramisu: {exc}\n")
    except KeyboardInterrupt:
        pass
