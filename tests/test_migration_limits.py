#!/usr/bin/env python3
"""Tests for GET /api/limits, >1 GiB storage gating, 16 KB icon hard cap,
and high-to-low capability migration via POST /import?dry_run=1 & ?on_limit=reject|truncate."""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from hub_harness import HubHarness  # noqa: E402

PORT = 8917


def make_activities(count, reverse_order=False):
    acts = []
    for i in range(1, count + 1):
        order = (count + 1 - i) if reverse_order else i
        acts.append({
            "id": str(i),
            "name": f"Activity {i}",
            "type": "Generic",
            "order": order,
            "deviceIds": [],
            "startSequence": [],
            "stopSequence": [],
        })
    return {"activities": acts}


def main():
    # 1. Flash (<=1 GiB) Hub defaults and migration behavior
    with HubHarness(port=PORT, env={"HARMONY_STORAGE_TOTAL_BYTES": str(10 * 1024 * 1024)}) as hub:
        st, body = hub.http_get("/api/limits")
        assert st == 200 and body.get("ok"), f"/api/limits failed: {st} {body}"
        assert body["storage_large"] is False, body
        eff = body["effective"]
        assert eff["max_activities"] == 32, eff
        assert eff["rf_max_activities"] == 32, eff
        assert eff["custom_icon_max_bytes"] == 16384, eff
        assert eff["config_file_max_bytes"] == 1000000, eff

        # POST /api/settings rejects icon size > 16384
        st, body = hub.http_post("/api/settings", {"custom_icon_max_bytes": 32768})
        assert st == 400, f"expected 400 for >16 KB icon, got {st} {body}"

        # POST /api/settings rejects icon count > 128 on <=1 GiB storage
        st, body = hub.http_post("/api/settings", {"custom_icon_max_count": 512})
        assert st == 400, f"expected 400 for >128 icons on flash, got {st} {body}"

        # Dry-run pre-flight catches 35 activities (limit 32) without writing
        bundle = {
            "activities": make_activities(35, reverse_order=True),
            "settings": {"custom_icon_max_bytes": 65536, "custom_icon_max_count": 512},
        }
        st, body = hub.http_post("/import?dry_run=1", {"target": "bundle", "payload": bundle})
        assert st == 200 and body.get("dry_run") is True, (st, body)
        assert body["fit"] is False, body
        assert any(e["key"] == "activities" and e["actual"] == 35 and e["limit"] == 32
                   for e in body["over_limits"]), body
        assert any("16384" in w for w in body["warnings"]), body

        # Default POST /import rejects over-limit bundle with 409 (no silent loss)
        st, body = hub.http_post("/import", {"target": "bundle", "payload": bundle})
        assert st == 409 and body.get("ok") is False, (st, body)
        assert any(e["key"] == "activities" for e in body.get("over_limits", [])), body

        # Explicit ?on_limit=truncate keeps top 32 by order (Activity 4..35 when reverse_order=True)
        st, body = hub.http_post("/import?on_limit=truncate", {"target": "bundle", "payload": bundle})
        assert st == 200 and body.get("ok") is True, (st, body)
        tr = body.get("truncated", [])
        assert any(t["key"] == "activities" and t["kept"] == 32 and t["dropped"] == 3 for t in tr), tr

        st, acts_resp = hub.http_get("/api/activities")
        assert st == 200, (st, acts_resp)
        names = {a["name"] for a in acts_resp.get("activities", [])}
        assert len(names) == 32, len(names)
        assert "Activity 35" in names and "Activity 4" in names, "highest-order activities must survive"
        assert "Activity 1" not in names and "Activity 2" not in names and "Activity 3" not in names

        # Plain sequence > 64 steps (without If) is now refused on import
        big_seq = [{"type": "Delay", "delayMs": 100} for _ in range(65)]
        bad_acts = {"activities": [{"id": "1", "name": "TooLong", "startSequence": big_seq, "stopSequence": []}]}
        st, body = hub.http_post("/import", {"target": "activities", "payload": bad_acts})
        assert st == 400, f"expected 400 for >64 plain steps, got {st} {body}"

    # 2. Large (>1 GiB) storage mode unlocks count/total/config limits, STILL caps icon bytes at 16 KB
    with HubHarness(port=PORT, env={"HARMONY_STORAGE_TOTAL_BYTES": str(16 * 1024 * 1024 * 1024)}) as hub:
        st, body = hub.http_get("/api/limits")
        assert st == 200 and body["storage_large"] is True, (st, body)
        assert body["effective"]["custom_icon_max_count"] == 2048, body
        assert body["effective"]["custom_icon_max_bytes"] == 16384, body
        assert body["effective"]["config_file_max_bytes"] >= 2000000, body

        st, body = hub.http_post("/api/settings", {"custom_icon_max_bytes": 32768})
        assert st == 400, f"16 KB hard cap must hold on >1 GiB storage too, got {st} {body}"
        st, body = hub.http_post("/api/settings", {"custom_icon_max_count": 512})
        assert st == 200 and body["custom_icon_max_count"] == 512, (st, body)

    print("[+] test_migration_limits.py: all checks passed")


if __name__ == "__main__":
    main()
