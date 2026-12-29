#!/usr/bin/env python3
"""
Hub-wide Classic Bluetooth settings API (docs/API.md 6.11):
- GET /api/bt/settings without bt_settings.json returns {"ok": true, "disable_sniff": false}
- POST /api/bt/settings validates JSON object and boolean disable_sniff (400 otherwise)
- POST /api/bt/settings persists bt_settings.json atomically and GET returns the saved value
- GET /api/bt/settings and POST /api/bt/settings are admin only (403 for a user account)
"""

import base64
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from hub_harness import HubHarness  # noqa: E402

PORT = 9293
PORT_AUTH = 9294
failed = 0


def check(cond, name, detail=""):
    global failed
    if cond:
        print("  PASS %s" % name)
    else:
        failed += 1
        print("  FAIL %s %s" % (name, detail))


def main():
    try:
        with HubHarness(port=PORT) as hub:
            path = os.path.join(hub.data_dir, "bt_settings.json")

            st, r = hub.http_get("/api/bt/settings")
            check(st == 200 and r == {"ok": True, "disable_sniff": False},
                  "GET defaults to disable_sniff=false", (st, r))

            bad_bodies = [
                ({}, "missing disable_sniff"),
                ({"disable_sniff": "true"}, "string disable_sniff"),
                ({"disable_sniff": 1}, "integer disable_sniff"),
                ({"disable_sniff": None}, "null disable_sniff"),
            ]
            for body, label in bad_bodies:
                st, r = hub.http_post("/api/bt/settings", body)
                check(st == 400 and isinstance(r, dict) and r.get("ok") is False,
                      "%s returns 400" % label, (st, r))
            st, r = hub.http_post("/api/bt/settings", None, raw=b"[true]")
            check(st == 400, "array body returns 400", (st, r))
            check(not os.path.exists(path), "invalid requests do not create bt_settings.json")

            st, r = hub.http_post("/api/bt/settings", {"disable_sniff": True})
            check(st == 200 and r == {"ok": True, "disable_sniff": True},
                  "POST disable_sniff=true returns 200", (st, r))
            saved = json.load(open(path)) if os.path.exists(path) else None
            check(saved == {"disable_sniff": True}, "bt_settings.json saved with true", saved)

            st, r = hub.http_get("/api/bt/settings")
            check(st == 200 and r == {"ok": True, "disable_sniff": True},
                  "GET returns saved disable_sniff=true", (st, r))

            st, r = hub.http_post("/api/bt/settings", {"disable_sniff": False})
            check(st == 200 and r == {"ok": True, "disable_sniff": False},
                  "POST disable_sniff=false returns 200", (st, r))
            saved = json.load(open(path)) if os.path.exists(path) else None
            check(saved == {"disable_sniff": False}, "bt_settings.json saved with false", saved)

        users = {
            "auth_enabled": True,
            "users": [
                {"username": "admin", "password": "adminpw1", "role": "admin"},
                {"username": "viewer", "password": "viewerpw", "role": "user"},
            ],
        }
        # not 127.0.0.1: a request from loopback may pass without an account
        with HubHarness(port=PORT_AUTH, host="127.0.0.2", extra_config_files={"users.json": users}) as hub:
            def auth(user, pw):
                return {"Authorization": "Basic " + base64.b64encode(("%s:%s" % (user, pw)).encode()).decode()}

            st, r = hub.http_get("/api/bt/settings", headers=auth("viewer", "viewerpw"))
            check(st == 403, "user role forbidden from GET /api/bt/settings", (st, r))

            st, r = hub.http_post("/api/bt/settings", {"disable_sniff": True}, headers=auth("viewer", "viewerpw"))
            check(st == 403, "user role forbidden from POST /api/bt/settings", (st, r))

            st, r = hub.http_get("/api/bt/settings", headers=auth("admin", "adminpw1"))
            check(st == 200 and r.get("disable_sniff") is False,
                  "admin role may GET /api/bt/settings", (st, r))

            st, r = hub.http_post("/api/bt/settings", {"disable_sniff": True}, headers=auth("admin", "adminpw1"))
            check(st == 200 and r.get("disable_sniff") is True,
                  "admin role may POST /api/bt/settings", (st, r))
    except Exception as exc:
        print("  FAIL exception:", exc)
        return 1

    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
