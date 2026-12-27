#!/usr/bin/env python3
"""
Bluetooth reconnect rules, on hub_daemon_test in dry-run mode: after a command
(check_and_trigger_bt_reconnect_for_command in hw_action.c) and at the start of an activity
(bt_activity_event in orchestrator.c). The daemon logs one "BT reconnect trigger" or "BT connect at activity
start" line per device it reconnects; the test reads the log after each request.

A Bluetooth device is reconnected when a command named by its btTriggerCommandName (optionally
"<deviceId>:<command>") is sent to the trigger device, or when a command is sent to the device
itself; a held key does it once, at its press. Never for power-down commands, never for a device
with btAutoReconnect 0, never while no activity runs or starts; the first steps of a start from off
count too. btReconnectDurationSec goes with it: how long hub_btstack tries, 0 without a value, and
for a step of an activity 120 s, once.

When another activity becomes the current one (the Switched point of its start), the hosts of its
Bluetooth devices are connected without a command. Not a device with btAutoReconnect 0, one that waits
for its btTriggerCommandName, or one that is not in the activity. Without btReconnectDurationSec for
120 s, once: a key after them tries without a limit (hub_btstack, test_bt_hub_btstack.c). The same
activity asked for again does it again. A host that is connected already gets the command too:
hub_btstack keeps its link and knows which host the activity uses.

Replaces tests/test_bt_reconnect_trigger.c, which tested a copy of the function kept inside the
test file (the copy had already lost the "no activity" rule).
"""

import json
import os
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from hub_harness import HubHarness, SAMPLE_CONFIG  # noqa: E402

PORT = 9266
MEDIA_BOX = "00:11:22:33:44:88"
TABLET = "00:11:22:33:44:99"
COMBI_BOX = "00:11:22:33:44:CC"
BTHID_STATUS = "/tmp/bthid_status"  # hub_btstack's: the host it is connected to
failed = 0


def check(cond, name, detail=""):
    global failed
    if cond:
        print("  PASS %s" % name)
    else:
        failed += 1
        print("  FAIL %s %s" % (name, detail))


def devices_config():
    with open(os.path.join(SAMPLE_CONFIG, "devices.json")) as f:
        cfg = json.load(f)
    tv = next(d for d in cfg["devices"] if str(d["id"]) == "1")
    ir_power = next(c for c in tv["commands"] if c["name"] == "PowerOn")
    cfg["devices"] += [
        {"id": "5", "name": "Stream Box", "type": "BT", "bdaddr": "00:11:22:33:44:55",
         "btTriggerDeviceId": "1", "btTriggerCommandName": "PowerOn", "btReconnectDelaySec": 0,
         "btReconnectDurationSec": 45, "commands": [{"name": "Home", "keyCode": "HID:0C:0223"}]},
        {"id": "6", "name": "Game Pad", "type": "BT", "bdaddr": "00:11:22:33:44:66",
         "btAutoReconnect": 0, "btTriggerDeviceId": "1", "btTriggerCommandName": "PowerOn",
         "commands": [{"name": "Home", "keyCode": "HID:0C:0223"}]},
        {"id": "7", "name": "Audio Link", "type": "BT", "bdaddr": "00:11:22:33:44:77",
         "btTriggerCommandName": "1:InputHdmi1", "btReconnectDelaySec": 0,
         "commands": [{"name": "Home", "keyCode": "HID:0C:0223"}]},
        {"id": "8", "name": "Media Box", "type": "BT", "bdaddr": MEDIA_BOX, "btReconnectDurationSec": 90,
         "commands": [{"name": "Home", "keyCode": "HID:0C:0223"}]},
        {"id": "11", "name": "Quiet Phone", "type": "BT", "bdaddr": "00:11:22:33:44:BB", "btAutoReconnect": 0,
         "commands": [{"name": "Home", "keyCode": "HID:0C:0223"}]},
        {"id": "9", "name": "Tablet", "type": "BT", "bdaddr": TABLET,
         "commands": [{"name": "Home", "keyCode": "HID:0C:0223"}]},
        {"id": "12", "name": "Combi Box", "type": "Combined", "transports": ["bt", "ir"], "bdaddr": COMBI_BOX,
         "commands": [dict(ir_power, name="IRPower", transport="ir")]},
    ]
    return cfg


def activities_config():
    with open(os.path.join(SAMPLE_CONFIG, "activities.json")) as f:
        cfg = json.load(f)
    home = {"type": "Command", "deviceId": "8", "command": "Home"}
    tv_on = {"type": "Command", "deviceId": "1", "command": "PowerOn"}
    box_on = {"type": "Command", "deviceId": "12", "command": "IRPower"}
    cfg["activities"] += [
        # the TV (infrared), a device with its own trigger, two that never reconnect, and the box
        {"id": "20", "name": "Play Media", "type": "Custom", "deviceIds": ["1", "5", "6", "8", "11"],
         "startSequence": [tv_on, home, {"type": "Switched"}, {"type": "Delay", "delay": 3000}, tv_on],
         "stopSequence": []},
        {"id": "21", "name": "Two Hosts", "type": "Custom", "deviceIds": ["8", "9"],
         "startSequence": [], "stopSequence": []},
        # a command to the box before and after the Switched point, one that a device waits for
        {"id": "22", "name": "Combined Box", "type": "Custom", "deviceIds": ["1", "7", "12"],
         "startSequence": [box_on, {"type": "Command", "deviceId": "1", "command": "InputHdmi1"},
                           {"type": "Switched"}, box_on], "stopSequence": []},
    ]
    # "off" is no activity, whatever devices a configuration gives it
    off = [a for a in cfg["activities"] if str(a["id"]) == "-1"]
    if not off:
        off = [{"id": "-1", "name": "PowerOff", "startSequence": [], "stopSequence": []}]
        cfg["activities"] += off
    off[0]["deviceIds"] = ["8"]
    return cfg


class Log:
    def __init__(self, path):
        self.path = path
        self.pos = 0

    def new_lines(self):
        time.sleep(0.4)
        with open(self.path, "rb") as f:
            f.seek(self.pos)
            data = f.read()
            self.pos = f.tell()
        return data.decode("utf-8", "replace")


def triggered(text):
    names = []
    for line in text.splitlines():
        if "BT reconnect trigger:" in line and "device='" in line:
            names.append(line.split("device='", 1)[1].split("'", 1)[0])
    return names


def connected(text):
    """The hosts connected at an activity start, with the seconds they are tried for"""
    lines = text.splitlines()
    hosts = []
    for i, line in enumerate(lines):
        if "BT connect at activity start:" not in line:
            continue
        addr = line.split("target=", 1)[1].strip()
        sent = [x.split("connect_host ", 1)[1] for x in lines[i + 1:] if "simulated: connect_host " + addr in x]
        hosts.append(sent[0] if sent else "%s not sent" % addr)
    return hosts


def switch(hub, activity, sending_ok=False):
    """Asks for an activity and waits until the Hub is in it (sending_ok: its last steps may still go out)"""
    st, r = hub.http_post("/api/activity", {"activity": activity})
    check(st == 200, "activity %s asked for" % activity, "%s %s" % (st, r))
    return wait_for(hub, activity, sending_ok)


def wait_for(hub, activity, sending_ok=False):
    for _ in range(60):
        st, a = hub.http_get("/api/activity")
        if isinstance(a, dict) and str(a.get("activity")) == activity and not a.get("busy") and \
                (sending_ok or not a.get("sending")):
            return a
        time.sleep(0.1)
    check(False, "the Hub is in activity %s" % activity, str(a))
    return a


def activity_starts(hub, log):
    print("[-] an activity starts")
    a = switch(hub, "20", sending_ok=True)
    text = log.new_lines()
    check(connected(text) == ["%s 90" % MEDIA_BOX],
          "from off: its Bluetooth host is connected, for its btReconnectDurationSec; not the one with "
          "its own trigger, the one with btAutoReconnect 0 or one of another activity", str(connected(text)))
    check(triggered(text) == ["Stream Box", "Media Box"],
          "the steps before the Switched point count: the TV's PowerOn for the device that waits for it, "
          "and a key for the box itself", text)
    check("connect_host 00:11:22:33:44:55 45\n" in text, "the waiting device is tried from off as well", text)
    # the last step still runs after the host was connected
    for _ in range(20):
        if a.get("sending"):
            break
        time.sleep(0.05)
        a = hub.http_get("/api/activity")[1] or {}
    check(a.get("sending") is True, "it does not wait for the steps after the Switched point", str(a))
    wait_for(hub, "20")
    time.sleep(1)
    text = log.new_lines()
    check("BT connect at activity start:" not in text, "once, not again when the last step went out", text)
    check(triggered(text) == ["Stream Box"], "that step is the command the device with its own trigger waits for", text)

    switch(hub, "20", sending_ok=True)
    got = connected(log.new_lines())
    check(got == ["%s 90" % MEDIA_BOX], "asked for again while it runs: its host again", str(got))
    wait_for(hub, "20")
    log.new_lines()

    switch(hub, "21")
    got = connected(log.new_lines())
    check(sorted(got) == ["%s 90" % MEDIA_BOX, "%s 120 once" % TABLET],
          "another activity: every host of it, for 120 s without the setting", str(got))

    switch(hub, "-1")
    check(connected(log.new_lines()) == [], "a power off connects nothing")

    with open(BTHID_STATUS, "w") as f:
        json.dump({"ok": True, "state": "listening", "target": MEDIA_BOX}, f, separators=(",", ":"))
    try:
        switch(hub, "21")
        got = connected(log.new_lines())
        check(sorted(got) == ["%s 90" % MEDIA_BOX, "%s 120 once" % TABLET],
              "a host that is connected already gets it too: hub_btstack leaves its link alone", str(got))
    finally:
        os.unlink(BTHID_STATUS)
    switch(hub, "-1")
    log.new_lines()


def steps_have_the_limit(hub, log):
    print("[-] the steps of an activity start, for devices without btReconnectDurationSec")
    switch(hub, "22")
    time.sleep(1)
    text = log.new_lines()
    sent = [x.split("connect_host ", 1)[1] for x in text.splitlines() if "simulated: connect_host " in x]
    # the start switches the TV on by itself, which the Stream Box waits for
    check(triggered(text) == ["Stream Box", "Combi Box", "Audio Link", "Combi Box"], "its steps connect the hosts", text)
    check(sorted(sent) == ["00:11:22:33:44:55 45", "00:11:22:33:44:77 120 once"] + ["%s 120 once" % COMBI_BOX] * 3,
          "each of them for 120 s, once, as the Switched point; a time that is set stays", str(sent))
    hub.http_post("/api/ir-send", {"deviceId": "12", "command": "IRPower"})
    text = log.new_lines()
    check("connect_host %s 0\n" % COMBI_BOX in text, "a command that is no step: without a limit", text)
    switch(hub, "-1")
    log.new_lines()


def main():
    log_path = tempfile.mktemp(prefix="bt_trigger_", suffix=".log")
    try:
        with HubHarness(port=PORT, log_path=log_path,
                        # the trigger lines are developer-level lines (payload/source/hub_log.h)
                        extra_config_files={"devices.json": devices_config(),
                                            "activities.json": activities_config(), "log_level": "2\n"}) as hub:
            log = Log(log_path)
            log.new_lines()

            print("[-] no activity running: nothing is reconnected")
            hub.http_post("/api/ir-send", {"deviceId": "1", "command": "PowerOn"})
            check(triggered(log.new_lines()) == [], "PowerOn while off triggers nothing")

            activity_starts(hub, log)
            steps_have_the_limit(hub, log)

            st, r = hub.http_post("/api/activity", {"activity": "10"})
            check(st == 200, "activity 10 starts", "%s %s" % (st, r))
            for _ in range(50):
                st, a = hub.http_get("/api/activity")
                if isinstance(a, dict) and str(a.get("activity")) == "10" and not a.get("busy"):
                    break
                time.sleep(0.2)
            log.new_lines()

            print("[-] activity running")
            hub.http_post("/api/ir-send", {"deviceId": "1", "command": "PowerOn"})
            text = log.new_lines()
            got = triggered(text)
            check(got == ["Stream Box"], "PowerOn on the trigger device reconnects its BT device only",
                  str(got))
            check("connect_host 00:11:22:33:44:55 45\n" in text, "it is tried for its btReconnectDurationSec", text)

            hub.http_post("/api/ir-send", {"deviceId": "1", "command": "InputHdmi1"})
            text = log.new_lines()
            got = triggered(text)
            check(got == ["Audio Link"], "\"<deviceId>:<command>\" trigger form", str(got))
            check("connect_host 00:11:22:33:44:77 0\n" in text, "without the setting it is tried without a limit", text)

            hub.http_post("/api/ir-send", {"deviceId": "1", "command": "PowerOff"})
            check(triggered(log.new_lines()) == [], "a power-down command never reconnects")

            hub.http_post("/api/ir-send", {"deviceId": "5", "command": "Home"})
            got = triggered(log.new_lines())
            check(got == ["Stream Box"], "a command for the BT device itself reconnects it", str(got))

            print("[-] held keys")
            for dev, name, box in (("1", "InputHdmi1", "Audio Link"), ("5", "Home", "Stream Box")):
                for action in ("press", "hold", "hold", "release"):
                    st, r = hub.http_post("/api/ir-send", {"deviceId": dev, "command": name, "action": action})
                    if dev == "1":  # no hub_btstack here: a key of the Bluetooth device itself fails
                        check(st == 200, "%s of %s" % (action, name), "%s %s" % (st, r))
                got = triggered(log.new_lines())
                check(got == [box], "%s held: one reconnect, at the press" % name, str(got))

            hub.http_post("/api/ir-send", {"deviceId": "6", "command": "Home"})
            check(triggered(log.new_lines()) == [], "btAutoReconnect 0: never reconnected")
    finally:
        try:
            os.unlink(log_path)
        except OSError:
            pass

    if failed:
        print("[-] %d check(s) failed" % failed)
        sys.exit(1)
    print("[+] BT reconnect trigger: all checks passed")


if __name__ == "__main__":
    main()
