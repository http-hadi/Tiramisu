"""Terminal-native art and reusable interface elements."""
from functools import lru_cache

from PIL import Image
from rich.text import Text
from textual.containers import Container, VerticalScroll
from textual.screen import ModalScreen
from textual.widgets import Button, Input, OptionList, Static

from .artwork import reference_image


@lru_cache(maxsize=13)
def terminal_art(columns):
    # Each Braille cell carries 2 × 4 samples from the original cake and wordmark.
    # Keep the calibrated palette bands in the cake, stars, lettering and subtitle.
    rows = round(columns * 11 / 78)
    source = reference_image("console").crop((214, 71, 1083, 230))
    pixels = source.resize((columns * 2, rows * 4), Image.Resampling.BILINEAR).load()
    order = ((0, 0, 1), (0, 1, 2), (0, 2, 4), (0, 3, 64),
             (1, 0, 8), (1, 1, 16), (1, 2, 32), (1, 3, 128))
    lines = []
    for y in range(rows):
        line = []
        for x in range(columns):
            code = 0
            lit = []
            for cx, cy, bit in order:
                sample = pixels[2 * x + cx, 4 * y + cy]
                if max(sample) >= 38:
                    code |= bit
                    lit.append(sample)
            if lit:
                r, g, b = (sum(rgb[i] for rgb in lit) / len(lit) for i in range(3))
                tone = "gold" if r > b + 13 and r > g + 4 else "lavender" if b > g + 10 else "white"
                line.append((chr(0x2800 + code), tone))
            else:
                line.append((" ", "white"))
        lines.append(line)
    return lines


def logo(palette, width, variant):
    if variant == "compact" or width < 75:
        return Text("◇  T I R A M I S U\nUniversal Windows Compatibility Engine",
                    palette[4], justify="center")
    art = Text()
    columns = min(88, max(76, width - 4))
    shades = {"white": palette[2], "lavender": palette[4], "gold": palette[7]}
    indent = " " * max(0, (width - columns) // 2)
    for line in terminal_art(columns):
        art.append(indent)
        for glyph, tone in line:
            art.append(glyph, shades[tone])
        art.append("\n")
    art.rstrip()
    return art


class Review(ModalScreen[bool]):
    BINDINGS = [("escape", "dismiss(False)", "Cancel")]

    def __init__(self, title, details):
        super().__init__()
        self.heading, self.details = title, details

    def compose(self):
        with Container(id="dialog"):
            yield Static(Text(self.heading, "bold"), classes="dialog-title")
            with VerticalScroll(id="review-body"):
                for line in self.details.splitlines()[:500]:
                    style = ("green" if line.startswith("+") else "red" if line.startswith("-") else None)
                    yield Static(Text(line, style))
            yield Button("Approve", id="approve", variant="primary")
            yield Button("Cancel", id="reject")

    def on_mount(self):
        self.query_one("#reject").focus()

    def on_button_pressed(self, event):
        self.dismiss(event.button.id == "approve")


class Palette(ModalScreen[str | None]):
    BINDINGS = [("escape", "dismiss(None)", "Close"), ("down", "move", "Select result")]

    def __init__(self, title, entries):
        super().__init__()
        self.heading, self.entries = title, entries
        self.filtered = []

    def compose(self):
        with Container(id="dialog"):
            yield Static(Text(self.heading, "bold"), classes="dialog-title")
            yield Input(placeholder="Filter commands…", id="find")
            yield OptionList(id="results")

    def on_mount(self):
        self.update_options("")
        self.query_one(Input).focus()

    def update_options(self, term):
        options = self.query_one(OptionList)
        self.filtered = [entry for entry in self.entries if term.casefold() in " ".join(entry).casefold()]
        options.clear_options()
        options.add_options(Text(f"{name:<16} {description}") for name, description in self.filtered)
        if self.filtered:
            options.highlighted = 0

    def on_input_changed(self, event):
        self.update_options(event.value)

    def on_input_submitted(self):
        if self.filtered:
            self.dismiss(self.filtered[0][0])

    def action_move(self):
        self.query_one(OptionList).focus()

    def on_option_list_option_selected(self, event):
        self.dismiss(self.filtered[event.option_index][0])
