import argparse
import json
import os
from pathlib import Path
import subprocess
import sys


def main():
    parser = argparse.ArgumentParser(description="Restore the pinned Slate host generators.")
    parser.add_argument("cache_repository", type=Path)
    parser.add_argument("host_rid")
    parser.add_argument("--re2c-archive", default=os.environ.get("RE2C_ARCHIVE_FILE"))
    parser.add_argument("--lemon-archive", default=os.environ.get("LEMON_ARCHIVE_FILE"))
    args = parser.parse_args()

    helper = args.cache_repository / "scripts/restore-native-dependency.py"
    suffix = ".exe" if args.host_rid.startswith("windows-") else ""
    host = f"tools/{args.host_rid}"
    required = {
        "re2c": (
            "share/re2c/stdlib/unicode_categories.re",
            "share/re2c/stdlib/unicode_properties.re",
        ),
        "lemon": ("share/lemon/lempar.c",),
    }
    for name, files in required.items():
        lock = Path("slates/dependencies") / f"{name}.lock.json"
        version = json.loads(lock.read_text(encoding="utf-8"))["source"]["version"]
        command = [
            sys.executable, helper, "locked", lock,
            "--destination", f"build/slate-tools/{name}-{version}",
            "--executable", f"{host}/bin/{name}{suffix}", "--reuse",
        ]
        for file in files:
            command.extend(("--require", f"{host}/{file}"))
        archive = getattr(args, f"{name}_archive")
        if archive:
            command.extend(("--archive", archive))
        if os.environ.get("GITHUB_ENV"):
            command.extend(("--env-prefix", f"SLATE_{name.upper()}"))
        subprocess.run(command, check=True)


if __name__ == "__main__":
    main()
