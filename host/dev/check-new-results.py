from collections import Counter
import json
import os
import subprocess
import sys


def calls(args, source=None):
    result = subprocess.run(['ast-grep', 'scan', '--rule', 'host/dev/new-results.yml', '--json=stream', *args],
                            input=source, capture_output=True, text=True)
    if result.returncode and (result.returncode != 1 or not result.stdout.strip()):
        sys.stderr.write(result.stderr)
        sys.exit(result.returncode)
    return [json.loads(row) for row in result.stdout.splitlines()]


def key(hit):
    return ''.join(hit['text'].split())


base = os.environ.get('QUALITY_DIFF_BASE') or 'HEAD'
if not base.strip('0'):
    base = 'HEAD'
subprocess.run(['git', 'rev-parse', '--verify', '--quiet', base + '^{commit}'], stdout=subprocess.DEVNULL, check=True)
seen = {}
status = 0
for hit in calls(['--', *sys.argv[1:]]):
    path = hit['file']
    if path not in seen:
        show = subprocess.run(['git', 'show', f'{base}:{path}'], capture_output=True, text=True, errors='replace')
        seen[path] = Counter(key(h) for h in calls(['--stdin'], show.stdout)) if show.returncode == 0 else Counter()
    call = key(hit)
    if seen[path][call]:
        seen[path][call] -= 1
    else:
        print(f"{path}:{hit['range']['start']['line'] + 1}: {hit['message']}")
        status = 1
sys.exit(status)
