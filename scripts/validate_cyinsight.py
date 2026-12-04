"""Explicit device-free CyInsight validation. No downloads or production hooks."""
import argparse
from datetime import datetime, timezone
import hashlib
import json
from pathlib import Path
import platform
import re
import shutil
import subprocess
import sys
from reporting import source_digest, dependency_fingerprint

ROOT = Path(__file__).resolve().parents[1]
REVISION = 'bc844721f2c1be0d037cc506be4f7d0d921329a4'
INSIGHT_VERSION = '0.1.1'


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--insight-source', type=Path, required=True, help='Unmodified checkout of the pinned CyInsightLib revision')
    parser.add_argument('--cydsp-source', type=Path, default=ROOT.parent / 'CyDSP')
    parser.add_argument('--runtime', choices=['static', 'shared', 'both'], default='both')
    parser.add_argument('--cmake', type=Path)
    args = parser.parse_args()
    source = args.insight_source.resolve(strict=True)
    dsp = args.cydsp_source.resolve(strict=True)
    dsp_version_match = re.search(r'project\(CyDSP VERSION ([0-9.]+)', (dsp / 'CMakeLists.txt').read_text(encoding='utf-8'))
    if not dsp_version_match:
        parser.error('Cannot identify the CyDSP source version')
    dsp_version = dsp_version_match[1]
    core_version = re.search(r'project\(CyAudioCore VERSION ([0-9.]+)', (ROOT / 'CMakeLists.txt').read_text(encoding='utf-8'))[1]
    cmake = args.cmake or shutil.which('cmake')
    if not cmake and sys.platform == 'win32':
        cmake = Path('C:/Program Files/Microsoft Visual Studio/2022/Community/Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe')
    if not cmake or not Path(cmake).is_file():
        parser.error('CMake 3.24+ required; provide --cmake PATH')
    cmake = Path(cmake).resolve()
    ctest = cmake.with_name('ctest.exe' if sys.platform == 'win32' else 'ctest')
    base = ROOT / 'build/cyinsight'
    logs = base / 'logs'
    logs.mkdir(parents=True, exist_ok=True)
    report = {'status': 'running', 'timeUtc': datetime.now(timezone.utc).isoformat(),
              'system': platform.platform(), 'architecture': platform.machine(),
              'revision': REVISION, 'coreVersion': core_version, 'insightVersion': INSIGHT_VERSION, 'dspVersion': dsp_version,
              'sourceSha256': source_digest(),
              'dependency': dependency_fingerprint(dsp), 'checks': {}}

    def run(label, command, cwd=ROOT, timeout=900):
        print(label, flush=True)
        result = subprocess.run([str(x) for x in command], cwd=cwd, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, encoding='utf-8', errors='replace', timeout=timeout)
        (logs / (label + '.log')).write_text(result.stdout, encoding='utf-8')
        report['checks'][label] = {'exitCode': result.returncode}
        if result.returncode:
            raise RuntimeError(label + ': ' + result.stdout[-6000:])
        return result.stdout

    def configure(label, source_dir, binary, options):
        command = [cmake, '-S', source_dir, '-B', binary]
        if sys.platform == 'win32':
            command += ['-G', 'Visual Studio 17 2022', '-A', 'x64']
        run(label, [*command, '-DCMAKE_BUILD_TYPE=Release', *options])

    def build(label, binary):
        run(label, [cmake, '--build', binary, '--config', 'Release', '--parallel', '6'])

    def test(label, binary):
        run(label, [ctest, '--test-dir', binary, '-C', 'Release', '--output-on-failure'])

    def deploy(prefix, binary):
        if sys.platform == 'win32' and (prefix / 'bin/CyInsightLib.dll').is_file():
            for folder in (binary / 'Release', binary / 'cyaudio/Release'):
                if folder.is_dir(): shutil.copy2(prefix / 'bin/CyInsightLib.dll', folder)

    def install(label, binary, prefix):
        run(label, [cmake, '--install', binary, '--config', 'Release', '--prefix', prefix])

    def symbols(label, binary, enabled):
        if sys.platform != 'win32': return
        dumpbins = sorted(Path('C:/Program Files/Microsoft Visual Studio/2022/Community/VC/Tools/MSVC').glob('*/bin/Hostx64/x64/dumpbin.exe'))
        if not dumpbins: raise RuntimeError('dumpbin required for the Windows binary audit')
        for library in ['CyAudioCoreEngine', 'CyAudioCoreFiles', 'CyAudioCoreDevices', 'CyAudioCoreSources', 'CyAudioCorePlugins']:
            output = run(label + '-' + library, [dumpbins[-1], '/symbols', binary / 'cyaudio/Release' / (library + '.lib')])
            references = [line for line in output.splitlines() if 'UNDEF' in line and '@cyi@@' in line]
            if bool(references) != enabled: raise RuntimeError(library + ': unexpected runtime references')
            report['checks'][label + '-' + library]['runtimeReferences'] = len(references)
        executable = binary / 'Release/cyaudio_insight_integration.exe'
        imports = run(label + '-imports', [dumpbins[-1], '/dependents', executable])
        if not enabled and 'cyinsightlib' in imports.lower(): raise RuntimeError('OFF executable imports tracing runtime')

    hashes = {}
    try:
        git = ['git', '-c', 'safe.directory=' + source.as_posix(), '-C', source]
        if run('upstream-revision', [*git, 'rev-parse', 'HEAD']).strip() != REVISION:
            raise RuntimeError('CyInsightLib must be checked out at ' + REVISION)
        if run('upstream-clean', [*git, 'status', '--porcelain']).strip():
            raise RuntimeError('CyInsightLib checkout must be unmodified; sources left untouched')
        report['upstreamLicenseSha256'] = hashlib.sha256((source / 'LICENSE').read_bytes()).hexdigest()
        run('source-policy', [sys.executable, ROOT / 'scripts/verify_sources.py'])
        run('separation', [sys.executable, ROOT / 'scripts/verify_separation.py', '--cydsp-source', dsp])
        modes = ['static', 'shared'] if args.runtime == 'both' else [args.runtime]
        for mode in modes:
            runtime = base / ('runtime-' + mode)
            prefix = base / ('install-' + mode)
            configure('runtime-' + mode + '-configure', source, runtime,
                      ['-DBUILD_SHARED_LIBS=' + ('ON' if mode == 'shared' else 'OFF'),
                       '-DCYINSIGHTLIB_ENABLED=ON', '-DCYINSIGHTLIB_BUILD_TESTS=ON',
                       '-DCYINSIGHTLIB_BUILD_EXAMPLE=OFF', '-DCYINSIGHTLIB_BUILD_BENCHMARK=OFF', '-DCYINSIGHTLIB_INSTALL=ON'])
            build('runtime-' + mode + '-build', runtime)
            test('runtime-' + mode + '-tests', runtime)
            install('runtime-' + mode + '-install', runtime, prefix)
            if (prefix / 'share/CyInsightLib/LICENSE').read_bytes() != (source / 'LICENSE').read_bytes():
                raise RuntimeError('Installed upstream license changed')
            binary = base / ('validation-' + mode)
            configure('on-' + mode + '-configure', ROOT / 'tests/cyinsight', binary,
                      ['-DCMAKE_PREFIX_PATH=' + prefix.as_posix(), '-DCyInsightLib_DIR=' + (prefix / 'lib/cmake/CyInsightLib').as_posix(),
                       '-DCYAUDIOCORE_INSIGHT_TRACE=ON',
                       '-DCYAUDIOCORE_CYDSP_SOURCE_DIR=' + dsp.as_posix(), '-DCYAUDIOCORE_BUILD_TESTS=ON',
                       '-DCYAUDIOCORE_COMPILE_CHECKS=ON', '-DCYAUDIOCORE_BUILD_INSIGHT_EXAMPLE=ON'])
            build('on-' + mode + '-build', binary)
            deploy(prefix, binary)
            test('on-' + mode + '-tests', binary)
            symbols('on-' + mode + '-symbols', binary, True)
            hashes['on-' + mode] = hashlib.sha256((binary / 'samples.bin').read_bytes()).hexdigest()
            executable_dir = binary / 'cyaudio' / ('Release' if sys.platform == 'win32' else '')
            run('example-' + mode, [executable_dir / ('cyaudio_insight_capture.exe' if sys.platform == 'win32' else 'cyaudio_insight_capture')], binary)
            installed = base / ('cyaudio-install-' + mode)
            install('on-' + mode + '-install', binary, installed)
            # Move the installation before configuring consumers to exercise relocation.
            relocated = base / ('relocated-' + mode + '-' + datetime.now(timezone.utc).strftime('%Y%m%d%H%M%S%f'))
            if not installed.resolve().is_relative_to(ROOT.resolve()) or not relocated.resolve().is_relative_to(ROOT.resolve()):
                raise RuntimeError('Installation relocation must remain inside this workspace')
            installed.rename(relocated)
            consumer = base / ('consumer-' + mode)
            configure('consumer-' + mode + '-configure', ROOT / 'tests/cyinsight', consumer,
                      ['-DCYAUDIOCORE_INSIGHT_INSTALLED=ON', '-DCYAUDIOCORE_INSIGHT_TRACE=ON',
                       '-DCyAudioCore_DIR=' + (relocated / 'lib/cmake/CyAudioCore').as_posix(),
                       '-DCyDSP_DIR=' + (relocated / 'lib/cmake/CyDSP').as_posix(),
                       '-DCyInsightLib_DIR=' + (prefix / 'lib/cmake/CyInsightLib').as_posix(),
                       '-DCYAUDIOCORE_EXPECTED_CYDSP_VERSION=' + dsp_version,
                       '-DCYAUDIOCORE_EXPECTED_CORE_VERSION=' + core_version,
                       '-DCMAKE_PREFIX_PATH=' + relocated.as_posix() + ';' + prefix.as_posix()])
            build('consumer-' + mode + '-build', consumer); deploy(prefix, consumer); test('consumer-' + mode + '-tests', consumer)
            hashes['consumer-' + mode] = hashlib.sha256((consumer / 'samples.bin').read_bytes()).hexdigest()
            minimal = base / ('minimal-' + mode)
            configure('minimal-' + mode + '-configure', ROOT / 'tests/cyinsight/package', minimal,
                      ['-DCMAKE_PREFIX_PATH=' + relocated.as_posix() + ';' + prefix.as_posix(),
                       '-DCyAudioCore_DIR=' + (relocated / 'lib/cmake/CyAudioCore').as_posix(),
                       '-DCyDSP_DIR=' + (relocated / 'lib/cmake/CyDSP').as_posix(),
                       '-DCyInsightLib_DIR=' + (prefix / 'lib/cmake/CyInsightLib').as_posix(),
                       '-DCYAUDIOCORE_EXPECTED_CYDSP_VERSION=' + dsp_version, '-DCYAUDIOCORE_EXPECTED_INSIGHT=ON',
                       '-DCYAUDIOCORE_EXPECTED_CORE_VERSION=' + core_version])
            build('minimal-' + mode + '-build', minimal); deploy(prefix, minimal); test('minimal-' + mode + '-tests', minimal)

        binary = base / 'off'
        configure('off-configure', ROOT / 'tests/cyinsight', binary,
                  ['-DCYAUDIOCORE_INSIGHT_TRACE=OFF', '-DCYAUDIOCORE_CYDSP_SOURCE_DIR=' + dsp.as_posix(),
                   '-DCMAKE_DISABLE_FIND_PACKAGE_CyInsightLib=TRUE', '-DCYAUDIOCORE_BUILD_TESTS=ON', '-DCYAUDIOCORE_COMPILE_CHECKS=ON'])
        build('off-build', binary); test('off-tests', binary); symbols('off-symbols', binary, False)
        hashes['off'] = hashlib.sha256((binary / 'samples.bin').read_bytes()).hexdigest()
        installed = base / 'cyaudio-install-off'; install('off-install', binary, installed)
        minimal = base / 'minimal-off'
        configure('minimal-off-configure', ROOT / 'tests/cyinsight/package', minimal,
                  ['-DCMAKE_PREFIX_PATH=' + installed.as_posix(), '-DCMAKE_DISABLE_FIND_PACKAGE_CyInsightLib=TRUE',
                   '-DCyAudioCore_DIR=' + (installed / 'lib/cmake/CyAudioCore').as_posix(),
                   '-DCyDSP_DIR=' + (installed / 'lib/cmake/CyDSP').as_posix(),
                   '-DCYAUDIOCORE_EXPECTED_CYDSP_VERSION=' + dsp_version, '-DCYAUDIOCORE_EXPECTED_INSIGHT=OFF',
                   '-DCYAUDIOCORE_EXPECTED_CORE_VERSION=' + core_version])
        build('minimal-off-build', minimal); test('minimal-off-tests', minimal)
        parent = base / 'parent-target'
        configure('parent-target-configure', ROOT / 'tests/cyinsight/parent', parent,
                  ['-DCYAUDIOCORE_PARENT_INSIGHT_SOURCE=' + source.as_posix(),
                   '-DCMAKE_PREFIX_PATH=' + installed.as_posix(),
                   '-DCyDSP_DIR=' + (installed / 'lib/cmake/CyDSP').as_posix(),
                   '-DCYAUDIOCORE_EXPECTED_CYDSP_VERSION=' + dsp_version])
        build('parent-target-build', parent); test('parent-target-tests', parent)
        configure('production-configure', ROOT, base / 'production',
                  ['-DCYAUDIOCORE_CYDSP_SOURCE_DIR=' + dsp.as_posix(), '-DCMAKE_DISABLE_FIND_PACKAGE_CyInsightLib=TRUE'])
        if len(set(hashes.values())) != 1: raise RuntimeError('ON/OFF/installed audio differs: ' + str(hashes))
        if report['sourceSha256'] != source_digest() or report['dependency'] != dependency_fingerprint(dsp):
            raise RuntimeError('Compiler inputs changed during validation; rerun against stable sources')
        report['audioSha256'] = hashes
        report['status'] = 'passed'
    except Exception as error:
        report['status'] = 'failed'; report['error'] = str(error)
    finally:
        (base / 'report.json').write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8')
    if report['status'] != 'passed': raise SystemExit(report['error'])
    print('PASS CyAudioCore CyInsight validation; report: ' + str(base / 'report.json'))


if __name__ == '__main__':
    main()
