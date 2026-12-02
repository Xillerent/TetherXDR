"""Create and check a recoverable project snapshot, keeping previous snapshots intact."""
import argparse
import hashlib
import os
from datetime import datetime
from pathlib import Path
from zipfile import ZIP_DEFLATED, ZipFile


def files_for_checkpoint(root):
    for name in (".github", "docs", "protocol", "ipados", "windows", "releases", "tools"):
        for directory, folders, files in os.walk(root / name):
            path = Path(directory)
            folders[:] = [f for f in folders if f not in {
                ".git", "__pycache__", "DerivedData", "webview2_data", "build", "out", "node_modules"
            } or (f == "build" and "third_party" in path.parts)]
            if path == root / "windows":
                folders[:] = [f for f in folders if not f.startswith("build-")]
            for filename in files:
                yield path / filename
    for path in root.iterdir():
        if path.is_file() and (path.suffix == ".md" or path.name == ".gitignore"):
            yield path
    # Keep the original trial executable alongside artifacts from the current developer build.
    for build_dir in (root / "windows/build", root / "windows/out/build-release"):
        for config in ("Release", "Debug"):
            path = build_dir / config
            if path.is_dir():
                for file in path.iterdir():
                    if file.is_file() and file.suffix in {".exe", ".dll", ".pdb", ".log"}:
                        yield file
                for folder in ("ui", "docs", "vdd"):
                    yield from (p for p in (path / folder).rglob("*") if p.is_file())
    evidence = root / "windows" / "out" / "verification"
    yield from (p for p in evidence.rglob("*") if p.is_file())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("label")
    parser.add_argument("--skip-active-log", action="append", default=[],
                        help="Exact project-relative path of a log currently held by an installer")
    args = parser.parse_args()
    if not args.label or any(not(c.isascii() and (c.isalnum() or c in "-_")) for c in args.label):
        parser.error("Use a short alphanumeric label")
    root = Path(__file__).resolve().parents[1]
    target = root.parent / (root.name + ".checkpoints")
    target.mkdir(exist_ok=True)
    now = datetime.now().astimezone()
    output = target / (now.strftime("%Y%m%d-%H%M%S-%f") + "-" + args.label + ".zip")
    partial = output.with_suffix(".partial")
    manifest = []
    try:
        with ZipFile(partial, "x", ZIP_DEFLATED, compresslevel=3) as archive:
            for path in sorted(set(files_for_checkpoint(root))):
                name = path.relative_to(root).as_posix()
                if name in args.skip_active_log:
                    manifest.append("OPEN LOG omitted  " + name)
                    continue
                content = path.read_bytes()
                archive.writestr(name, content)
                manifest.append(hashlib.sha256(content).hexdigest() + "  " + name)
            archive.writestr("CHECKPOINT-SHA256.txt", "\n".join(manifest) + "\n")
        with ZipFile(partial) as archive:
            if bad := archive.testzip():
                raise IOError("CRC check failed for " + bad)
            for required in ("continuation_state.md", "windows/CMakeLists.txt", "ipados/project.yml",
                             "protocol/tetherxdr_protocol.h"):
                archive.getinfo(required)
        os.replace(partial, output)
        print(f"{output} ({output.stat().st_size} bytes; {len(manifest)} entries)")
    finally:
        partial.unlink(missing_ok=True)


if __name__ == "__main__":
    main()
