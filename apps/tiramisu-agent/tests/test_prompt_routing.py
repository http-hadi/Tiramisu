import json
import os
from pathlib import Path
import sys

import pytest

from tiramisu_agent import codex_session
from tiramisu_agent.clients import Client
from tiramisu_agent.console import Console
from tiramisu_agent.settings import Settings

SESSION = "019c184e-2e2c-7a92-9cf4-239cb8097524"
OTHER_SESSION = "019c184e-2e2c-7a92-9cf4-239cb8097525"


@pytest.mark.skipif(os.name == "nt", reason="Executable fixture uses a POSIX shebang")
@pytest.mark.asyncio
@pytest.mark.parametrize("reported, completed", [(SESSION, True), (OTHER_SESSION, True), (SESSION, False)])
async def test_codex_checks_session_and_completion(tmp_path, reported, completed):
    script = tmp_path / "codex"
    script.write_text(f"""#!{sys.executable}
import json
import sys
from pathlib import Path

Path("request.json").write_text(json.dumps([sys.argv[1:], sys.stdin.read()]))
print(json.dumps({{"type": "thread.started", "thread_id": {reported!r}}}))
print(json.dumps({{"type": "turn.started"}}))
print(json.dumps({{"type": "item.completed", "item": {{"type": "agent_message", "text": "Checked."}}}}))
if {completed!r}:
    print(json.dumps({{"type": "turn.completed"}}))
else:
    print(json.dumps({{"type": "turn.failed", "error": {{"message": "Sign in again."}}}}))
    sys.exit(1)
""", encoding="utf-8")
    script.chmod(0o700)
    bound = []
    progress = []
    prompt = "Check the workspace\nThis is the second line."
    request = codex_session.send(script, str(tmp_path), "gpt-test", SESSION, prompt,
                                 on_session=bound.append, on_progress=progress.append)
    if reported != SESSION:
        with pytest.raises(ValueError, match="different session"):
            await request
        assert bound == []
        assert progress == []
    elif not completed:
        with pytest.raises(ValueError, match="Sign in again"):
            await request
    else:
        assert await request == "Checked."
        assert bound == [SESSION]
        assert progress == ["Codex accepted the turn"]
    assert json.loads((tmp_path / "request.json").read_text()) == [
        ["exec", "--json", "--sandbox", "read-only", "--model", "gpt-test", "resume", SESSION, "-"], prompt,
    ]


@pytest.mark.asyncio
async def test_terminal_preserves_a_draft_and_sends_to_selected_codex_session(tmp_path, monkeypatch):
    client = Client("Codex", Path("/local/bin/codex"), "codex")
    monkeypatch.setattr("tiramisu_agent.console.discover", lambda _: [client])
    monkeypatch.setattr("tiramisu_agent.controller.discover", lambda _: [client])
    calls = []

    async def reply(executable, workspace, model, thread, prompt, *, on_session, on_progress):
        calls.append((executable, workspace, model, thread, prompt))
        on_session(SESSION)
        on_progress("Codex accepted the turn")
        return "I checked the selected workspace."

    monkeypatch.setattr("tiramisu_agent.codex_session.send", reply)
    app = Console(Settings(workspace=str(tmp_path)), transient=True)
    async with app.run_test(size=(100, 32)) as pilot:
        await pilot.click("#skip")
        await pilot.click("#secondary")
        composer = app.query_one("#prompt")
        composer.load_text("face")
        await pilot.press("enter")
        assert composer.text == "face" and calls == []
        await pilot.click("#pick-agent")
        await pilot.click("#primary")
        assert app.step == 3
        await pilot.pause(.25)
        app.query_one("#setup-model").value = "gpt-test"
        app.query_one("#setup-thread").value = SESSION
        await pilot.click("#primary")
        assert app.step == 0 and composer.text == "face"
        assert "Codex" in app.query_one("#destination").content.plain
        await pilot.click("#send")
        await pilot.pause()
        assert calls == [(client.path, str(tmp_path), "gpt-test", SESSION, "face")]
        assert composer.text == "" and app.ai_verified
        assert app.messages[-1]["content"] == "I checked the selected workspace."
        assert app.config.codex_session == SESSION
