# Build a site release of the clean tree into <work>/build/<rev>: the core bundle, one zip per mod, the static site with
# its own marketplace (market.ts) and Screen Cast's page, and the site test. Config: the JSON tg dev stack site writes (stack.publish.json "site").
import json, os, shutil, subprocess, sys
from pathlib import Path

c = json.loads(Path(sys.argv[1]).read_text())
root, rev = Path(c['root']), c['rev']
D = Path(c['work']) / 'build' / rev
# the build names its zip by git's short id, which grows with the repository; every other step uses 8 digits
env = {**os.environ, 'GIT_CONFIG_COUNT': '1', 'GIT_CONFIG_KEY_0': 'core.abbrev', 'GIT_CONFIG_VALUE_0': '8'}
if c.get('path'): env['PATH'] = c['path'] + os.pathsep + env['PATH']

def run(*cmd, **kw):
    print('+', ' '.join(cmd), flush=True)
    subprocess.run(cmd, cwd=root, env={**env, **kw.pop('env', {})}, check=True, **kw)

def clean(why):
    if os.environ.get('DIRTY'): return
    st = subprocess.run(['git', 'status', '--porcelain', '--untracked-files=normal'], cwd=root, capture_output=True, text=True, check=True).stdout
    if st: sys.exit(f'{why}:\n{st}')

clean('tree not clean')
assert subprocess.run(['git', 'rev-parse', '--short=8', 'HEAD'], cwd=root, capture_output=True, text=True).stdout.strip() == rev, 'HEAD moved'
shutil.rmtree(D, ignore_errors=True); D.mkdir(parents=True)
run('node', 'bin/tg.js', 'dev', 'build', '--core-only')
core = D / 'core.zip'
shutil.copyfile(next((root / 'out').glob(f'tinkerglass-*-{rev}.zip')), core)
run('node_modules/.bin/tsx', 'tools/site/market.ts', str(D))
clean('the build changed the tree')
pins = json.loads((root / 'stack.json').read_text())['mods']
with open(D / 'site.log', 'w') as log:
    run('node', 'bin/tg.js', 'web', '--build', f'--bundle={core}', stdout=log, stderr=subprocess.STDOUT,
        env={'VITE_TG_SOURCE': 'preview', 'VITE_TG_SITE': c.get('label', 'own build'), 'VITE_TG_SITE_MODS': (D / 'own.json').read_text(),
             'VITE_TG_DEFAULT_MODS': json.dumps([pins[i]['url'] for i in ['analog', 'osd_fonts', 'background', 'sounds']]),
             'VITE_TG_MOD_PROXY': '/market', 'VITE_TG_REPO': c.get('repoUrl', '')})
run('node', '--test', '--import=./host/leftovers.ts', 'host/web/test/site.test.ts', env={'TG_SITE_TEST': '1', 'TG_SITE_KIND': 'preview'})
run('cmp', str(core), 'host/web/build/bundle/tinkerglass.zip')
shutil.copytree(root / 'host/web/build', D / 'site')
shutil.move(D / 'market', D / 'site/market')
# Screen Cast's page for Chrome, from the commit the mod on this site is built from; not in the app's own worker
cast, pin = D / 'site/cast', pins['screencast']['rev']
cast.mkdir()
for name, path in {'index.html': 'assets/viewer.html', 'sw.js': 'web/secure/sw.js'}.items():
    (cast / name).write_bytes(subprocess.check_output(['git', '-C', str(root / 'mods/screencast'), 'show', f'{pin}:{path}']))
print('built', D)
