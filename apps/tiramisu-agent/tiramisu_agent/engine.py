"""Versioned engine gateway and the explicit compatibility adapter for existing consoles."""
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
import hmac
from ipaddress import IPv6Address
import json
import re
import ssl
from urllib.error import HTTPError, URLError
from urllib.parse import quote, urlsplit
from urllib.request import Request, ProxyHandler, HTTPRedirectHandler, build_opener

READ = {
    "status": "/api/status", "games": "/games", "graphics": "/api/render-status",
    "logs": "/api/logs", "settings": "/api/settings", "storage": "/api/storage",
    "api-tail": "/api/launch-api-tail", "checkpoint": "/api/launch-checkpoint",
    "fault": "/api/launch-worker-fault", "steam": "/api/steam/status", "steam-library": "/api/steam/library",
}
WRITE = {"launch", "stop", "rescan", "steam-install", "settings-set", "game-input"}
SECRET = re.compile(r"(?i)(bearer\s+[^\s,;]+|(?:token|api[_ -]?key|password|control_code|cookie)\s*[:=]\s*[^\s,;]+|https?://[^\s]+)")
CONTROL = re.compile(r"[\x00-\x08\x0b-\x1f\x7f-\x9f\u202a-\u202e\u2066-\u2069]")
LIMIT = 2 << 20
CONSOLE_PORT = 9127


class EngineError(RuntimeError):
    def __init__(self, message, status=None):
        super().__init__(message)
        self.status = status


class ConnectionFailure(EngineError):
    pass


class NoRedirect(HTTPRedirectHandler):
    def redirect_request(self, *args, **kwargs):
        return None


def clean(text):
    return CONTROL.sub("", SECRET.sub("[redacted]", text))


def sanitize(value):
    if isinstance(value, str):
        return clean(value)
    if isinstance(value, list):
        return [sanitize(v) for v in value]
    if isinstance(value, dict):
        return {clean(k): sanitize(v) for k, v in value.items()
                if not re.search(r"password|secret|token|cookie|(^|_)url|control_code|authorization|api_key", k, re.I)}
    return value


def endpoint(value, default_port=None, secure=False):
    value = value.strip()
    if not value:
        raise EngineError("Enter the Xbox IP address" if default_port == CONSOLE_PORT else "No endpoint configured")
    if "://" not in value:
        if value.count(":") > 1 and not value.startswith("["):
            try:
                IPv6Address(value)
            except ValueError:
                raise EngineError("Enter a valid IP address, or enclose IPv6 in brackets to include a port") from None
            value = f"[{value}]"
        value = f"http://{value}"
    try:
        p = urlsplit(value)
    except ValueError:
        raise EngineError("Enter a valid IP address or endpoint") from None
    try:
        port = p.port
    except ValueError as exc:
        raise EngineError("Invalid endpoint port") from exc
    if not p.hostname or p.username or p.password or p.query or p.fragment or p.scheme not in {"http", "https"}:
        raise EngineError("Enter an HTTP or HTTPS endpoint without credentials or query parameters")
    if secure and p.scheme == "http" and p.hostname not in {"localhost", "127.0.0.1", "::1"}:
        raise EngineError("Remote gateways require HTTPS")
    host = f"[{p.hostname}]" if ":" in p.hostname else p.hostname
    return f"{p.scheme}://{host}{':' + str(port or default_port) if port or default_port else ''}{p.path.rstrip('/')}"


def console_endpoint(value):
    return endpoint(value, CONSOLE_PORT)


def setup_address(value, transport):
    if value and transport == "legacy":
        p = urlsplit(console_endpoint(value))
        if p.scheme == "http" and not p.path:
            host = f"[{p.hostname}]" if ":" in p.hostname else p.hostname
            return host if p.port == CONSOLE_PORT else f"{host}:{p.port}"
    return value


def exchange(url, method="GET", body=None, token="", limit=LIMIT, timeout=6):
    headers = {"Accept": "application/json, text/plain"}
    if body is not None:
        headers["Content-Type"] = "application/json"
    if token:
        headers["Authorization"] = f"Bearer {token}"
    request = Request(url, data=body, headers=headers, method=method)
    try:
        with build_opener(ProxyHandler({}), NoRedirect()).open(request, timeout=timeout) as response:
            data = response.read(limit + 1)
            if len(data) > limit:
                raise EngineError("Reply exceeded the configured size limit")
            return response.status, data.decode("utf-8", "replace")
    except HTTPError as exc:
        raise EngineError(f"Request returned HTTP {exc.code}", exc.code) from None
    except (URLError, OSError) as exc:
        cause = getattr(exc, "reason", exc)
        reason = "Timed out" if isinstance(cause, TimeoutError) else getattr(cause, "strerror", None) or "Connection failed"
        raise ConnectionFailure(f"{reason} at {urlsplit(url).netloc}") from None


def valid_game(arg):
    return 0 < len(arg) <= 200 and not any(c in arg for c in "/\\") and CONTROL.search(arg) is None and "\n" not in arg and arg not in {".", ".."}


CONFIG_CHOICES = {"vsync": {"true", "false"}, "show_fps": {"true", "false"},
                  "frame_rate_cap": {"0", "30", "60", "120"}, "shader_cache": {"true", "false"}}


def write_payload(name, arg):
    if name in {"settings-set", "game-input"}:
        try:
            field, value = json.loads(arg)
            if not isinstance(field, str) or not isinstance(value, str):
                raise ValueError()
            if name == "game-input" and valid_game(field) and value in {"auto", "controller", "kbm", "pad2kbm"}:
                return "/api/config/" + quote(field, safe=""), json.dumps({"input": value}).encode()
            if name == "settings-set" and value in CONFIG_CHOICES.get(field, ()):
                return "/api/settings", json.dumps({field: json.loads(value)}).encode()
        except (ValueError, TypeError):
            pass
        raise EngineError("Invalid setting or value", 400)
    raise EngineError("Unknown configuration operation", 400)


def operation(name, arg):
    if name in {"settings-set", "game-input"}:
        return "POST", write_payload(name, arg)[0]
    if name in READ and not arg:
        return "GET", READ[name]
    if name == "launch" and valid_game(arg):
        return "POST", "/api/launch/" + quote(arg, safe="")
    if name in {"stop", "rescan"} and not arg:
        return "POST", "/api/" + name
    if name == "steam-install" and re.fullmatch(r"[0-9]{1,10}", arg) and 0 < int(arg) <= 0xffffffff:
        return "POST", "/api/steam/download/" + str(int(arg))
    if name == "profile" and valid_game(arg):
        return "GET", "/api/game-profile/" + quote(arg, safe="")
    raise EngineError("Invalid operation or game name", 400)


class Engine:
    def __init__(self, target, transport="gateway", token="", fixture=None):
        self.target, self.transport, self.token, self.fixture = target, transport, token, fixture

    @property
    def label(self):
        return "MOCK ENGINE" if self.fixture is not None else ("LAN • legacy" if self.transport == "legacy" else "Gateway v1")

    def call(self, name, arg=""):
        method, path = operation(name, arg)
        if self.fixture is not None:
            if method != "GET":
                raise EngineError("Preview does not operate an Xbox")
            if name not in self.fixture:
                raise EngineError("Preview fixture has no data for this operation")
            return self.fixture[name]
        if self.transport == "gateway":
            if not self.token:
                raise EngineError("Set TIRAMISU_ENGINE_TOKEN to use the authenticated gateway")
            base = endpoint(self.target, secure=True)
            _, content = exchange(base + "/v1/operation", "POST",
                                  json.dumps({"operation": name, "argument": arg}).encode(), self.token)
            try:
                reply = json.loads(content)
                if reply.get("version") != 1 or "result" not in reply:
                    raise ValueError()
                return reply["result"]
            except (ValueError, AttributeError):
                raise EngineError("Invalid v1 gateway response") from None
        base = console_endpoint(self.target)
        body = b"{}" if method == "POST" else None
        if name in {"settings-set", "game-input"}:
            _, body = write_payload(name, arg)
        try:
            status, content = exchange(base + path, method, body)
        except ConnectionFailure as exc:
            if name == "status":
                raise EngineError(f"{exc}. Open Tiramisu on the Xbox, then retry.") from None
            raise
        if name == "steam-install":
            return {"accepted": status == 202, "message": clean(content)}
        if name in {"logs", "profile"}:
            return clean(content)[-48_000:]
        try:
            value = json.loads(content)
        except ValueError:
            raise EngineError("Console returned invalid JSON") from None
        if name == "status" and not isinstance(value, dict):
            raise EngineError("Unexpected console status")
        if name == "status" and not isinstance(value.get("guest_running"), bool):
            raise EngineError("Endpoint did not identify itself as Tiramisu")
        return sanitize(value)


def serve_gateway(upstream, host, port, token, writes=False, cert=None, key=None):
    if len(token) < 24:
        raise ValueError("TIRAMISU_ENGINE_TOKEN must contain at least 24 characters")
    if host not in {"127.0.0.1", "::1", "localhost"} and not (cert and key):
        raise ValueError("A gateway exposed to the network requires a TLS certificate and key")
    engine = Engine(console_endpoint(upstream), "legacy")

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *args):
            pass

        def respond(self, status, data):
            body = json.dumps(data).encode()
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(body)

        def do_POST(self):
            if self.path != "/v1/operation":
                return self.respond(404, {"error": "Unknown v1 route"})
            if not hmac.compare_digest(self.headers.get("Authorization", "").encode(), f"Bearer {token}".encode()):
                return self.respond(401, {"error": "Authentication required"})
            try:
                size = int(self.headers.get("Content-Length", "0"))
                if not 0 < size <= 4096:
                    raise ValueError()
                data = json.loads(self.rfile.read(size))
                name, arg = data["operation"], data.get("argument", "")
                if not isinstance(name, str) or not isinstance(arg, str):
                    raise ValueError()
            except (ValueError, TypeError, KeyError, AttributeError):
                return self.respond(400, {"error": "Malformed operation"})
            if name in WRITE and not writes:
                return self.respond(403, {"error": "Gateway is read-only"})
            try:
                self.respond(200, {"version": 1, "result": engine.call(name, arg)})
            except EngineError as exc:
                self.respond(exc.status or 502, {"error": str(exc)})

    class Server(ThreadingHTTPServer):
        def get_request(self):
            peer, address = super().get_request()
            peer.settimeout(10)
            return peer, address

    if ":" in host:
        import socket
        Server.address_family = socket.AF_INET6
    with Server((host, port), Handler) as server:
        if cert and key:
            context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            context.load_cert_chain(cert, key)
            server.socket = context.wrap_socket(server.socket, server_side=True)
        server.serve_forever()
