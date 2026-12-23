#!/usr/bin/env python3
"""Daytona 3 Loader: launcher window (Qt Quick, qml/Main.qml). All settings also work with core.py on the command line."""
import os, subprocess, sys, threading

HERE = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, HERE)
os.environ.setdefault('QT_QUICK_CONTROLS_STYLE', 'Basic')
from PySide6.QtCore import QObject, QTimer, QUrl, Property, Qt, Signal, Slot  # noqa: E402
from PySide6.QtGui import QDesktopServices, QFont, QFontDatabase, QGuiApplication, QIcon  # noqa: E402
from PySide6.QtQml import QQmlApplicationEngine  # noqa: E402
from PySide6.QtQuick import QQuickWindow  # noqa: E402,F401  (window type of the root object)
import core  # noqa: E402
from texts import T, tr  # noqa: E402

VERSION = open(os.path.join(core.ROOT, 'VERSION')).read().strip() if os.path.exists(os.path.join(core.ROOT, 'VERSION')) else ''
RESOLUTIONS = ['1280x720', '1920x1080', '1920x1200', '2560x1440', '2560x1600', '3440x1440', '3840x1600', '3840x2160', '5120x1440', '5120x2160']
RATES = ['60', '90', '120', '144', '165', '180', '240', '360']
# Qt key -> Windows virtual key code (letters and digits are equal)
VK = {Qt.Key_Left: 0x25, Qt.Key_Up: 0x26, Qt.Key_Right: 0x27, Qt.Key_Down: 0x28, Qt.Key_Return: 0x0D, Qt.Key_Enter: 0x0D, Qt.Key_Space: 0x20, Qt.Key_Escape: 0x1B, Qt.Key_Tab: 0x09,
      Qt.Key_Backspace: 0x08, Qt.Key_Shift: 0x10, Qt.Key_Control: 0x11, Qt.Key_Alt: 0x12, Qt.Key_Insert: 0x2D, Qt.Key_Home: 0x24, Qt.Key_End: 0x23, Qt.Key_PageUp: 0x21, Qt.Key_PageDown: 0x22,
      Qt.Key_Comma: 0xBC, Qt.Key_Period: 0xBE, Qt.Key_Minus: 0xBD, Qt.Key_Plus: 0xBB, Qt.Key_Asterisk: 0x6A, Qt.Key_Slash: 0x6F}
VK.update({getattr(Qt, f'Key_F{i}'): 0x6F + i for i in range(1, 13)}); VK.update({k: k for k in list(range(0x30, 0x3A)) + list(range(0x41, 0x5B))})
VK_NAME = {0x25: '←', 0x26: '↑', 0x27: '→', 0x28: '↓', 0x0D: 'Enter', 0x20: 'Space', 0x1B: 'Esc', 0x09: 'Tab', 0x08: 'Backspace', 0x10: 'Shift', 0x11: 'Ctrl', 0x12: 'Alt', 0x2D: 'Ins', 0x24: 'Home', 0x23: 'End', 0x21: 'PgUp', 0x22: 'PgDn', 0xBC: ',', 0xBE: '.', 0xBD: '-', 0xBB: '+', 0x6A: 'Num *', 0x6F: 'Num /'}
VK_NAME.update({0x6F + i: f'F{i}' for i in range(1, 13)})
PAD_NAME = {'a': 'A / ✕', 'b': 'B / ○', 'x': 'X / □', 'y': 'Y / △', 'start': 'Start', 'back': 'Back', 'guide': 'Guide', 'leftshoulder': 'L1', 'rightshoulder': 'R1', 'lefttrigger': 'L2', 'righttrigger': 'R2', 'leftstick': 'L3', 'rightstick': 'R3',
            'dpup': 'D-Pad ↑', 'dpdown': 'D-Pad ↓', 'dpleft': 'D-Pad ←', 'dpright': 'D-Pad →', 'leftx-': 'L-Stick ←', 'leftx+': 'L-Stick →', 'lefty-': 'L-Stick ↑', 'lefty+': 'L-Stick ↓', 'rightx-': 'R-Stick ←', 'rightx+': 'R-Stick →', 'righty-': 'R-Stick ↑', 'righty+': 'R-Stick ↓'}


def source_name(src):
    kind, _, rest = src.partition(':')
    if kind == 'key':
        try: v = int(rest, 0)
        except ValueError: return src
        return VK_NAME.get(v, chr(v) if 0x30 <= v <= 0x5A else f'{tr("key")} {v}')
    if kind == 'pad': return PAD_NAME.get(rest, rest)
    c = rest.partition(':')[2]
    return {'b': 'Joy ' + c[1:], 'h': 'Hat ' + c[1:], 'a': 'Axis ' + c[1:].replace('~', '')}.get(c[:1], src)


class Backend(QObject):
    changed = Signal(); live = Signal(); menu = Signal(int); learned = Signal(); _ui = Signal(object)

    def __init__(self):
        super().__init__(); self.s = core.load(); self.game = None; self.mon = None; self._devices = []; self._busy = False; self._status = ''; self._problem = ''; self._learn = ''; self._progress = -1.0; self._sure = False
        self._live = [0, 0, 0, 0]; self._runners = [] if core.WIN else core.find_runners(); self.quitting = False
        self._ui.connect(lambda f: f(), Qt.QueuedConnection); self.check()
        self.dev_timer = QTimer(self, interval=4000); self.dev_timer.timeout.connect(self.scan); self.dev_timer.start(); self.scan(); self.start_monitor()

    def bg(self, f): threading.Thread(target=f, daemon=True).start()

    # ---- state for the window
    def check(self):
        self._problem = ''
        if not self.s['game']: self._problem = 'no_game'
        else:
            try: core.check_game(self.s['game'])
            except (core.Problem, OSError) as e: self._problem = getattr(e, 'key', 'no_game')
        if not self._problem and not core.WIN:
            try: core.runner(self.s)
            except core.Problem as e: self._problem = e.key
        self.changed.emit()

    running = Property(bool, lambda self: self.game is not None, notify=changed)
    busy = Property(bool, lambda self: self._busy, notify=changed)
    ready = Property(bool, lambda self: not self._problem, notify=changed)
    progress = Property(float, lambda self: self._progress, notify=changed)
    learning = Property(str, lambda self: tr('startb' if self._learn == 'start' else self._learn) if self._learn else '', notify=changed)
    version = Property(str, lambda self: VERSION, constant=True)
    devices = Property(str, lambda self: ', '.join(d[0] for d in self._devices), notify=changed)
    steer = Property(float, lambda self: self._live[0] / 32767, notify=live)
    gas = Property(float, lambda self: self._live[1] / 65535, notify=live)
    brake = Property(float, lambda self: self._live[2] / 65535, notify=live)

    @Property(str, notify=changed)
    def status(self): return self._status or tr(self._problem or 'ready')
    @Property(str, notify=changed)
    def mainAction(self): return tr('stop' if self.game else 'get_runner' if self._problem == 'no_runner' else 'start' if not self._problem else 'choose_game')
    @Property('QVariantList', notify=changed)
    def summary(self):
        s = self.s; w = self.screen()
        return [{'k': tr('resolution'), 'v': s['resolution'].replace('x', ' × ') if s['resolution'] != 'auto' else f'{w[0]} × {w[1]}'}, {'k': tr('fps'), 'v': self.rate_text()},
                {'k': 'VRR', 'v': tr('on' if s['vrr'] else 'off')}, {'k': tr('rumble'), 'v': f'{s["rumble"]} %' if s['rumble'] else tr('off')}]

    @Slot(str, result=str)
    def t(self, key): return tr(key)

    def screen(self):
        sc = QGuiApplication.primaryScreen(); g, r = sc.geometry(), sc.devicePixelRatio()
        return round(g.width() * r), round(g.height() * r), max(60, round(sc.refreshRate()))

    def rate_text(self):
        hz = self.screen()[2]; n = int(self.s['fps']) if self.s['fps'].isdigit() else (hz - hz // 40 if self.s['vrr'] else hz)
        return f'{max(60, n)} fps'

    # ---- rows of the settings pages
    @Slot(str, result='QVariantList')
    def rows(self, page):
        s = self.s; w, h, hz = self.screen(); out = []
        def row(key, kind, value='', frac=0.0, hint=None): out.append(dict(key=key, kind=kind, label=tr('startb' if key == 'start' else key), hint=tr(key + '_h') if hint is None else hint, value=value, frac=frac, on=kind == 'toggle' and bool(s.get(key))))
        def toggle(key): row(key, 'toggle', tr('on' if s[key] else 'off'))
        def slider(key, lo, hi, text): row(key, 'slider', text, (s[key] - lo) / (hi - lo))
        if page == 'display':
            row('resolution', 'choice', f'{tr("native")} ({w} × {h})' if s['resolution'] == 'auto' else s['resolution'].replace('x', ' × '))
            row('fps', 'choice', f'{tr("auto_fps")} ({self.rate_text()})' if s['fps'] == 'auto' else s['fps'] + ' fps')
            for k in ('vrr', 'vsync', 'fullscreen') + (() if core.WIN else ('gamescope',)): toggle(k)
            slider('volume', 0, 100, f'{s["volume"]} %' if s['volume'] else tr('off'))
        elif page == 'controls':
            slider('rumble', 0, 100, f'{s["rumble"]} %' if s['rumble'] else tr('off')); slider('force', 0, 100, f'{s["force"]} %' if s['force'] else tr('off')); toggle('invert_force')
            slider('deadzone', 0, 40, f'{s["deadzone"]} %'); slider('curve', 10, 30, f'{s["curve"] / 10:.1f}'); slider('range', 40, 100, f'{s["range"]} %'); row('test_rumble', 'action', tr('run'))
        elif page == 'mapping':
            for f in core.FUNCTIONS: row(f, 'bind', '   ·   '.join(source_name(x) for x in s['bindings'][f].split(',') if x and not x.startswith('joy:*')) or tr('not_set'), hint='')
            row('reset_map', 'action', tr('run'))
        elif page == 'system':
            row('game_folder', 'action', s['game'] or tr('none'))
            if not core.WIN:
                own = core.bundled_runner(); auto = own or next(iter(self._runners), '')
                row('runner', 'choice', os.path.basename(s['runner']) or (f'{tr("built_in" if own else "newest")} ({os.path.basename(auto)})' if auto else tr('none')))
            row('testmenu', 'action', tr('run')); toggle('camera'); row('saves', 'action', tr('open'))
            n = core.states_size(); row('clear_states', 'action', tr('again') if self._sure else f'{n / 1e9:.1f} GB' if n else tr('none')); row('log', 'action', tr('open')); toggle('diag')
        return out

    @Slot(str, int)
    def step(self, key, d):
        s = self.s
        def cycle(options, cur): i = options.index(cur) if cur in options else 0; return options[(i + d) % len(options)]
        if key == 'resolution': w, h, _ = self.screen(); s[key] = cycle(['auto'] + [r for r in RESOLUTIONS if r != f'{w}x{h}'], s[key])
        elif key == 'fps': s[key] = cycle(['auto'] + RATES, s[key])
        elif key == 'runner': s[key] = cycle([''] + self._runners, s[key])
        elif key in ('volume', 'rumble', 'force', 'range', 'deadzone', 'curve'):
            lo, hi, st = dict(volume=(0, 100, 5), rumble=(0, 100, 10), force=(0, 100, 10), range=(40, 100, 5), deadzone=(0, 40, 1), curve=(10, 30, 1))[key]; s[key] = min(hi, max(lo, s[key] + d * st))
        elif isinstance(s.get(key), bool): s[key] = not s[key]
        else: return
        self.store()

    @Slot(str, float)
    def slide(self, key, frac):
        lo, hi, st = dict(volume=(0, 100, 5), rumble=(0, 100, 5), force=(0, 100, 5), range=(40, 100, 5), deadzone=(0, 40, 1), curve=(10, 30, 1))[key]
        v = min(hi, max(lo, round((lo + frac * (hi - lo)) / st) * st))
        if v != self.s[key]: self.s[key] = v; self.store()

    def store(self): core.save(self.s); self.check(); self.start_monitor()

    @Slot(str)
    def activate(self, key):
        """Actions without a dialog; 'game_folder' is handled by the window."""
        if key == 'test_rumble' and not self.game: self.bg(lambda: subprocess.run([core.input_program(), 'rumble', core.INPUT_INI], stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=10, **core.NO_WINDOW))
        elif key == 'reset_map': self.s['bindings'] = dict(core.BINDINGS); self.store()
        elif key == 'clear_states' and not self.game and core.states_size():      # asks once more on the button itself
            if self._sure: core.clear_states(); self._sure = False
            else: self._sure = True; QTimer.singleShot(4000, lambda: (setattr(self, '_sure', False), self.changed.emit()))
            self.changed.emit()
        elif key == 'testmenu' and not self._problem: self.launch(True)
        elif key == 'saves': os.makedirs(core.SAVES, exist_ok=True); QDesktopServices.openUrl(QUrl.fromLocalFile(core.DATA))
        elif key == 'log' and os.path.exists(core.LOG): QDesktopServices.openUrl(QUrl.fromLocalFile(core.LOG))
        elif key in core.FUNCTIONS: self.learn(key)
        else: self.step(key, 1)

    @Slot(QUrl)
    def setGame(self, url):
        self._busy = True; self._status = tr('preparing'); self.changed.emit(); path = url.toLocalFile()
        def work():
            g = core.find_game(path)
            def done(): self._busy = False; self._status = ''; self.s['game'] = g or path; core.save(self.s); self.check()
            self._ui.emit(done)
        self.bg(work)

    # ---- controllers
    def scan(self):
        if self.game or self._learn or self.quitting: return
        def work():
            try: r = subprocess.run([core.input_program(), 'list'], capture_output=True, text=True, encoding='utf-8', errors='replace', timeout=10, stdin=subprocess.DEVNULL, **core.NO_WINDOW).stdout
            except (OSError, subprocess.TimeoutExpired): return
            d = [l.split('\t') for l in r.splitlines() if l.count('\t') == 3]
            def done():
                if d != self._devices: self._devices = d; self.changed.emit()
            self._ui.emit(done)
        self.bg(work)

    def start_monitor(self):
        self.stop_monitor()
        if self.game or self._learn or self.quitting: return
        core.write_input(self.s)
        try: self.mon = m = subprocess.Popen([core.input_program(), 'monitor', core.INPUT_INI, '0'], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True, **core.NO_WINDOW)
        except OSError: return
        def read():
            last = None
            for line in m.stdout:
                try: v = [int(x) for x in line.split()]
                except ValueError: continue
                if len(v) == 5 and v != last: pressed = v[4] & ~(last[4] if last else v[4]); last = v; self._ui.emit(lambda v=v, p=pressed: self.on_live(m, v, p))
        self.bg(read)

    def on_live(self, m, v, pressed):
        if m is not self.mon: return
        self._live = v; self.live.emit()
        if pressed and QGuiApplication.focusWindow(): self.menu.emit(pressed)

    def stop_monitor(self):
        m, self.mon = self.mon, None
        if m:
            try: m.stdin.close(); m.terminate()
            except OSError: pass
            self.bg(m.wait)

    def learn(self, func):
        self.stop_monitor(); self._learn = func; self.changed.emit()
        def work():
            try: self.lp = subprocess.Popen([core.input_program(), 'learn', '8'], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True, **core.NO_WINDOW); r = self.lp.communicate()[0].strip()
            except OSError: r = ''
            self._ui.emit(lambda: self.bind(func, r))
        QTimer.singleShot(350, lambda: self.bg(work))           # the button that opened this must be released first

    def bind(self, func, src):
        if self._learn != func: return
        self._learn = ''
        if src:
            kind = src.split(':')[0]; old = [x for x in self.s['bindings'][func].split(',') if x and x.split(':')[0] != kind]
            self.s['bindings'][func] = ','.join(sorted(old + [src], key=lambda x: ('pad', 'joy', 'key').index(x.split(':')[0])))
        self.store()

    @Slot(int)
    def learnKey(self, key):
        func = self._learn
        if not func: return
        if key == Qt.Key_Delete: self.s['bindings'][func] = ''
        elif key not in VK: return
        if getattr(self, 'lp', None) and self.lp.poll() is None: self.lp.terminate()
        self.bind(func, '' if key == Qt.Key_Delete else f'key:0x{VK[key]:02X}')

    # ---- game
    @Slot()
    def main(self):
        if self.game: self.bg(self.game.stop)
        elif self._problem == 'no_runner': self.download()
        elif not self._problem and not self._busy: self.launch(False)

    def launch(self, test):
        if self.game or self._busy: return
        self.stop_monitor(); g = core.Game(dict(self.s), test, self.screen()); self.game = g; self._status = tr('preparing'); self.changed.emit()
        def status(k): self._ui.emit(lambda: (setattr(self, '_status', tr(k)), self.changed.emit()))
        def work():
            err = ''
            try:
                import time
                g.start(status); t = time.time(); rc = g.wait()
                if rc and time.time() - t < 20: err = tr('ended_early')
            except core.Problem as e: g.finish(); err = f'{tr(e.key)} {e.detail}'
            except Exception as e: g.finish(); err = f'{tr("error")}: {e}'
            def done(): self.game = None; self.s = core.load(); self._status = err; self.check(); self.start_monitor(); QTimer.singleShot(12000, lambda: self._status == err and (setattr(self, '_status', ''), self.changed.emit()))
            self._ui.emit(done)
        self.bg(work)

    def download(self):
        if self._busy: return
        self._busy = True; self._progress = 0; self._status = tr('downloading'); self.changed.emit(); last = [0]
        def prog(d, t):
            p = d / max(t, 1)
            if p - last[0] >= .01 or p == 1: last[0] = p; self._ui.emit(lambda: (setattr(self, '_progress', p), setattr(self, '_status', tr('unpacking') if p == 1 else f'{tr("downloading")}: {p * 100:.0f} %'), self.changed.emit()))
        def work():
            err = ''
            try: core.download_runner(prog)
            except core.Problem as e: err = f'{tr(e.key)}: {e.detail}'
            def done(): self._busy = False; self._progress = -1.0; self._status = err; self._runners = core.find_runners(); self.check()
            self._ui.emit(done)
        self.bg(work)

    def close(self):
        self.quitting = True; self.stop_monitor()
        if self.game: self.game.stop()


def main():
    app = QGuiApplication(sys.argv); app.setApplicationName('Daytona 3 Loader'); app.setDesktopFileName('daytona3-loader'); app.setWindowIcon(QIcon(os.path.join(HERE, 'icon.svg')))
    for f in sorted(os.listdir(os.path.join(HERE, 'fonts'))):
        if f.endswith('.ttf'): QFontDatabase.addApplicationFont(os.path.join(HERE, 'fonts', f))
    for x in ('Barlow Condensed', 'Barlow Condensed Medium', 'Barlow Condensed SemiBold'): QFont.insertSubstitutions(x, ['D3 Symbols'])      # arrows and pad symbols, not every system has them
    b = Backend(); e = QQmlApplicationEngine(); e.setInitialProperties({'backend': b}); e.load(QUrl.fromLocalFile(os.path.join(HERE, 'qml', 'Main.qml')))
    if not e.rootObjects(): return 1
    shot = os.environ.get('D3_SHOT')                       # tests: "page:file.png,..." saves pictures of the window and ends
    if shot:
        w = e.rootObjects()[0]; todo = [x.split(':', 1) for x in shot.split(',')]
        def next_():
            if not todo: app.quit(); return
            p, f = todo.pop(0); w.setProperty('page', p); QTimer.singleShot(900, lambda: (w.grabWindow().save(f), next_()))
        QTimer.singleShot(1200, next_)
    rc = app.exec(); b.close(); del e
    return rc


if __name__ == '__main__': sys.exit(main())
