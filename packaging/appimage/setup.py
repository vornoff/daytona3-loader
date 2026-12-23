"""First step of AppRun: copies files out of the image. Arguments: image, folder of the programs, folder of the libraries.

Programs that Wine starts or that keep running must not depend on the mounted image. Libraries are provided only if this
system lacks them; those it has are never replaced, so that its graphics drivers see the libraries they were built for."""
import filecmp, os, re, shutil, subprocess, sys

here, programs, libs = sys.argv[1:4]
os.makedirs(programs, exist_ok=True); os.makedirs(libs, exist_ok=True)


def put(src, dst):
    if os.path.isfile(dst) and filecmp.cmp(src, dst, shallow=False): return
    tmp = f'{dst}.{os.getpid()}'; shutil.copy(src, tmp); os.replace(tmp, dst)


build = here + '/usr/share/daytona3-loader/build'
for n in os.listdir(build): put(f'{build}/{n}', f'{programs}/{n}')
have = set()
for tool in ('/usr/sbin/ldconfig', '/sbin/ldconfig', '/usr/bin/ldconfig'):
    if os.access(tool, os.X_OK):
        out = subprocess.run([tool, '-p'], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True, env={}).stdout
        have = {m[1] for m in re.finditer(r'^\s*(\S+) \([^)]*x86-64[^)]*\) => ', out, re.M)}; break
spare = here + '/usr/lib/fallback'
for n in os.listdir(spare):
    if n not in have: put(f'{spare}/{n}', f'{libs}/{n}')
for n in os.listdir(libs):
    if n in have: os.remove(f'{libs}/{n}')
