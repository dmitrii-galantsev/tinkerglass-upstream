import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory


ROOT = Path(__file__).resolve().parents[2]


def check(directory, files):
    commands = json.loads((directory / "compile_commands.json").read_text())
    if not commands:
        sys.exit("empty compile database: run ./tg dev build --experimental")
    units = {Path(c["directory"]) / c["file"] for c in commands}
    units = {u for u in units if "gen" not in u.relative_to(ROOT).parts and
             not u.is_relative_to(ROOT / "device/lib/nanopb")}
    if files and all(p.suffix == ".c" for p in files):
        units &= {p.resolve() for p in files}
    if not units:
        return 0  # host-only C tests have no NDK translation unit
    sysroot = Path(commands[0]["arguments"][0]).parents[1] / "sysroot"
    return subprocess.run([os.environ.get("CLANG_TIDY", "clang-tidy"), "--quiet", "-p", str(directory),
                           "--extra-arg-before=--sysroot=" + str(sysroot), *sorted(units)], cwd=ROOT).returncode


def main():
    parser = argparse.ArgumentParser(description="Run clang-tidy with the experimental device build's compiler flags.")
    parser.add_argument("--build-dir", type=Path, help="reuse a complete ./tg dev build --experimental from this directory")
    parser.add_argument("files", type=Path, nargs="*")
    args = parser.parse_args()
    if args.build_dir:
        return check(args.build_dir.resolve(), args.files)
    with TemporaryDirectory(prefix="tg-tidy-") as out:
        subprocess.run(["node", "--import", "tsx", "--input-type=module", "-e",
                        "import {build} from './host/cli/src/build.ts'; "
                        "await build(process.cwd(), {experimental:true, out:process.argv[1]});", out], cwd=ROOT, check=True)
        return check(Path(out), args.files)


if __name__ == "__main__":
    sys.exit(main())
