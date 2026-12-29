#!/usr/bin/env python3
"""The setup page of a plugin (docs/PLUGINS.md, "Setup Pages"), on a running hub_daemon:
 - GET /api/plugins/:id/setup-page: the page with its sandbox headers, the .gz to a client that takes
   it, 406 to one that does not when there is no other, nothing outside the plugin's folder
 - POST /api/plugins/:id/setup: what the plugin receives, its answer with data, the refusals
 - two calls that wait at most: the next is refused, and the Hub goes on answering
"""
import gzip
import http.client
import json
import os
import socket
import sys
import threading

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from hub_harness import HubHarness, PLUGIN_RUN_DIR  # noqa: E402

PORT = 8940
PAGE = b"<!doctype html><p>Setup</p>"
failures = []


def check(cond, name, detail=""):
    print("  [%s] %s%s" % ("PASS" if cond else "FAIL", name, (" (%s)" % (detail,)) if detail != "" and not cond else ""))
    if not cond:
        failures.append(name)


def install(hub, pid, setup=None, files=None):
    d = os.path.join(hub.data_dir, "plugins", pid)
    os.makedirs(os.path.join(d, "bin"), exist_ok=True)
    manifest = {"id": pid, "version": "1.0.0", "entrypoint": "bin/drv", "platform": "any"}
    if setup is not None:
        manifest["setup"] = setup
    with open(os.path.join(d, "manifest.json"), "w") as f:
        json.dump(manifest, f)
    drv = os.path.join(d, "bin", "drv")
    with open(drv, "w") as f:
        f.write("#!/bin/sh\nexec sleep 300\n")
    os.chmod(drv, 0o755)
    for name, data in (files or {}).items():
        with open(os.path.join(d, name), "wb") as f:
            f.write(data)
    return d


def page(pid, accept=None):
    """(status, headers, bytes) of the setup page"""
    conn = http.client.HTTPConnection("127.0.0.1", PORT, timeout=10)
    conn.putrequest("GET", "/api/plugins/%s/setup-page" % pid, skip_accept_encoding=True)
    if accept:
        conn.putheader("Accept-Encoding", accept)
    conn.endheaders()
    r = conn.getresponse()
    data = r.read()
    conn.close()
    return r.status, r.headers, data


def pages(hub):
    print("[-] the page")
    install(hub, "both", {"page": "setup.html"}, {"setup.html": PAGE, "setup.html.gz": gzip.compress(PAGE)})
    install(hub, "packed", {"page": "setup.html"}, {"setup.html.gz": gzip.compress(PAGE)})
    install(hub, "none")
    install(hub, "missing", {"page": "setup.html"})
    install(hub, "outside", {"page": "../both/setup.html"})
    os.symlink("/etc/passwd", os.path.join(install(hub, "linked", {"page": "setup.html"}), "setup.html"))

    st, h, data = page("both")
    check(st == 200 and data == PAGE and h.get("Content-Encoding") is None, "the plain page", (st, data))
    csp = h.get("Content-Security-Policy") or ""
    check("sandbox allow-scripts;" in csp and "default-src 'none'" in csp, "its sandbox policy", csp)
    check(h.get("Cache-Control") == "no-store" and h.get("X-Content-Type-Options") == "nosniff", "not cached, not sniffed")
    for pid in ("both", "packed"):
        st, h, data = page(pid, "gzip, deflate")
        check(st == 200 and h.get("Content-Encoding") == "gzip" and gzip.decompress(data) == PAGE,
              "%s: compressed for a client that takes gzip" % pid, st)
    st, h, data = page("packed")
    check(st == 406 and h.get("Content-Encoding") is None, "only the .gz, a client without gzip: 406", (st, data))
    for pid, want in (("none", 404), ("missing", 404), ("outside", 404), ("linked", 403), ("not-there", 404)):
        st, h, data = page(pid)
        check(st == want and b"root:" not in data, "%s: %d" % (pid, want), (st, data[:80]))


def calls(hub):
    print("[-] the calls")
    install(hub, "driver", {"page": "setup.html"})
    url = "/api/plugins/driver/setup"
    st, r = hub.http_post(url, {"action": "scan"})
    check(st == 400 and "not running" in str(r), "a plugin that does not run: 400", (st, r))
    st, r = hub.http_post("/api/plugins/action", {"id": "driver", "action": "start"})
    check(st == 200, "the plugin starts", (st, r))
    st, r = hub.http_post(url, {"action": "scan"})
    check(st == 400 and "no socket" in str(r), "no socket: 400", (st, r))

    path = os.path.join(PLUGIN_RUN_DIR, "driver.sock")
    sock = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
    sock.bind(path)
    sock.settimeout(5)
    out = {}

    def call(key, body):
        out[key] = hub.http_post(url, body, timeout=20)

    def start(key, body):
        t = threading.Thread(target=call, args=(key, body))
        t.start()
        return t, json.loads(sock.recv(65536))

    def answer(msg, **reply):
        with socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM) as s:
            s.sendto(json.dumps(dict(reply, id=msg["request_id"])).encode(), os.path.join(PLUGIN_RUN_DIR, "hub.sock"))

    try:
        for bad in ([1], {}, {"action": ""}, {"action": "x" * 64}, {"action": 5}):
            st, r = hub.http_post(url, bad)
            check(st == 400, "%.40s: 400" % json.dumps(bad), (st, r))

        t, msg = start("ok", {"action": "scan", "params": {"net": "é"}})
        check(msg.get("plugin_id") == "driver" and msg.get("command") == "setup" and msg.get("action") == "scan"
              and msg.get("params") == {"net": "é"} and msg.get("request_id"), "what the plugin receives", msg)
        data = {"values": {"host": "tv.local"}, "found": ["x" * 3000, 2]}
        answer(msg, ok=True, data=data)
        t.join()
        check(out["ok"][0] == 200 and out["ok"][1].get("ok") is True and out["ok"][1].get("data") == data,
              "its answer, with data", str(out["ok"])[:200])

        t, msg = start("no", {"action": "login"})
        answer(msg, ok=False, reason="wrong_pin")
        t.join()
        check(out["no"] == (400, {"ok": False, "reason": "wrong_pin"}), "the plugin says no: 400 and its reason", out["no"])

        st, r = hub.http_post(url, {"action": "scan", "params": {"text": "x" * 9000}})
        check(st == 413, "more than a plugin reads: 413", (st, r))

        a, first = start("a", {"action": "slow", "timeout_ms": 15000})
        b, second = start("b", {"action": "slow", "timeout_ms": 15000})
        st, r = hub.http_post(url, {"action": "third"}, timeout=5)
        check(st == 409, "two calls wait: the third is refused at once", (st, r))
        st, r = hub.http_get("/api/plugins", timeout=5)
        check(st == 200, "the Hub answers other requests meanwhile", st)
        answer(first, ok=True)
        answer(second, ok=True)
        a.join()
        b.join()
        check(out["a"][0] == 200 and out["b"][0] == 200, "both get their answer", (out["a"], out["b"]))

        t, msg = start("late", {"action": "slow", "timeout_ms": 500})
        t.join()
        check(out["late"][0] == 504, "no answer in time: 504", out["late"])
        answer(msg, ok=True)
        t, msg = start("next", {"action": "scan"})
        answer(msg, ok=True, data={"n": 1})
        t.join()
        check(out["next"][0] == 200 and out["next"][1].get("data") == {"n": 1}, "a late answer is not the next call's", out["next"])
    finally:
        sock.close()
        os.unlink(path)


def main():
    print("[*] test_plugin_setup")
    os.makedirs(PLUGIN_RUN_DIR, exist_ok=True)
    with HubHarness(port=PORT, dry_run=False, env={"HARMONY_MOCK_PLUGINS": "1"}) as hub:
        pages(hub)
        calls(hub)
    print("[-] FAILED: " + ", ".join(failures) if failures else "[+] test_plugin_setup: all passed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
