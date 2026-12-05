"""Pixel-based host interface for the three supplied Tiramisu mockups."""
from __future__ import annotations

import asyncio
import io
from functools import lru_cache
import json
from pathlib import Path
import subprocess
import sys
import tkinter as tk
from tkinter import filedialog, simpledialog, ttk

from PIL import Image, ImageDraw, ImageFont, ImageTk
from rich.console import Console as RichConsole

from .clients import discover, open_client, register
from .artwork import reference_image
from .commands import COMMANDS, NAV
from .controller import AgentController
from .engine import EngineError, clean, endpoint, setup_address
from .settings import THEMES

BG = "#0c0810"
FG = "#eee7f0"
MUTED = "#b5aab9"
LAVENDER = "#e8abef"
GREEN = "#6af48d"
FOCUS = "#ddace7"

OUTPUT_SIZE = 24000


@lru_cache(maxsize=40)
def overlay_font(pixels, bold):
    fonts = ["DejaVuSansMono-Bold.ttf" if bold else "DejaVuSansMono.ttf"]
    if sys.platform == "win32":
        fonts += [r"C:\Windows\Fonts\consolab.ttf" if bold else r"C:\Windows\Fonts\consola.ttf"]
    elif sys.platform == "darwin":
        fonts += ["/System/Library/Fonts/Menlo.ttc"]
    for font in fonts:
        try:
            return ImageFont.truetype(font, pixels)
        except OSError:
            continue
    return ImageFont.load_default(size=pixels)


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
        width, height = reference_image(self.screen_name).size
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
        self.overlay_photos = []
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

    def label(self, x, y, value, *, size=16, color=FG, anchor=tk.W, bold=False):
        pixels = max(8, round(size * self.geometry[0]))
        font = overlay_font(pixels, bold)
        left, top, right, bottom = font.getbbox(value)
        if right <= left or bottom <= top:
            return
        image = Image.new("RGBA", (right - left, bottom - top))
        ImageDraw.Draw(image).text((-left, -top), value, font=font, fill=color)
        photo = ImageTk.PhotoImage(image, master=self.root)
        self.overlay_photos.append(photo)
        self.canvas.create_image(*self.point(x, y), image=photo, anchor=anchor, tags="overlay")

    def artwork_patch(self, box, x, y, width=None, height=None):
        """Composite original pixels for row chrome and badges at the current scale."""
        tile = reference_image(self.screen_name).crop(box)
        scale = self.geometry[0]
        size = (max(1, round((width or tile.width) * scale)), max(1, round((height or tile.height) * scale)))
        if tile.size != size:
            tile = tile.resize(size, Image.Resampling.LANCZOS)
        photo = ImageTk.PhotoImage(tile, master=self.root)
        self.overlay_photos.append(photo)
        self.canvas.create_image(*self.point(x, y), image=photo, anchor=tk.NW, tags="overlay")

    def action(self, box, callback):
        self.actions.append((box, callback))

    def draw(self):
        self.resize_job = None
        if self.closed:
            return
        frame = reference_image(self.screen_name)
        width, height = self.canvas.winfo_width(), self.canvas.winfo_height()
        # The two setup frames are two pixels shorter than the console frame.
        # Keep native artwork on the pixel grid when switching between them.
        if self.frame_key and self.frame_key[0] != self.screen_name:
            previous = reference_image(self.frame_key[0])
            if (width, height) == previous.size and frame.size != previous.size:
                self.root.geometry(f"{frame.width}x{frame.height}")
        scale = min(width / frame.width, height / frame.height)
        w, h = max(1, round(frame.width * scale)), max(1, round(frame.height * scale))
        dx, dy = (width - w) // 2, (height - h) // 2
        self.geometry = (scale, dx, dy)
        key = (self.screen_name, w, h)
        if self.frame_key != key:
            # Keep the uploaded pixels unchanged at their native dimensions.
            image = frame if (w, h) == frame.size else frame.resize((w, h), Image.Resampling.LANCZOS)
            self.frame_photo = ImageTk.PhotoImage(image, master=self.root)
            self.canvas.delete("artwork")
            self.canvas.create_image(dx, dy, anchor=tk.NW, image=self.frame_photo, tags="artwork")
            self.frame_key = key
        else:
            self.canvas.coords("artwork", dx, dy)
        self.canvas.tag_lower("artwork")
        self.canvas.delete("overlay")
        self.overlay_photos.clear()
        self.actions.clear()
        if self.reference:
            return
        if self.screen_name == "connect":
            self.draw_connect()
        elif self.screen_name == "provider":
            self.draw_provider()
        else:
            self.draw_console()
        if 0 <= self.focus_index < len(self.actions):
            self.rect(*self.actions[self.focus_index][0], color="", outline=FOCUS)
        self.place_widgets()

    def draw_connect(self):
        if self.address.get() and not self.widget:
            self.rect(304, 472, 1038, 505, "#110c17")
            self.label(312, 488, self.address.get()[:62], size=18)
        elif self.setup_transport == "gateway":
            self.rect(250, 473, 1038, 504, "#130d19")
            self.label(312, 488, "Enter the authenticated gateway URL", color=MUTED)
        if self.setup_status:
            self.rect(95, 624, 1185, 653)
            self.label(640, 639, self.setup_status[:122], anchor=tk.CENTER, color=LAVENDER, size=14)
        self.action((226, 458, 1054, 518), lambda: self.edit("address"))
        self.action((310, 552, 665, 610), self.connect)
        self.action((693, 552, 970, 610), self.advanced)
        if self.preview:
            self.rect(1058, 646, 1245, 666)
            self.label(1239, 656, "OFFLINE PREVIEW", anchor=tk.E, color=LAVENDER, size=13)

    def engine_badge(self, provider=False):
        if self.preview:
            caption, color = "offline preview", LAVENDER
        elif self.live is None:
            caption, color = "console disconnected" if provider else "engine disconnected", MUTED
        else:
            caption, color = ("console connected" if provider else "engine online"), GREEN
        if self.live is not None and not self.preview:
            return
        self.rect(874, 8, 1084, 37)
        self.label(1073, 23, "● " + caption, color=color, anchor=tk.E, size=16)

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
        self.engine_badge(provider=True)
        self.rect(96, 249, 1129, 280, "#100b14")
        self.label(116, 264, "Detected agents", size=16, color=LAVENDER)
        self.label(1112, 264, f"{len(self.clients)} installed", anchor=tk.E, size=14, color=MUTED)
        # Draw controls and type at the final device size on every resize.
        # The reference artwork supplies the undisturbed header, buttons and borders.
        self.rect(99, 287, 1181, 470, "#100b14")
        for row in range(3):
            index = self.agent_offset + row
            if index >= len(self.agents):
                break
            name, path, icon, kind = self.agents[index]
            y = 294 + 57 * row
            active = index == self.selected
            self.rounded(105, y, 1173, y + 51, 12,
                         "#302036" if active else "#160f1a", "#dba9e3" if active else "#47394e")
            self.label(151, y + 25, icon, size=22, color=LAVENDER, anchor=tk.CENTER)
            self.label(187, y + 15, name, size=17, color=FG, bold=active)
            display = path.replace(str(Path.home()) + "/", "~/", 1) if path.startswith(str(Path.home()) + "/") else path
            self.label(187, y + 36, display if len(display) <= 78 else "…" + display[-77:], size=13, color=MUTED)
            self.label(1103, y + 25, "Installed" if kind == "external" else "Built-in",
                       size=13, anchor=tk.E, color=LAVENDER if active else MUTED)
            self.label(1146, y + 25, "●" if active else "○", anchor=tk.CENTER,
                       color=LAVENDER if active else MUTED, size=18)
            self.action((105, y, 1173, y + 51), lambda i=index: self.select_agent(i))
        self.rect(316, 500, 1182, 564, "#100b14")
        name = self.agents[self.selected][0] if self.agents else ""
        self.label(332, 516, self.provider_note or f"Selected  ·  {name}", size=15, color=FG)
        self.label(332, 546, "Read-only console and workspace tools", size=13, color=MUTED)
        self.label(1065, 547, f"{self.selected + 1} / {len(self.agents)}", anchor=tk.E, size=14, color=MUTED)
        for x, glyph, delta in ((1090, "‹", -1), (1140, "›", 1)):
            self.rounded(x-17, 534, x+17, 560, 7, "#201525", "#4e3957")
            self.label(x, 547, glyph, anchor=tk.CENTER, size=20, color=LAVENDER)
            self.action((x-17, 534, x+17, 560), lambda d=delta: self.select_agent(self.selected + d))
        self.action((1134, 249, 1178, 280), self.rescan)
        self.action((269, 593, 590, 643), self.use_agent)
        self.action((616, 593, 790, 643), self.rescan)
        self.action((817, 593, 1025, 643), self.manual_options)

    def draw_console(self):
        self.engine_badge()
        self.artwork_patch((981, 261, 998, 290), 1126, 261, 96)
        workspace = Path(self.config.workspace).resolve().name or "default"
        if len(workspace) > 8:
            self.artwork_patch((981, 261, 998, 290), 948, 261, 274)
            self.label(1215, 277, f"workspace: {workspace[:18]}", anchor=tk.E, size=15, color=MUTED)
        else:
            self.label(1215, 277, workspace, color=FG, anchor=tk.E, size=15)
        self.artwork_patch((510, 675, 525, 706), 115, 675, 78)
        self.label(118, 691, "v0.1.5", size=16, color=MUTED)
        self.artwork_patch((510, 675, 525, 706), 355, 675, 195)
        self.label(361, 691, workspace[:20], size=15, color=FG)
        self.rect(1000, 676, 1255, 707)
        self.label(1246, 689, "x64  —   │   x86 (JIT)  —", anchor=tk.E, color=MUTED, size=15)
        if self.busy:
            self.label(641, 691, "Working…  Ctrl+C cancels", anchor=tk.CENTER, size=14, color=LAVENDER)
        self.action((1220, 6, 1256, 38), self.open_commands)
        if self.output:
            self.rect(65, 265, 620, 290)
            self.label(70, 277, f"✧  {self.heading() if self.page != 'agent' else 'Tiramisu Agent'}", color=LAVENDER, size=18)
            self.rect(58, 302, 1222, 492)
        else:
            for row, name in enumerate(("analyze", "diagnose", "status", "config")):
                self.action((91, 344 + row * 35, 1195, 378 + row * 35),
                            lambda n=name: self.suggest(n))
        self.action((31, 574, 1250, 650), lambda: self.edit("command"))

    def rebuild_widget(self, role):
        self.destroy_widget()
        variable = self.address if role == "address" else self.command_text
        self.widget = tk.Entry(self.canvas, textvariable=variable, background="#110c17",
                               foreground=FG, insertbackground=LAVENDER, borderwidth=0,
                               highlightthickness=0, selectbackground="#5d396b")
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
            x, y, width, height = (305, 473, 731, 30) if role == "address" else (93, 592, 1131, 35)
            self.widget.configure(font=("DejaVu Sans Mono", -max(9, round(18 * scale))))
            self.canvas.coords(self.widget_id, *self.point(x, y))
            self.canvas.itemconfigure(self.widget_id, width=round(width * scale), height=round(height * scale))
            self.canvas.tag_raise(self.widget_id)
        if self.output_widget:
            if self.step or not self.output:
                self.canvas.itemconfigure(self.output_window, state=tk.HIDDEN)
            else:
                self.output_widget.configure(font=("DejaVu Sans Mono", -max(8, round(15 * scale))))
                self.canvas.coords(self.output_window, *self.point(61, 303))
                self.canvas.itemconfigure(self.output_window, state=tk.NORMAL, width=round(1159 * scale),
                                          height=round(188 * scale))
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
