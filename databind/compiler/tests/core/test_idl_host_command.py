"""Generate a header with the native IDL tool from a path containing spaces."""

from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


compiler, fixture = (Path(value).resolve(strict=True) for value in sys.argv[1:])
with tempfile.TemporaryDirectory(prefix="salts idl host command ") as temporary:
    directory = Path(temporary)
    schema = directory / "source schema.schema"
    header = directory / "generated header.h"
    source = directory / "generated source.c"
    shutil.copyfile(fixture, schema)
    subprocess.run([compiler, schema.name, "--lang", "c", "--binary-codec",
                    "--output", header.name, "--source-output", source.name],
                   cwd=directory, check=True)
    for output in (header, source):
        if not output.read_bytes():
            raise SystemExit(f"The native IDL compiler produced an empty file: {output.name}")
