# Publish the uploaded stage: read the server config's hash, then run remote-publish.sh on the web host,
# which backs up the live tree first. Config: the JSON tg dev stack site writes.
from pathlib import Path
import json, subprocess, sys

c = json.loads(Path(sys.argv[1]).read_text())
rev, host = c['rev'], c['ssh']
paths = {k: c[k].replace('{rev}', rev) for k in ['stage', 'www', 'backup']}
conf = c['nginx']
want = subprocess.run(['ssh', host, f'sudo -n sha256sum {conf}'], capture_output=True, text=True, check=True).stdout.split()[0]
script = (Path(__file__).parent / 'remote-publish.sh').read_text()
subprocess.run(['ssh', host, 'bash', '-s', '--', rev, want, paths['stage'], paths['www'], paths['backup'], conf, *c.get('keep', [])], input=script, text=True, check=True)
