import argparse
from pathlib import Path
import subprocess


def main():
    parser = argparse.ArgumentParser(description="Check stale projection config rejection.")
    parser.add_argument("idlc", type=Path)
    parser.add_argument("schema", type=Path)
    parser.add_argument("config", type=Path)
    parser.add_argument("work_dir", type=Path)
    args = parser.parse_args()

    args.work_dir.mkdir(parents=True, exist_ok=True)
    native = args.work_dir / "stale_native.h"
    http = args.work_dir / "stale.http.h"
    native.unlink(missing_ok=True)
    http.unlink(missing_ok=True)

    result = subprocess.run(
        [args.idlc, args.schema, "--lang", "c", "--output", native,
         "--transports", "http", "--artifact-name", "stale",
         "--projection-config", args.config],
        capture_output=True, text=True, encoding="utf-8",
    )
    if result.returncode == 0 or "projection backend 'http' failed" not in result.stderr:
        raise SystemExit(
            f"Expected stale projection config rejection ({result.returncode})\n"
            f"{result.stdout}{result.stderr}"
        )
    if http.exists():
        raise SystemExit(f"Failed stale projection published HTTP artifact: {http}")


if __name__ == "__main__":
    main()
