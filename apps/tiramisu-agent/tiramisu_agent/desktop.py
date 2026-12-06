"""Graphical host interface for the Tiramisu terminal controller."""
from __future__ import annotations

import asyncio
import io
import json
from pathlib import Path
import subprocess
import tkinter as tk
from tkinter import filedialog, simpledialog, ttk

from PIL import Image, ImageTk
from rich.console import Console as RichConsole

from .clients import discover, open_client, register
from .artwork import reference_image
from .commands import COMMANDS, NAV
from .controller import AgentController
from .engine import EngineError, clean, endpoint, setup_address
from .settings import THEMES

BG, SURFACE, FG, MUTED, ACCENT, LINE, GREEN, WARN, _ = THEMES["midnight"]
OUTPUT_SIZE = 24000


class CanvasFeed:
    """Adapt Rich output from the shared controller to the desktop's text pane."""
    def __init__(self, desktop):
        self.desktop = desktop

    def clear(self):
        self.desktop.output = ""
        self.desktop.render_output()

    def write(self, renderable):
        if isinstance(renderable, str) or hasattr(renderable, "plain"):
            value = renderable if isinstance(renderable, str) else renderable.plain
        else:
            stream = io.StringIO()
            RichConsole(file=stream, width=114, color_system=None).print(renderable)
            value = stream.getvalue().rstrip()
        self.desktop.output = (self.desktop.output + value + "\n")[-OUTPUT_SIZE:]
        self.desktop.render_output()


class DesktopConsole(AgentController):
    def __init__(self, config, *, preview=False, setup=False, reference=None, root=None):
        self.root = tk.Tk() if root is None else root
        self.root.title("Tiramisu Agent")
        self.root.configure(background=BG)
        self.root.minsize(640, 360)
        self.initialize_controller(config, preview=preview, setup=setup, transient=False)
        self.reference = reference
        width, height = reference_image(self.screen_name).size if self.reference else (1280, 720)
        self.root.geometry(f"{width}x{height}")
        saved = config.engine if config.transport == "legacy" else ""
        try:
            saved = setup_address(saved, "legacy")
        except EngineError:
            pass
        self.address = tk.StringVar(value=saved)
        self.command_text = tk.StringVar()
        self.setup_status = ""
        self.output = ""
        self.feed = CanvasFeed(self)
        self.clients = {}
        self.agents = []
        self.registration = None
        self.provider_note = ""
        self.selected = 0
        self.agent_offset = 0
        self.focus_index = -1
        self.actions = []
        self.task = None
        self.connection = None
        self.status_task = None
        self.closed = False
        self.status_poll = None
        self.loop = asyncio.new_event_loop()
        self.canvas = tk.Canvas(self.root, highlightthickness=0, background=BG, takefocus=True)
        self.canvas.pack(fill=tk.BOTH, expand=True)
        self.canvas.bind("<Configure>", self.resize)
        self.canvas.bind("<Button-1>", self.click)
        self.canvas.bind("<Motion>", self.move)
        for pattern in ("<MouseWheel>", "<Button-4>", "<Button-5>"):
            self.canvas.bind(pattern, self.scroll_agents)
        self.root.bind("<KeyPress>", self.key)
        self.root.bind("<Control-k>", lambda event: self.open_commands())
        self.root.bind("<Control-p>", lambda event: self.open_commands())
        self.root.bind("<Control-c>", lambda event: self.cancel())
        self.root.protocol("WM_DELETE_WINDOW", self.exit)
        self.resize_job = None
        self.geometry = (1, 0, 0)
        self.frame_photo = None
        self.frame_key = None
        self.widget = None
        self.output_widget = None
        self.output_window = None
        if not self.reference:
            self.refresh_status()
            self.root.after(15, self.pump)
        self.canvas.focus_set()

    @property
    def colors(self):
        return THEMES.get(self.config.theme, THEMES["midnight"])

    @property
    def screen_name(self):
        return self.reference or {1: "connect", 2: "provider"}.get(self.step, "console")

    def pump(self):
        if self.closed:
            return
        self.loop.call_soon(self.loop.stop)
        self.loop.run_forever()
        self.root.after(15, self.pump)

    def run(self):
        try:
            self.root.mainloop()
        finally:
            pending = asyncio.all_tasks(self.loop)
            for task in pending:
                task.cancel()
            if pending:
                self.loop.run_until_complete(asyncio.gather(*pending, return_exceptions=True))
            self.loop.close()

    def exit(self):
        self.closed = True
        self.root.destroy()

    def cancel(self):
        if self.task and not self.task.done():
            self.task.cancel()
        elif self.connection and not self.connection.done():
            self.connection.cancel()
            self.setup_status = "Connection canceled"
            self.redraw()
        return "break"

    def heading(self):
        return dict(NAV).get(self.page, self.page.replace("-", " ").title())

    def layout(self):
        if self.step == 1 and self.config.engine and self.config.transport == self.setup_transport:
            self.address.set(setup_address(self.config.engine, self.setup_transport))
        if self.step == 2 and not self.agents:
            self.rescan()
        if self.step == 0:
            self.render_output()
        self.redraw()

    def chrome(self):
        self.redraw()

    def home(self):
        self.feed.clear()
        for item in self.messages:
            self.announce("› You" if item["role"] == "user" else "✦ Tiramisu", item["content"])
        self.redraw()

    def announce(self, label, payload=None):
        self.feed.write(label)
        if payload is not None:
            value = payload if isinstance(payload, str) else json.dumps(payload, indent=2, ensure_ascii=False)
            self.feed.write(clean(value))

    def apply_theme(self, name):
        self.config.theme = name
        self.redraw()
        self.render_output()

    def set_theme(self, name):
        self.apply_theme(name)
        self.persist()

    def persist(self):
        if not self.transient:
            self.config.save()

    def tune(self, args):
        if len(args) != 2 or args[0] != "mode" or args[1] not in {"observe", "assist", "execute"}:
            raise ValueError("Use /settings mode observe|assist|execute. Other preferences are available in terminal mode.")
        self.config.mode = args[1]
        self.persist()
        self.announce(f"Mode set to {args[1]}")

    def resize(self, _event):
        if self.resize_job is not None:
            self.root.after_cancel(self.resize_job)
        self.resize_job = self.root.after_idle(self.draw)

    def redraw(self):
        if not self.closed and self.resize_job is None:
            self.resize_job = self.root.after_idle(self.draw)

    def point(self, x, y):
        scale, dx, dy = self.geometry
        return dx + x * scale, dy + y * scale

    def rect(self, x1, y1, x2, y2, color=BG, *, outline=""):
        self.canvas.create_rectangle(*self.point(x1, y1), *self.point(x2, y2), fill=color,
                                     outline=outline, tags="overlay")

    def label(self, x, y, value, *, size=16, color=None, anchor=tk.W, bold=False, mono=False):
        pixels = max(8, round(size * self.geometry[0]))
        family = "TkFixedFont" if mono else "TkDefaultFont"
        self.canvas.create_text(*self.point(x, y), text=value, anchor=anchor, fill=color or self.colors[2],
                                font=(family, -pixels, "bold" if bold else "normal"), tags="overlay")

    def action(self, box, callback):
        self.actions.append((box, callback))

    def button(self, box, caption, callback, primary=False):
        bg, surface, fg, _, accent, line, *_ = self.colors
        x1, y1, x2, y2 = box
        self.rounded(*box, 6, accent if primary else surface, accent if primary else line)
        self.label((x1+x2)/2, (y1+y2)/2, caption, size=16, color=bg if primary else fg,
                   anchor=tk.CENTER, bold=True)
        self.action(box, callback)

    def draw(self):
        self.resize_job = None
        if self.closed:
            return
        frame = reference_image(self.screen_name) if self.reference else None
        design_w, design_h = frame.size if frame else (1280, 720)
        width, height = self.canvas.winfo_width(), self.canvas.winfo_height()
        scale = min(width / design_w, height / design_h)
        w, h = max(1, round(design_w * scale)), max(1, round(design_h * scale))
        dx, dy = (width - w) // 2, (height - h) // 2
        self.geometry = (scale, dx, dy)
        self.canvas.delete("overlay")
        self.actions.clear()
        if frame:
            key = (self.screen_name, w, h)
            if self.frame_key != key:
                artwork = frame if (w, h) == frame.size else frame.resize((w, h), Image.Resampling.LANCZOS)
                self.frame_photo = ImageTk.PhotoImage(artwork, master=self.root)
                self.canvas.delete("artwork")
                self.canvas.create_image(dx, dy, anchor=tk.NW, image=self.frame_photo, tags="artwork")
                self.frame_key = key
            else:
                self.canvas.coords("artwork", dx, dy)
            return
        bg, _, fg, muted, accent, line, success, warn, _ = self.colors
        self.canvas.configure(background=bg)
        self.rect(40, 78, 1240, 79, color=line)
        self.label(48, 43, "▰  Tiramisu Agent", size=21, color=accent, bold=True)
        status = "Offline preview" if self.preview else "Xbox connected" if self.live else "Xbox disconnected"
        self.label(1228, 43, status, size=14, color=warn if self.preview else success if self.live else muted,
                   anchor=tk.E, mono=True)
        if self.screen_name == "connect":
            self.draw_connect()
        elif self.screen_name == "provider":
            self.draw_provider()
        else:
            self.draw_console()
        if 0 <= self.focus_index < len(self.actions):
            self.rect(*self.actions[self.focus_index][0], color="", outline=accent)
        self.place_widgets()

    def draw_connect(self):
        _, surface, fg, muted, accent, line, *_ = self.colors
        self.label(250, 217, "Connect your Xbox", size=44, bold=True)
        self.label(250, 272, "Use the IP address shown in Tiramisu’s Tools tab.", size=18, color=muted)
        self.label(250, 421, "Gateway address" if self.setup_transport == "gateway" else "Xbox IP address",
                   color=muted)
        box = (250, 451, 1038, 512)
        self.rounded(*box, 7, surface, line)
        if not self.widget:
            self.label(274, 482, self.address.get()[:72] or
                       ("https://gateway.example" if self.setup_transport == "gateway" else "192.168.1.100"),
                       color=fg if self.address.get() else muted, mono=True, size=19)
        self.action(box, lambda: self.edit("address"))
        self.button((250, 548, 490, 600), "Connect", self.connect, primary=True)
        self.button((504, 548, 725, 600), "Advanced setup", self.advanced)
        self.button((739, 548, 900, 600), "Skip", self.finish_setup)
        if self.setup_status:
            self.label(250, 635, self.setup_status[:105], color=accent, size=15)

    def rounded(self, x1, y1, x2, y2, radius, fill, outline):
        points = [(x1+radius,y1),(x2-radius,y1),(x2,y1),(x2,y1+radius),
                  (x2,y2-radius),(x2,y2),(x2-radius,y2),(x1+radius,y2),
                  (x1,y2),(x1,y2-radius),(x1,y1+radius),(x1,y1)]
        coords = [v for p in points for v in self.point(*p)]
        self.canvas.create_polygon(coords, smooth=True, splinesteps=16, fill=fill,
                                   outline=outline, width=max(1,self.geometry[0]), tags="overlay")

    def scroll_agents(self, event):
        if self.step == 2:
            up = getattr(event, "num", 0) == 4 or getattr(event, "delta", 0) > 0
            self.select_agent(self.selected + (-1 if up else 1))
            return "break"

    def draw_provider(self):
        _, surface, fg, muted, accent, line, *_ = self.colors
        self.label(96, 151, "Choose an agent", size=38, bold=True)
        self.label(96, 198, f"{len(self.clients)} installed agents", color=muted)
        for row, (name, path, icon, kind) in enumerate(self.agents[self.agent_offset:self.agent_offset + 3]):
            index = self.agent_offset + row
            y = 237 + 84 * row
            active = index == self.selected
            box = (96, y, 1184, y + 72)
            self.rounded(*box, 7, surface, accent if active else line)
            self.label(132, y + 35, icon, size=19, color=accent)
            self.label(176, y + 23, name, size=18, bold=active)
            self.label(176, y + 49, path if len(path) <= 85 else "…" + path[-84:], size=13, color=muted, mono=True)
            self.label(1153, y + 35, "Selected" if active else ("Installed" if kind == "external" else "Built in"),
                       size=13, color=accent if active else muted, anchor=tk.E)
            self.action(box, lambda i=index: self.select_agent(i))
        self.label(96, 521, self.provider_note or "Use the arrow keys to browse.", size=14, color=muted)
        if self.agents:
            self.label(995, 522, f"{self.selected + 1} / {len(self.agents)}", color=muted, anchor=tk.E, mono=True)
        self.button((1016, 501, 1082, 544), "↑", lambda: self.select_agent(self.selected - 1))
        self.button((1092, 501, 1158, 544), "↓", lambda: self.select_agent(self.selected + 1))
        self.button((96, 576, 362, 626), "Use selected agent", self.use_agent, primary=True)
        self.button((376, 576, 520, 626), "Rescan", self.rescan)
        self.button((534, 576, 718, 626), "Manual setup", self.manual_options)

    def show_connection(self):
        self.step = 1
        self.focus_index = -1
        self.redraw()

    def show_agent_picker(self):
        self.step = 2
        self.focus_index = -1
        self.rescan()

    def draw_console(self):
        _, surface, fg, muted, accent, line, *_ = self.colors
        self.button((62, 102, 160, 146), "Xbox", self.show_connection)
        self.button((172, 102, 348, 146), "Agent & model", self.show_agent_picker)
        self.button((1068, 102, 1218, 146), "Commands", self.open_commands)
        self.label(63, 195, self.heading(), size=33, bold=True)
        workspace = Path(self.config.workspace).resolve().name or "default"
        self.label(1219, 195, workspace[:40], color=muted, size=14, anchor=tk.E, mono=True)
        self.rect(63, 222, 1218, 223, color=line)
        if not self.output:
            for row, name in enumerate(("analyze", "diagnose", "status", "config")):
                y = 250 + row * 61
                self.label(76, y + 20, f"/{name}", size=16, color=accent, mono=True)
                self.label(255, y + 20, COMMANDS[name], size=15, color=muted)
                self.rect(63, y + 45, 1218, y + 46, color=line)
                self.action((63, y, 1218, y + 46), lambda n=name: self.suggest(n))
        self.label(63, 560, self.prompt_destination, size=14, color=muted)
        box = (63, 583, 1092, 645)
        self.rounded(*box, 7, surface, line)
        if not self.widget:
            self.label(82, 614, self.command_text.get()[:90] or "Write a prompt or /command", color=muted)
        self.action(box, lambda: self.edit("command"))
        self.button((1103, 583, 1218, 645), "Working…" if self.busy else "Run", self.submit_command, primary=True)
        self.label(64, 677, "Enter sends   ·   Ctrl+K commands   ·   Esc clears focus", size=13, color=muted)

    def rebuild_widget(self, role):
        self.destroy_widget()
        variable = self.address if role == "address" else self.command_text
        self.widget = tk.Entry(self.canvas, textvariable=variable, background=self.colors[1],
                               foreground=self.colors[2], insertbackground=self.colors[4], borderwidth=0,
                               highlightthickness=0, selectbackground=self.colors[5])
        self.widget.role = role
        self.widget_id = self.canvas.create_window(0, 0, anchor=tk.NW, window=self.widget)
        self.widget.bind("<Return>", lambda event: self.connect() if role == "address" else self.submit_command())
        self.widget.bind("<KP_Enter>", lambda event: self.connect() if role == "address" else self.submit_command())
        self.widget.bind("<Escape>", lambda event: self.leave_widget())
        self.widget.bind("<Tab>", self.key)
        self.widget.bind("<Shift-Tab>", self.key)
        self.widget.focus_set()

    def edit(self, role):
        if not self.widget or self.widget.role != role:
            self.rebuild_widget(role)
        self.place_widgets()
        self.widget.icursor(tk.END)
        self.widget.focus_set()
        return "break"

    def destroy_widget(self):
        if self.widget is not None:
            self.canvas.delete(self.widget_id)
            self.widget.destroy()
            self.widget = None

    def leave_widget(self):
        self.destroy_widget()
        self.canvas.focus_set()
        return "break"

    def place_widgets(self):
        scale = self.geometry[0]
        role = "address" if self.step == 1 else "command" if self.step == 0 else None
        if self.widget and self.widget.role != role:
            self.destroy_widget()
        if self.widget:
            x, y, width, height = (273, 463, 737, 38) if role == "address" else (82, 596, 989, 36)
            self.widget.configure(background=self.colors[1], foreground=self.colors[2],
                                  insertbackground=self.colors[4], font=("TkFixedFont", -max(9, round(18 * scale))))
            self.canvas.coords(self.widget_id, *self.point(x, y))
            self.canvas.itemconfigure(self.widget_id, width=round(width * scale), height=round(height * scale))
            self.canvas.tag_raise(self.widget_id)
        if self.output_widget:
            if self.step or not self.output:
                self.canvas.itemconfigure(self.output_window, state=tk.HIDDEN)
            else:
                self.output_widget.configure(background=self.colors[0], foreground=self.colors[2],
                                             font=("TkFixedFont", -max(8, round(15 * scale))))
                self.canvas.coords(self.output_window, *self.point(63, 233))
                self.canvas.itemconfigure(self.output_window, state=tk.NORMAL, width=round(1159 * scale),
                                          height=round(302 * scale))
                self.canvas.tag_raise(self.output_window)

    def render_output(self):
        if self.output and self.output_widget is None:
            self.output_widget = tk.Text(self.canvas, background=BG, foreground=FG,
                                         borderwidth=0, highlightthickness=0, wrap=tk.WORD,
                                         padx=7, pady=3, state=tk.DISABLED, takefocus=True)
            self.output_window = self.canvas.create_window(0, 0, anchor=tk.NW, window=self.output_widget)
        if self.output_widget:
            self.output_widget.configure(state=tk.NORMAL)
            self.output_widget.delete("1.0", tk.END)
            self.output_widget.insert(tk.END, self.output)
            self.output_widget.configure(state=tk.DISABLED)
            self.output_widget.see(tk.END)
        self.place_widgets()

    def local_point(self, event):
        scale, dx, dy = self.geometry
        return ((event.x - dx) / scale, (event.y - dy) / scale)

    def action_at(self, event):
        x, y = self.local_point(event)
        return next((i for i, ((x1, y1, x2, y2), _) in enumerate(self.actions)
                     if x1 <= x <= x2 and y1 <= y <= y2), None)

    def click(self, event):
        index = self.action_at(event)
        if index is not None:
            self.focus_index = -1
            self.actions[index][1]()
            self.redraw()

    def move(self, event):
        self.canvas.configure(cursor="hand2" if self.action_at(event) is not None else "")

    def key(self, event):
        if self.reference or event.state & 0x4:
            return
        if event.keysym == "Escape" and self.step == 2:
            self.step = 1
            self.focus_index = -1
            self.redraw()
            return "break"
        if event.keysym in {"Tab", "ISO_Left_Tab"} and self.actions:
            delta = -1 if event.keysym == "ISO_Left_Tab" or event.state & 1 else 1
            self.focus_index = (self.focus_index + delta) % len(self.actions)
            self.canvas.focus_set()
            self.redraw()
            return "break"
        if event.widget is self.widget or event.widget is self.output_widget:
            return
        if event.keysym == "Return" and 0 <= self.focus_index < len(self.actions):
            self.actions[self.focus_index][1]()
            return "break"
        if self.step == 2 and event.keysym in {"Up", "Down"}:
            self.select_agent(self.selected + (1 if event.keysym == "Down" else -1))
            return "break"
        if event.keysym in {"Return", "KP_Enter"} and self.step == 1:
            return self.connect()
        if event.keysym == "Return" and self.step == 2:
            return self.use_agent()
        if event.char and event.char.isprintable() and self.step != 2:
            self.edit("address" if self.step == 1 else "command")
            if self.step == 1:
                self.widget.delete(0, tk.END)
            self.widget.insert(tk.END, event.char)
            return "break"

    def rescan(self):
        self.clients = {c.name: c for c in discover(self.config.custom_clients)}
        detected = [(c.name, str(c.path), c.icon, "external") for c in self.clients.values()]
        self.agents = detected + [("OpenAI-compatible provider", "Configure an inference endpoint", "✧", "compatible"),
                                  ("Local Ollama", "Use a local model with the built-in tools", "◎", "ollama"),
                                  ("Skip provider setup", "Continue to the Tiramisu console", "→", "skip")]
        self.select_agent(min(self.selected, len(self.agents) - 1))

    def select_agent(self, index):
        if self.agents:
            self.selected = max(0, min(index, len(self.agents) - 1))
            self.agent_offset = min(max(self.agent_offset, self.selected - 2), self.selected)
        self.redraw()

    def use_agent(self):
        if not self.agents:
            return "break"
        name, _, _, kind = self.agents[self.selected]
        if kind == "external":
            if self.preview:
                self.dialog(name, "Open the live picker to register a client.")
            elif not self.registration or self.registration.done():
                self.provider_note = f"Checking MCP for {name}…"
                self.redraw()
                self.registration = self.loop.create_task(self.register_client(self.clients[name]))
        elif kind in {"compatible", "ollama"}:
            self.manual(kind)
        else:
            self.finish_setup()
        return "break"

    async def register_client(self, client):
        try:
            installed, detail = await asyncio.to_thread(register, client, self.config.workspace)
        except (ValueError, OSError, subprocess.SubprocessError) as exc:
            self.provider_note = "Registration needs attention"
            self.dialog(client.name, str(exc))
        else:
            self.provider_note = f"{client.name}  ·  " + ("MCP registered" if installed else "Manual MCP setup")
            window = self.dialog(client.name, detail)
            if installed:
                def launch():
                    try:
                        open_client(client, self.config.workspace)
                    except (OSError, ValueError) as exc:
                        self.dialog(client.name, str(exc))
                        return
                    window.destroy()
                    self.finish_setup()
                ttk.Button(window, text=f"Open {client.name}", command=launch).pack(pady=8)
        self.redraw()

    def manual_options(self):
        window = tk.Toplevel(self.root, background=BG)
        window.title("Manual Setup")
        window.transient(self.root)
        def custom():
            window.destroy()
            path = filedialog.askopenfilename(title="Choose a coding agent executable", parent=self.root)
            if not path:
                return
            import os
            if not os.access(path, os.X_OK):
                self.dialog("Custom agent", "Choose an executable file.")
                return
            name = simpledialog.askstring("Custom agent", "Display name", initialvalue=Path(path).stem, parent=self.root)
            if name and name.strip():
                self.config.custom_clients[name.strip()] = path
                self.persist()
                self.rescan()
                for i, item in enumerate(self.agents):
                    if item[1] == path:
                        self.select_agent(i)
                        break
        ttk.Button(window, text="Add a local coding agent…", command=custom).pack(fill=tk.X, padx=18, pady=9)
        ttk.Button(window, text="Configure inference provider…",
                   command=lambda: (window.destroy(), self.manual())).pack(fill=tk.X, padx=18, pady=9)


    def manual(self, kind="compatible"):
        default = "http://127.0.0.1:11434/v1" if kind == "ollama" else self.config.provider_url
        target = simpledialog.askstring("Manual Setup", "Inference endpoint",
                                       initialvalue=default, parent=self.root)
        if target is None:
            return
        try:
            provider_url = endpoint(target, secure=True)
        except (ValueError, EngineError) as exc:
            self.dialog("Provider setup", str(exc))
            return
        model = simpledialog.askstring("Manual Setup", "Model name", initialvalue=self.config.model, parent=self.root)
        if model is not None:
            self.select_provider(kind)
            self.config.provider_url = provider_url
            self.config.model = model.strip()
            self.finish_setup()

    def finish_setup(self):
        self.persist()
        self.step = 0
        self.focus_index = -1
        self.home()
        self.canvas.focus_set()

    def advanced(self):
        target = simpledialog.askstring("Advanced Setup", "Authenticated gateway endpoint",
                                        initialvalue="http://127.0.0.1:8791", parent=self.root)
        if target is not None:
            self.setup_transport = "gateway"
            self.address.set(target)
            self.connect()

    def connect(self):
        if not self.connection or self.connection.done():
            self.connection = self.loop.create_task(self.connect_async())
        return "break"

    async def connect_async(self):
        self.setup_status = "Checking console status…"
        self.redraw()
        try:
            value = self.address.get()
            await self.connect_engine(value, self.setup_transport)
        except (ValueError, EngineError) as exc:
            self.setup_status = str(exc)
        else:
            self.setup_status = ""
            self.step = 2
            self.focus_index = -1
            self.rescan()
            self.leave_widget()
        self.redraw()

    def refresh_status(self):
        if self.status_poll:
            self.root.after_cancel(self.status_poll)
        self.status_poll = self.root.after(max(2000, min(self.config.refresh, 60) * 1000), self.refresh_status)
        if (self.config.engine or self.preview) and (not self.status_task or self.status_task.done()):
            self.status_task = self.loop.create_task(self.poll_engine(self.engine))

    async def poll_engine(self, engine):
        try:
            result = await asyncio.to_thread(engine.call, "status")
        except (ValueError, EngineError):
            result = None
        if engine is self.engine and result != self.live:
            self.live = result
            self.redraw()

    def suggest(self, name):
        self.command_text.set("/" + name + " ")
        self.edit("command")

    def submit_command(self):
        value = self.command_text.get().strip()
        if not value:
            return "break"
        if self.task and not self.task.done():
            return "break"
        if len(value) > 8000:
            self.announce("Instructions are limited to 8,000 characters.")
            return "break"
        self.command_text.set("")
        self.leave_widget()
        self.task = self.loop.create_task(self.submit(value))
        return "break"

    def action_theme(self):
        name = simpledialog.askstring("Theme", "Choose " + ", ".join(THEMES), parent=self.root)
        if name in THEMES:
            self.set_theme(name)

    def action_palette(self):
        return self.open_commands()

    def open_commands(self):
        if self.reference:
            return "break"
        window = tk.Toplevel(self.root, background=BG)
        window.title("Tiramisu Commands")
        window.transient(self.root)
        commands = tk.Listbox(window, width=83, height=16, font=("DejaVu Sans Mono", 11),
                              background=BG, foreground=FG, selectbackground="#52345b")
        commands.pack(fill=tk.BOTH, expand=True, padx=12, pady=12)
        for command, description in COMMANDS.items():
            commands.insert(tk.END, f"/{command:<14}  {description}")
        commands.selection_set(0)
        commands.focus_set()
        def choose(_event):
            selected = commands.curselection()
            if selected:
                window.destroy()
                self.step = 0
                self.suggest(list(COMMANDS)[selected[0]])
                self.redraw()
        commands.bind("<Return>", choose)
        commands.bind("<Double-Button-1>", choose)
        window.bind("<Escape>", lambda event: window.destroy())
        return "break"

    def dialog(self, heading, body, *, approve=None):
        window = tk.Toplevel(self.root, background=BG)
        window.title(heading)
        window.transient(self.root)
        window.grab_set()
        text = tk.Text(window, width=84, height=13, wrap=tk.WORD, background=BG, foreground=FG,
                       font=("DejaVu Sans Mono", 11), padx=12, pady=12)
        text.pack(fill=tk.BOTH, expand=True)
        text.insert("1.0", clean(body))
        text.configure(state=tk.DISABLED)
        controls = ttk.Frame(window)
        controls.pack(fill=tk.X, padx=12, pady=10)
        def close(answer=False):
            if approve is not None and not approve.done():
                approve.set_result(answer)
            window.destroy()
        button = ttk.Button(controls, text="Cancel" if approve is not None else "Close", command=close)
        button.pack(side=tk.RIGHT)
        button.focus_set()
        if approve is not None:
            ttk.Button(controls, text="Approve", command=lambda: close(True)).pack(side=tk.RIGHT, padx=8)
        window.protocol("WM_DELETE_WINDOW", close)
        window.bind("<Escape>", lambda event: close())
        return window

    async def review(self, title, body):
        result = self.loop.create_future()
        window = self.dialog(title, body, approve=result)
        try:
            return await result
        finally:
            if not self.closed and window.winfo_exists():
                window.destroy()
