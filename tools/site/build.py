# Build a site release of the clean tree into <work>/build/<rev>: field bundle, core-only bundle, one zip per
# mod, the static site, and the site test. Config: the JSON tg dev stack site writes (stack.publish.json "site").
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
run('node', 'bin/tg.js', 'dev', 'build', '--only=' + ','.join(c['mods']))
src = next((root / 'out').glob(f'tinkerglass-*-{rev}.zip'))
shutil.copyfile(src, D / 'field.zip')
run('node', 'bin/tg.js', 'dev', 'build', '--core-only')
shutil.copyfile(src, D / 'core-bundle.zip')
run('node_modules/.bin/tsx', 'tools/site/make-mods.ts', str(D / 'field.zip'), str(D / 'mods'))
clean('the build changed the tree')
sha = subprocess.run(['git', 'rev-parse', 'HEAD'], cwd=root, capture_output=True, text=True).stdout.strip()
with open(D / 'site.log', 'w') as log:
    run('node', 'bin/tg.js', 'web', '--build', f'--bundle={D / "field.zip"}', '--full-bundle', stdout=log, stderr=subprocess.STDOUT,
        env={'VITE_TG_SOURCE': 'preview', 'VITE_TG_STACK': '1', 'VITE_TG_STACK_SHA': sha, 'VITE_TG_REPO': c.get('repoUrl', '')})
run('node', '--test', '--import=./host/leftovers.ts', 'host/web/test/site.test.ts', env={'TG_SITE_TEST': '1', 'TG_SITE_KIND': 'preview', 'TG_SITE_STACK': '1'})
run('cmp', str(D / 'field.zip'), 'host/web/build/bundle/tinkerglass.zip')
shutil.copytree(root / 'host/web/build', D / 'site')
print('built', D)
