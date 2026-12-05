"""Operations shared by both Tiramisu Agent frontends."""
from __future__ import annotations

import asyncio
from collections import deque
import datetime
from ipaddress import ip_address
import json
import os
import re
import shlex
import signal
import uuid

from rich.text import Text

from .agent import Model, converse
from . import codex_session
from .clients import discover
from .commands import COMMANDS, FIXTURE
from .engine import Engine, WRITE, clean, console_endpoint, endpoint
from .settings import HOME, THEMES, atomic_json
from .tools import DOCS, ENGINE_TOOLS, TARGETS, TOOLS, Toolset


class AgentController:
    def initialize_controller(self, config, *, preview, setup, transient):
        self.config = config
        if config.mode not in {"observe", "assist", "execute"}:
            config.mode = "observe"
        self.preview, self.transient = preview, transient or preview
        self.step = 1 if setup or (not config.engine and not preview) else 0
        self.setup_transport = "legacy"
        self.page = "agent"
        self.live = None
        self.ai_verified = False
        self.busy = False
        self.errors = deque(maxlen=7)
        self.metrics = deque(maxlen=30)
        self.task_log = deque(maxlen=40)
        self.messages = []
        self.inputs = []
        self.history_position = 0
        self.active_game = ""
        self.session = uuid.uuid4().hex[:8].upper()
        self.status_pending = False
        self.generation = 0
        self.process = None
        self.secret = os.environ.get("TIRAMISU_ENGINE_TOKEN", "")
        self.engine = self.make_engine()

    async def connect_engine(self, address, transport):
        url = console_endpoint(address) if transport == "legacy" else endpoint(address, secure=True)
        candidate = Engine(url, transport, self.secret, self.engine.fixture)
        status = await asyncio.to_thread(candidate.call, "status")
        self.engine, self.live = candidate, status
        self.config.engine, self.config.transport = url, transport
        self.generation += 1
        self.persist()

    @property
    def prompt_route(self):
        route = self.config.prompt_route
        if route in {"commands", "codex", "provider"}:
            return route
        return "provider" if self.config.model else "commands"

    @property
    def prompt_destination(self):
        if self.prompt_route == "codex":
            return "Codex · " + (self.config.codex_model or "client default")
        if self.prompt_route == "provider":
            return f"{self.config.provider} · {self.config.model or 'choose a model'}"
        return "Console commands"

    @property
    def codex(self):
        return next((client for client in discover(self.config.custom_clients)
                     if client.adapter == "codex"), None)

    def select_codex(self, thread=None, *, new=False):
        if self.preview:
            raise ValueError("Start the live terminal to connect to Codex.")
        if not self.codex:
            raise ValueError("Install Codex on this host and sign in with codex login.")
        before = (self.prompt_route, self.config.codex_session)
        if thread:
            self.config.codex_session = codex_session.session_id(thread)
        elif new:
            self.config.codex_session = ""
        self.config.prompt_route = "codex"
        if new or before != (self.prompt_route, self.config.codex_session):
            self.messages.clear()
            self.ai_verified = False
        self.persist()

    def make_engine(self):
        return Engine(self.config.engine, self.config.transport, self.secret, FIXTURE if self.preview else None)

    def select_provider(self, name, url=None):
        target = url or ("http://127.0.0.1:11434/v1" if name == "ollama" else "https://api.openai.com/v1")
        if (self.prompt_route, self.config.provider, self.config.provider_url) != ("provider", name, target):
            self.config.model = ""
            self.messages.clear()
            self.ai_verified = False
        self.config.prompt_route = "provider"
        self.config.provider, self.config.provider_url = name, target

    def toolset(self):
        return Toolset(self.config.workspace, self.engine, self.config.mode)

    def draw_performance(self):
        self.feed.clear()
        self.announce("Performance · sampled console counters")
        if not self.metrics:
            self.announce("Waiting for samples from /api/render-status")
            return
        rates = []
        for lhs, rhs in zip(self.metrics, list(self.metrics)[1:]):
            t0, g0, n0, _ = lhs
            t1, g1, n1, _ = rhs
            if g0 and g0 == g1 and n0 is not None and n1 is not None and n1 >= n0 and t1 > t0:
                rates.append((n1 - n0) / (t1 - t0))
        _, guest, presents, memory = self.metrics[-1]
        graph = "".join("▁▂▃▄▅▆▇█"[min(7, int(x * 7 / max(1, max(rates))))] for x in rates) if rates else "Unavailable"
        self.feed.write(Text(f"Guest           {guest or 'Idle'}\n"
                             f"D3D11 Presents  {presents if presents is not None else 'Unavailable'}\n"
                             f"Commit          {str(memory) + ' MiB' if memory is not None else 'Unavailable'}\n"
                             f"Presents / s    {graph}\n"
                             "CPU, uptime and frame time are unavailable from this endpoint."))
        if rates:
            self.feed.write(Text(f"Last sampled Present rate   {rates[-1]:.2f} / s", self.colors[6]))

    def log_action(self, message):
        time = datetime.datetime.now().strftime("%H:%M:%S")
        item = f"{time}  {message}"
        self.task_log.append(item)
        if self.busy:
            self.feed.write(Text(item, self.colors[3]))
        self.chrome()

    async def submit(self, value):
        self.busy = True
        self.chrome()
        try:
            if value.startswith("/"):
                parsed = shlex.split(value[1:], posix=os.name != "nt")
                if not parsed:
                    self.action_palette()
                    return
                command, *args = [x[1:-1] if os.name == "nt" and x.startswith('"') and x.endswith('"') else x for x in parsed]
                if command not in COMMANDS:
                    raise ValueError(f"Unknown command /{command}. Use /help.")
                await self.command(command, args)
            else:
                try:
                    ip_address(value.strip())
                except ValueError:
                    await self.ask(value)
                else:
                    await self.command("connect", [value.strip()])
        except (ValueError, OSError, RuntimeError, KeyError, TypeError, TimeoutError) as exc:
            self.announce("Operation could not finish", str(exc))
            self.log_action("operation failed")
        except asyncio.CancelledError:
            self.announce("Operation interrupted")
            self.log_action("operation interrupted")
            raise
        finally:
            self.busy = False
            self.chrome()

    async def ask(self, prompt):
        if self.preview:
            raise ValueError("Preview uses fixture commands. Start the live terminal to send a prompt.")
        route = self.prompt_route
        config = self.config
        if route == "commands":
            raise ValueError("Open /provider or /agent codex to set a prompt destination. Use /help for console commands.")
        if route == "provider" and not config.model:
            raise ValueError("Choose a provider and enter its model name in setup or with /model NAME.")
        client = self.codex if route == "codex" else None
        if route == "codex" and not client:
            raise ValueError("Codex is no longer installed on this host.")
        self.page = "agent"
        self.layout()
        self.announce("You", prompt)
        self.announce(self.prompt_destination, "Sending prompt…")
        self.ai_verified = False
        if client:
            def bound(thread):
                config.codex_session = thread
                self.persist()
                self.log_action("Codex session · " + thread)

            answer = await codex_session.send(
                client.path, config.workspace, config.codex_model, config.codex_session,
                prompt, on_session=bound, on_progress=self.log_action,
            )
            speaker = "Codex"
        else:
            key = os.environ.get("TIRAMISU_AI_KEY", "") or (os.environ.get("OPENAI_API_KEY", "") if config.provider == "openai" else "")
            model = Model(config.provider_url, config.model, key, config.provider)
            prior = [{k: item[k] for k in ("role", "content")} for item in self.messages]
            answer = await converse(model, prompt, prior, config.mode, self.invoke,
                                   lambda n: self.log_action("tool call · " + clean(n)))
            speaker = config.model
        self.ai_verified = True
        self.announce(speaker, answer)
        self.messages.extend([{"role": "user", "content": clean(prompt)}, {"role": "assistant", "content": answer}])
        self.messages = self.messages[-40:]

    async def invoke(self, name, args):
        tool = TOOLS.get(name)
        if not tool or not isinstance(args, dict) or args.keys() != tool.parameters.keys() or not all(
                isinstance(v, str) and len(v) <= 16000 for v in args.values()):
            raise ValueError("Invalid tool call")
        mode = self.config.mode
        if not tool.read_only and self.preview:
            raise ValueError("The mock preview can only run read-only tools")
        if not tool.read_only and mode == "observe":
            raise ValueError("Observe mode allows public read-only tools")
        if (name in TARGETS or ENGINE_TOOLS.get(name) in WRITE) and mode != "execute":
            raise ValueError("Select Execute in /settings mode execute")
        tools = self.toolset()
        if name == "propose_edit":
            file, original, patch, diff = await asyncio.to_thread(tools.proposal, **args)
            if not await self.review("Approve source change", diff):
                return {"status": "declined"}
            if mode == "assist":
                path = HOME / "proposals" / f"{uuid.uuid4().hex}.diff"
                path.parent.mkdir(parents=True, mode=0o700, exist_ok=True)
                fd = os.open(path, os.O_CREAT | os.O_EXCL | os.O_WRONLY, 0o600)
                with os.fdopen(fd, "w", encoding="utf-8") as f:
                    f.write(diff)
                self.announce("Patch saved for review", str(path))
                result = {"status": "proposal saved; source unchanged"}
            else:
                await asyncio.to_thread(tools.apply_proposal, file, original, patch)
                result = {"status": "applied"}
        elif name in TARGETS:
            argv = TARGETS[name]
            if not await self.review("Run workspace command", f"Workspace: {tools.root}\nCommand: {shlex.join(argv)}"):
                return {"status": "declined"}
            result = await self.run_task(argv, tools.root)
        else:
            if not tool.read_only and not await self.review("Approve operation",
                f"{name}\n{json.dumps(args, ensure_ascii=False)}\n{tool.description}"):
                return {"status": "declined"}
            try:
                result = await asyncio.to_thread(tools.invoke, name, args)
            except Exception:
                self.log_action(f"{name} failed")
                raise
        self.log_action(f"{name} finished")
        return result

    async def run_task(self, argv, cwd):
        # Host build scripts are user-authorized trusted workspace executables.
        env = {k: v for k, v in os.environ.items() if not re.search("KEY|TOKEN|SECRET|PASS|COOKIE", k, re.I)}
        flags = {"start_new_session": True} if os.name != "nt" else {}
        proc = await asyncio.create_subprocess_exec(*argv, cwd=cwd, env=env, stdout=subprocess.PIPE,
                                                    stderr=subprocess.STDOUT, **flags)
        self.process = proc
        tail = deque(maxlen=20)
        try:
            async with asyncio.timeout(1800):
                while data := await proc.stdout.read(4096):
                    line = clean(data.decode("utf-8", "replace"))
                    tail.append(line)
                    self.feed.write(Text(line))
                code = await proc.wait()
        except (TimeoutError, asyncio.CancelledError):
            if proc.returncode is None:
                if os.name != "nt":
                    os.killpg(proc.pid, signal.SIGTERM)
                else:
                    proc.terminate()
                try:
                    await asyncio.wait_for(proc.wait(), timeout=3)
                except TimeoutError:
                    if os.name != "nt":
                        os.killpg(proc.pid, signal.SIGKILL)
                    else:
                        proc.kill()
                    await proc.wait()
            raise
        finally:
            self.process = None
        return {"exit_code": code, "tail": "".join(tail)[-12000:]}

    async def command(self, name, args):
        arg = " ".join(args)
        if name == "exit":
            self.exit()
            return
        if name == "agent" and args:
            if args == ["commands"]:
                self.config.prompt_route = "commands"
                self.messages.clear()
                self.ai_verified = False
                self.persist()
            elif args[0] == "codex" and len(args) <= 2:
                value = args[1] if len(args) == 2 else ""
                self.select_codex(value if value and value != "new" else None, new=value == "new")
            else:
                raise ValueError("Use /agent codex [new|SESSION_UUID] or /agent commands.")
            self.page = "agent"
            self.layout()
            self.home()
            return
        if name in {"connect", "provider"}:
            if name == "connect" and args:
                if len(args) != 1:
                    raise ValueError("Use /connect XBOX_IP")
                await self.connect_engine(args[0], "legacy")
                self.announce("Connected to " + args[0])
                return
            if name == "provider" and args:
                if args[0] not in {"openai", "ollama", "compatible"}:
                    raise ValueError("Use /provider openai|ollama|compatible [HTTPS or loopback base URL]")
                if len(args) > 2 or (args[0] == "compatible" and len(args) != 2):
                    raise ValueError("Use /provider compatible https://provider.example/v1.")
                self.select_provider(args[0], endpoint(args[1], secure=True) if len(args) > 1 else None)
                self.persist()
                self.announce("Provider selected", f"{self.config.provider} · /model NAME to configure")
                return
            self.step = 1 if name == "connect" else 2
            if name == "connect":
                self.setup_transport = "legacy"
            self.layout()
            return
        if name == "theme":
            if args:
                if arg not in THEMES:
                    raise ValueError("Unknown theme. Use /theme for choices.")
                self.set_theme(arg)
            else:
                self.action_theme()
            return
        if name == "model":
            if args:
                if self.prompt_route == "codex":
                    self.config.codex_model = "" if arg == "default" else arg
                else:
                    if self.prompt_route != "provider" or self.config.model != arg:
                        self.messages.clear()
                    self.config.model = arg
                    self.config.prompt_route = "provider"
                self.ai_verified = False
                self.persist()
            self.announce("Prompt destination", self.prompt_destination)
            return
        if name == "session":
            self.session_command(args)
            return
        if name == "settings" and args:
            self.tune(args)
            return
        if name in {"launch", "profile", "analyze"} and not arg:
            arg = self.active_game if name != "analyze" else ""
            if not arg:
                raise ValueError(f"/{name} requires " + ("a local path" if name == "analyze" else "an installed title"))
        supports_args = {"launch", "profile", "games", "analyze", "steam", "install", "config", "input"}
        if args and name not in supports_args:
            raise ValueError(f"/{name} takes no arguments")
        if name in {"clear", "agent"}:
            if name == "clear":
                if self.prompt_route == "codex":
                    raise ValueError("Use /agent codex new to start a fresh Codex session.")
                self.messages.clear()
            self.page = "agent"
            self.layout()
            self.home()
            return
        self.page = name
        self.layout()
        self.feed.clear()
        tools = self.toolset()
        if name == "help":
            self.announce("Commands and keybindings")
            for key, description in COMMANDS.items():
                line = Text(f"/{key:<14}", self.colors[4])
                line.append(description)
                self.feed.write(line)
            self.announce("Shortcuts", self.config.keymap)
            self.feed.write(Text("Enter sends · Ctrl+J inserts a line · Ctrl+Up / Ctrl+Down recall history · Ctrl+C interrupts"))
        elif name == "settings":
            data = vars(self.config).copy()
            data["workspace"] = str(tools.root)
            self.announce("Local preferences", data)
            self.announce("Edit with /settings FIELD VALUE", "mode observe|assist|execute · density normal|compact · key KEY ACTION")
        elif name == "tasks":
            self.announce("Task history", "\n".join(self.task_log) or "No operations in this session")
        elif name == "diagnose":
            self.announce("Launch diagnosis", await asyncio.to_thread(tools.diagnostics))
        elif name == "performance":
            self.draw_performance()
        elif name == "games":
            games = await asyncio.to_thread(self.engine.call, "games")
            records = games.get("games", []) if isinstance(games, dict) else games
            if not isinstance(records, list):
                raise ValueError("Unrecognized game library format")
            if arg:
                match = next((r for r in records if isinstance(r, dict) and r.get("name", "").casefold() == arg.casefold()), None)
                if not match:
                    raise ValueError("Title is absent from the console's reported library")
                self.active_game = match["name"]
                self.announce("Selected game", match)
            else:
                self.announce("Installed game library")
                for row in records:
                    if isinstance(row, str):
                        self.feed.write(Text(row))
                    elif isinstance(row, dict):
                        self.feed.write(Text(f"  ›  {row.get('name', 'Unnamed'):<28} "
                                             f"{row.get('arch') or '—':<6} {row.get('location') or '—':<9} "
                                             f"{row.get('compat') or 'No compatibility evidence'}"))
                self.announce("Select with /games TITLE. Request a launch with /launch TITLE.")
        elif name in {"launch", "stop", "rescan", "build", "test"}:
            lookup = {"launch": "launch_game", "stop": "stop_game", "rescan": "rescan_games",
                      "build": "build_host", "test": "run_checks"}
            result = await self.invoke(lookup[name], {"game": arg} if name == "launch" else {})
            self.announce("Launch request" if name == "launch" else COMMANDS[name], result)
            self.refresh_status()
        elif name == "config" and args:
            if len(args) != 2:
                raise ValueError("Use /config FIELD VALUE or /config to read values")
            self.announce("Configuration request", await self.invoke("set_engine_option", {"field": args[0], "value": args[1]}))
        elif name == "input":
            if len(args) < 2:
                raise ValueError("Use /input MODE TITLE")
            self.announce("Game input preference", await self.invoke("set_game_input", {"game": " ".join(args[1:]), "value": args[0]}))
        elif name == "steam":
            if arg not in {"", "library"}:
                raise ValueError("Use /steam or /steam library")
            self.announce("Console Steam " + (arg or "status"), await asyncio.to_thread(
                self.engine.call, "steam-library" if arg else "steam"))
        elif name == "install":
            if not arg.isascii() or not arg.isdecimal() or len(arg) > 10 or not 0 < int(arg) <= 0xffffffff:
                raise ValueError("Use /install APPID with an App ID from /steam library")
            self.announce("Steam install request", await self.invoke("install_steam_game", {"appid": arg}))
        elif name == "analyze":
            self.announce("Static Windows import analysis", await asyncio.to_thread(tools.invoke, "analyze_pe", {"path": arg}))
        elif name in {"compat", "graphics", "apis", "runtime", "filesystem"}:
            self.announce(self.heading())
            doc = "compatibility" if name == "compat" else name
            for source in DOCS[doc]:
                exists = (tools.root / source).is_file()
                self.feed.write(Text(f"{'Source' if exists else 'Unavailable'}  {source}", self.colors[3]))
            if name == "compat":
                matrix = tools.root / "docs/title-matrix.md"
                if matrix.is_file():
                    self.announce("Title evidence · docs/title-matrix.md", await asyncio.to_thread(tools.excerpt, matrix))
            route = {"graphics": "graphics", "apis": "api-tail", "filesystem": "storage"}.get(name)
            if route:
                self.announce("Live console evidence", await asyncio.to_thread(self.engine.call, route))
        else:
            lookup = {"logs": "logs", "status": "status", "profile": "profile", "config": "settings"}
            if name in lookup:
                result = await asyncio.to_thread(self.engine.call, lookup[name], arg)
                self.announce(COMMANDS[name], result)
                if name == "status":
                    self.live = result

    def session_command(self, args):
        if self.prompt_route == "codex":
            if args:
                raise ValueError("Codex saves this session. Use /agent codex SESSION_UUID to resume it.")
            self.announce("Codex session", self.config.codex_session or "Created when the first prompt is sent.")
        elif not args:
            self.announce(self.prompt_destination, "Use /session save or /session resume for API chat history.")
        elif args == ["save"] and not self.preview:
            atomic_json(HOME / "conversation.json", self.messages)
            self.announce("Conversation saved")
        elif args == ["resume"] and not self.preview:
            history = json.loads((HOME / "conversation.json").read_text(encoding="utf-8"))
            self.messages = [item for item in history[-40:] if isinstance(item, dict) and
                             item.get("role") in {"user", "assistant"} and isinstance(item.get("content"), str)]
            self.page = "agent"
            self.layout()
            self.home()
        else:
            raise ValueError("Use /session save or /session resume in a live workspace")

