from hashlib import sha256

import pytest
from PIL import ImageChops

from tiramisu_agent.artwork import reference_image, reference_path
from tiramisu_agent.presentation import logo
from tiramisu_agent.settings import THEMES


@pytest.mark.parametrize(("screen", "size", "digest"), [
    ("connect", (1280, 720), "4d1e9719dc561e43a2e30b552f2797f4a0243770c217ae1ba42d76b4c79a813b"),
    ("provider", (1280, 720), "a46aa84f4d756cf5abf44915e6abdb28fb7ef5569b23569ec96d81e456276d3a"),
    ("console", (1280, 722), "b79965ab371196ff1f8734ed106673cd3a563027ca9ecf6c1619af18a245068d"),
])
def test_reference_assets(screen, size, digest):
    assert sha256(reference_path(screen).read_bytes()).hexdigest() == digest
    assert reference_image(screen).size == size


def test_wide_terminal_renders_reference_art():
    art = logo(THEMES["midnight"], 100, "full").plain
    assert len(art.splitlines()) >= 10
    assert any("⠁" <= glyph <= "⣿" for glyph in art)
    assert "T I R A M I S U" in logo(THEMES["midnight"], 42, "full").plain


def test_reference_pixels_at_native_resolution():
    tk = pytest.importorskip("tkinter")
    from PIL import ImageGrab
    from tiramisu_agent.artwork import SCREENS
    from tiramisu_agent.desktop import DesktopConsole
    from tiramisu_agent.settings import Settings

    try:
        root = tk.Tk()
    except tk.TclError:
        pytest.skip("Desktop display unavailable")
    root.overrideredirect(True)
    root.geometry("1280x722+0+0")
    app = DesktopConsole(Settings(), reference="console", root=root)
    try:
        if root.winfo_screenwidth() < 1280 or root.winfo_screenheight() < 722:
            pytest.skip("Display too small for the original artwork")
        for name in SCREENS:
            ref = reference_image(name)
            root.geometry(f"{ref.width}x{ref.height}+0+0")
            app.reference = name
            root.update()
            app.draw()
            root.update_idletasks()
            result = ImageGrab.grab(bbox=(0, 0, *ref.size))
            assert ImageChops.difference(ref, result.convert("RGB")).getbbox() is None
            assert app.actions == []
    finally:
        app.exit()
        app.loop.close()
