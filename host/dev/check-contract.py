import json
import re
import subprocess
import sys
from pathlib import Path

contract = json.loads(Path('contract/device.json').read_text())
rules = []
for key, calls in [('files', 'tmp_path'), ('paths', 'tgc_path|P')]:
    literals = '|'.join(re.escape(json.dumps(s)) for s in contract[key].values())
    rules.append(json.dumps({
        'id': f'contract-{key}', 'language': 'C', 'severity': 'error',
        'message': f'Use the generated macro from contract/device.json ({key}).',
        'rule': {'kind': 'call_expression', 'all': [
            {'has': {'field': 'function', 'regex': f'^({calls})$'}},
            {'has': {'field': 'arguments', 'has': {'kind': 'string_literal', 'regex': f'^({literals})$'}}},
        ]},
    }))
sys.exit(subprocess.run(['ast-grep', 'scan', '--inline-rules', '\n---\n'.join(rules),
                         '--report-style', 'short', '--', *sys.argv[1:]]).returncode)
