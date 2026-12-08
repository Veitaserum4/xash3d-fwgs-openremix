#!/usr/bin/env python3
"""Print one release's section of CHANGELOG.md as GitHub release notes.

usage: release-notes.py TAG
"""
import re
import sys
from pathlib import Path

CHANGELOG = Path(__file__).resolve().parent.parent.parent / 'CHANGELOG.md'
HEADER = '### **Please read the README in the release archive for installation instructions.**\n\n'


def main() -> None:
	if len(sys.argv) != 2:
		sys.exit(__doc__.strip())
	tag = sys.argv[1]
	text = CHANGELOG.read_text(encoding='utf-8')
	match = re.search(rf'^## {re.escape(tag)}\s*$(.*?)(?=^## |\Z)', text, re.MULTILINE | re.DOTALL)
	if not match:
		sys.exit(f'CHANGELOG.md has no "## {tag}" section')
	# the section's own headings sit one level up on the release page
	body = re.sub(r'^### ', '## ', match.group(1).strip(), flags=re.MULTILINE)
	sys.stdout.write(HEADER + body + '\n')


if __name__ == '__main__':
	main()
