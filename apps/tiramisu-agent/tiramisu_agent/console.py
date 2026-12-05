from __future__ import annotations

import asyncio
from collections import deque
from ipaddress import ip_address
import json
from pathlib import Path
import re
import subprocess
from .clients import discover, register

from rich.syntax import Syntax
from rich.text import Text
from textual import on
from textual.app import App
from textual.binding import Binding
from textual.containers import Horizontal, Vertical, VerticalScroll
from textual.widgets import Button, Input, OptionList, RichLog, Static, TextArea
from textual.theme import Theme

from .controller import AgentController
from .engine import EngineError, clean, endpoint, setup_address
from .presentation import Palette, Review
from .settings import THEMES, Settings

from .commands import COMMANDS, NAV

CSS = """
Screen { background: $background; color: $foreground; }
#top { height: 3; padding: 0 2; border-bottom: solid $primary; background: $surface; }
#tool-row { height: 3; margin: 0 2; align-vertical: middle; }
#tool-row Button { margin-right: 1; }
#frame { height: 1fr; margin: 0 2; }
#nav { width: 25; height: 1fr; margin-right: 1; border: round $primary; background: $surface; }
#main-panel { width: 1fr; height: 1fr; border: round $primary; background: $background; }
#panel-title { height: 2; padding: 0 1; border-bottom: solid $secondary; color: $primary; }
#feed { height: 1fr; padding: 0 1; scrollbar-size-vertical: 1; scrollbar-gutter: stable; }
#context { width: 31; height: 1fr; margin-left: 1; padding: 0 1; border: round $secondary; }
#suggest, #destination { height: 1; margin: 0 3; color: $secondary; }
#compose-box { height: 5; padding: 0 1; margin: 0 2; border: round $primary; }
#prompt { height: 1fr; width: 1fr; border: none; background: $background; }
#send { min-width: 8; margin-left: 1; align-vertical: middle; }
#foot { height: 1; margin: 0 3; color: $text-muted; }
#setup { height: 1fr; border: round $primary; margin: 0 2 1 2; padding: 1 2; }
#setup-inner { width: 100%; max-width: 86; height: auto; }
#setup-title { height: auto; color: $primary; text-style: bold; margin-bottom: 1; }
#setup-info { height: auto; margin-bottom: 1; }
#setup-choice { margin-bottom: 1; height: auto; max-height: 10; border: round $secondary; }
#setup-row { height: auto; }
#setup-row Button { margin-right: 1; }
#primary { min-width: 15; }
#secondary { min-width: 16; }
#setup-input, #setup-model, #setup-thread, #setup-url { background: $surface; border: round $primary; }
#setup-input:focus, #setup-model:focus, #setup-thread:focus, #setup-url:focus { border: round $secondary; }
.center { text-align: center; height: auto; }
.hidden { display: none; }
ModalScreen { align: center middle; background: $background 70%; }
#dialog { width: 85%; max-width: 100; height: 75%; border: round $primary; background: $surface; padding: 1 2; }
.dialog-title { height: 2; color: $primary; }
#review-body, #results { height: 1fr; }
Button { min-width: 7; }
"""

class Transcript(RichLog):
    def __init__(self):
        super().__init__(id="feed", wrap=True, min_width=1, max_lines=750)
        self.entries = deque(maxlen=250)
        self.viewport_width = 0

    def write(self, content, *args, **kwargs):
        if args or kwargs:  # RichLog replays deferred writes after its first layout.
            return super().write(content, *args, **kwargs)
        self.entries.append(content)
        if self.viewport_width:
            super().write(content, width=self.viewport_width)
        return self

    def clear(self):
        self.entries.clear()
        return super().clear()

    def on_resize(self, event):
        width = self.scrollable_content_region.width
        if width < 1 or width == self.viewport_width:
            return
        self.viewport_width = width
        super().clear()
        for entry in self.entries:
            super().write(entry, width=width, scroll_end=False)
        self.scroll_end(animate=False, x_axis=False)


class Console(AgentController, App):
    CSS = CSS
    TITLE = "Tiramisu Agent"
    BINDINGS = [Binding("ctrl+c", "interrupt", "Interrupt", priority=True),
                Binding("escape", "escape_panel", show=False),
                Binding("ctrl+enter", "send_prompt", "Send", priority=True),
                Binding("enter", "send_prompt", "Send", priority=True),
                Binding("ctrl+j", "newline", "New line", priority=True),
                Binding("ctrl+up", "history(-1)", show=False),
                Binding("ctrl+down", "history(1)", show=False),
                Binding("tab", "tab_region", "Next region", priority=True),
                Binding("shift+tab", "focus_previous", show=False, priority=True)]

    def __init__(self, config: Settings, *, preview=False, setup=False, transient=False):
        super().__init__()
        self.initialize_controller(config, preview=preview, setup=setup, transient=transient)
        if config.border not in {"round", "solid", "double", "ascii"}:
            config.border = "round"
        self.detected = []
        self.setup_choices = []
        self.setup_target = None
        self.setup_waiting = False
        for combo, action in config.keymap.items():
            if action in {"palette", "navigate", "logs", "games", "diagnostics", "theme", "sidebar", "help"}:
                self.bind(combo, action, show=False)
        self.refresh_timer = None


    def compose(self):
        yield Static(id="top")
        with Horizontal(id="tool-row"):
            yield Button("Xbox", id="connect-xbox")
            yield Button("Agent & model", id="pick-agent", variant="primary")
            yield Button("Commands", id="open-commands")
        with Horizontal(id="frame"):
            yield OptionList(*(Text(f"  {n}") for _, n in NAV), id="nav")
            with Vertical(id="main-panel"):
                yield Static(id="panel-title")
                yield Transcript()
            yield Static(id="context")
        yield Static(id="suggest")
        yield Static(id="destination")
        with Horizontal(id="compose-box"):
            yield TextArea(id="prompt", tab_behavior="focus")
            yield Button("Send", id="send", variant="primary")
        with VerticalScroll(id="setup"):
            with Vertical(id="setup-inner"):
                yield Static(id="setup-title")
                yield Static(id="setup-info")
                yield Input(id="setup-input", placeholder="Xbox IP address (e.g. 192.168.1.100)")
                yield OptionList(id="setup-choice")
                yield Input(id="setup-model", placeholder="Model name")
                yield Input(id="setup-thread", placeholder="Local Codex session UUID")
                yield Input(id="setup-url", placeholder="Provider URL ending in /v1")
                with Horizontal(id="setup-row"):
                    yield Button("Connect", id="primary", variant="primary")
                    yield Button("Advanced Setup", id="secondary")
                    yield Button("Skip", id="skip")
                yield Static(id="setup-status", classes="center")
        yield Static(id="foot")

    def on_mount(self):
        self.query_one("#prompt", TextArea).cursor_blink = self.config.motion
        self.apply_theme(self.config.theme if self.config.theme in THEMES else "midnight")
        self.layout()
        self.home()
        self.refresh_timer = self.set_interval(max(2, min(60, self.config.refresh)), self.refresh_status)
        self.refresh_status()

    def on_resize(self, event):
        if self.is_mounted:
            self.layout(event.size, focus=False)

    @property
    def colors(self):
        p = list(THEMES.get(self.config.theme, THEMES["midnight"]))
        if re.fullmatch(r"#[0-9a-fA-F]{6}", self.config.accent):
            p[4] = self.config.accent
        if self.config.colors == "256":
            from rich.color import Color, ColorSystem
            from rich._palettes import EIGHT_BIT_PALETTE
            p = ["#%02x%02x%02x" % tuple(EIGHT_BIT_PALETTE[Color.parse(c).downgrade(ColorSystem.EIGHT_BIT).number]) for c in p]
        if self.config.colors == "16":
            from rich.color import Color, ColorSystem
            standard = ("#000000", "#aa0000", "#00aa00", "#aa5500", "#0000aa", "#aa00aa", "#00aaaa", "#aaaaaa",
                        "#555555", "#ff5555", "#55ff55", "#ffff55", "#5555ff", "#ff55ff", "#55ffff", "#ffffff")
            p = [standard[Color.parse(c).downgrade(ColorSystem.STANDARD).number] for c in p]
        return p

    def apply_theme(self, name):
        self.config.theme = name
        bg, surface, fg, muted, accent, alt, success, warn, error = self.colors
        self.register_theme(Theme("agent", primary=accent, secondary=alt, foreground=fg, background=bg,
                                  surface=surface, panel=surface, success=success, warning=warn, error=error,
                                  dark=name != "frost"))
        self.theme = "agent"
        for selector in ("#main-panel", "#nav", "#context", "#compose-box", "#setup"):
            self.query_one(selector).styles.border = (self.config.border, accent)
        self.chrome()

    def layout(self, size=None, *, focus=True):
        width, height = size or self.size
        for selector, visible in {
            "#frame": not self.step, "#compose-box": not self.step, "#suggest": not self.step and height >= 23,
            "#destination": not self.step, "#tool-row": not self.step and height >= 17,
            "#panel-title": height >= 22,
            "#setup": bool(self.step), "#nav": self.config.sidebar and width >= 80,
            "#context": self.config.context and width >= 115 and (self.config.sidebar or self.page != "agent"),
        }.items():
            self.query_one(selector).display = visible
        self.query_one("#top").styles.height = 3 if height >= 22 else 2
        self.query_one("#compose-box").styles.height = 5 if height >= 26 and self.config.density == "normal" else 4
        if self.step and focus:
            self.show_setup()
        elif not self.step and (focus or not self.screen.focused or not self.screen.focused.display):
            self.query_one("#prompt").focus()
        self.chrome(width=width, height=height)

    def chrome(self, *, width=None, height=None):
        if not self.is_mounted:
            return
        width = width or self.size.width
        height = height or self.size.height
        p = self.colors
        title = Text("Tiramisu Agent", p[4], no_wrap=True, overflow="ellipsis")
        if self.preview:
            title.append("   Preview", p[7])
        elif self.live:
            title.append("   Xbox connected", p[6])
        else:
            title.append("   Xbox disconnected", p[3])
        if height >= 22:
            work = Path(self.config.workspace).name or self.config.workspace
            title.append(f"\n{work}  ·  {self.config.mode.title()}", p[3])
        self.query_one("#top", Static).update(title)
        hint = "↑ ↓ select  ·  Enter continue" if self.step == 2 else "Tab moves focus  ·  Esc closes setup" if self.step else (
            "Enter sends  ·  Ctrl+J newline  ·  Ctrl+K commands" if width >= 57 else "Enter send  ·  Ctrl+K commands")
        self.query_one("#foot", Static).update(Text(
            hint, p[3], no_wrap=True, overflow="ellipsis"))
        destination = "Console fixtures" if self.preview else self.prompt_destination
        if self.prompt_route == "codex" and not self.preview:
            session = self.config.codex_session
            if width >= 51 or not session:
                destination += "  ·  " + (f"Session {session[:8]}" if session else "New session")
            else:
                destination += "  ·  " + session[:8]
        state = "Working" if self.busy else "Responded" if self.ai_verified else ""
        if state:
            destination += f"  ·  {state}"
        self.query_one("#destination", Static).update(Text(destination, p[4], no_wrap=True, overflow="ellipsis"))
        self.query_one("#send", Button).disabled = self.busy
        self.query_one("#send", Button).label = "Run" if self.preview or self.prompt_route == "commands" else "Send"
        self.query_one("#prompt", TextArea).placeholder = (
            "Enter /status, /games, or another command" if self.preview or self.prompt_route == "commands"
            else "Write a prompt or /command")
        self.query_one("#panel-title", Static).update(Text(self.heading(), p[4]))
        context = Text("Console and agent\n\n", p[4])
        context.append(f"{self.engine.label}\n{self.config.mode.title()} permissions\n", p[2])
        context.append(f"\n{self.prompt_destination}\n", p[3])
        if self.live:
            context.append(f"\nGuest\n{self.live.get('running_game') or 'Idle'}\n", p[2])
        if self.active_game:
            context.append(f"\nSelected game\n{self.active_game}\n")
        if self.task_log:
            context.append("\nRecent activity\n", p[4])
            for item in list(self.task_log)[-5:]:
                context.append(item + "\n", p[3])
        self.query_one("#context", Static).update(context)

    def heading(self):
        return dict(NAV).get(self.page, "Workspace") if self.page != "agent" else "Workspace"

    @property
    def feed(self):
        return self.query_one(RichLog)

    def announce(self, label, payload=None):
        self.feed.write(Text(label, self.colors[4]))
        if payload is not None:
            if isinstance(payload, str):
                self.feed.write(Text(clean(payload)))
            else:
                self.feed.write(Syntax(clean(json.dumps(payload, indent=2, ensure_ascii=False)), "json",
                                       theme="ansi_dark" if self.config.theme != "frost" else "ansi_light",
                                       word_wrap=True))

    def home(self):
        self.feed.clear()
        if self.messages:
            for item in self.messages[-24:]:
                self.announce("› You" if item["role"] == "user" else "✦ Tiramisu", item["content"])
            return
        if self.preview:
            self.announce("Preview workspace", "Try /status or /games with fixture data.")
        elif self.prompt_route == "commands":
            self.announce("Start with a console command",
                          "Connect your Xbox for live commands. Choose Agent & model to send prompts.")
        elif self.prompt_route == "codex":
            self.announce("Send a prompt to Codex", "Use /session to see its local session UUID.")
        else:
            self.announce("Send a prompt", "The destination above the composer shows the selected API model.")
        for name in ("status", "games", "diagnose"):
            line = Text(f"  ›  /{name:<11} ", self.colors[4])
            line.append(COMMANDS[name], self.colors[3])
            self.feed.write(line)


    def show_setup(self):
        heading = self.query_one("#setup-title", Static)
        info = self.query_one("#setup-info", Static)
        result = self.query_one("#setup-status", Static)
        form = self.query_one("#setup-input", Input)
        choice = self.query_one("#setup-choice", OptionList)
        primary = self.query_one("#primary", Button)
        secondary = self.query_one("#secondary", Button)
        model = self.query_one("#setup-model", Input)
        thread = self.query_one("#setup-thread", Input)
        url = self.query_one("#setup-url", Input)
        result.update("")
        kind, provider = self.setup_target or ("commands", None)
        form.display = self.step == 1
        choice.display = self.step == 2
        self.query_one("#skip").display = self.step == 1
        model.display = self.step == 3
        thread.display = self.step == 3 and kind == "codex"
        url.display = self.step == 3 and provider == "compatible"
        if self.step == 1:
            heading.update("Connect your Xbox")
            info.update("Use the IP address shown in Tiramisu’s Tools tab." if self.setup_transport == "legacy"
                        else "Enter the address of your authenticated LAN gateway.")
            saved = self.config.engine if self.config.transport == self.setup_transport else ""
            try:
                form.value = setup_address(saved, self.setup_transport)
            except EngineError:
                form.value = saved
            form.placeholder = "Xbox IP address (e.g. 192.168.1.100)" if self.setup_transport == "legacy" else "https://gateway.example"
            primary.label = "Connect"
            secondary.label = "Advanced Setup" if self.setup_transport == "legacy" else "Xbox IP"
            form.focus()
        elif self.step == 2:
            self.setup_target = None
            heading.update("Choose a prompt destination")
            info.update("API models and local Codex receive prompts here. Connectors add Tiramisu tools to another app.")
            self.detected = discover(self.config.custom_clients)
            self.setup_choices = [
                ("provider", "openai", "OpenAI API · use a model name and API key"),
                ("provider", "ollama", "Ollama · use an installed local model"),
                ("provider", "compatible", "Compatible API · use your own provider URL"),
            ]
            if any(client.adapter == "codex" for client in self.detected):
                self.setup_choices.insert(0, ("codex", None, "Local Codex session · use your installed CLI login"))
            options = self.setup_choices + [
                ("connector", client, f"{client.name} · install tools for its own composer") for client in self.detected
            ]
            self.setup_choices = options
            choice.clear_options()
            choice.add_options(Text(label) for _, _, label in options)
            choice.highlighted = 0
            # A fresh picker does not change the current destination until selection.
            primary.label = "Continue"
            secondary.label = "Console only"
            choice.focus()
        elif self.step == 3:
            if kind == "codex":
                heading.update("Configure your Codex session")
                info.update("Both fields are optional. An empty model uses the Codex default. An empty session starts a new one.")
                model.placeholder = "Codex model, optional"
                model.value = self.config.codex_model
                thread.value = self.config.codex_session
            else:
                heading.update("Configure your API model")
                if provider == "ollama":
                    info.update("Start Ollama and enter the exact model name from ollama list.")
                else:
                    info.update("Enter the exact model ID. Set the API key in TIRAMISU_AI_KEY before starting Tiramisu.")
                existing = provider == self.config.provider
                model.value = self.config.model if existing else ""
                model.placeholder = "Model ID"
                url.value = self.config.provider_url if existing and provider == "compatible" else ""
            primary.label = "Open console"
            secondary.label = "Back"
            (url if url.display else model if model.display else primary).focus()

    @on(OptionList.OptionHighlighted, "#setup-choice")
    def route_highlighted(self, event):
        if self.step == 2 and event.option_index < len(self.setup_choices):
            mode, _, _ = self.setup_choices[event.option_index]
            self.query_one("#primary", Button).label = "Install tools" if mode == "connector" else "Continue"

    @on(OptionList.OptionSelected, "#setup-choice")
    def route_selected(self):
        self.advance_setup()

    def open_console(self):
        self.step = 0
        self.persist()
        self.layout()
        self.home()

    def advance_setup(self):
        if self.setup_waiting or self.busy:
            return
        result = self.query_one("#setup-status", Static)
        try:
            if self.step == 1:
                self.run_worker(self.connect_setup(), group="setup", exit_on_error=False)
            elif self.step == 2 and self.setup_choices:
                index = self.query_one("#setup-choice", OptionList).highlighted
                kind, key, _ = self.setup_choices[index or 0]
                if kind == "connector":
                    self.run_worker(self.install_connector(key), group="setup", exit_on_error=False)
                    return
                self.setup_target = kind, key
                self.step = 3
                self.layout()
            elif self.step == 3:
                selected = self.query_one("#setup-model", Input).value.strip()
                kind, provider = self.setup_target
                if kind == "provider":
                    if not selected:
                        raise ValueError("Enter a model ID, or choose Back for Console only.")
                    target = self.config.provider_url if provider == self.config.provider else None
                    if provider == "compatible":
                        address = self.query_one("#setup-url", Input).value.strip()
                        if not address:
                            raise ValueError("Enter the provider URL.")
                        target = endpoint(address, secure=True)
                    if self.config.model != selected:
                        self.messages.clear()
                        self.ai_verified = False
                    self.select_provider(provider, target)
                    self.config.model = selected
                elif kind == "codex":
                    thread = self.query_one("#setup-thread", Input).value.strip()
                    self.select_codex(thread or None, new=not thread)
                    if selected != self.config.codex_model:
                        self.ai_verified = False
                    self.config.codex_model = selected
                self.open_console()
        except (EngineError, ValueError) as exc:
            result.update(Text(str(exc), self.colors[8]))

    @on(Button.Pressed)
    def controls(self, event):
        name = event.button.id
        if name == "send":
            self.send_prompt()
        elif name == "connect-xbox" and not self.busy:
            self.step = 1
            self.layout()
        elif name == "pick-agent" and not self.busy:
            self.step = 2
            self.layout()
        elif name == "open-commands":
            self.action_palette()
        elif self.step and not self.setup_waiting:
            if name == "skip":
                self.step = 2
                self.layout()
            elif name == "secondary":
                if self.step == 1:
                    self.setup_transport = "legacy" if self.setup_transport == "gateway" else "gateway"
                    self.show_setup()
                elif self.step == 2:
                    self.config.prompt_route = "commands"
                    self.messages.clear()
                    self.ai_verified = False
                    self.open_console()
                else:
                    self.step = 2
                    self.layout()
            elif name == "primary":
                self.advance_setup()

    @on(Input.Submitted)
    def setup_submit(self, event):
        if (self.step == 1 and event.input.id == "setup-input") or (
                self.step == 3 and event.input.id in {"setup-model", "setup-thread", "setup-url"}):
            self.advance_setup()

    async def install_connector(self, client):
        result = self.query_one("#setup-status", Static)
        if self.preview:
            result.update("Open the live terminal to install a connector.")
            return
        self.setup_waiting = True
        result.update(Text(f"Checking the connector for {client.name}…"))
        try:
            installed, detail = await asyncio.to_thread(register, client, self.config.workspace)
            if installed:
                detail += f" Send prompts in {client.name} to use its session."
            result.update(Text(detail))
        except (ValueError, OSError, subprocess.SubprocessError) as exc:
            result.update(Text(str(exc), self.colors[8]))
        finally:
            self.setup_waiting = False

    async def connect_setup(self):
        value = self.query_one("#setup-input", Input).value
        result = self.query_one("#setup-status", Static)
        self.setup_waiting = True
        result.update("Checking Xbox connection…")
        try:
            await self.connect_engine(value, self.setup_transport)
        except (EngineError, ValueError) as exc:
            result.update(Text(str(exc), self.colors[8]))
        else:
            self.step = 2
            self.layout()
        finally:
            self.setup_waiting = False

    def persist(self):
        if not self.transient:
            try:
                self.config.save()
            except OSError as exc:
                self.notify(str(exc), severity="error")


    def refresh_status(self):
        if not self.status_pending and (self.config.engine or self.preview):
            self.status_pending = True
            self.run_worker(self.poll(self.engine, self.generation), group="telemetry", exit_on_error=False)

    async def poll(self, engine, generation):
        try:
            status = await asyncio.to_thread(engine.call, "status")
            if generation != self.generation:
                return
            self.live = status
            if self.page == "performance":
                render = await asyncio.to_thread(engine.call, "graphics")
                count = render.get("d3d11_successful_presents")
                self.metrics.append((asyncio.get_running_loop().time(), status.get("running_game"), count,
                                     render.get("guest_commit_mib")))
                self.draw_performance()
        except (EngineError, ValueError) as exc:
            if generation == self.generation:
                if self.live is not None or not self.errors or self.errors[-1] != str(exc):
                    self.errors.append(str(exc))
                self.live = None
        finally:
            self.status_pending = False
            self.chrome()


    @on(TextArea.Changed, "#prompt")
    def suggestions(self, event):
        raw = event.text_area.text
        suggestion = ""
        if raw.startswith("/") and not any(c.isspace() for c in raw):
            suggestion = "    ".join(f"/{n}" for n in COMMANDS if n.startswith(raw[1:]))[:max(0, self.size.width - 8)]
        self.query_one("#suggest", Static).update(Text(suggestion))

    def action_tab_region(self):
        prompt = self.query_one("#prompt", TextArea)
        raw = prompt.text
        if not self.step and prompt.has_focus and raw.startswith("/") and not any(c.isspace() for c in raw):
            options = [n for n in COMMANDS if n.startswith(raw[1:])]
            if len(options) == 1 and raw != "/" + options[0]:
                prompt.load_text("/" + options[0] + " ")
                prompt.move_cursor((0, len(prompt.text)))
                return
        self.screen.focus_next()

    def check_action(self, action, parameters):
        if action in {"send_prompt", "newline"}:
            return not self.step and self.screen is self.screen_stack[0] and self.query_one("#prompt").has_focus
        return True

    def action_newline(self):
        self.query_one("#prompt", TextArea).insert("\n")

    def action_send_prompt(self):
        if not self.step and self.query_one("#prompt").has_focus:
            self.send_prompt()

    def send_prompt(self):
        if self.step:
            return
        prompt = self.query_one("#prompt", TextArea)
        command = prompt.text.strip()
        if not command:
            return
        if self.busy:
            self.notify("A command is running. Ctrl+C interrupts it.", severity="warning")
            return
        if len(command) > 8000:
            self.notify("Instructions are limited to 8,000 characters.", severity="warning")
            return
        if not command.startswith("/"):
            try:
                ip_address(command)
            except ValueError:
                if self.preview or self.prompt_route == "commands":
                    self.notify("Use a /command or choose a live Agent & model to send this draft.")
                    return
                if self.prompt_route == "provider" and not self.config.model:
                    self.notify("Enter a model using Agent & model or /model NAME.")
                    return
        self.inputs.append(command)
        self.inputs = self.inputs[-100:]
        self.history_position = len(self.inputs)
        prompt.clear()
        prompt.focus()
        self.busy = True
        self.chrome()
        self.run_worker(self.submit(command), group="foreground", exit_on_error=False)

    def action_history(self, direction):
        if self.step or not self.query_one("#prompt").has_focus:
            return
        self.history_position = max(0, min(len(self.inputs), self.history_position + direction))
        prompt = self.query_one("#prompt", TextArea)
        prompt.load_text(self.inputs[self.history_position] if self.history_position < len(self.inputs) else "")
        lines = prompt.text.split("\n")
        prompt.move_cursor((len(lines) - 1, len(lines[-1])))

    def action_interrupt(self):
        if self.busy:
            self.workers.cancel_group(self, "foreground")
            return
        if self.step:
            self.exit()
        else:
            self.query_one("#prompt", TextArea).clear()

    def action_escape_panel(self):
        if self.step and not self.setup_waiting:
            self.open_console()
        elif not self.step:
            self.query_one("#prompt").focus()

    def action_palette(self):
        if not self.step:
            self.push_screen(Palette("Command palette", [(f"/{n}", d) for n, d in COMMANDS.items()]), self.fill_command)

    def fill_command(self, value):
        if value:
            prompt = self.query_one("#prompt", TextArea)
            prompt.load_text(value + " ")
            prompt.move_cursor((0, len(prompt.text)))
            prompt.focus()

    def action_navigate(self):
        if not self.step:
            self.push_screen(Palette("Navigate workspace", [(n, title) for n, title in NAV]), self.select_section)

    def action_logs(self):
        self.select_section("logs")

    def action_games(self):
        self.select_section("games")

    def action_diagnostics(self):
        self.select_section("diagnose")

    def action_theme(self):
        if not self.step:
            self.push_screen(Palette("Tiramisu themes", [(k, f"Tiramisu {k.title()}") for k in THEMES]), self.set_theme)

    def action_sidebar(self):
        self.config.sidebar = not self.config.sidebar
        self.persist()
        self.layout()
        if self.query_one("#nav").display:
            self.query_one("#nav").focus()

    def action_help(self):
        self.select_section("help")

    @on(OptionList.OptionSelected, "#nav")
    def choose_nav(self, event):
        self.select_section(NAV[event.option_index][0])

    def select_section(self, page):
        if not page or self.step or self.busy:
            return
        if page in {"launch", "build"}:
            self.page = page
            self.layout()
            self.feed.clear()
            if page == "launch":
                self.announce("Launch Manager", "Use /games to select an installed title. /launch TITLE submits an Xbox launch request after review.")
            else:
                self.announce("Builds", "/build packages the UWP host. /test runs Tiramisu's compatibility suite. Both require Execute and review.")
                self.announce("Recent activity", list(self.task_log))
            return
        self.run_worker(self.submit("/" + page), group="foreground", exit_on_error=False)

    def set_theme(self, name):
        if name:
            self.apply_theme(name)
            self.persist()


    async def review(self, title, body):
        return await self.push_screen_wait(Review(title, clean(body)))


    def tune(self, args):
        field, *rest = args
        value = " ".join(rest)
        options = {
            "mode": {"observe", "assist", "execute"},
            "border": {"round", "solid", "double", "ascii"}, "density": {"normal", "compact"},
            "colors": {"auto", "16", "256", "truecolor"},
        }
        if field in options and value in options[field]:
            setattr(self.config, field, value)
        elif field in {"sidebar", "context", "motion"} and value in {"on", "off"}:
            setattr(self.config, field, value == "on")
        elif field == "refresh" and value.isdigit() and 2 <= int(value) <= 60:
            self.config.refresh = int(value)
            self.refresh_timer.stop()
            self.refresh_timer = self.set_interval(self.config.refresh, self.refresh_status)
        elif field == "workspace" and Path(value).expanduser().is_dir():
            self.config.workspace = str(Path(value).expanduser().resolve())
        elif field == "accent" and (value == "default" or re.fullmatch(r"#[0-9a-fA-F]{6}", value)):
            self.config.accent = "" if value == "default" else value
        elif field == "key" and len(rest) == 2 and re.fullmatch(r"(?:ctrl\+[a-z]|f(?:[1-9]|1[0-2]))", rest[0]):
            from .settings import KEYS
            if rest[1] not in KEYS.values() or rest[0] in {"ctrl+c", "ctrl+j"}:
                raise ValueError("Choose a configurable action and an unreserved key")
            self.config.keymap[rest[0]] = rest[1]
            self.bind(rest[0], rest[1], show=False)
        else:
            raise ValueError("Unknown or invalid preference. Use /settings to inspect preference names.")
        self.persist()
        self.query_one("#prompt", TextArea).cursor_blink = self.config.motion
        self.apply_theme(self.config.theme)
        self.layout()
        self.announce("Preference saved", f"{field} = {value}")
