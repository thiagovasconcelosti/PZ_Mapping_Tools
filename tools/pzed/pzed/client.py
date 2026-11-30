"""Clientes do pzbridge: TCP (NDJSON + JSON-RPC 2.0) e pasta inbox."""
import itertools
import json
import os
import socket
import sys
import time
import uuid

from . import calllog
from .schema import EDITORS, PORTS

BUSY = -32004
RETRY_DELAYS = (0.5, 1.0, 2.0)  # espera crescente entre tentativas em busy


class BridgeError(Exception):
    def __init__(self, code, message, data=None):
        super().__init__(f"[{code}] {message}")
        self.code, self.message, self.data = code, message, data

    def to_dict(self):
        d = {"code": self.code, "message": self.message}
        if self.data is not None:
            d["data"] = self.data
        return d


# ---------- caminhos ----------

def bridge_home():
    """Pasta do token e dos arquivos de descoberta."""
    if os.environ.get("PZBRIDGE_HOME"):
        return os.environ["PZBRIDGE_HOME"]
    if sys.platform == "win32" and os.environ.get("APPDATA"):
        return os.path.join(os.environ["APPDATA"], "pzbridge")
    return os.path.join(os.path.expanduser("~"), ".config", "pzbridge")


def work_dir():
    """Raiz de pzed_inbox/ e pzed_outbox/."""
    if os.environ.get("PZED_WORK"):
        return os.environ["PZED_WORK"]
    inbox = bridge_config().get("inboxRoot")
    if inbox:
        return os.path.dirname(os.path.normpath(inbox))
    if sys.platform == "win32":
        return r"D:\Projetos pessoais\REA\Zomboid\work"
    return os.path.join(os.getcwd(), "work")


def _read_file(path):
    try:
        with open(path, encoding="utf-8") as f:
            return f.read().strip() or None
    except OSError:
        return None


def bridge_config():
    """config.json do pzbridge (tokenFile, inboxRoot), gravado pelo app ou por app.setBridge."""
    try:
        with open(os.path.join(bridge_home(), "config.json"), encoding="utf-8") as f:
            return json.load(f)
    except (OSError, ValueError):
        return {}


def read_token(editor=None):
    """Mesma ordem do app: PZBRIDGE_TOKEN, PZBRIDGE_TOKEN_FILE, arquivo de descoberta do editor,
    config.json (tokenFile / token) e por fim <bridge_home>/token."""
    if os.environ.get("PZBRIDGE_TOKEN"):
        return os.environ["PZBRIDGE_TOKEN"].strip()
    if os.environ.get("PZBRIDGE_TOKEN_FILE"):
        tok = _read_file(os.environ["PZBRIDGE_TOKEN_FILE"])
        if tok:
            return tok
    if editor:
        info = discover(editor) or {}
        if info.get("tokenFile"):
            tok = _read_file(info["tokenFile"])
            if tok:
                return tok
    cfg = bridge_config()
    if cfg.get("tokenFile"):
        tok = _read_file(cfg["tokenFile"])
        if tok:
            return tok
    if cfg.get("token"):
        return str(cfg["token"]).strip()
    return _read_file(os.path.join(bridge_home(), "token"))


def discover(editor):
    """Lê %APPDATA%\\pzbridge\\<editor>.json (gravado pelo app ao abrir)."""
    p = os.path.join(bridge_home(), f"{editor}.json")
    if os.path.exists(p):
        try:
            with open(p, encoding="utf-8") as f:
                return json.load(f)
        except (OSError, ValueError):
            return None
    return None


def resolve_port(editor):
    env = os.environ.get(f"PZBRIDGE_PORT_{editor.upper()}") or os.environ.get("PZBRIDGE_PORT")
    if env:
        return int(env)
    info = discover(editor)
    if info and info.get("port"):
        return int(info["port"])
    return PORTS[editor]


def _raise_if_error(resp):
    if "error" in resp:
        e = resp["error"]
        raise BridgeError(e.get("code", -32010), e.get("message", "erro"), e.get("data"))
    return resp.get("result")


def is_retryable(err):
    """busy é transitório (janela aberta, arrasto) salvo quando o app diz retryable:false."""
    if err.code != BUSY:
        return False
    return not (isinstance(err.data, dict) and err.data.get("retryable") is False)


class _Base:
    """Retry em busy, ms da última resposta e log de cada chamada."""
    transport = "?"
    retries = len(RETRY_DELAYS)
    log = True

    def _one(self, method, params):
        raise NotImplementedError

    def call(self, method, params=None):
        return _raise_if_error(self.call_raw(method, params))

    def call_raw(self, method, params=None):
        """Resposta JSON-RPC inteira (result/error, ms, edited). Levanta BridgeError só em erro de transporte."""
        params = params or {}
        t0 = time.perf_counter()
        attempt = 0
        while True:
            attempt += 1
            try:
                resp = self._one(method, params)
            except BridgeError as e:
                self._log(method, params, None, e.to_dict(), t0, attempt)
                raise
            err = resp.get("error")
            if err and attempt <= self.retries:
                be = BridgeError(err.get("code", -32010), err.get("message", ""), err.get("data"))
                if is_retryable(be):
                    time.sleep(RETRY_DELAYS[min(attempt - 1, len(RETRY_DELAYS) - 1)])
                    continue
            break
        self.last_response = resp
        self.last_ms = resp.get("ms")
        self.last_edited = resp.get("edited")
        self.last_attempts = attempt
        self._log(method, params, resp, err, t0, attempt)
        return resp

    def _log(self, method, params, resp, err, t0, attempts):
        if self.log:
            calllog.record(self.editor, self.transport, method, params, resp, err,
                           int((time.perf_counter() - t0) * 1000), attempts)


# ---------- TCP ----------

class TcpClient(_Base):
    transport = "tcp"

    def __init__(self, editor="tilezed", host="127.0.0.1", port=None, token=None, timeout=60.0,
                 on_progress=None):
        self.editor = editor
        self.host, self.port = host, port or resolve_port(editor)
        self.token = token if token is not None else read_token(editor)
        self.timeout = timeout
        self._ids = itertools.count(1)
        self._sock = None
        self._buf = b""
        self.events = []  # notificações 'event' recebidas
        self.on_progress = on_progress  # função(evento) chamada a cada evento progress
        self.last_response = self.last_ms = self.last_edited = None
        self.last_attempts = 0

    def connect(self):
        if self._sock:
            return self
        try:
            self._sock = socket.create_connection((self.host, self.port), timeout=self.timeout)
        except OSError as e:
            raise BridgeError(-32010, f"{self.editor} não responde em {self.host}:{self.port} "
                                      f"(o app está aberto?): {e}") from None
        if self.token is None:
            raise BridgeError(-32000, f"token não encontrado em {bridge_home()} nem em PZBRIDGE_TOKEN")
        self._send({"jsonrpc": "2.0", "id": 0, "method": "auth", "params": {"token": self.token}})
        _raise_if_error(self._recv_response(0))
        return self

    def close(self):
        if self._sock:
            try:
                self._sock.close()
            finally:
                self._sock = None

    def __enter__(self):
        return self.connect()

    def __exit__(self, *a):
        self.close()

    def _send(self, obj):
        self._sock.sendall(json.dumps(obj, ensure_ascii=False).encode("utf-8") + b"\n")

    def _readline(self):
        while b"\n" not in self._buf:
            chunk = self._sock.recv(65536)
            if not chunk:
                raise BridgeError(-32010, "conexão fechada pelo app")
            self._buf += chunk
        line, self._buf = self._buf.split(b"\n", 1)
        return json.loads(line.decode("utf-8"))

    def _recv_response(self, rid):
        while True:
            msg = self._readline()
            if "id" not in msg and msg.get("method") == "event":
                ev = msg.get("params", {})
                if ev.get("type") == "progress" and self.on_progress:
                    self.on_progress(ev)
                    continue
                self.events.append(ev)
                continue
            if msg.get("id") == rid:
                return msg

    def _one(self, method, params):
        self.connect()
        rid = next(self._ids)
        self._send({"jsonrpc": "2.0", "id": rid, "method": method, "params": params or {}})
        return self._recv_response(rid)

    def wait_event(self, timeout=None):
        """Bloqueia até chegar um evento (após events.subscribe)."""
        if self.events:
            return self.events.pop(0)
        self.connect()
        old = self._sock.gettimeout()
        self._sock.settimeout(timeout)
        try:
            while True:
                msg = self._readline()
                if "id" not in msg and msg.get("method") == "event":
                    return msg.get("params", {})
        except socket.timeout:
            return None
        finally:
            self._sock.settimeout(old)


# ---------- Inbox ----------

class InboxClient(_Base):
    """Grava pedidos em <work>/pzed_inbox/<editor>/<id>.json e lê <work>/pzed_outbox/<editor>/<id>.json."""
    transport = "inbox"

    def __init__(self, editor="tilezed", root=None, timeout=120.0, poll=0.2):
        self.editor = editor
        self.last_response = self.last_ms = self.last_edited = None
        self.last_attempts = 0
        self.root = root or work_dir()
        self.timeout, self.poll = timeout, poll

    @property
    def inbox(self):
        return os.path.join(self.root, "pzed_inbox", self.editor)

    @property
    def outbox(self):
        return os.path.join(self.root, "pzed_outbox", self.editor)

    def submit(self, method, params=None, rid=None):
        """Só grava o pedido. Retorna o id (nome do arquivo)."""
        rid = rid or time.strftime("%Y%m%d-%H%M%S-") + uuid.uuid4().hex[:6]
        req = {"jsonrpc": "2.0", "id": rid, "method": method, "params": params or {}}
        os.makedirs(self.inbox, exist_ok=True)
        tmp = os.path.join(self.inbox, f"{rid}.json.tmp")
        with open(tmp, "w", encoding="utf-8", newline="\n") as f:
            json.dump(req, f, ensure_ascii=False, indent=1)
        os.replace(tmp, os.path.join(self.inbox, f"{rid}.json"))
        return rid

    def response_path(self, rid):
        return os.path.join(self.outbox, f"{rid}.json")

    def wait(self, rid, timeout=None):
        deadline = time.time() + (self.timeout if timeout is None else timeout)
        p = self.response_path(rid)
        while time.time() < deadline:
            if os.path.exists(p):
                try:
                    with open(p, encoding="utf-8") as f:
                        return json.load(f)
                except ValueError:
                    pass  # ainda sendo gravado
            time.sleep(self.poll)
        raise BridgeError(-32004, f"sem resposta em {p} após {timeout or self.timeout}s "
                                  "(o app está aberto com a inbox ligada?)")

    def _one(self, method, params):
        resp = self.wait(self.submit(method, params))
        result = resp.get("result")
        png = os.path.join(self.outbox, f"{resp.get('id')}.png")
        if isinstance(result, dict) and os.path.exists(png) and "path" not in result:
            result["capturePath"] = png
        return resp

    def close(self):
        pass

    def __enter__(self):
        return self

    def __exit__(self, *a):
        pass


def connect(editor="tilezed", mode=None, **kw):
    """mode: 'tcp' (padrão) ou 'inbox' (env PZED_MODE)."""
    if editor not in EDITORS:
        raise ValueError(f"editor inválido: {editor} (use {', '.join(EDITORS)})")
    mode = mode or os.environ.get("PZED_MODE", "tcp")
    if mode == "inbox":
        return InboxClient(editor, **{k: v for k, v in kw.items() if k in ("root", "timeout", "poll")})
    return TcpClient(editor, **{k: v for k, v in kw.items() if k in ("host", "port", "token", "timeout")})
