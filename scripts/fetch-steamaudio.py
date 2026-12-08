#!/usr/bin/env python3
"""Fetch the Steam Audio runtime libraries the engine loads for ray-traced audio.

Downloads the pinned Steam Audio SDK release, checks its SHA-256 and extracts
libphonon.so (Linux x64) and phonon.dll (Windows x64) into
3rdparty/steamaudio/lib/<platform>/, where `waf install` picks them up.
The headers are vendored in 3rdparty/steamaudio/include and need no download.
"""
import argparse
import hashlib
import shutil
import sys
import tempfile
import urllib.request
import zipfile
from pathlib import Path

VERSION = '4.8.1'
URL = f'https://github.com/ValveSoftware/steam-audio/releases/download/v{VERSION}/steamaudio_{VERSION}.zip'
SHA256 = '4a0aa5ec1176f38f0b0993a37c2259d9e86f27e22d5e24f83ec4c3cb9a1d5449'

LIBS = {
	'linux-x64': ['libphonon.so'],
	'windows-x64': ['phonon.dll'],
}

ROOT = Path(__file__).resolve().parent.parent / '3rdparty' / 'steamaudio' / 'lib'


def download(dest: Path) -> None:
	print(f'Downloading Steam Audio {VERSION}...')
	digest = hashlib.sha256()
	with urllib.request.urlopen(URL) as response, open(dest, 'wb') as out:
		while chunk := response.read(1 << 20):
			digest.update(chunk)
			out.write(chunk)
	if digest.hexdigest() != SHA256:
		sys.exit(f'SHA-256 mismatch for {URL}: got {digest.hexdigest()}')


def main() -> None:
	parser = argparse.ArgumentParser(description=__doc__)
	parser.add_argument('--platform', choices=sorted(LIBS), action='append',
		help='platform to extract (repeatable, default: all)')
	parser.add_argument('--zip', type=Path, help='use an already downloaded SDK zip')
	args = parser.parse_args()
	platforms = args.platform or sorted(LIBS)

	with tempfile.TemporaryDirectory() as tmp:
		archive = args.zip
		if archive is None:
			archive = Path(tmp) / 'steamaudio.zip'
			download(archive)

		with zipfile.ZipFile(archive) as sdk:
			for platform in platforms:
				for name in LIBS[platform]:
					target = ROOT / platform / name
					target.parent.mkdir(parents=True, exist_ok=True)
					with sdk.open(f'steamaudio/lib/{platform}/{name}') as src, open(target, 'wb') as dst:
						shutil.copyfileobj(src, dst)
					print(f'  {target.relative_to(ROOT.parent.parent.parent)}')

	print('Done.')


if __name__ == '__main__':
	main()
