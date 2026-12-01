import argparse
from pathlib import Path
import subprocess


def reject(idlc, work_dir, name, schema, diagnostic_parts):
    schema_file = work_dir / f"{name}.schema"
    header = work_dir / f"{name}.h"
    source = work_dir / f"{name}.c"
    schema_file.write_text(schema, encoding="utf-8")
    expected_header = b"existing header\n"
    expected_source = b"existing source\n"
    header.write_bytes(expected_header)
    source.write_bytes(expected_source)

    first_diagnostic = None
    for _ in range(2):
        result = subprocess.run(
            [idlc, schema_file, "--lang", "c", "--output", header,
             "--source-output", source],
            capture_output=True, text=True, encoding="utf-8",
        )
        if result.returncode == 0 or any(
            part not in result.stderr for part in diagnostic_parts
        ):
            raise SystemExit(f"{name}: wrong rejection ({result.returncode}): {result.stderr}")
        if header.read_bytes() != expected_header or source.read_bytes() != expected_source:
            raise SystemExit(f"{name}: rejected generation changed caller output")
        if first_diagnostic is not None and first_diagnostic != result.stderr:
            raise SystemExit(f"{name}: rejection diagnostic changed between attempts")
        first_diagnostic = result.stderr


def main():
    parser = argparse.ArgumentParser(description="Check IDL compiler semantic gates.")
    parser.add_argument("idlc", type=Path)
    parser.add_argument("work_dir", type=Path)
    args = parser.parse_args()
    args.work_dir.mkdir(parents=True, exist_ok=True)

    for name in ("datetime", "date", "time", "duration", "decimal", "bigint", "money"):
        reject(args.idlc, args.work_dir, name, f"message Gate {{ {name} value; }}",
               ("Gate.value", name))
    reject(args.idlc, args.work_dir, "MadeUp", "message Gate { MadeUp value; }",
           ("unknown logical type", "MadeUp"))
    reject(args.idlc, args.work_dir, "union",
           "composite Point { int32 x; } union Choice { Point point; } message Gate { Choice value; }",
           ("union declarations", "union"))

    # Shapes without a canonical CSTL provider must preserve the caller's output.
    containers = {
        "uuid_list": "message Gate { list<uuid> value; }",
        "uuid_set": "message Gate { set<uuid> value; }",
        "uuid_map": "message Gate { map<string,uuid> value; }",
        "record_set": "message Item { string name; } message Gate { set<Item> value; }",
    }
    for name, schema in containers.items():
        reject(args.idlc, args.work_dir, name, schema, ("Gate.value", "canonical CSTL"))

    canonical = args.work_dir / "canonical_containers.schema"
    canonical.write_text(
        "message Canonical { list<uint32> values; set<string> tags; map<string,uint32> attrs; "
        "optional list<uint32> maybe_values; nullable set<string> maybe_tags; "
        "optional nullable map<string,uint32> maybe_attrs; }",
        encoding="utf-8",
    )
    subprocess.run(
        [args.idlc, canonical, "--lang", "c", "--output", canonical.with_suffix(".h"),
         "--source-output", canonical.with_suffix(".c")],
        check=True,
    )


if __name__ == "__main__":
    main()
