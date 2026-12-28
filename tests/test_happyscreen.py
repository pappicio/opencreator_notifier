"""The page of the touchscreen: the choice, the agent and what it asks for.   python3 tests/test_happyscreen.py BINARY"""
import json, os, subprocess, sys, tempfile, threading, time, urllib.error, urllib.request
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, ROOT + "/server")
from oc_apprise_server import parse_form
bad, PAGE = [], "opencreator_notifier"
sent, refuse = [], []
screen = {"agent": None, "ask": [], "answers": [], "links": 0}


def check(name, ok, detail=""):
    print(("PASS " if ok else "FAIL ") + name + ("" if ok else "   %s" % (detail,)))
    if not ok: bad.append(name)


def wait(test, seconds=9):
    end = time.time() + seconds
    while time.time() < end and not test(): time.sleep(0.05)
    return test()


class Fake(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    def log_message(self, *a): pass
    def out(self, body, code=200):
        body = body if isinstance(body, bytes) else json.dumps(body).encode()
        self.send_response(code); self.send_header("Content-Length", str(len(body))); self.end_headers(); self.wfile.write(body)
    def body(self): return self.rfile.read(int(self.headers["Content-Length"])).decode()


class Moon(Fake):
    def frame(self):
        head = self.rfile.read(2); size = head[1] & 0x7F
        size = int.from_bytes(self.rfile.read(2), "big") if size == 126 else size
        mask = self.rfile.read(4)
        if head[0] & 15 != 1: self.rfile.read(size); return self.frame()        # "are you there?"
        return json.loads(bytes(b ^ mask[k & 3] for k, b in enumerate(self.rfile.read(size))))
    def tell(self, message):
        raw = json.dumps(message).encode()
        self.wfile.write(b"\x81" + (bytes([len(raw)]) if len(raw) < 126 else b"\x7e" + len(raw).to_bytes(2, "big")) + raw); self.wfile.flush()
    def do_GET(self):
        if self.path == "/websocket":
            self.send_response(101); self.end_headers(); self.close_connection = True
            screen["agent"] = self.frame()["params"]; screen["links"] += 1; me = screen["links"]
            self.tell({"jsonrpc": "2.0", "result": {"connection_id": 1}, "id": 1})
            while screen["links"] == me:
                if screen["ask"]:
                    self.tell(dict(screen["ask"].pop(0), jsonrpc="2.0", id=77)); screen["answers"].append(self.frame())
                time.sleep(0.02)
            return None
        if "snapshot" in self.path:
            self.send_response(200); self.send_header("Content-Type", "image/jpeg"); self.send_header("Content-Length", "4"); self.end_headers(); self.wfile.write(b"\xff\xd8\xff\xe0"); return
        if self.path == "/server/info": return self.out({"result": {"klippy_state": "ready", "klippy_connected": True}})
        self.out({"result": {"status": {"print_stats": {"state": "standby", "filename": ""}}}})
    def do_POST(self):          # the Apprise server
        fields, image = parse_form(self.headers["Content-Type"], self.rfile.read(int(self.headers["Content-Length"])))
        sent.append((fields["urls"], bool(image))); self.out({"error": "refused"} if fields["urls"] in refuse else {}, 424 if fields["urls"] in refuse else 200)


def serve(kind):
    s = ThreadingHTTPServer(("127.0.0.1", 0), kind); threading.Thread(target=s.serve_forever, daemon=True).start(); return s.server_port


moon = serve(Moon)
data, F = tempfile.mkdtemp(), "http://127.0.0.1:%d" % moon
os.makedirs(data + "/config")
with open(data + "/config/printer.cfg", "w") as f: f.write("")
service_of = lambda i, name, on: {"id": i, "name": name, "provider": "ntfy", "url": "ntfy://" + i, "enabled": on, "settings": {"server_url": "https://ntfy.sh", "topic": i}}
with open(data + "/config.json", "w") as f:
    json.dump({"services": [service_of("a", "Telegram", True), service_of("b", "Phone", False)], "apprise_server": F, "snapshot_url": F + "/?action=snapshot"}, f)
oc = data + "/opencreator"
os.makedirs(oc + "/bridge/cmd")
with open(oc + "/bridge/cmd/oc-happyscreen", "w") as f: f.write("#!/bin/sh\necho \"$*\" >> %s/pages\necho page $2\n" % data)
os.chmod(oc + "/bridge/cmd/oc-happyscreen", 0o755)
with open(data + "/tunneled.sh", "w") as f: f.write("")           # not executable: SoC mode
os.chmod(data + "/tunneled.sh", 0o644)
with open(data + "/passwd", "w") as f: f.write("me:x:1:1::/:/bin/sh\n")
with open(data + "/shadow", "w") as f: f.write("me:$6$bdnuuWVB7uxayRsk$3OL0ussS41EpFspncjq9wJ6wUQAJzcRFT1BBwMeK0v2fy.Waad.kY.6Mm0HjQQeisJNpE.AcmAYUZMPSe4/xe1:1::::::\n")
env = dict(os.environ, OC_DIR=oc, OC_PLUGIN_ROOT=ROOT, OC_DATA_DIR=data, OC_CONFIG_DIR=data + "/config", OC_LOG_FILE=data + "/log", OC_MOONRAKER_URL=F,
           OC_WEB_PORT="18888", OC_MODE_MARKER=data + "/tunneled.sh", OC_API_CONFIG=data + "/none", OC_PASSWD_FILE=data + "/passwd",
           OC_SHADOW_FILE=data + "/shadow", OC_PY_BASE=sys.executable, PYTHONDONTWRITEBYTECODE="1")
service, cookie = subprocess.Popen([sys.argv[1]], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env=env), {}


def pages():
    try:
        with open(data + "/pages") as f: return f.read().split("\n")[:-1]
    except OSError: return []


def call(path, body=None):
    r = urllib.request.Request("http://127.0.0.1:18888" + path, None if body is None else json.dumps(body).encode(), dict({"Content-Type": "application/json"}, **cookie))
    try:
        with urllib.request.urlopen(r, timeout=20) as x:
            if x.headers["Set-Cookie"]: cookie["Cookie"] = x.headers["Set-Cookie"].split(";")[0]
            return x.status, json.load(x)
    except urllib.error.HTTPError as e: return e.code, {}
    except OSError: return 0, {}


def touch(method, **params):
    count = len(screen["answers"]); screen["ask"].append({"method": method, "params": params})
    wait(lambda: len(screen["answers"]) > count); return screen["answers"][-1]


def state(): return touch("state")["result"]
def line(text, seconds=9): return wait(lambda: text in state()["line"]["text"], seconds)
def saved():
    with open(data + "/config.json") as f: return json.load(f)


EVENTS = ["event:" + k for k in ("printer_started", "started", "paused", "resumed", "complete", "error", "cancelled")]
try:
    check("the choice needs the login", wait(lambda: call("/api/screen")[0] == 401, 20) and call("/api/screen", {"on": True})[0] == 401)
    call("/api/login", {"username": "me", "password": "x"})
    got = call("/api/screen")[1]
    check("off until it is wanted", not got["on"] and got["items"] == [] and not pages() and screen["agent"] is None, got)
    check("what can be ticked", [p["id"] for p in got["parts"]] == ["service", "test", "photo", "plugins", "to:a", "to:b"] + EVENTS and got["parts"][4]["text"] == "To Telegram", got)
    got = call("/api/screen", {"on": True})[1]
    check("switched on: the main ones, the page is put there", got["items"] == ["service", "test", "photo"] and wait(lambda: pages() == ["--own install " + PAGE]), (got, pages()))
    check("signed up to Moonraker", wait(lambda: screen["agent"]) and screen["agent"]["client_name"] == "oc_notifier")
    check("not ticked, not there", "error" in touch("tap", id="to:a", value=False) and "error" in touch("tap", id="plugins", value=False))
    call("/api/screen", {"items": ["service", "test", "photo", "plugins", "to:a", "to:b", "event:paused"]})
    b = touch("buttons")["result"]
    check("parts and values", [i["text"] for i in b["items"]] == ["Notifications", "Send a test", "Send a picture of now", "From the other plugins", "To Telegram", "To Phone", "Print paused"]
          and b["values"]["to:a"] is True and b["values"]["to:b"] is False and "ntfy" not in json.dumps(b), b)
    sent.clear(); touch("tap", id="test")
    check("test", line("Sent to Telegram") and sent == [("ntfy://a", False)], (state(), sent))
    sent.clear(); touch("tap", id="photo")
    check("with the picture", wait(lambda: sent == [("ntfy://a", True)]) and line("Sent to Telegram"), (state(), sent))
    refuse.append("ntfy://a"); touch("tap", id="test")
    check("a service that refuses is said", line("Not sent to Telegram"), state()); refuse.clear()
    rev = state()["rev"]
    touch("tap", id="to:b", value=True); touch("tap", id="event:paused", value=False); touch("tap", id="plugins", value=False)
    check("switches are saved", [s["enabled"] for s in saved()["services"]] == [True, True] and saved()["events"]["paused"] is False
          and saved()["events"]["started"] and saved()["enable_plugins"] is False and saved()["services"][1]["url"] == "ntfy://b", saved())
    touch("tap", id="service", value=False)
    check("all off", line("Notifications are off", 15) and state()["hidden"] == ["test", "photo"] and saved()["enable_service"] is False, state())
    touch("tap", id="service", value=True)
    check("on again", line("On") and state()["hidden"] == [])
    new = {"services": [dict(service_of("a", "Tele", True), url="")]}
    check("a service less and another name", call("/api/config", new)[0] == 200 and state()["rev"] != rev
          and [i["text"] for i in touch("buttons")["result"]["items"]].count("To Tele") == 1 and "To Phone" not in json.dumps(touch("buttons")))
    call("/api/screen", {"on": False}); links = screen["links"]
    check("switched off: page away", wait(lambda: pages()[-1] == "--own remove " + PAGE), pages())
    screen["links"] += 1; time.sleep(3)
    check("and no agent any more", screen["links"] == links + 1)
finally:
    service.terminate(); log = service.communicate()[0]
with open(data + "/log") as f: log += f.read()
check("no errors in the log", "Sanitizer" not in log and "runtime error" not in log and " ERROR " not in log, log[-1500:])
print("ALL OK" if not bad else "FAILED: " + ", ".join(bad)); sys.exit(bool(bad))
