"""Daytona 3 Loader: settings, runtime folder and game start (Linux and Windows, standard library only).

  python3 launcher/core.py start          start the game with the saved settings
  python3 launcher/core.py start --test   start the operator menu of the cabinet
  python3 launcher/core.py game PATH      set the game folder
  python3 launcher/core.py set KEY VALUE  change a setting (keys: DEFAULTS below)
  python3 launcher/core.py status         show what was found
  python3 launcher/core.py runner         download GE-Proton (Linux, only without the AppImage, which contains it)

The game folder is only read. The game runs in a folder of its own that links to the game files:
  <data>/runtime/Daytona        copy of Daytona.exe, loader DLL, settings; links to everything else
  <data>/saves/{GameData,ShellData}   the files the game writes (high scores, operator settings, logs)
"""
import glob, hashlib, json, os, re, shutil, signal, struct, subprocess, sys, tarfile, threading, time, urllib.request, zipfile

WIN = os.name == 'nt'
HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
BUILD = os.environ.get('D3_BUILD') or os.path.join(ROOT, 'build')
HOME = os.path.expanduser('~')
if WIN:
    CONFIG = os.path.join(os.environ.get('APPDATA', HOME), 'Daytona3Loader')
    DATA = os.path.join(os.environ.get('LOCALAPPDATA', HOME), 'Daytona3Loader')
else:
    CONFIG = os.path.join(os.environ.get('XDG_CONFIG_HOME') or os.path.join(HOME, '.config'), 'daytona3-loader')
    DATA = os.path.join(os.environ.get('XDG_DATA_HOME') or os.path.join(HOME, '.local/share'), 'daytona3-loader')
SETTINGS, INPUT_INI = os.path.join(CONFIG, 'settings.json'), os.path.join(CONFIG, 'input.ini')
SAVES, RUNTIME, PREFIX, LOG = (os.path.join(DATA, n) for n in ('saves', 'runtime', 'prefix', 'last-run.log'))
GE_NAME = 'GE-Proton11-12-x86_64'
GE_URL = 'https://github.com/GloriousEggroll/proton-ge-custom/releases/download/GE-Proton11-12/' + GE_NAME
MIN_GE = (11, 0)

DEFAULTS = dict(game='', resolution='auto', fps='auto', vrr=True, vsync=False, fullscreen=True, gamescope=False, camera=False, hdr=False, hdr_white=200, hdr_peak='auto',
                runner='', volume=100, rumble=100, force=70, invert_force=False, deadzone=8, curve=14, range=100, diag=False)
FUNCTIONS = ['steer_left', 'steer_right', 'gas', 'brake', 'start', 'view1', 'view2', 'view3', 'view4', 'gear_up', 'gear_down',
             'gear1', 'gear2', 'gear3', 'gear4', 'menu', 'quit']
BINDINGS = dict(steer_left='pad:leftx-,key:0x25,joy:*:a0-', steer_right='pad:leftx+,key:0x27,joy:*:a0+',
                gas='pad:righttrigger,pad:a,key:0x26,joy:*:a2~-', brake='pad:lefttrigger,pad:x,key:0x28,joy:*:a3~-', start='pad:start,key:0x0D',
                view1='pad:dpup,key:0x31', view2='pad:dpdown,key:0x32', view3='pad:dpleft,key:0x33', view4='pad:dpright,key:0x34',
                gear_up='pad:rightshoulder,key:0x41', gear_down='pad:leftshoulder,key:0x5A', gear1='', gear2='', gear3='', gear4='',
                menu='pad:back,key:0x1B', quit='')


class Problem(Exception):
    """An error with a text for the user (key of the translation table in texts.py, plus details)."""
    def __init__(self, key, detail=''): super().__init__(f'{key} {detail}'.strip()); self.key, self.detail = key, detail


# ---------------------------------------------------------------- settings
def load():
    s = dict(DEFAULTS); s['bindings'] = dict(BINDINGS)
    try:
        with open(SETTINGS, encoding='utf-8') as f: d = json.load(f)
        b = d.pop('bindings', None) or {}
        s.update({k: v for k, v in d.items() if k in DEFAULTS and isinstance(v, type(DEFAULTS[k]))})
        s['bindings'].update({k: v for k, v in b.items() if k in BINDINGS and isinstance(v, str)})
        if b and 'menu' not in b and b.get('quit') == 'key:0x1B': s['bindings']['quit'] = ''      # settings from before the pause menu: Esc opens it now
    except (OSError, ValueError, AttributeError): pass
    return s


def write_atomic(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path + '.new', 'w', encoding='utf-8', newline='\n') as f: f.write(text)
    os.replace(path + '.new', path)


def save(s):
    write_atomic(SETTINGS, json.dumps(s, indent=2, ensure_ascii=False) + '\n'); write_input(s)


def options(s):
    """Everything the pause menu (loader/options.c) and the input program need, as texts."""
    return {**{k: str(int(s[k]) if isinstance(s[k], bool) else s[k]) for k in DEFAULTS if k not in ('game', 'runner') and not (WIN and k == 'gamescope')}, **s['bindings']}


def write_input(s, path=INPUT_INI): write_atomic(path, '# written by the launcher\n' + ''.join(f'{k}={v}\n' for k, v in options(s).items()))


def take_options(path, before):
    """Takes over what was changed in the pause menu."""
    try:
        with open(path, encoding='utf-8', errors='replace') as f: new = dict(l.rstrip('\n').split('=', 1) for l in f if '=' in l and l[0] != '#')
    except OSError: return
    diff = {k: v for k, v in new.items() if before.get(k, v) != v}
    if not diff: return
    s = load()
    for k, v in diff.items():
        if k in s['bindings']: s['bindings'][k] = v
        elif k in DEFAULTS and k not in ('game', 'runner'):
            t = type(DEFAULTS[k])
            try: s[k] = v == '1' if t is bool else t(v)
            except ValueError: pass
    save(s)


# ---------------------------------------------------------------- game folder
def exe_fits(exe):
    """True if the EXE has the code the loader builds on. The list is in dinput8.dll (loader.c, "sites"); all other bytes may differ."""
    try:
        with open(os.path.join(BUILD, 'dinput8.dll'), 'rb') as f: m = re.search(rb'D3SITES:([0-9a-f=;]+)', f.read())
    except OSError: raise Problem('no_build', 'dinput8.dll')
    if not m: raise Problem('no_build', 'dinput8.dll')
    with open(exe, 'rb') as f: d = f.read()
    try:
        pe = struct.unpack_from('<I', d, 60)[0]; machine, count = struct.unpack_from('<HH', d, pe + 4); size = struct.unpack_from('<H', d, pe + 20)[0]
        if d[pe:pe + 4] != b'PE\0\0' or machine != 0x14c: return False
        base = struct.unpack_from('<I', d, pe + 52)[0]; sections = [struct.unpack_from('<III', d, pe + 24 + size + 40 * i + 12) for i in range(count)]
    except struct.error: return False
    if base != 0x400000: return False
    for site in m[1].decode().strip(';').split(';'):
        va, code = site.split('='); rva = int(va, 16) - base; code = bytes.fromhex(code)
        if not any(v <= rva < v + n and d[o + rva - v:o + rva - v + len(code)] == code for v, n, o in sections): return False
    return True


def find_game(path):
    """Folder that contains Daytona/, GameData/, assets/ ... for any folder above it or inside it; '' if there is none."""
    if not path or not os.path.isdir(path): return ''
    def ok(p): return os.path.isfile(os.path.join(p, 'Daytona', 'Daytona.exe')) and os.path.isdir(os.path.join(p, 'Daytona', 'rom'))
    path = os.path.abspath(path)
    for p in (path, os.path.dirname(path)):
        if ok(p): return p
    todo = [(path, 0)]
    while todo:
        p, depth = todo.pop(0)
        if ok(p): return p
        if depth < 4:
            try: todo += [(e.path, depth + 1) for e in os.scandir(p) if e.is_dir(follow_symlinks=False) and not e.name.startswith('.')]
            except OSError: pass
    return ''


_checked = {}
def check_game(game):
    if not game or not os.path.isdir(game): raise Problem('no_game')
    exe = os.path.join(game, 'Daytona', 'Daytona.exe')
    if not os.path.isfile(exe): raise Problem('no_game', game)
    st = os.stat(exe); k = (exe, st.st_mtime_ns, st.st_size)
    if k not in _checked: _checked[k] = exe_fits(exe)
    if not _checked[k]: raise Problem('wrong_exe', exe)


# ---------------------------------------------------------------- Wine (Linux)
def runner_ok(p):
    return os.access(os.path.join(p, 'files/bin/wine'), os.X_OK) and os.path.isfile(os.path.join(p, 'files/lib/wine/dxvk/i386-windows/d3d11.dll'))


def bundled_runner():
    """The Wine that comes with the AppImage, or an empty string."""
    p = os.environ.get('D3_WINE', ''); return p if p and runner_ok(p) else ''


def find_runners():
    """GE-Proton versions installed on this system, newest first."""
    dirs = [os.path.join(DATA, 'runners'), HOME + '/.steam/root/compatibilitytools.d', HOME + '/.local/share/Steam/compatibilitytools.d',
            HOME + '/.var/app/com.valvesoftware.Steam/data/Steam/compatibilitytools.d', HOME + '/.local/share/lutris/runners/wine',
            HOME + '/.var/app/net.lutris.Lutris/data/lutris/runners/wine', '/usr/share/steam/compatibilitytools.d']
    out, seen = [], set()
    for d in dirs:
        for p in glob.glob(d + '/GE-Proton*'):
            m = re.match(r'GE-Proton(\d+)-(\d+)', os.path.basename(p)); r = os.path.realpath(p)
            if m and r not in seen and (int(m[1]), int(m[2])) >= MIN_GE and runner_ok(p): seen.add(r); out.append(((int(m[1]), int(m[2])), p))
    return [p for _, p in sorted(out, reverse=True)]


def runner(s):
    if s['runner'] and runner_ok(s['runner']): return s['runner']
    r = bundled_runner() or next(iter(find_runners()), '')
    if not r: raise Problem('no_runner')
    return r


def download_runner(progress=lambda done, total: None):
    """Fetches GE-Proton from its GitHub release, checks the published SHA-512 and unpacks it to <data>/runners."""
    dest = os.path.join(DATA, 'runners'); os.makedirs(dest, exist_ok=True); part = os.path.join(dest, 'download.part')
    try:
        with urllib.request.urlopen(GE_URL + '.sha512sum', timeout=30) as r: want = r.read().decode().split()[0].lower()
        h = hashlib.sha512()
        with urllib.request.urlopen(GE_URL + '.tar.gz', timeout=30) as r, open(part, 'wb') as f:
            total = int(r.headers.get('Content-Length') or 0); done = 0
            for b in iter(lambda: r.read(1 << 20), b''): f.write(b); h.update(b); done += len(b); progress(done, total)
        if h.hexdigest() != want: raise Problem('download', 'SHA-512')
        progress(1, 1); tmp = os.path.join(dest, 'unpack'); shutil.rmtree(tmp, ignore_errors=True)
        with tarfile.open(part) as t: t.extractall(tmp, filter='tar')
        name = os.listdir(tmp)[0]; shutil.rmtree(os.path.join(dest, name), ignore_errors=True); os.rename(os.path.join(tmp, name), os.path.join(dest, name)); os.rmdir(tmp)
    except (OSError, IndexError, tarfile.TarError) as e: raise Problem('download', str(e))
    finally:
        if os.path.exists(part): os.remove(part)


def host_env():
    """Environment without the settings of the AppImage, for Wine and other programs of the host."""
    e = dict(os.environ)
    for k in ('PYTHONPATH', 'PYTHONHOME', 'PYTHONNOUSERSITE', 'PYTHONDONTWRITEBYTECODE', 'QT_PLUGIN_PATH', 'QML2_IMPORT_PATH', 'QT_QPA_PLATFORM_PLUGIN_PATH', 'LD_LIBRARY_PATH'): e.pop(k, None)
    if e.get('D3_HOST_PATH'): e['PATH'] = e.pop('D3_HOST_PATH')
    return e


def lib_env():
    """host_env() plus the libraries that the AppImage provides because this system lacks them."""
    e = host_env(); d = e.get('D3_LIBS')
    if d: e['LD_LIBRARY_PATH'] = d
    return e


def wine_env(run, wayland=False):
    e = lib_env(); libs = [p for p in (run + '/files/lib/x86_64-linux-gnu', e.get('LD_LIBRARY_PATH')) if p]
    e.update(WINEPREFIX=PREFIX, WINEARCH='wow64', WINEDEBUG=e.get('WINEDEBUG', '-all'), LD_LIBRARY_PATH=':'.join(libs), DXVK_LOG_LEVEL=e.get('DXVK_LOG_LEVEL', 'none'),
             WINEDLLOVERRIDES='winemenubuilder.exe=d;mscoree=d;mshtml=d;dinput8=n,b;d3dcompiler_46=n,b;d3d11,dxgi,d3d9=n,b')
    if wayland: e['WINE_GRAPHICS_DRIVER'] = 'wayland'; e['WINEDLLOVERRIDES'] += ';winewayland.drv=b'
    return e


def wine_overrides():
    """For the Windows package under Wine: the game must use the DLLs next to it, Wine's own shader compiler fails on its shaders.
    Written to the settings of Wine for Daytona.exe only; WINEDLLOVERRIDES would not reach a program started from here."""
    import ctypes, winreg
    if not hasattr(ctypes.WinDLL('ntdll'), 'wine_get_version'): return
    with winreg.CreateKey(winreg.HKEY_CURRENT_USER, r'Software\Wine\AppDefaults\Daytona.exe\DllOverrides') as k:
        for dll in ('dinput8', 'd3dcompiler_46'): winreg.SetValueEx(k, dll, 0, winreg.REG_SZ, 'native,builtin')


def display_peak():
    """Peak brightness in nits from the EDID of the connected HDR display (Linux; Wine does not pass it on). 0: unknown, or displays differ."""
    found = set()
    for f in glob.glob('/sys/class/drm/card*-*/edid'):
        try: d = open(f, 'rb').read()
        except OSError: continue
        for i in range(128, len(d) - 127, 128):
            b = d[i:i + 128]; p, end = 4, b[2]
            if b[0] != 2: continue                                       # CTA-861 extension
            while p < min(end, 127):
                n = b[p] & 31
                if b[p] >> 5 == 7 and n >= 4 and b[p + 1] == 6 and b[p + 2] & 4 and b[p + 4]: found.add(round(50 * 2 ** (b[p + 4] / 32)))      # HDR static metadata with ST 2084
                p += n + 1
    return found.pop() if len(found) == 1 else 0


def prepare_prefix(run):
    mark = os.path.join(PREFIX, 'daytona3-loader'); want = os.path.basename(run) + ' 1\n'
    try:
        if open(mark).read() == want: return
    except OSError: pass
    os.makedirs(PREFIX, exist_ok=True); e = wine_env(run); w = run + '/files/bin/wine'
    subprocess.run([w, 'wineboot', '-u'], env=e, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=300)
    # controllers are read by our own input program, Wine leaves them alone
    subprocess.run([w, 'reg', 'add', r'HKLM\System\CurrentControlSet\Services\winebus', '/v', 'Start', '/t', 'REG_DWORD', '/d', '4', '/f'], env=e, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=120)
    subprocess.run([run + '/files/bin/wineserver', '-w'], env=e, timeout=120)
    if not os.path.isfile(os.path.join(PREFIX, 'system.reg')): raise Problem('prefix')
    open(mark, 'w').write(want)


# ---------------------------------------------------------------- runtime folder
SKIP = re.compile(r'(?i)^(bkp\.exe|.*\.(ppf|log|dxvk-cache|raw|txt)|teknoparrot.*|xirumble\.cfg|deadzone\.cfg|dinput8\.dll|d3d(9|11)\.dll|dxgi\.dll|d3loader\..*|d3-input\.bin|openparrot.*)$')

def is_link(p):
    return os.path.islink(p) or (WIN and os.path.isdir(p) and bool(os.lstat(p).st_file_attributes & 0x400))


def unlink(p):
    """Removes a link (never what it points to) or a file."""
    if WIN and is_link(p) and os.path.isdir(p): os.rmdir(p)
    elif os.path.lexists(p): os.remove(p)


def link(src, dst):
    if WIN and os.path.isdir(src): import _winapi; _winapi.CreateJunction(src, dst)
    elif WIN: shutil.copy2(src, dst)
    else: os.symlink(src, dst)


def clear_runtime():
    """Empties the runtime folder. Links are removed as links; only the two folders made here are entered."""
    for d in (os.path.join(RUNTIME, 'Daytona'), RUNTIME):
        if is_link(d): unlink(d); continue
        if not os.path.isdir(d): continue
        for n in os.listdir(d):
            p = os.path.join(d, n)
            if is_link(p) or os.path.isfile(p): unlink(p)
        try: os.rmdir(d)
        except OSError: pass


def backup_saves():
    src = os.path.join(SAVES, 'ShellData')
    if not os.path.isdir(src): return
    d = os.path.join(DATA, 'backups'); os.makedirs(d, exist_ok=True); old = sorted(glob.glob(os.path.join(d, 'ShellData-*.zip')))
    files = sorted(os.listdir(src))
    if old:
        with zipfile.ZipFile(old[-1]) as z:
            if sorted(z.namelist()) == files and all(z.read(n) == open(os.path.join(src, n), 'rb').read() for n in files): return
    with zipfile.ZipFile(os.path.join(d, time.strftime('ShellData-%Y%m%d-%H%M%S.zip')), 'w', zipfile.ZIP_DEFLATED) as z:
        for n in files: z.write(os.path.join(src, n), n)
    for p in old[:-9]: os.remove(p)


def prepare_runtime(s):
    game = s['game']; check_game(game)
    for f in ('dinput8.dll', 'd3input.exe' if WIN else 'd3input'):
        if not os.path.isfile(os.path.join(BUILD, f)): raise Problem('no_build', f)
    clear_runtime(); rd = os.path.join(RUNTIME, 'Daytona'); os.makedirs(rd, exist_ok=True)
    for d in ('GameData', 'ShellData'):
        own = os.path.join(SAVES, d)
        if not os.path.isdir(own):
            tmp = own + '.new'; shutil.rmtree(tmp, ignore_errors=True)
            shutil.copytree(os.path.join(game, d), tmp, ignore=shutil.ignore_patterns('debug.txt', '.shaders')); os.rename(tmp, own)
        link(own, os.path.join(RUNTIME, d))
    backup_saves()
    ini = os.path.join(SAVES, 'GameData', 'config.ini')                  # the cabinet's photo camera, off unless wanted
    if os.path.isfile(ini):
        t = open(ini, encoding='latin-1', newline='').read(); n = re.sub(r'(?m)^(ENABLE_CAPTURE\s*=\s*)\d', r'\g<1>' + str(int(s['camera'])), t)
        if n != t: open(ini, 'w', encoding='latin-1', newline='').write(n)
    for e in os.scandir(game):
        if e.name not in ('Daytona', 'GameData', 'ShellData') and e.is_dir(): link(e.path, os.path.join(RUNTIME, e.name))
    for e in os.scandir(os.path.join(game, 'Daytona')):
        if e.name == 'Daytona.exe' or SKIP.match(e.name): continue
        link(e.path, os.path.join(rd, e.name))
    shutil.copyfile(os.path.join(game, 'Daytona', 'Daytona.exe'), os.path.join(rd, 'Daytona.exe'))
    shutil.copyfile(os.path.join(BUILD, 'dinput8.dll'), os.path.join(rd, 'dinput8.dll'))
    for n, f in (('d3menu1.ttf', 'SemiBold'), ('d3menu2.ttf', 'ExtraBoldItalic')): shutil.copyfile(os.path.join(HERE, 'fonts', f'BarlowCondensed-{f}.ttf'), os.path.join(rd, n))      # pause menu
    m = re.fullmatch(r'(\d+)x(\d+)', s['resolution']); w, h = (m[1], m[2]) if m else ('0', '0')
    fps = int(s['fps']) if s['fps'].isdigit() else 0
    write_atomic(os.path.join(rd, 'd3loader.ini'), '[Loader]\n' + ''.join(f'{k}={v}\n' for k, v in dict(Width=w, Height=h, Fullscreen=int(s['fullscreen']),
                 FPS=fps, VRR=int(s['vrr']), VSync=int(s['vsync']), Limiter=1, Diag=int(s['diag']), Peak=0 if WIN else display_peak() or 1000).items()))
    if not WIN:
        dx = os.path.join(runner(s), 'files/lib/wine/dxvk/i386-windows')
        for f in ('d3d11.dll', 'dxgi.dll', 'd3d9.dll'): shutil.copyfile(os.path.join(dx, f), os.path.join(rd, f))
    return rd


def input_program(): return os.path.join(BUILD, 'd3input.exe' if WIN else 'd3input')
NO_WINDOW = dict(creationflags=0x08000000) if WIN else {}


# ---------------------------------------------------------------- start
class Game:
    """A running game: start(), then wait(); stop() ends it."""
    def __init__(self, settings, test=False, display=None):
        self.s, self.test, self.display, self.proc, self.inp = settings, test, display, None, None; self.stopped, self.status, self.opts = False, lambda key: None, ''

    def start(self, status=lambda key: None):
        s = self.s; self.status = status; status('preparing'); run = None
        if not WIN: run = runner(s)
        check_game(s['game'])
        if not WIN:
            if not os.path.isfile(os.path.join(PREFIX, 'system.reg')): status('first_start')
            prepare_prefix(run)
        rd = prepare_runtime(s); self.opts = os.path.join(rd, 'd3options.ini'); self.given = options(s); write_input(s, self.opts); self.log = open(LOG, 'w', encoding='utf-8', errors='replace'); shm = os.path.join(rd, 'd3-input.bin')
        with open(shm, 'wb') as f: f.write(bytes(512))
        self.inp = subprocess.Popen([input_program(), 'run', shm, self.opts], stdin=subprocess.DEVNULL, stdout=self.log, stderr=self.log, env=None if WIN else lib_env(), **NO_WINDOW)
        args = ['Daytona.exe'] + (['-t'] if self.test else [])
        if WIN: wine_overrides(); self.proc = subprocess.Popen([os.path.join(rd, args[0])] + args[1:], cwd=rd, stdout=self.log, stderr=self.log)
        else:
            scope = s['gamescope'] and shutil.which('gamescope', path=lib_env().get('PATH'))
            # HDR reaches the display only through Wayland (or gamescope); without HDR the game stays on X11
            self.env = wine_env(run, s['hdr'] and not scope and bool(os.environ.get('WAYLAND_DISPLAY'))); self.run = run; cmd = [run + '/files/bin/wine'] + args
            if scope:
                # LD_LIBRARY_PATH is meant for Wine only
                lib = self.env.pop('LD_LIBRARY_PATH'); g = ['gamescope', '-f']
                if self.display: g += ['-W', str(self.display[0]), '-H', str(self.display[1]), '-w', str(self.display[0]), '-h', str(self.display[1]), '-r', str(self.display[2])]
                if s['vrr']: g.append('--adaptive-sync')
                if s['hdr']: g.append('--hdr-enabled'); self.env.update(ENABLE_GAMESCOPE_WSI='1', DXVK_HDR='1')
                cmd = g + ['--', 'env', 'LD_LIBRARY_PATH=' + lib] + cmd
            self.proc = subprocess.Popen(cmd, cwd=rd, env=self.env, stdin=subprocess.DEVNULL, stdout=self.log, stderr=self.log, start_new_session=True)
        status('running')

    def wait(self):
        while True:
            try: rc = self.proc.wait()
            finally: self.finish()
            if self.stopped or not self.restart_wanted(): return rc
            new = load(); self.s = {**new, 'game': self.s['game'], 'runner': self.s['runner']}; self.start(self.status)      # "Restart the game now" in the pause menu

    def restart_wanted(self):
        try:
            with open(os.path.join(RUNTIME, 'Daytona', 'd3-input.bin'), 'rb') as f: f.seek(268); return f.read(4) == b'\1\0\0\0'
        except OSError: return False

    def finish(self):
        if self.inp and self.inp.poll() is None:
            self.inp.terminate()
            try: self.inp.wait(3)
            except subprocess.TimeoutExpired: self.inp.kill()
        if not WIN and self.proc: subprocess.run([self.run + '/files/bin/wineserver', '-k'], env=wine_env(self.run), stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        try:
            own = os.path.join(RUNTIME, 'Daytona', 'd3loader.log')
            if os.path.isfile(own): self.log.write('\n---- d3loader.log\n' + open(own, encoding='utf-8', errors='replace').read())
            self.log.close()
        except (OSError, ValueError): pass
        if self.opts: take_options(self.opts, self.given); self.opts = ''

    def stop(self):
        self.stopped = True
        if not self.proc or self.proc.poll() is not None: return
        if WIN: self.proc.terminate()
        else:
            subprocess.run([self.run + '/files/bin/wineserver', '-k'], env=wine_env(self.run), stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            try: self.proc.wait(5)
            except subprocess.TimeoutExpired: os.killpg(self.proc.pid, signal.SIGTERM)


def main(argv):
    s = load(); c = argv[0] if argv else 'status'
    try:
        if c == 'start':
            g = Game(s, '--test' in argv); signal.signal(signal.SIGTERM, lambda *_: threading.Thread(target=g.stop).start()); g.start(lambda k: print(k, flush=True))
            try: return g.wait()
            except KeyboardInterrupt: g.stop(); return 130
        if c == 'game' and len(argv) > 1:
            p = find_game(argv[1]); check_game(p); s['game'] = p; save(s); print(p); return 0
        if c == 'set' and len(argv) > 2:
            k, v = argv[1], argv[2]
            if k in s['bindings']: s['bindings'][k] = v
            elif k not in DEFAULTS: print('unknown setting', k, file=sys.stderr); return 2
            else: t = type(DEFAULTS[k]); s[k] = v.lower() in ('1', 'true', 'yes', 'on') if t is bool else t(v)
            save(s); return 0
        if c == 'runner': download_runner(lambda d, t: print(f'\r{d * 100 // max(t, 1)} %', end='', flush=True)); print(); return 0
        if c == 'status':
            print('settings:', SETTINGS); print('data:    ', DATA); print('game:    ', s['game'] or '-')
            for f in (lambda: check_game(s['game']), lambda: None if WIN else print('runner:  ', runner(s))):
                try: f()
                except Problem as e: print('problem: ', e)
            r = subprocess.run([input_program(), 'list'], capture_output=True, text=True, **NO_WINDOW); print('devices:'); print(r.stdout.rstrip() or '-'); return 0
    except Problem as e: print('error:', e, file=sys.stderr); return 1
    print(__doc__); return 2


if __name__ == '__main__': sys.exit(main(sys.argv[1:]))
