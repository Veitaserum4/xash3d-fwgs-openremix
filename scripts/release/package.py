#!/usr/bin/env python3
"""Assemble a release archive from the build outputs.

Windows: Xash3D-OpenRemix-win64.zip, and -symbols.zip with the PDBs.
Linux:   Xash3D-OpenRemix-linux-x64.tar.gz.

The archive holds one folder of the same name, laid out as a game folder:
the engine and its libraries, the OpenRemix runtime beside them, each game's
64-bit code in <game>/cl_dlls and <game>/dlls, the launchers and README from
dist/<platform>, and the XashMod OpenRemix mod.
"""
import argparse
import os
import shutil
import tarfile
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent

NAMES = {
	'windows': 'Xash3D-OpenRemix-win64',
	'linux': 'Xash3D-OpenRemix-linux-x64',
}

# what the engine's waf install leaves that a player doesn't need
SKIP_SUFFIXES = {'.lib', '.exp', '.ilk', '.a'}


def copy_tree(src: Path, dst: Path) -> None:
	for path in sorted(src.rglob('*')):
		if path.is_dir() or path.suffix.lower() in SKIP_SUFFIXES:
			continue
		target = dst / path.relative_to(src)
		target.parent.mkdir(parents=True, exist_ok=True)
		if path.is_symlink():
			if target.exists() or target.is_symlink():
				target.unlink()
			os.symlink(os.readlink(path), target)
		else:
			shutil.copy2(path, target)


def linux_remix(remix: Path, dst: Path) -> None:
	"""libremix.so and its aliases, SDL3 and the notices from a `meson install`."""
	libs = [p for p in remix.rglob('libremix.so*') if p.is_file() or p.is_symlink()]
	if not libs:
		raise SystemExit(f'no libremix.so under {remix}')
	for lib in libs:
		target = dst / lib.name
		if lib.is_symlink():
			os.symlink(os.readlink(lib), target)
		else:
			shutil.copy2(lib, target)
	for sdl in remix.rglob('libSDL3.so*'):
		shutil.copy2(sdl, dst / sdl.name, follow_symlinks=True)
	licenses = next((p for p in remix.rglob('licenses') if p.is_dir()), None)
	if licenses:
		copy_tree(licenses, dst / 'licenses' / 'OpenRemix')


def main() -> None:
	parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
	parser.add_argument('--platform', choices=sorted(NAMES), required=True)
	parser.add_argument('--engine', type=Path, required=True, help='waf install --destdir output')
	parser.add_argument('--games', type=Path, required=True, help='scripts/release/build-games.sh output')
	parser.add_argument('--remix', type=Path, required=True,
		help='Windows: the flat OpenRemix runtime (build-windows-remix.py --output); '
		     'Linux: a `meson install --destdir` of OpenRemix plus libSDL3.so.0')
	parser.add_argument('--symbols', type=Path, action='append', default=[], help='extra folders of PDBs')
	parser.add_argument('--output', type=Path, required=True, help='folder to write the archives to')
	args = parser.parse_args()

	name = NAMES[args.platform]
	stage = args.output / name
	if stage.exists():
		shutil.rmtree(stage)
	stage.mkdir(parents=True)

	# OpenRemix first: the engine's own files win where both have one
	if args.platform == 'windows':
		copy_tree(args.remix, stage)
	else:
		linux_remix(args.remix, stage)
	copy_tree(args.engine, stage)
	copy_tree(args.games, stage)
	copy_tree(ROOT / 'dist' / args.platform, stage)
	copy_tree(ROOT / 'rtx-remix', stage / 'rtx-remix')
	if args.platform == 'linux':
		# the Windows runtime ships the profile; on Linux it comes from dist/windows too
		copy_tree(ROOT / 'dist' / 'windows' / 'openremix', stage / 'openremix')
	(stage / 'licenses').mkdir(exist_ok=True)
	shutil.copy2(ROOT / '3rdparty' / 'steamaudio' / 'LICENSE.md', stage / 'licenses' / 'SteamAudio.md')

	args.output.mkdir(parents=True, exist_ok=True)

	if args.platform == 'windows':
		pdbs = [p for p in stage.rglob('*.pdb')]
		for folder in args.symbols:
			pdbs += [p for p in folder.rglob('*.pdb')]
		with zipfile.ZipFile(args.output / f'{name}-symbols.zip', 'w', zipfile.ZIP_DEFLATED, compresslevel=9) as z:
			for pdb in pdbs:
				base = stage if pdb.is_relative_to(stage) else next(f for f in args.symbols if pdb.is_relative_to(f))
				z.write(pdb, f'{name}-symbols/{pdb.relative_to(base).as_posix()}')
		for pdb in stage.rglob('*.pdb'):
			pdb.unlink()

		with zipfile.ZipFile(args.output / f'{name}.zip', 'w', zipfile.ZIP_DEFLATED, compresslevel=9) as z:
			for path in sorted(stage.rglob('*')):
				if path.is_file():
					z.write(path, f'{name}/{path.relative_to(stage).as_posix()}')
		archives = [f'{name}.zip', f'{name}-symbols.zip']
	else:
		for script in stage.glob('*.sh'):
			script.chmod(0o755)
		(stage / 'xash3d').chmod(0o755)
		with tarfile.open(args.output / f'{name}.tar.gz', 'w:gz', compresslevel=9) as t:
			t.add(stage, arcname=name)
		archives = [f'{name}.tar.gz']

	shutil.rmtree(stage)
	for archive in archives:
		size = (args.output / archive).stat().st_size
		print(f'{archive}: {size / 1048576:.1f} MiB')


if __name__ == '__main__':
	main()
