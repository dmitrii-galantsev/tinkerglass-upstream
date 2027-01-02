# Fetch every staged file from the live site at each configured address and compare bytes; retired paths must be gone.
from pathlib import Path
from urllib.parse import urlparse
import hashlib, json, subprocess, sys

c = json.loads(Path(sys.argv[1]).read_text())
rev, url = c['rev'], c['url'].rstrip('/') + '/'
site = Path(c['work']) / ('stage-' + rev)
name = urlparse(url).hostname
ips = c.get('addresses') or [None]
def fetch(ip, path):
    resolve = ['--resolve', f'{name}:443:{ip}'] if ip else []
    b = subprocess.check_output(['curl', '--noproxy', '*', *resolve, '--max-time', '30', '-sS', '-w', '%{http_code}', url + path])
    return int(b[-3:]), b[:-3]
bad = 0
files = sorted(str(p.relative_to(site)) for p in site.rglob('*') if p.is_file())
for ip in ips:
    for path in files:
        code, body = fetch(ip, path)
        if code != 200 or body != (site / path).read_bytes(): bad += 1; print('MISMATCH', ip, path, code, hashlib.sha256(body).hexdigest()[:12])
    for path in ['', 'app/', 'mods/', 'about/', 'files/', 'cast/', 'market/repos']:
        page = site / path / ('index.json' if path.startswith('market') else 'index.html')
        if not page.exists(): continue
        code, body = fetch(ip, path)
        if code != 200 or body != page.read_bytes(): bad += 1; print('MISMATCH', ip, path or '/', code)
    for path in c.get('gonePaths', []):
        code, body = fetch(ip, path)
        if path.endswith('/'):
            # a page that is gone gets the app's fallback page, as every unknown path does
            if body != (site / 'fallback.html').read_bytes(): bad += 1; print('STILL THERE', ip, path, code)
        elif code != 404: bad += 1; print('STILL THERE', ip, path, code)
    for path in c.get('keep', []):
        code, body = fetch(ip, path + '/')
        if code != 200 or body == (site / 'fallback.html').read_bytes(): bad += 1; print('NOT KEPT', ip, path, code)
    print(ip or name, len(files), 'files checked')
print('FAILURES', bad); sys.exit(1 if bad else 0)
