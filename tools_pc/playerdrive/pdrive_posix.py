#!/usr/bin/env python3
# pdrive_posix.py -- the macOS + Linux/X11 twin of pdrive.ps1 (player-realistic release chaos driver).
# Launches the game the way a player does (no args, no GE_* env), drives it with real OS input events
# (macOS: CoreGraphics CGEventPost; Linux: X11 XTest), takes F12 shots, records what it did. Same step
# language as pdrive.ps1 (see its header), plus:
#   cmdtab        switch to another app and back is up to the script: macOS Cmd-Tab, Linux Alt-Tab
#   point gx gy   pointer to front-end UI coords (440x330, centred 4:3 region of the client area)
#   waitlog re s  wait up to s seconds for regex re in data/ge007.log (WAITLOG ok / MISS)
# Needs: macOS -- Accessibility for the calling process (ssh: sshd-keygen-wrapper); Linux -- a logged-in
# X11 session (DISPLAY set; libX11 + libXtst). System python3 + ctypes only, nothing to install.
#   python3 pdrive_posix.py <gamedir> <script.txt> <outdir> [exe]
import ctypes, ctypes.util, glob, os, random, re, shutil, subprocess, sys, time

game, script, out = sys.argv[1], sys.argv[2], sys.argv[3]
MAC = sys.platform == "darwin"
exe = sys.argv[4] if len(sys.argv) > 4 else ("ge007.aarch64" if MAC else "ge007.x86_64")
os.makedirs(out, exist_ok=True)
steplog = open(os.path.join(out, "steps.log"), "a", buffering=1)
memcsv = open(os.path.join(out, "mem.csv"), "w", buffering=1); memcsv.write("t_ms,rss_mb\n")
t0 = time.monotonic(); seq = 0; proc = None; last_mem = -60.0
def ms(): return int((time.monotonic() - t0) * 1000)
def log(m): line = "%8d %s" % (ms(), m); steplog.write(line + "\n"); print(line, flush=True)
def alive(): return proc is not None and proc.poll() is None
MODS = ("LShift", "LCtrl", "Alt", "Cmd")


class MacBackend:
    KC = dict(W=13, A=0, S=1, D=2, E=14, Q=12, R=15, F=3, X=7, Z=6, Space=49, Return=36, Enter=36, Tab=48,
              Escape=53, Esc=53, Backspace=51, LShift=56, LCtrl=59, Alt=58, Cmd=55, F4=118, F10=109,
              F11=103, F12=111, Up=126, Down=125, Left=123, Right=124, **{"1": 18, "2": 19, "3": 20})
    FLAG = {"LShift": 0x20000, "LCtrl": 0x40000, "Alt": 0x80000, "Cmd": 0x100000}
    TITLEBAR = int(os.environ.get("PD_TITLEBAR", "28"))   # points above the content area

    def __init__(self):
        class CGPoint(ctypes.Structure): _fields_ = [("x", ctypes.c_double), ("y", ctypes.c_double)]
        self.P = CGPoint
        cg = self.cg = ctypes.CDLL(ctypes.util.find_library("ApplicationServices"))
        V = ctypes.c_void_p
        cg.CGEventCreateKeyboardEvent.restype = V; cg.CGEventCreateKeyboardEvent.argtypes = [V, ctypes.c_uint16, ctypes.c_bool]
        cg.CGEventCreateMouseEvent.restype = V; cg.CGEventCreateMouseEvent.argtypes = [V, ctypes.c_uint32, CGPoint, ctypes.c_uint32]
        cg.CGEventCreate.restype = V; cg.CGEventCreate.argtypes = [V]
        cg.CGEventGetLocation.restype = CGPoint; cg.CGEventGetLocation.argtypes = [V]
        cg.CGEventPost.argtypes = [ctypes.c_uint32, V]
        cg.CGEventSetFlags.argtypes = [V, ctypes.c_uint64]
        cg.CGEventSetIntegerValueField.argtypes = [V, ctypes.c_uint32, ctypes.c_int64]
        cg.CGEventCreateScrollWheelEvent.restype = V
        cg.CGEventCreateScrollWheelEvent.argtypes = [V, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_int32]
        self.cf = ctypes.CDLL(ctypes.util.find_library("CoreFoundation")); self.cf.CFRelease.argtypes = [V]
        self.flags = 0

    def _post(self, e): self.cg.CGEventPost(0, e); self.cf.CFRelease(e)
    def key(self, name, down):
        e = self.cg.CGEventCreateKeyboardEvent(None, self.KC[name], down)
        if name in self.FLAG: self.flags = (self.flags | self.FLAG[name]) if down else (self.flags & ~self.FLAG[name])
        self.cg.CGEventSetFlags(e, self.flags); self._post(e)
    def _cursor(self):
        e = self.cg.CGEventCreate(None); p = self.cg.CGEventGetLocation(e); self.cf.CFRelease(e); return p
    def _mouse(self, kind, x, y, dx=0, dy=0):
        e = self.cg.CGEventCreateMouseEvent(None, kind, self.P(x, y), 1 if kind in (3, 4) else 0)
        if kind == 5: self.cg.CGEventSetIntegerValueField(e, 4, dx); self.cg.CGEventSetIntegerValueField(e, 5, dy)
        self._post(e)
    def move_rel(self, dx, dy): p = self._cursor(); self._mouse(5, p.x + dx, p.y + dy, dx, dy)
    def button(self, right, down): p = self._cursor(); self._mouse((3 if down else 4) if right else (1 if down else 2), p.x, p.y)
    def wheel(self, n): self._post(self.cg.CGEventCreateScrollWheelEvent(None, 0, 1, n))

    def osa(self, src, timeout=10):
        try:
            r = subprocess.run(["osascript", "-e", src], capture_output=True, text=True, timeout=timeout)
            return r.stdout.strip() if r.returncode == 0 else "ERR:" + r.stderr.strip()
        except subprocess.TimeoutExpired: return "ERR:timeout"
    def _p(self, pid): return 'first process whose unix id is %d' % pid
    def nwin(self, pid):
        r = self.osa('tell application "System Events" to count windows of (%s)' % self._p(pid))
        return int(r) if r.isdigit() else 0
    def is_front(self, pid): return self.osa('tell application "System Events" to frontmost of (%s)' % self._p(pid)) == "true"
    def focus(self, pid): self.osa('tell application "System Events" to set frontmost of (%s) to true' % self._p(pid))
    def point_ui(self, pid, gx, gy):
        r = self.osa('tell application "System Events" to get {position, size} of window 1 of (%s)' % self._p(pid))
        try: x, y, w, h = [float(v) for v in r.split(",")]
        except ValueError: return False
        y += self.TITLEBAR; h -= self.TITLEBAR
        if self.osa('tell application "System Events" to get value of attribute "AXFullScreen" of window 1 of (%s)' % self._p(pid)) == "true":
            y -= self.TITLEBAR; h += self.TITLEBAR
        sx, sy = fit43(x, y, w, h, gx, gy)
        self._mouse(5, sx, sy); return True
    def pointer_into(self, pid):   # a player's pointer is over their window before they click
        r = self.osa('tell application "System Events" to get {position, size} of window 1 of (%s)' % self._p(pid))
        try: x, y, w, h = [float(v) for v in r.split(",")]
        except ValueError: return False
        c = self._cursor()
        if x + 8 < c.x < x + w - 8 and y + self.TITLEBAR + 4 < c.y < y + h - 8: return False
        self._mouse(5, x + w / 2, y + self.TITLEBAR + (h - self.TITLEBAR) / 2); return True
    def _attr(self, pid, a, v): return self.osa('tell application "System Events" to set value of attribute "%s" of window 1 of (%s) to %s' % (a, self._p(pid), v))
    def minimize(self, pid): return self._attr(pid, "AXMinimized", "true")
    def restore(self, pid): return self._attr(pid, "AXMinimized", "false")
    def fullscreen(self, pid): return self._attr(pid, "AXFullScreen", "true")
    def resize(self, pid, w, h): return self.osa('tell application "System Events" to set size of window 1 of (%s) to {%d, %d}' % (self._p(pid), w, h))
    def close(self, pid): return self.osa('tell application "System Events" to click (first button of window 1 of (%s) whose subrole is "AXCloseButton")' % self._p(pid))
    def appswitch(self): self.key("Cmd", True); time.sleep(0.04); tap("Tab"); time.sleep(0.15); self.key("Cmd", False)
    def windows(self, pid): return self.osa('tell application "System Events" to get name of every window of (%s)' % self._p(pid))


class X11Backend:
    KS = dict(W="w", A="a", S="s", D="d", E="e", Q="q", R="r", F="f", X="x", Z="z", Space="space", Return="Return",
              Enter="Return", Tab="Tab", Escape="Escape", Esc="Escape", Backspace="BackSpace", LShift="Shift_L",
              LCtrl="Control_L", Alt="Alt_L", Cmd="Super_L", F4="F4", F10="F10", F11="F11", F12="F12",
              Up="Up", Down="Down", Left="Left", Right="Right", **{"1": "1", "2": "2", "3": "3"})

    def __init__(self):
        U, L, V, I = ctypes.c_ulong, ctypes.c_long, ctypes.c_void_p, ctypes.c_int
        x = self.x = ctypes.CDLL(ctypes.util.find_library("X11") or "libX11.so.6")
        t = self.t = ctypes.CDLL(ctypes.util.find_library("Xtst") or "libXtst.so.6")
        x.XOpenDisplay.restype = V; x.XOpenDisplay.argtypes = [ctypes.c_char_p]
        self.d = x.XOpenDisplay(None)
        if not self.d: sys.exit("pdrive_posix: cannot open X display (DISPLAY=%s)" % os.environ.get("DISPLAY"))
        x.XDefaultRootWindow.restype = U; x.XDefaultRootWindow.argtypes = [V]
        x.XStringToKeysym.restype = U; x.XStringToKeysym.argtypes = [ctypes.c_char_p]
        x.XKeysymToKeycode.restype = ctypes.c_ubyte; x.XKeysymToKeycode.argtypes = [V, U]
        x.XFlush.argtypes = [V]; x.XSync.argtypes = [V, I]
        x.XInternAtom.restype = U; x.XInternAtom.argtypes = [V, ctypes.c_char_p, I]
        x.XQueryTree.argtypes = [V, U, ctypes.POINTER(U), ctypes.POINTER(U), ctypes.POINTER(ctypes.POINTER(U)), ctypes.POINTER(ctypes.c_uint)]
        x.XGetWindowProperty.argtypes = [V, U, U, L, L, I, U, ctypes.POINTER(U), ctypes.POINTER(I), ctypes.POINTER(U), ctypes.POINTER(U), ctypes.POINTER(ctypes.POINTER(ctypes.c_ubyte))]
        x.XFree.argtypes = [V]
        x.XGetGeometry.argtypes = [V, U, ctypes.POINTER(U), ctypes.POINTER(I), ctypes.POINTER(I), ctypes.POINTER(ctypes.c_uint), ctypes.POINTER(ctypes.c_uint), ctypes.POINTER(ctypes.c_uint), ctypes.POINTER(ctypes.c_uint)]
        x.XTranslateCoordinates.argtypes = [V, U, U, I, I, ctypes.POINTER(I), ctypes.POINTER(I), ctypes.POINTER(U)]
        x.XGetInputFocus.argtypes = [V, ctypes.POINTER(U), ctypes.POINTER(I)]
        x.XSendEvent.argtypes = [V, U, I, L, V]
        x.XIconifyWindow.argtypes = [V, U, I]; x.XMapRaised.argtypes = [V, U]; x.XResizeWindow.argtypes = [V, U, ctypes.c_uint, ctypes.c_uint]
        t.XTestFakeKeyEvent.argtypes = [V, ctypes.c_uint, I, U]
        t.XTestFakeButtonEvent.argtypes = [V, ctypes.c_uint, I, U]
        t.XTestFakeMotionEvent.argtypes = [V, I, I, I, U]
        t.XTestFakeRelativeMotionEvent.argtypes = [V, I, I, U]
        self.root = x.XDefaultRootWindow(self.d); self.U = U
        self.a_pid = x.XInternAtom(self.d, b"_NET_WM_PID", 0)

    def _f(self): self.x.XFlush(self.d)
    def key(self, name, down):
        kc = self.x.XKeysymToKeycode(self.d, self.x.XStringToKeysym(self.KS[name].encode()))
        self.t.XTestFakeKeyEvent(self.d, kc, 1 if down else 0, 0); self._f()
    def move_rel(self, dx, dy): self.t.XTestFakeRelativeMotionEvent(self.d, dx, dy, 0); self._f()
    def button(self, right, down): self.t.XTestFakeButtonEvent(self.d, 3 if right else 1, 1 if down else 0, 0); self._f()
    def wheel(self, n):
        b = 4 if n > 0 else 5
        for _ in range(max(1, abs(n))): self.t.XTestFakeButtonEvent(self.d, b, 1, 0); self.t.XTestFakeButtonEvent(self.d, b, 0, 0)
        self._f()

    def _prop_card(self, w, atom):
        U, I = self.U, ctypes.c_int
        at, af, n, rest = U(), I(), U(), U(); data = ctypes.POINTER(ctypes.c_ubyte)()
        if self.x.XGetWindowProperty(self.d, w, atom, 0, 1, 0, 0, ctypes.byref(at), ctypes.byref(af), ctypes.byref(n), ctypes.byref(rest), ctypes.byref(data)) != 0 or not data:
            return None
        v = ctypes.cast(data, ctypes.POINTER(ctypes.c_ulong))[0] if n.value else None
        self.x.XFree(data); return v
    def _children(self, w):
        U = self.U; r, p, ch, n = U(), U(), ctypes.POINTER(U)(), ctypes.c_uint()
        if not self.x.XQueryTree(self.d, w, ctypes.byref(r), ctypes.byref(p), ctypes.byref(ch), ctypes.byref(n)): return []
        out = [ch[i] for i in range(n.value)]
        if ch: self.x.XFree(ch)
        return out
    def _geom(self, w):
        U, I = self.U, ctypes.c_int
        r, x, y, ww, hh, bw, dp = U(), I(), I(), ctypes.c_uint(), ctypes.c_uint(), ctypes.c_uint(), ctypes.c_uint()
        if not self.x.XGetGeometry(self.d, w, ctypes.byref(r), ctypes.byref(x), ctypes.byref(y), ctypes.byref(ww), ctypes.byref(hh), ctypes.byref(bw), ctypes.byref(dp)): return None
        ax, ay, c = I(), I(), U()
        self.x.XTranslateCoordinates(self.d, w, self.root, 0, 0, ctypes.byref(ax), ctypes.byref(ay), ctypes.byref(c))
        return ax.value, ay.value, ww.value, hh.value
    def win(self, pid):   # the largest window carrying _NET_WM_PID == pid
        best, area, stack = None, 0, [self.root]
        while stack:
            w = stack.pop(); stack += self._children(w)
            if self._prop_card(w, self.a_pid) == pid:
                g = self._geom(w)
                if g and g[2] * g[3] > area: best, area = w, g[2] * g[3]
        return best
    def nwin(self, pid): return 1 if self.win(pid) else 0
    def is_front(self, pid):
        w = self.win(pid); f, rv = self.U(), ctypes.c_int()
        self.x.XGetInputFocus(self.d, ctypes.byref(f), ctypes.byref(rv))
        return bool(w) and (f.value == w or f.value in self._children(w))
    def _client_msg(self, w, atom, *data):
        # XClientMessageEvent inside a 24-long XEvent union
        ev = (ctypes.c_long * 24)()
        ev[0] = 33; ev[1] = 0; ev[2] = 1; ev[3] = ctypes.cast(self.d, ctypes.c_void_p).value or 0
        ev[4] = w; ev[5] = self.x.XInternAtom(self.d, atom, 0); ev[6] = 32
        for i, v in enumerate(data): ev[7 + i] = v
        self.x.XSendEvent(self.d, self.root, 0, (1 << 20) | (1 << 19), ctypes.byref(ev)); self._f()
    def focus(self, pid):
        w = self.win(pid)
        if w: self._client_msg(w, b"_NET_ACTIVE_WINDOW", 2, 0, 0)
    def point_ui(self, pid, gx, gy):
        w = self.win(pid); g = w and self._geom(w)
        if not g: return False
        sx, sy = fit43(*g, gx, gy)
        self.t.XTestFakeMotionEvent(self.d, -1, int(sx), int(sy), 0); self._f(); return True
    def pointer_into(self, pid):
        w = self.win(pid); g = w and self._geom(w)
        if not g: return False
        U, I = self.U, ctypes.c_int; r, c, rx, ry, wx, wy, m = U(), U(), I(), I(), I(), I(), ctypes.c_uint()
        self.x.XQueryPointer.argtypes = [ctypes.c_void_p, U, ctypes.POINTER(U), ctypes.POINTER(U), ctypes.POINTER(I), ctypes.POINTER(I), ctypes.POINTER(I), ctypes.POINTER(I), ctypes.POINTER(ctypes.c_uint)]
        self.x.XQueryPointer(self.d, self.root, ctypes.byref(r), ctypes.byref(c), ctypes.byref(rx), ctypes.byref(ry), ctypes.byref(wx), ctypes.byref(wy), ctypes.byref(m))
        x, y, ww, hh = g
        if x + 8 < rx.value < x + ww - 8 and y + 8 < ry.value < y + hh - 8: return False
        self.t.XTestFakeMotionEvent(self.d, -1, int(x + ww / 2), int(y + hh / 2), 0); self._f(); return True
    def minimize(self, pid): w = self.win(pid); return "ok" if w and self.x.XIconifyWindow(self.d, w, 0) else "FAILED"
    def restore(self, pid): w = self.win(pid); w and self.x.XMapRaised(self.d, w); self._f(); return "ok" if w else "FAILED"
    def fullscreen(self, pid):
        w = self.win(pid)
        if not w: return "FAILED"
        self._client_msg(w, b"_NET_WM_STATE", 1, self.x.XInternAtom(self.d, b"_NET_WM_STATE_FULLSCREEN", 0), 0, 2); return "ok"
    def resize(self, pid, ww, hh): w = self.win(pid); w and self.x.XResizeWindow(self.d, w, ww, hh); self._f(); return "ok" if w else "FAILED"
    def close(self, pid):
        w = self.win(pid)
        if not w: return "FAILED"
        self._client_msg(w, b"_NET_CLOSE_WINDOW", 0, 2); return "ok"
    def appswitch(self): self.key("Alt", True); time.sleep(0.04); tap("Tab"); time.sleep(0.15); self.key("Alt", False)
    def windows(self, pid): return "win=%s" % self.win(pid)


def fit43(x, y, w, h, gx, gy):   # front-end UI (440x330) -> screen, across the centred 4:3 region
    vw, vh, ox, oy = w, h, 0.0, 0.0
    if w / h > 4.0 / 3.0: vw = h * 4.0 / 3.0; ox = (w - vw) / 2
    else: vh = w * 3.0 / 4.0; oy = (h - vh) / 2
    return x + ox + gx / 440.0 * vw, y + oy + gy / 330.0 * vh


B = MacBackend() if MAC else X11Backend()
def tap(name, hold=60): B.key(name, True); time.sleep(hold / 1000); B.key(name, False)
held = set()

def ensure_focus(why):
    if not alive() or B.is_front(proc.pid): return
    B.focus(proc.pid); time.sleep(0.25)
    log("FOCUS-RESTORE before '%s' -> %s" % (why, "ok" if B.is_front(proc.pid) else "FAILED"))

def sample_mem(force=False):
    global last_mem
    if not alive(): return
    if force or time.monotonic() - last_mem >= 60:
        last_mem = time.monotonic()
        r = subprocess.run(["ps", "-o", "rss=", "-p", str(proc.pid)], capture_output=True, text=True).stdout.strip()
        if r: memcsv.write("%d,%.1f\n" % (ms(), int(r) / 1024))

def shot(name):
    global seq
    pngs = lambda: set(glob.glob(os.path.join(game, "**", "*.png"), recursive=True))
    before = pngs(); ensure_focus("shot " + name); tap("F12")
    new = None; dl = time.monotonic() + 8   # 8 s: the X220 can take >4 s to write a PNG
    while time.monotonic() < dl and not new:
        time.sleep(0.2); n = pngs() - before
        if n: new = max(n, key=os.path.getmtime)
    seq += 1
    if new:
        dst = os.path.join(out, "%03d_%s.png" % (seq, name)); shutil.copy(new, dst); log("shot %s -> %s" % (name, dst))
    else: log("shot %s -> NO FILE (game not drawing / not focused / not running)" % name)

log("pdrive_posix start platform=%s game=%s script=%s" % ("mac" if MAC else "x11", game, script))
if not MAC:   # a locked GNOME/KDE session swallows every XTest event: fail loudly, never sweep a lock screen
    try:
        sid = subprocess.run(["loginctl", "show-user", str(os.getuid()), "-p", "Display", "--value"], capture_output=True, text=True).stdout.strip()
        locked = sid and subprocess.run(["loginctl", "show-session", sid, "-p", "LockedHint", "--value"], capture_output=True, text=True).stdout.strip() == "yes"
    except OSError: locked = False
    if locked:
        log("ABORT: the desktop session is LOCKED (loginctl LockedHint=yes); unlock it and disable the lock screen first")
        sys.exit(3)
for raw in open(script):
    line = raw.split("#", 1)[0].strip()
    if not line: continue
    p = line.split(); cmd = p[0].lower(); sample_mem()
    if cmd == "relaunch":
        if alive(): continue
        log("relaunch: previous process exited rc=%s" % (proc.returncode if proc else "n/a")); cmd = "launch"
    if proc is not None and not alive() and cmd not in ("launch", "expectexit", "log", "wait", "oshot"):
        log("SKIP '%s' (process exited rc=%s)" % (line, proc.returncode)); continue
    if cmd == "launch":
        # F10 > Restart Game relaunches the game as a NEW process the driver does not own; close any
        # instance of this exe still running so two games never share the desktop
        exe_path = os.path.join(game, exe)
        for op in subprocess.run(["pgrep", "-f", "^" + re.escape(exe_path)], capture_output=True, text=True).stdout.split():
            if proc is None or int(op) != proc.pid:
                log("closing a stray instance pid=%s (a self-relaunch via F10 Restart Game)" % op)
                subprocess.run(["kill", op]); time.sleep(2); subprocess.run(["kill", "-9", op], capture_output=True)
        env = {k: v for k, v in os.environ.items() if not k.startswith("GE_")}
        proc = subprocess.Popen([os.path.join(game, exe)], cwd=game, env=env, stdin=subprocess.DEVNULL,
                                stdout=open(os.path.join(out, "stdout.txt"), "a"), stderr=subprocess.STDOUT)
        s = time.monotonic()
        while alive() and B.nwin(proc.pid) == 0 and time.monotonic() - s < 180: time.sleep(0.5)
        log("launch pid=%d windows=%d after %d ms" % (proc.pid, B.nwin(proc.pid) if alive() else 0, int((time.monotonic() - s) * 1000)))
        ensure_focus("launch"); sample_mem(True)
    elif cmd == "wait": time.sleep(int(p[1]) / 1000)
    elif cmd == "key": ensure_focus(line); tap(p[1], int(p[2]) if len(p) > 2 else 60); log(line)
    elif cmd == "hold": ensure_focus(line); tap(p[1], int(p[2])); log(line)
    elif cmd == "combo":
        ensure_focus(line); ks = p[1].split("+")
        for k in ks: B.key(k, True); held.add(k); time.sleep(0.04)
        for k in reversed(ks): B.key(k, False); held.discard(k); time.sleep(0.02)
        log(line)
    elif cmd == "cmdtab":
        B.appswitch(); time.sleep(0.3); log("appswitch away -> game frontmost=%s" % B.is_front(proc.pid))
    elif cmd == "click":
        ensure_focus(line); right = len(p) > 1 and p[1] == "right"; hold = int(p[2]) if len(p) > 2 else 60
        if B.pointer_into(proc.pid): log("pointer moved into the window")
        B.button(right, True); time.sleep(hold / 1000); B.button(right, False); log(line)
    elif cmd == "move":
        ensure_focus(line); n = int(p[3]) if len(p) > 3 else 20; st = int(p[4]) if len(p) > 4 else 8
        for _ in range(n): B.move_rel(int(p[1]) // n, int(p[2]) // n); time.sleep(st / 1000)
        log(line)
    elif cmd == "point":
        ensure_focus(line); ok = B.point_ui(proc.pid, float(p[1]), float(p[2])); time.sleep(0.03)
        B.move_rel(1, 0); time.sleep(0.03); B.move_rel(-1, 0)   # a real motion event for SDL
        log("%s -> %s" % (line, "ok" if ok else "FAILED"))
    elif cmd == "waitlog":
        rx = re.compile(p[1]); lim = float(p[2]); s = time.monotonic(); hit = False; lf = os.path.join(game, "data", "ge007.log")
        while time.monotonic() - s < lim and alive():
            try:
                with open(lf, errors="replace") as f:
                    if rx.search(f.read()): hit = True; break
            except OSError: pass
            time.sleep(0.5)
        log("WAITLOG %s '%s' after %d ms%s" % ("ok" if hit else "MISS", p[1], int((time.monotonic() - s) * 1000), "" if hit or alive() else " (process exited)"))
    elif cmd == "wheel": ensure_focus(line); B.wheel(int(p[1]) // 120 or 1); log(line)
    elif cmd == "shot": shot(p[1])
    elif cmd == "oshot": log("oshot %s -> skipped (no OS screen capture in this driver)" % p[1])
    elif cmd == "focus": ensure_focus("focus"); log("focus")
    elif cmd == "minimize": log("minimize %s" % B.minimize(proc.pid))
    elif cmd == "restore": log("restore %s" % B.restore(proc.pid)); time.sleep(0.3); ensure_focus("restore")
    elif cmd == "maximize": log("fullscreen %s" % B.fullscreen(proc.pid))
    elif cmd == "resize": log("%s %s" % (line, B.resize(proc.pid, int(p[1]), int(p[2]))))
    elif cmd == "close": log("close (window close request) %s" % B.close(proc.pid))
    elif cmd == "dialogs": log("windows: %s" % B.windows(proc.pid))
    elif cmd == "expectexit":
        try:
            proc.wait(int(p[1])); log("EXIT rc=%s" % proc.returncode); seq += 1
            gl = os.path.join(game, "data", "ge007.log")
            if os.path.exists(gl): shutil.copy(gl, os.path.join(out, "%03d_exit.ge007.log" % seq))
        except subprocess.TimeoutExpired:
            log("NO-EXIT after %s s (hang?)" % p[1]); proc.kill(); proc.wait(10); log("killed the stuck process so the next launch starts alone")
    elif cmd == "rand":
        rng = random.Random(int(p[1])); count, lo, hi, keys = int(p[2]), int(p[3]), int(p[4]), p[5].split(",")
        log("rand seed=%s count=%d keys=%s" % (p[1], count, p[5]))
        for i in range(count):
            if not alive(): log("rand stopped at %d: process exited rc=%s" % (i, proc.returncode)); break
            k = rng.choice(keys); ensure_focus("rand %d" % i)
            if k == "LMB": B.pointer_into(proc.pid); B.button(False, True); time.sleep(0.05); B.button(False, False)
            elif k == "MOUSE": B.move_rel(rng.randint(-300, 300), rng.randint(-150, 150))
            else: tap(k, rng.randint(40, 160))
            steplog.write("%8d   rand[%d] %s\n" % (ms(), i, k)); time.sleep(rng.randint(lo, hi) / 1000); sample_mem()
    elif cmd == "log": log("NOTE " + " ".join(p[1:]))
    else: log("UNKNOWN STEP '%s'" % line)

for op in subprocess.run(["pgrep", "-f", "^" + re.escape(os.path.join(game, exe))], capture_output=True, text=True).stdout.split():
    if proc is None or int(op) != proc.pid or not alive():
        if proc is not None and alive() and int(op) == proc.pid: continue
        log("end: closing a stray instance pid=%s" % op); subprocess.run(["kill", op])
for m in MODS:   # never leave a modifier logically held
    try: B.key(m, False)
    except Exception: pass
sample_mem(True)
for f in ("data/ge007.log", "data/ge007.ini", "data/ge007.eep", "ge007.crash.log", "data/ge007.crash.log"):
    s = os.path.join(game, f)
    if os.path.exists(s): shutil.copy(s, os.path.join(out, os.path.basename(f) + ".after"))
log("pdrive_posix end; process %s" % ("STILL RUNNING (left for the caller)" if alive() else
    ("exited rc=%s" % proc.returncode) if proc else "never launched"))
