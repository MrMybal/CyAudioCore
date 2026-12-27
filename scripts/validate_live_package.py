"""Core-only installed consumer and CyDSP package discovery, in isolated prefixes, without devices.

The consumer is examples/LiveKeyboard.cpp, compiled and run against a relocated installation.
Discovery uses empty stand-ins for CyDSP packages: it checks which version CMake selects or
refuses, never that CyAudioCore works with that version. Use --build-dir trees made from real
CyDSP revisions for that.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
from reporting import source_digest

ROOT = Path(__file__).resolve().parents[1]
p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
p.add_argument('--build-dir', type=Path, required=True, help='Built CyAudioCore tree, Core alone or complete')
p.add_argument('--config', default='Release')
p.add_argument('--generator', default='Visual Studio 17 2022')
p.add_argument('--jobs', type=int, default=4, help='CMake configurations at once')
p.add_argument('--consumer-only', action='store_true', help='Skip the discovery cases, which do not depend on --build-dir')
p.add_argument('--cmake', default=r'C:/Program Files/Microsoft Visual Studio/2022/Community/Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe')
a = p.parse_args()
build = a.build_dir.resolve(strict=True)
folder = Path(tempfile.mkdtemp(prefix='live-package-', dir=ROOT/'build'))
report = {'status': 'running', 'build': str(build), 'sourceSha256': source_digest(),
          'physicalDevices': False, 'folder': str(folder), 'checks': []}
platform = ['-A', 'x64'] if a.generator.startswith('Visual Studio') else []
isolated = ['-DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF', '-DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=OFF',
            '-DCMAKE_FIND_USE_CMAKE_SYSTEM_PATH=OFF', '-DCMAKE_FIND_USE_CMAKE_ENVIRONMENT_PATH=OFF',
            '-DCMAKE_FIND_USE_SYSTEM_ENVIRONMENT_PATH=OFF']


def run(name, args):
    result = subprocess.run([str(x) for x in args], cwd=ROOT, capture_output=True, text=True,
                            encoding='utf-8', errors='replace', timeout=300)
    text = result.stdout+result.stderr
    (folder/(name+'.log')).write_text(text, encoding='utf-8', newline='\n')
    return result.returncode, text


def expect(name, condition, detail=''):
    report['checks'].append({'name': name, 'passed': bool(condition)})
    if not condition:
        raise RuntimeError(name+' failed: '+detail[-3000:])
    print('PASS '+name, flush=True)


def stand_in(version):
    """A CyDSP package that answers for its version like the real one, and contains nothing."""
    prefix = folder/'stand-ins'/version
    where = prefix/'lib/cmake/CyDSP'
    if where.exists():
        return prefix
    where.mkdir(parents=True)
    (where/'CyDSPConfig.cmake').write_text(
        'add_library(CyDSP::CyDSP INTERFACE IMPORTED)\n'
        'foreach(c IN LISTS CyDSP_FIND_COMPONENTS)\n'
        ' if(NOT c STREQUAL "CyDSP")\n  set(CyDSP_${c}_FOUND FALSE)\n endif()\nendforeach()\n'
        'foreach(c IN LISTS CyDSP_FIND_COMPONENTS)\n'
        ' if(CyDSP_FIND_REQUIRED_${c} AND NOT CyDSP_${c}_FOUND)\n'
        '  set(CyDSP_FOUND FALSE)\n  set(CyDSP_NOT_FOUND_MESSAGE "missing ${c}")\n endif()\nendforeach()\n',
        encoding='utf-8', newline='\n')
    script = folder/'stand-ins'/('write-'+version+'.cmake')
    script.write_text('include(CMakePackageConfigHelpers)\nwrite_basic_package_version_file("'
                      + (where/'CyDSPConfigVersion.cmake').as_posix()+'" VERSION '+version
                      + ' COMPATIBILITY SameMinorVersion ARCH_INDEPENDENT)\n', encoding='utf-8', newline='\n')
    code, text = run('stand-in-'+version, [a.cmake, '-P', script])
    if code:
        raise RuntimeError(text)
    return prefix


def configure(name, prefixes, *options):
    return run('discovery-'+name, [
        a.cmake, '-S', ROOT, '-B', folder/'discovery'/name, '-G', a.generator, *platform, *isolated,
        '-DCMAKE_PREFIX_PATH='+';'.join(x.as_posix() for x in prefixes),
        *('-DCYAUDIOCORE_BUILD_'+m+'=OFF' for m in ('DEVICES', 'FILES', 'SOURCES', 'PLUGINS')), *options])


def discovery():
    dsp = {v: stand_in(v) for v in ('0.5.9', '0.6.0', '0.7.0', '0.8.0')}
    located = lambda v: '-DCyDSP_DIR='+(dsp[v]/'lib/cmake/CyDSP').as_posix()
    cases = [  # name, visible packages, options, selected version or None
        ('only-0.7', ['0.7.0'], [], '0.7.0'),
        ('only-0.6', ['0.6.0'], [], '0.6.0'),
        ('0.7-beside-0.6', ['0.6.0', '0.7.0'], [], '0.7.0'),
        ('0.7-beside-0.5', ['0.5.9', '0.7.0'], [], '0.7.0'),
        ('0.6-beside-0.5', ['0.5.9', '0.6.0'], [], '0.6.0'),
        ('0.6-asked-by-series', ['0.7.0', '0.6.0'], ['-DCYAUDIOCORE_CYDSP_SERIES=0.6;0.7'], '0.6.0'),
        ('0.6-asked-by-location', ['0.7.0'], [located('0.6.0')], '0.6.0'),
        ('only-0.5', ['0.5.9'], [], None),
        ('only-0.8', ['0.8.0'], [], None),
        ('0.5-asked-by-location', ['0.7.0'], [located('0.5.9')], None),
        ('0.8-asked-by-location', ['0.7.0'], [located('0.8.0')], None)]
    with ThreadPoolExecutor(a.jobs) as pool:
        results = list(pool.map(lambda c: configure(c[0], [dsp[v] for v in c[1]], *c[2]), cases))
    for (name, _, _, wanted), (code, text) in zip(cases, results):
        found = re.search(r'CyAudioCore dependency: CyDSP (\S+)', text)
        if wanted:
            expect('discovery '+name+' selects '+wanted, not code and found and found[1] == wanted, text)
        else:
            expect('discovery '+name+' is refused', code and '0.7;0.6' in text, text)
    code, text = configure('0.6-asked-by-location', [dsp['0.7.0']])
    expect('a second configuration keeps the choice', not code and 'CyDSP 0.6.0' in text, text)
    # A build folder keeps the list of series that an earlier version put in its cache.
    code, text = configure('old-list', [dsp['0.5.9']], '-DCYAUDIOCORE_CYDSP_SERIES=0.4;0.3;0.5;0.6;0.7')
    expect('an old list of series does not bring 0.5 back', code and 'requires CyDSP 0.6 or later' in text, text)


def consumer():
    prefix, relocated = folder/'installed', folder/'relocated'
    code, text = run('install', [a.cmake, '--install', build, '--config', a.config, '--prefix', prefix])
    expect('install', not code, text)
    shutil.move(prefix, relocated)
    installed = (relocated/'lib/cmake/CyAudioCore/CyAudioCoreConfig.cmake').read_text(encoding='utf-8')
    report['cydsp'] = re.search(r'CyAudioCore_CYDSP_VERSION "([^"]+)"', installed)[1]
    own = relocated/'lib/cmake/CyDSP/CyDSPConfig.cmake'
    source = folder/'consumer'
    source.mkdir()
    shutil.copy(ROOT/'examples/LiveKeyboard.h', source)
    shutil.copy(ROOT/'examples/LiveKeyboard.cpp', source)
    (source/'CMakeLists.txt').write_text('''cmake_minimum_required(VERSION 3.24)
project(LiveKeyboardConsumer LANGUAGES CXX)
find_package(CyAudioCore 0.2 CONFIG REQUIRED COMPONENTS Core)
foreach(package IN ITEMS CyAudioCore CyDSP)
 cmake_path(IS_PREFIX EXPECTED_PREFIX "${${package}_DIR}" NORMALIZE inside)
 if(NOT inside)
  message(FATAL_ERROR "${package} comes from ${${package}_DIR}")
 endif()
endforeach()
add_executable(live_keyboard LiveKeyboard.cpp)
target_link_libraries(live_keyboard PRIVATE CyAudioCore::Core)
''', encoding='utf-8', newline='\n')
    options = ['-G', a.generator, *platform, *isolated, '-DEXPECTED_PREFIX='+relocated.as_posix()]
    out = folder/'consumer-build'
    # Both packages normally live in one prefix; a separate CyDSP prefix comes from the cache.
    prefixes = [relocated]
    if not own.exists():
        cache = (build/'CMakeCache.txt').read_text(encoding='utf-8')
        prefixes.append(Path(re.search(r'^CyDSP_DIR:PATH=(.+)$', cache, re.M)[1]).parents[2])
        options[-1] = '-DEXPECTED_PREFIX='+ROOT.as_posix()
        report['separateCyDSP'] = str(prefixes[1])
    path = '-DCMAKE_PREFIX_PATH='+';'.join(x.as_posix() for x in prefixes)
    code, text = run('consumer-configure', [a.cmake, '-S', source, '-B', out, *options, path])
    expect('consumer finds CyAudioCore::Core with CyDSP '+report['cydsp'], not code, text)
    code, text = run('consumer-build', [a.cmake, '--build', out, '--config', a.config])
    expect('consumer builds with Core alone', not code, text)
    program = next(x for x in (out/a.config/'live_keyboard.exe', out/'live_keyboard.exe', out/'live_keyboard') if x.exists())
    code, text = run('consumer-run', [program])
    expect('consumer runs', not code and 'All as expected.' in text, text)
    # The archive must refuse every other CyDSP, even of the same series, and one without Stretch.
    lone = folder/'lone'
    shutil.copytree(relocated, lone, ignore=lambda where, names: {'CyDSP', 'cydsp'} & set(names))
    major, minor, patch = report['cydsp'].split('.')
    others = {'another patch of its series': stand_in(major+'.'+minor+'.'+str(int(patch)+1)),
              'another series': stand_in('0.7.0' if minor == '6' else '0.6.0')}
    if re.search(r'if\(ON\)\s*find_dependency\(CyDSP', installed):
        others['its version without Stretch'] = stand_in(report['cydsp'])
    for index, (name, other) in enumerate(others.items()):
        code, text = run('refusal-'+str(index), [
            a.cmake, '-S', source, '-B', folder/('refusal-'+str(index)), *options,
            '-DCMAKE_PREFIX_PATH='+lone.as_posix()+';'+other.as_posix()])
        expect('installed archive refuses '+name, code and 'CyDSP' in text, text)
        report.setdefault('refused', []).append(name)


try:
    if not a.consumer_only:
        discovery()
    consumer()
    expect('sources unchanged', report['sourceSha256'] == source_digest())
    report['status'] = 'passed'
except Exception as error:
    report['status'], report['error'] = 'failed', str(error)
finally:
    (folder/'report.json').write_text(json.dumps(report, indent=2)+'\n', encoding='utf-8', newline='\n')
if report['status'] != 'passed':
    raise SystemExit(report['error'])
print('PASS live package validation: '+os.path.relpath(folder/'report.json', ROOT))
