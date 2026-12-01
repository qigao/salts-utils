from pathlib import Path
import shutil
import sys
from tempfile import TemporaryDirectory


# The import library and DLL share a Ninja edge so generators can run as
# soon as they link, including when Ninja builds a single generated fixture.
link_source, link_output, runtime_source, runtime_output = map(Path, sys.argv[1:])
with TemporaryDirectory(dir=link_output.parent) as directory:
    staged_link = Path(directory) / link_output.name
    staged_runtime = Path(directory) / runtime_output.name
    shutil.copyfile(link_source, staged_link)
    shutil.copyfile(runtime_source, staged_runtime)
    staged_runtime.replace(runtime_output)
    staged_link.replace(link_output)
