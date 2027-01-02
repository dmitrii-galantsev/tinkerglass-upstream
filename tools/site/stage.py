# Stage <work>/build/<rev> into <work>/stage-<rev>: the site, files/ (mod zips, sources, SHA256SUMS, index), with a privacy scan of every file and zip member. --upload copies it to the web host and reads it back.
from pathlib import Path
from zipfile import ZipFile
import gzip, hashlib, html, json, re, shutil, subprocess, sys

c = json.loads(Path(sys.argv[1]).read_text())
root, rev, work = c['root'], c['rev'], Path(c['work'])
assert re.fullmatch('[a-f0-9]{8}', rev) and sys.flags.optimize == 0
base, site = work / 'build' / rev, work / ('stage-' + rev)
mods = sorted(p.stem for p in (base / 'mods').glob('*.zip'))
# keys and tokens anywhere; the host's own names come from the local config
BAD = '|'.join([r'-----BEGIN (?:[A-Z0-9 ]+ )?PRIVATE KEY-----', r'gh[pousr]_[a-zA-Z0-9]{32,}', r'github_pat_[a-zA-Z0-9_]{50,}',
                r'AKIA[A-Z0-9]{16}', r'xox[baprs]-[a-zA-Z0-9-]{24,}', *c.get('privacy', [])])
BAD = re.compile(BAD.encode(), re.I)
GONE = re.compile('|'.join(c['gone']).encode(), re.I) if c.get('gone') else None
BADNAME = r'(?i)(?:^|/)(?:\.git|\.env|\.ssh|node_modules|hwdump|private|credentials|captures?|gallery|footage)(?:/|$)|\.(?:img|pcap|dmg|tgz|tar|bak|gz|pem|key|raw|iq|iqp|cs8|cu8|log|7z|rar|p12|mp4|mov|h264|h265|dng|jpg|jpeg)$'
# upstream Background's wallpapers and Screen Cast's synthetic test clip
ALLOWED = r'(?:^|[:/])mods/background/assets/(?:aurora|contours|stars|tinkerglass)\.jpg$|^tinkerglass-mod-screencast-[a-f0-9]{8}:test/fixtures/clip\.h264$'
HOOKS = {f'{p}{s}_hook.bin' for s in ['cp', 'radio'] for p in ['files/mods/analog/assets/', 'assets/']} | {'files/mods/portal/assets/pictures.bin'}

def sha(p): return hashlib.sha256(p.read_bytes()).hexdigest()
def git(r, *a): return subprocess.check_output(['git', '-C', r, *a])
def hashes(d): return {str(p.relative_to(d)): sha(p) for p in sorted(d.rglob('*')) if p.is_file()}
found = []
def scan(n, b, source=False):
    if b[:2] == b'\x1f\x8b': b = gzip.decompress(b)   # Portal's pages
    m = BAD.search(b) or (None if source or not GONE else GONE.search(b))
    if m: found.append((n, m.group(0)))
    if re.search(BADNAME, n) and not re.search(ALLOWED, n): found.append((n, 'name'))

assert git(root, 'rev-parse', rev).decode().startswith(rev)
assert not any(p.is_symlink() for p in (base / 'site').rglob('*'))
assert not (base / 'site/files').exists()
if site.exists(): shutil.rmtree(site)
shutil.copytree(base / 'site', site); site.chmod(0o700)
out = site / 'files'; (out / 'mods').mkdir(parents=True)
core = site / 'bundle/tinkerglass.zip'; worker = (site / 'service-worker.js').read_text()
assert sha(core) == sha(base / 'core.zip') and sha(core) in worker
assert list(site.rglob('*.zip')) == [core]
assert not re.search(r'["\'`/](?:cast|market)/', worker), 'the app would keep a copy of what is beside it'
for p in site.rglob('*'):
    if p.is_file() and p != core: scan(str(p.relative_to(site)), p.read_bytes())
pins = json.loads(git(root, 'show', f'{rev}:stack.json'))['mods']
sources = [(root, rev, f'tinkerglass-{rev}', {'LICENSE', 'NOTICE', 'THIRD-PARTY-NOTICES'})]
for mid, pin in sorted(pins.items()):
    if pin['track'] == 'release': continue   # its own repository has the source of the archive
    sources.append((f'{root}/mods/{mid}', pin['rev'], f'tinkerglass-mod-{mid.replace("_", "-")}-{pin["rev"][:8]}', set()))
for r, commit, name, must in sources:
    src = out / f'{name}-source.zip'; prefix = name + '/'
    git(r, 'archive', '--format=zip', '--prefix=' + prefix, '-o', str(src), commit)
    with ZipFile(src) as z:
        names = {n[len(prefix):] for n in z.namelist() if not n.endswith('/')}
        assert names == set(git(r, 'ls-tree', '-r', '--name-only', commit).decode().splitlines())
        assert must <= names, must - names
        for n in names:
            b = z.read(prefix + n); scan(name + ':' + n, b, source=True)
            assert not n.endswith(('.elf', '.so')) and not b.startswith(b'\x7fELF'), n
        print(name, 'source files', len(names))
rows = []
own = json.loads((base / 'own.json').read_text())
listed = {v['sha256'] for r in json.loads((site / 'market/repos/index.json').read_text())['repos'] for l in r['releases'] for m in l['mods'].values() for v in m}
for f in [core, *[out / 'mods' / f'{m}.zip' for m in mods]]:
    if f != core: shutil.copyfile(base / 'mods' / f.name, f)
    with ZipFile(f) as z:
        for n in z.namelist():
            scan(f.name + ':' + n, z.read(n))
            assert not n.endswith('.bin') or n in HOOKS, n
        if f == core:
            data = json.loads(z.read('bundle.json')); assert data['git'] == rev
            assert all(m['manifest']['id'].startswith('core.') for m in data['mods'])
            version = data['version']
        else:
            m = json.loads(z.read('release.json'))['manifest']; assert m['id'] == f.stem and sha(f) in listed, f
            if f.stem == 'screencast':   # the goggles and the site hand out one page, of one build
                assert z.read('files/mods/screencast/assets/viewer.html') == (site / 'cast/index.html').read_bytes()
            by = 'built here' if sha(f) in own else 'its release'
            rows.append(f'<tr><td><a href="mods/{f.name}">{html.escape(m["name"])}</a></td><td>{html.escape(m["version"])}</td><td>{by}</td><td>{sha(f)[:16]}</td></tr>')
(out / 'index.html').write_text(f'''<!doctype html><html lang="en"><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>TinkerGlass {version} files</title>
<style>body{{max-width:46rem;margin:4vh auto;padding:1rem;font:15px/1.5 ui-monospace,Menlo,Consolas,monospace;background:#0c0e0c;color:#c9cdc4}}a{{color:#eef1e4}}h1,h2{{color:#eef1e4;font-family:system-ui,sans-serif}}h1{{font-size:1.6rem}}h2{{font-size:1rem;margin-top:1.6rem}}table{{border-collapse:collapse;width:100%}}td{{padding:4px 8px;border-bottom:1px solid #2a302a;overflow-wrap:anywhere}}@media(max-width:32rem){{td:nth-child(4){{display:none}}}}p{{color:#9aa293}}</style>
<h1>TinkerGlass {version}</h1><p>Install from the <a href="../">home page</a> (USB, Chrome or Edge). Check files with <a href="SHA256SUMS">SHA256SUMS</a>.</p>
<h2>Platform</h2><table><tr><td><a href="../bundle/tinkerglass.zip">tinkerglass.zip</a></td><td>the platform, without mods</td></tr></table>
<h2>Mods</h2><table>{''.join(rows)}</table>
<h2>Source</h2><table>{''.join(f'<tr><td><a href="{n}-source.zip">{n}</a></td></tr>' for _, _, n, _ in sources)}</table></html>''')
(out / 'SHA256SUMS').write_text(''.join(f'{sha(p)}  {p.relative_to(out) if p != core else "../bundle/tinkerglass.zip"}\n' for p in [core, *sorted(out.rglob('*.zip'))]))
scan('files/index.html', (out / 'index.html').read_bytes())
assert all(sha(site / k) == v for k, v in hashes(base / 'site').items())
print((out / 'SHA256SUMS').read_text()); assert len(list(site.rglob('*.zip'))) == 1 + len(mods) + len(sources)
if found:
    print('PRIVACY SCAN FOUND:'); [print(' ', n, w) for n, w in found[:60]]; sys.exit(1)
print('privacy scan: clean,', sum(1 for _ in site.rglob('*') if _.is_file()), 'files')
if sys.argv[2:] != ['--upload']: sys.exit()
host, remote = c['ssh'], c['stage'].replace('{rev}', rev)
subprocess.run(['ssh', host, f'set -e; sudo -n mkdir -m700 {remote}; sudo -n chown "$(id -un):$(id -gn)" {remote}'], check=True)
subprocess.run(['rsync', '-a', str(site) + '/', f'{host}:{remote}/'], check=True)
subprocess.run(['ssh', host, f'set -e; test "$(stat -c %a {remote})" = 700; cd {remote}/files; sha256sum --quiet -c SHA256SUMS'], check=True)
readback = work / ('readback-' + rev)
if readback.exists(): shutil.rmtree(readback)
readback.mkdir(mode=0o700)
subprocess.run(['rsync', '-a', f'{host}:{remote}/', str(readback) + '/'], check=True)
assert hashes(site) == hashes(readback); print('readback identical:', len(hashes(site)))
