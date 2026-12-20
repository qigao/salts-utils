"""Qualify and restore the published CMeta SDK for each selected CI profile."""
import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import re
import subprocess
import tarfile


def read(path):
    return json.loads(path.read_bytes())


def api(path):
    return json.loads(subprocess.check_output(['gh', 'api', 'repos/qigao/cmeta/' + path]))


def asset(release, name):
    matches = [entry for entry in release['assets'] if entry['name'] == name]
    if len(matches) != 1 or not re.fullmatch(r'sha256:[0-9a-f]{64}', matches[0]['digest']):
        raise ValueError('Missing unique SHA-256-qualified CMeta release asset: ' + name)
    return matches[0]


def verify(path, sha256, size):
    with path.open('rb') as stream:
        digest = hashlib.file_digest(stream, 'sha256').hexdigest()
    if digest != sha256 or path.stat().st_size != size:
        raise ValueError('Prepared CMeta input failed integrity verification: ' + path.name)
    return path


def check_selection(manifest):
    if (manifest['schemaVersion'] != 1 or manifest['repository'] != 'https://github.com/qigao/cmeta'
            or manifest['version'] != version or manifest['tag'] != tag or manifest['commit'] != commit
            or 'cmeta_cmeta' not in manifest['slatePackages']
            or manifest['dependencies']['SaltsBase'] != os.environ['SALTS_BASE_VERSION']
            or manifest['dependencies']['vcpkg-cache'] != 'master'
            or not re.fullmatch(r'[0-9a-f]{40}', manifest['cache_source'])):
        raise ValueError('CMeta release does not match the selected SDK inputs')


def prepare(matrix):
    helper = Path(os.environ['VCPKG_CACHE_REPOSITORY_ROOT'], 'scripts/setup-compiler-toolchain.py')
    spec = importlib.util.spec_from_file_location('transport', helper)
    transport = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(transport)

    def acquire(entry):
        sha256 = entry['digest'][7:]
        path = blobs / sha256
        transport.verified_download(entry['browser_download_url'], path, sha256, entry['size'])
        return path

    release = api('releases/tags/' + tag)
    if release['draft'] or release['prerelease'] or not release['published_at'] or release['tag_name'] != tag:
        raise ValueError('Expected a published stable CMeta release')
    metadata = asset(release, f'cmeta-{version}-manifest.json')
    manifest = read(acquire(metadata))
    check_selection(manifest)
    run_id = manifest['ci']['runId']
    attempt = manifest['ci']['runAttempt']
    run = api(f'actions/runs/{run_id}/attempts/{attempt}')
    if (api('commits/' + tag)['sha'] != commit or run['id'] != run_id or run['run_attempt'] != attempt
            or run['conclusion'] != 'success' or run['head_sha'] != commit
            or api('git/commits/' + commit)['tree']['sha'] != manifest['sourceTree']):
        raise ValueError('CMeta producer attempt did not qualify the tagged source')
    for profile in (entry['sdk'] for entry in read(matrix)['include']):
        sdk = select_sdk(manifest, profile)
        if sdk['checkout'] != commit or sdk['sdk_manifest']['source'] != commit:
            raise ValueError('CMeta SDK checkout differs from the qualified source: ' + profile)
        entry = asset(release, sdk['file'])
        if (entry['digest'], entry['size']) != ('sha256:' + sdk['sha256'], sdk['sizeBytes']):
            raise ValueError('CMeta manifest and release asset disagree: ' + profile)
        acquire(entry)
    record.write_text(json.dumps(metadata, indent=2) + '\n', encoding='utf-8')


def select_sdk(manifest, profile):
    matches = [sdk for sdk in manifest['sdks'] if sdk['platform'] == profile]
    if len(matches) != 1:
        raise ValueError('Expected one CMeta release SDK for ' + profile)
    return matches[0]


def restore(profile):
    metadata = read(record)
    sha256 = metadata['digest'][7:]
    manifest = read(verify(blobs / sha256, sha256, metadata['size']))
    check_selection(manifest)
    sdk = select_sdk(manifest, profile)
    embedded = sdk['sdk_manifest']
    base = read(Path(os.environ['SALTS_BASE_ROOT'], 'sdk-restore-receipt.json'))
    if embedded['base'] != base:
        raise ValueError('Restored SaltsBase differs from the CMeta SDK dependency')
    archive = verify(blobs / sdk['sha256'], sdk['sha256'], sdk['sizeBytes'])
    root = Path('build/dependencies', f'cmeta-{version}-{profile}').resolve()
    root.mkdir(parents=True, exist_ok=True)
    with tarfile.open(archive) as package:
        package.extractall(root, filter='data')
    if read(root / 'cmeta-sdk-manifest.json') != embedded:
        raise ValueError('Restored CMeta receipt disagrees with the release manifest')
    receipt = {'version': version, 'source': commit, 'profile': profile, 'sha256': sdk['sha256'],
               'producer': manifest['ci']['runId'], 'attempt': manifest['ci']['runAttempt']}
    (root / 'sdk-restore-receipt.json').write_text(json.dumps(receipt, indent=2) + '\n', encoding='utf-8')
    with Path(os.environ['GITHUB_ENV']).open('a', encoding='utf-8') as output:
        output.write('CMETA_ROOT=' + root.as_posix() + '\n')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest='phase', required=True)
    commands.add_parser('prepare').add_argument('matrix', type=Path)
    commands.add_parser('restore').add_argument('profile')
    args = parser.parse_args()
    version = os.environ['CMETA_VERSION']
    commit = os.environ['CMETA_REF']
    if not re.fullmatch(r'[0-9]+\.[0-9]+\.[0-9]+', version) or not re.fullmatch(r'[0-9a-f]{40}', commit):
        raise ValueError('Expected an exact CMeta release version and commit')
    tag = 'v' + version
    inputs = Path('build/ci-inputs')
    blobs = inputs / 'blobs'
    record = inputs / 'cmeta-release.json'
    if args.phase == 'prepare':
        prepare(args.matrix)
    else:
        restore(args.profile)
