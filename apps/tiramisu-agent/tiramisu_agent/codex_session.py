"""Run prompts through the installed Codex CLI and retain its real session ID."""

from __future__ import annotations

import asyncio
from contextlib import suppress
import json
import os
from pathlib import Path
import re
import signal

from .engine import clean

_SESSION_ID = re.compile(r"[0-9a-fA-F]{8}(?:-[0-9a-fA-F]{4}){3}-[0-9a-fA-F]{12}")


def session_id(value: str) -> str:
    if not isinstance(value, str) or not _SESSION_ID.fullmatch(value):
        raise ValueError("Enter a local Codex session UUID, or choose New session.")
    return value.lower()


def command(executable: Path, model: str, thread: str) -> list[str]:
    argv = [str(executable), "exec", "--json", "--sandbox", "read-only"]
    if model:
        argv.extend(("--model", model))
    if thread:
        argv.extend(("resume", session_id(thread)))
    argv.append("-")  # Keep prompts out of process arguments.
    return argv


async def terminate(proc: asyncio.subprocess.Process) -> None:
    if proc.returncode is not None:
        return
    try:
        if os.name == "nt":
            proc.terminate()
        else:
            os.killpg(proc.pid, signal.SIGTERM)
    except ProcessLookupError:
        return
    try:
        await asyncio.wait_for(proc.wait(), 3)
    except TimeoutError:
        with suppress(ProcessLookupError):
            if os.name == "nt":
                proc.kill()
            else:
                os.killpg(proc.pid, signal.SIGKILL)
        await proc.wait()


async def send(executable: Path, workspace: str, model: str, thread: str, prompt: str,
               *, on_session, on_progress) -> str:
    root = Path(workspace).expanduser().resolve()
    if not root.is_dir():
        raise ValueError("Set an existing Codex workspace with /settings workspace PATH.")
    argv = command(executable, model, thread)
    child_env = os.environ.copy()
    child_env.pop("TIRAMISU_AI_KEY", None)
    flags = {"start_new_session": True} if os.name != "nt" else {}
    proc = await asyncio.create_subprocess_exec(
        *argv, cwd=root, env=child_env, stdin=asyncio.subprocess.PIPE,
        stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.DEVNULL,
        limit=1024 * 1024, **flags,
    )
    answer = ""
    failure = ""
    seen = ""
    finished = False
    try:
        async with asyncio.timeout(180):
            with suppress(BrokenPipeError, ConnectionResetError):
                proc.stdin.write(prompt.encode("utf-8"))
                await proc.stdin.drain()
            proc.stdin.close()
            while raw := await proc.stdout.readline():
                try:
                    event = json.loads(raw)
                except (ValueError, UnicodeError):
                    continue
                if not isinstance(event, dict):
                    continue
                kind = event.get("type")
                if kind == "thread.started":
                    actual = session_id(event.get("thread_id", ""))
                    if thread and actual != session_id(thread):
                        raise ValueError("Codex opened a different session. Prompt results were discarded.")
                    seen = actual
                    on_session(actual)
                elif kind == "turn.started":
                    on_progress("Codex accepted the turn")
                elif kind == "item.completed":
                    item = event.get("item")
                    if isinstance(item, dict) and item.get("type") == "agent_message":
                        body = item.get("text")
                        if isinstance(body, str) and body.strip():
                            answer = clean(body[:24000])
                elif kind == "turn.completed":
                    finished = True
                elif kind in {"turn.failed", "error"}:
                    error = event.get("error") if kind == "turn.failed" else event
                    if isinstance(error, dict):
                        failure = clean(str(error.get("message", "")))[:480]
            code = await proc.wait()
    except TimeoutError:
        await terminate(proc)
        raise ValueError("Codex did not finish within three minutes. Run /session to find this turn’s session.") from None
    except BaseException:
        await terminate(proc)
        raise
    if code or not finished or not seen or not answer:
        raise ValueError(failure or "Codex did not complete this turn. Check its sign-in, model, and session ID.")
    return answer
