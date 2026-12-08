import json
import os
import re
import subprocess
import sys

result = subprocess.run(['ast-grep', 'scan', '--rule', 'host/dev/new-results.yml', '--json=stream',
                         '--', *sys.argv[1:]], capture_output=True, text=True)
if result.returncode != 1 or not result.stdout.strip():
    sys.stderr.write(result.stderr)
    sys.exit(result.returncode)

base = os.environ.get('QUALITY_DIFF_BASE')
revision = [base] if base and base.strip('0') else ['--cached']
hunks = {}
status = 0
for row in result.stdout.splitlines():
    hit = json.loads(row)
    path = hit['file']
    if path not in hunks:
        diff = subprocess.check_output(['git', 'diff', '--no-color', '--no-ext-diff', '--no-textconv',
                                        '-U0', '--inter-hunk-context=0', *revision, '--', path], text=True, errors='replace')
        hunks[path] = [(int(n), int(n) + int(count or 1)) for n, count in
                       re.findall(r'^@@ -[\d,]+ \+(\d+)(?:,(\d+))? @@', diff, re.M)]
    start = hit['range']['start']['line'] + 1
    end = hit['range']['end']['line'] + 1
    if any(lo <= end and start < hi and lo < hi for lo, hi in hunks[path]):
        print(f"{path}:{start}: {hit['message']}")
        status = 1
sys.exit(status)
