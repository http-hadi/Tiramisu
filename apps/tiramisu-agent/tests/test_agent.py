import asyncio
from contextlib import contextmanager
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import io
import json
from pathlib import Path
import socket
import threading
import time

import pytest

from tiramisu_agent.agent import Model, converse
from tiramisu_agent.cli import mcp
from tiramisu_agent.console import Console
from tiramisu_agent.engine import Engine, EngineError, endpoint, serve_gateway
from tiramisu_agent.settings import Settings
from tiramisu_agent.tools import Toolset


@contextmanager
def http(handler):
    with ThreadingHTTPServer(("127.0.0.1", 0), handler) as server:
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            yield f"http://127.0.0.1:{server.server_port}"
        finally:
            server.shutdown()
            thread.join()


class Fixture(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def respond(self, payload, code=200):
        body = json.dumps(payload).encode()
        self.send_response(code)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        routes = {
            "/api/status": {"guest_running": False, "control_code": "secret"},
            "/games": [{"name": "Fixture"}],
        }
        self.respond(routes.get(self.path, {}), 200 if self.path in routes else 404)

    def do_POST(self):
        body = self.rfile.read(int(self.headers.get("Content-Length", "0")))
        if self.path == "/api/launch/Fixture%20One":
            return self.respond({"queued": True}, 202)
        request = json.loads(body)
        if any(m["role"] == "tool" for m in request["messages"]):
            self.respond({"choices": [{"message": {"content": "Guest state checked."}}]})
        else:
            self.respond({"choices": [{"message": {"tool_calls": [
                {"id": "one", "function": {"name": "engine_status", "arguments": "{}"}}
            ]}}]})


def test_gateway_auth_read_and_permission(tmp_path, monkeypatch):
    monkeypatch.setattr("sys.stdout", io.StringIO())
    with http(Fixture) as url:
        with socket.socket() as sock:
            sock.bind(("127.0.0.1", 0))
            port = sock.getsockname()[1]
        token = "test-gateway-token-more-than-24-characters"
        t = threading.Thread(target=serve_gateway, args=(url, "127.0.0.1", port, token), daemon=True)
        t.start()
        time.sleep(.1)
        engine = Engine(f"http://127.0.0.1:{port}", token=token)
        assert engine.call("status") == {"guest_running": False}
        assert engine.call("games") == [{"name": "Fixture"}]
        with pytest.raises(EngineError) as exc:
            engine.call("launch", "Fixture One")
        assert exc.value.status == 403
        with pytest.raises(EngineError) as exc:
            Engine(engine.target, token="wrong").call("status")
        assert exc.value.status == 401
        assert Engine(url, "legacy").call("launch", "Fixture One") == {"queued": True}
        with pytest.raises(EngineError):
            Engine(url, "legacy").call("launch", "../Fixture")
        with pytest.raises(EngineError):
            endpoint("http://192.0.2.1", secure=True)


@pytest.mark.asyncio
async def test_tool_loop_against_http_provider(tmp_path):
    with http(Fixture) as url:
        tools = Toolset(tmp_path, Engine(url, "legacy"), "observe")
        called = []
        async def run(name, args):
            return await asyncio.to_thread(tools.invoke, name, args)
        assert await converse(Model(url, "test", provider="compatible"), "Status?", [], "observe", run,
                              called.append) == "Guest state checked."
        assert called == ["engine_status"]


def test_path_scope_and_mcp(tmp_path):
    outside = tmp_path / "private"
    outside.write_text("private")
    repo = tmp_path / "repo"
    repo.mkdir()
    (repo / "docs").mkdir()
    try:
        (repo / "docs" / "link.md").symlink_to(outside)
    except OSError:
        pytest.skip("Symlinks unavailable")
    tools = Toolset(repo, Engine("", fixture={"status": {"guest_running": False}}), "observe")
    with pytest.raises(ValueError):
        tools.invoke("read_source", {"path": "docs/link.md"})
    with pytest.raises(ValueError):
        tools.invoke("launch_game", {"game": "Fixture"})
    req = {"jsonrpc": "2.0", "id": 1, "method": "tools/call",
           "params": {"name": "engine_status", "arguments": {}}}
    out = io.StringIO()
    mcp(tools, io.BytesIO((json.dumps(req) + "\n").encode()), out)
    assert json.loads(out.getvalue())["result"]["content"][0]["text"] == '{"guest_running": false}'


@pytest.mark.asyncio
async def test_terminal_navigation_theme_and_resize():
    app = Console(Settings(), preview=True)
    async with app.run_test(size=(124, 38)) as pilot:
        assert app.query_one("#prompt").has_focus
        await pilot.press(*"/status", "enter")
        await pilot.pause(.2)
        assert app.page == "status"
        assert not app.query_one("#prompt").text
        await pilot.press("ctrl+b")
        assert app.query_one("#nav").display
        await pilot.resize_terminal(44, 18)
        await pilot.pause(.25)
        assert not app.query_one("#nav").display
        assert app.query_one("#prompt").region.right <= 44
        await pilot.press(*"/theme", "space", *"frost", "enter")
        await pilot.pause(.2)
        assert app.config.theme == "frost"
        await pilot.press("a", "ctrl+j", "b")
        assert app.query_one("#prompt").text == "a\nb"


@pytest.mark.asyncio
async def test_setup_selection_and_launch_review():
    from tiramisu_agent.presentation import Review
    calls = []

    class Record(Fixture):
        def do_POST(self):
            calls.append(self.path)
            super().do_POST()

    with http(Record) as url:
        config = Settings(engine=url, transport="legacy", mode="execute")
        app = Console(config, setup=True, transient=True)
        async with app.run_test(size=(124, 38)) as pilot:
            await pilot.click("#primary")
            await pilot.pause(.3)
            assert app.step == 2
            await pilot.click("#secondary")
            await pilot.pause(.2)
            assert app.step == 0 and app.live is not None
            app.fill_command("/launch Fixture One")
            await pilot.press("enter")
            await pilot.pause(.2)
            assert isinstance(app.screen, Review) and calls == []
            await pilot.click("#reject")
            await pilot.pause(.2)
            assert calls == []
            app.fill_command("/launch Fixture One")
            await pilot.press("enter")
            await pilot.pause(.2)
            await pilot.click("#approve")
            await pilot.pause(.2)
            assert calls == ["/api/launch/Fixture%20One"]


def test_config_scope_and_unavailable_metrics():
    from tiramisu_agent.engine import write_payload
    path, body = write_payload("settings-set", '["vsync","true"]')
    assert path == "/api/settings" and json.loads(body) == {"vsync": True}
    with pytest.raises(EngineError):
        write_payload("settings-set", '["network_games_root","/tmp"]')
    with pytest.raises(EngineError):
        write_payload("game-input", '["Fixture/One","kbm"]')
    with pytest.raises(EngineError):
        Engine("", fixture={}).call("graphics")


@pytest.mark.asyncio
async def test_setup_connects_with_just_the_xbox_ip(monkeypatch):
    calls = []

    def exchange(url, method, body):
        calls.append((url, method, body))
        return 200, '{"guest_running": false}'

    monkeypatch.setattr("tiramisu_agent.engine.exchange", exchange)
    app = Console(Settings(), transient=True)
    async with app.run_test(size=(124, 38)) as pilot:
        form = app.query_one("#setup-input")
        assert "Xbox IP address" in form.placeholder
        assert str(app.query_one("#secondary").label) == "Advanced Setup"
        form.value = "192.168.1.100"
        await pilot.press("enter")
        await pilot.pause(.2)
        assert app.step == 2
        assert app.config.engine == "http://192.168.1.100:9127"
        assert calls == [(app.config.engine + "/api/status", "GET", None)]


def test_console_address_round_trip():
    from tiramisu_agent.engine import console_endpoint, setup_address

    assert console_endpoint(" 192.168.1.100 ") == "http://192.168.1.100:9127"
    assert console_endpoint("2001:db8::1") == "http://[2001:db8::1]:9127"
    assert setup_address("http://192.168.1.100:9127", "legacy") == "192.168.1.100"
    assert setup_address("http://192.168.1.100:9000", "legacy") == "192.168.1.100:9000"
    assert setup_address("https://gateway.example", "gateway") == "https://gateway.example"


def test_interactive_terminal_color_overrides_inherited_no_color(monkeypatch):
    import os
    import sys
    from tiramisu_agent.cli import terminal_app

    monkeypatch.setattr(sys.stdout, "isatty", lambda: True)
    monkeypatch.setenv("TERM", "xterm-256color")
    monkeypatch.setenv("COLORTERM", "truecolor")
    monkeypatch.setenv("NO_COLOR", "1")
    assert not terminal_app(Settings()).no_color
    assert os.environ["NO_COLOR"] == "1"
    assert terminal_app(Settings(), no_color=True).no_color


@pytest.mark.asyncio
async def test_connection_saved_before_leaving_provider(tmp_path, monkeypatch):
    monkeypatch.setattr("tiramisu_agent.settings.HOME", tmp_path)
    with http(Fixture) as url:
        app = Console(Settings())
        async with app.run_test() as pilot:
            app.query_one("#setup-input").value = url
            await pilot.press("enter")
            await pilot.pause(.15)
            assert app.step == 2
            assert Settings.load().engine == url
            previous = app.engine
            with pytest.raises(EngineError):
                await app.connect_engine("", "legacy")
            assert app.engine is previous and Settings.load().engine == url


@pytest.mark.asyncio
async def test_bare_ip_in_home_connects_without_ai(monkeypatch):
    def exchange(url, method, body):
        assert url == "http://10.0.0.23:9127/api/status"
        return 200, '{"guest_running":false}'

    monkeypatch.setattr("tiramisu_agent.engine.exchange", exchange)
    app = Console(Settings(engine="10.0.0.23"), transient=True)
    async with app.run_test() as pilot:
        await pilot.press(*"10.0.0.23", "enter")
        await pilot.pause(.15)
        assert app.config.engine == "http://10.0.0.23:9127" and app.live == {"guest_running": False}


def test_desktop_live_screens(tmp_path, monkeypatch):
    import time
    tk = pytest.importorskip("tkinter")
    from PIL import ImageChops, ImageGrab
    from tiramisu_agent.artwork import reference_image
    from tiramisu_agent.desktop import DesktopConsole

    try:
        root = tk.Tk()
    except tk.TclError:
        pytest.skip("Desktop display unavailable")
    monkeypatch.setattr("tiramisu_agent.settings.HOME", tmp_path)
    root.overrideredirect(True)

    with http(Fixture) as url:
        app = DesktopConsole(Settings(), root=root)
        root.geometry("1280x720+0+0")

        def wait_until(condition):
            until = time.monotonic() + 3
            while time.monotonic() < until:
                root.update()
                if condition():
                    return
                time.sleep(.01)
            pytest.fail("Timed out waiting for live UI")

        def same_pixels(screen, box):
            result = ImageGrab.grab(bbox=box).convert("RGB")
            assert ImageChops.difference(result, reference_image(screen).crop(box)).getbbox() is None

        try:
            if root.winfo_screenwidth() < 1280 or root.winfo_screenheight() < 722:
                pytest.skip("Display too small for the original artwork")
            root.update()
            same_pixels("connect", (0, 0, 1280, 720))
            app.canvas.event_generate("<Button-1>", x=435, y=487)
            root.update()
            app.widget.insert(0, url)
            app.widget.focus_force()
            app.widget.event_generate("<Return>")
            wait_until(lambda: app.step == 2 and app.frame_key[0] == "provider")
            assert Settings.load().engine == url
            same_pixels("provider", (11, 47, 1267, 240))
            same_pixels("provider", (260, 590, 1030, 645))
            app.select_agent(len(app.agents) - 1)
            app.canvas.event_generate("<Button-1>", x=460, y=617)
            wait_until(lambda: app.step == 0 and app.frame_key == ("console", 1280, 722))
            same_pixels("console", (20, 48, 1260, 255))
            same_pixels("console", (56, 296, 1223, 543))
            same_pixels("console", (25, 570, 1255, 654))
            app.canvas.event_generate("<Button-1>", x=160, y=428)
            root.update()
            assert app.command_text.get().strip() == "/status"
            app.submit_command()
            wait_until(lambda: "guest_running" in app.output)
        finally:
            app.exit()
            app.loop.run_until_complete(asyncio.sleep(0))
            pending = asyncio.all_tasks(app.loop)
            for task in pending:
                task.cancel()
            if pending:
                app.loop.run_until_complete(asyncio.gather(*pending, return_exceptions=True))
            app.loop.close()


def test_discover_clients_without_shell_path(tmp_path):
    from tiramisu_agent.clients import discover
    def executable(path):
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text("#!/bin/sh\nexit 9\n")
        path.chmod(0o700)
    executable(tmp_path / ".opencode/bin/opencode")
    executable(tmp_path / ".npm-global/bin/cline")
    executable(tmp_path / ".local/bin/agy")
    executable(tmp_path / "private/my-client")
    ext = tmp_path / ".vscode/extensions/saoudrizwan.claude-dev-1"
    ext.mkdir(parents=True)
    (ext / "package.json").write_text('{"publisher":"saoudrizwan","name":"claude-dev"}')
    (tmp_path / ".claude").mkdir()
    result = discover({"My client": str(tmp_path / "private/my-client")}, home=tmp_path, search_path="")
    assert {c.name for c in result} == {"OpenCode", "Cline", "Antigravity CLI", "Cline · Code", "My client"}


def test_register_preserves_settings_and_reports_conflicts(tmp_path, monkeypatch):
    from tiramisu_agent import clients
    path = tmp_path / "mcp.json"
    path.write_text('{"mcpServers":{"existing":{"url":"example"}},"keep":true}')
    monkeypatch.setattr(clients, "config_target", lambda _: (path, "mcpServers"))
    monkeypatch.setattr(clients, "server_command", lambda: ["/bin/tiramisu agent", "mcp"])
    monkeypatch.setattr(clients, "probe", lambda command, workspace: None)
    cursor = clients.Client("Cursor", tmp_path / "cursor", "cursor")
    assert clients.register(cursor, tmp_path)[0]
    original = path.read_bytes()
    assert clients.register(cursor, tmp_path)[0] and path.read_bytes() == original
    data = json.loads(original)
    assert data["keep"] and data["mcpServers"]["existing"] == {"url":"example"}
    data["mcpServers"]["tiramisu"]["command"] = "custom"
    path.write_text(json.dumps(data))
    with pytest.raises(ValueError, match="conflict"):
        clients.register(cursor, tmp_path)
    assert json.loads(path.read_bytes()) == data


def test_stdio_process_lists_real_engine_tool(tmp_path):
    from tiramisu_agent.clients import probe, server_command
    probe(server_command(), tmp_path)
