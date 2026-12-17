"""Headless JA co-op bug report test: host + guest, both file a report through the window (console on stdin).

   python3 tools/ja/report_test.py <.../openjk_sp-headless.app/Contents/MacOS/openjk_sp.arm64> <port> <workdir> [map]
   Pass: both logs say "Bug report saved", the guest log "is with the host"; <workdir>/host/base/bugreports has
   both reports (report.json, track.jsonl, log.txt, shot.jpg)."""
import os, subprocess, sys, time

BIN = sys.argv[1]           # .../openjk_sp-headless.app/Contents/MacOS/openjk_sp.arm64
PORT = sys.argv[2]
WORK = sys.argv[3]
MAP = sys.argv[4] if len(sys.argv) > 4 else "yavin1b"
BASE = "/Users/michalkudrnac/jedi-coop/ja-data/GameData"


def start(name, late):
    home = os.path.join(WORK, name)
    os.makedirs(os.path.join(home, "base"), exist_ok=True)
    args = [BIN, "+set", "fs_basepath", BASE, "+set", "fs_homepath", home, "+set", "vid_hidden", "1",
            "+set", "s_initsound", "0", "+set", "in_mouse", "0", "+set", "r_fullscreen", "0", "+set", "r_mode", "-1",
            "+set", "r_customwidth", "640", "+set", "r_customheight", "480", "+set", "com_skipIntroVideo", "1",
            "+set", "developer", "1", "+set", "coop_port", PORT, "+set", "coop_name", name.capitalize()] + late
    return subprocess.Popen(args, stdin=subprocess.PIPE, stdout=open(os.path.join(WORK, name + ".log"), "wb"),
                            stderr=subprocess.STDOUT, env=dict(os.environ, SDL_MAC_BACKGROUND_APP="1"),
                            start_new_session=True)


def send(p, cmd):
    p.stdin.write((cmd + "\n").encode())
    p.stdin.flush()


def logtext(name):
    with open(os.path.join(WORK, name + ".log"), "rb") as f:
        return f.read().decode("latin-1")


def wait_for(name, text, secs):
    end = time.time() + secs
    while time.time() < end:
        if text in logtext(name):
            return True
        time.sleep(0.5)
    return False


def report(p, name, sentence):
    send(p, "echo REPTEST %s report" % name)
    send(p, "coop_report")
    time.sleep(1.5)
    send(p, "coop_press 141 250 305")     # mouse1 on the text field
    time.sleep(0.5)
    send(p, "coop_type " + sentence)
    time.sleep(0.5)
    send(p, "coop_press 10")              # enter: the field is done
    time.sleep(0.5)
    send(p, "coop_press 141 250 358")     # mouse1 on ODESLAT
    time.sleep(1)


os.makedirs(WORK, exist_ok=True)
host = start("host", ["+coop_host", "+devmap", MAP])
guest = None
try:
    time.sleep(12)
    guest = start("guest", ["+coop_connect", "127.0.0.1:" + PORT])
    ok = wait_for("guest", "bound F8", 120)
    print("guest in game:", ok)
    time.sleep(20)
    report(guest, "guest", "Guest napsal vetu o chybe")
    report(host, "host", "Host vidi chybu \\qtest\\q")
    print("guest report with host:", wait_for("guest", "is with the host", 90))
    time.sleep(2)
    # F8 itself: the key the game bound
    send(guest, "echo REPTEST guest F8")
    send(guest, "coop_press 135")
    time.sleep(1.5)
    send(guest, "coop_press 27")          # Esc: cancel
    time.sleep(1)
finally:
    for p in (host, guest):
        if p:
            p.kill()
