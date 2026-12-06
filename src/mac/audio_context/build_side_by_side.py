"""Build and verify the independently installed macOS audio edition."""

import argparse
import plistlib
from pathlib import Path
import shutil
import subprocess
import tempfile
import xml.etree.ElementTree as ET

from build_tools import mozc_version
from mac.tweak_installer_files import Codesign


STANDARD_ID = 'org.mozc.inputmethod.Japanese'
AUDIO_ID = 'jp.mozkey.inputmethod.AudioContext'
CAPTURE_ID = 'jp.mozkey.audio.context.capture'
RECEIPT_ID = 'jp.mozkey.pkg.AudioContext'
APP = Path('Library/Input Methods/MozkeyAudioContext.app')
SUPPORT = Path('Applications/MozkeyAudioContext')
CAPTURE = SUPPORT / 'Mozkey Audio Context.app'
UNINSTALLER = SUPPORT / 'UninstallMozkeyAudioContext.app'
AGENTS = Path('Library/LaunchAgents')
PREFLIGHT = Path(__file__).with_name('preinstall.sh')
COMPONENT_PACKAGE = 'MozkeyAudioContext.pkg'
SERVICES = {'Converter': 'session', 'Renderer': 'renderer'}


def read_plist(path):
  return plistlib.loads(path.read_bytes())


def write_plist(path, data):
  path.write_bytes(plistlib.dumps(data, sort_keys=False))


def audio_id(identifier):
  if identifier == STANDARD_ID or identifier.startswith(STANDARD_ID + '.'):
    return AUDIO_ID + identifier[len(STANDARD_ID):]
  raise ValueError(f'Unexpected original Mozkey bundle ID: {identifier}')


def localize(bundle, uninstall=False):
  for strings_file in (bundle / 'Contents/Resources').glob('*.lproj/InfoPlist.strings'):
    try:
      strings = read_plist(strings_file)
    except plistlib.InvalidFileException:
      xml = subprocess.check_output(
          ['/usr/bin/plutil', '-convert', 'xml1', '-o', '-', str(strings_file)]
      )
      strings = plistlib.loads(xml)
    japanese = strings_file.parent.name in {'ja.lproj', 'Japanese.lproj'}
    name = 'Mozkey 音声版' if japanese else 'Mozkey Audio Context'
    if uninstall:
      name = name + ' の削除' if japanese else 'Uninstall ' + name
    for key in ('CFBundleName', 'CFBundleDisplayName'):
      strings[key] = name
    if not uninstall:
      for key, value in list(strings.items()):
        if key.startswith('com.apple.inputmethod.'):
          strings[key] = value.replace('Mozkey', name)
    write_plist(strings_file, strings)


def agent_plist(component, service):
  label = f'{AUDIO_ID}.{component}'
  program = APP / f'Contents/Resources/Mozc{component}.app/Contents/MacOS/Mozc{component}'
  return {
      'Label': label,
      'Program': '/' + str(program),
      'MachServices': {f'{label}.{service}': True},
      'LimitLoadToSessionType': 'Aqua',
      'KeepAlive': False,
  }


def stage_payload(standard, companion, root):
  sources = {
      APP: standard / 'Library/Input Methods/Mozc.app',
      UNINSTALLER: standard / 'Applications/Mozc/UninstallMozc.app',
      CAPTURE: companion,
  }
  for destination, source in sources.items():
    shutil.copytree(source, root / destination, symlinks=True)

  main = root / APP / 'Contents/Info.plist'
  for bundle in [root / APP, *(root / APP / 'Contents/Resources').glob('*.app'),
                 root / UNINSTALLER]:
    info_path = bundle / 'Contents/Info.plist'
    info = read_plist(info_path)
    info['CFBundleIdentifier'] = audio_id(info['CFBundleIdentifier'])
    if info_path == main:
      info['CFBundleName'] = 'Mozkey Audio Context'
      info['CFBundleDisplayName'] = 'Mozkey Audio Context'
      info['InputMethodConnectionName'] = 'MozkeyAudioContext_1_Connection'
      for mode in info['ComponentInputModeDict']['tsInputModeListKey'].values():
        mode['TISInputSourceID'] = audio_id(mode['TISInputSourceID'])
    write_plist(info_path, info)
  localize(root / APP)
  localize(root / UNINSTALLER, uninstall=True)

  agents = root / AGENTS
  agents.mkdir(parents=True)
  for component, service in SERVICES.items():
    write_plist(agents / f'{AUDIO_ID}.{component}.plist', agent_plist(component, service))
  verify_payload(root)


def verify_payload(root):
  library = root / 'Library'
  applications = root / 'Applications'
  expected_directories = {
      root: {'Applications', 'Library'},
      library: {'Input Methods', 'LaunchAgents'},
      library / 'Input Methods': {APP.name},
      root / AGENTS: {f'{AUDIO_ID}.{component}.plist' for component in SERVICES},
      applications: {SUPPORT.name},
      root / SUPPORT: {CAPTURE.name, UNINSTALLER.name},
  }
  for directory, expected in expected_directories.items():
    if directory.is_symlink() or {path.name for path in directory.iterdir()} != expected:
      raise ValueError(f'Unexpected installer payload entries in {directory}')
  expected_ids = {
      APP: AUDIO_ID,
      CAPTURE: CAPTURE_ID,
      UNINSTALLER: AUDIO_ID + '.UninstallMozc',
  }
  for component in SERVICES:
    expected_ids[APP / f'Contents/Resources/Mozc{component}.app'] = f'{AUDIO_ID}.{component}'
  for bundle, identifier in expected_ids.items():
    if (root / bundle).is_symlink():
      raise ValueError(f'Unexpected symbolic link in installer payload: {bundle}')
    info = read_plist(root / bundle / 'Contents/Info.plist')
    if info['CFBundleIdentifier'] != identifier:
      raise ValueError(f'Unexpected bundle ID in {bundle}')
  info = read_plist(root / APP / 'Contents/Info.plist')
  modes = info['ComponentInputModeDict']['tsInputModeListKey'].values()
  if info['InputMethodConnectionName'] != 'MozkeyAudioContext_1_Connection' or any(
      not mode['TISInputSourceID'].startswith(AUDIO_ID + '.') for mode in modes
  ):
    raise ValueError('The input source must use the audio edition namespace')
  for component, service in SERVICES.items():
    agent = root / AGENTS / f'{AUDIO_ID}.{component}.plist'
    if agent.is_symlink() or read_plist(agent) != agent_plist(component, service):
      raise ValueError(f'Unexpected {component} launch agent configuration')


def distribution():
  root = ET.Element('installer-gui-script', {'minSpecVersion': '1'})
  ET.SubElement(root, 'title').text = 'Mozkey Audio Context'
  ET.SubElement(ET.SubElement(root, 'allowed-os-versions'), 'os-version', {'min': '26.0'})
  ET.SubElement(root, 'domains', {'enable_localSystem': 'true'})
  ET.SubElement(root, 'options', {
      'rootVolumeOnly': 'true', 'customize': 'never', 'hostArchitectures': 'arm64',
  })
  outline = ET.SubElement(root, 'choices-outline')
  ET.SubElement(outline, 'line', {'choice': RECEIPT_ID})
  choice = ET.SubElement(root, 'choice', {'id': RECEIPT_ID, 'visible': 'false'})
  ET.SubElement(choice, 'pkg-ref', {'id': RECEIPT_ID})
  ET.SubElement(root, 'pkg-ref', {'id': RECEIPT_ID, 'onConclusion': 'RequireLogout'}).text = COMPONENT_PACKAGE
  return ET.ElementTree(root)


def build(args):
  version = mozc_version.MozcVersion(str(args.version_file)).GetMozkeyInstallerVersion()
  with tempfile.TemporaryDirectory() as directory:
    work = Path(directory)
    source = work / 'source'
    subprocess.run(['/usr/bin/ditto', '-x', '-k', args.input.resolve(), source], check=True)
    root = work / 'payload'
    stage_payload(source / 'installer/root', args.companion, root)
    Codesign(str(root), '-')

    scripts = work / 'scripts'
    scripts.mkdir()
    preflight = shutil.copyfile(PREFLIGHT, scripts / 'preinstall')
    Path(preflight).chmod(0o755)
    components = work / 'components.plist'
    subprocess.run(['/usr/bin/pkgbuild', '--analyze', '--root', root, components], check=True)
    metadata = read_plist(components)
    for component in metadata:
      component['BundleIsRelocatable'] = False
      component['BundleIsVersionChecked'] = False
      component['BundleOverwriteAction'] = ''
    write_plist(components, metadata)

    subprocess.run([
        '/usr/bin/pkgbuild', '--root', root, '--component-plist', components,
        '--scripts', scripts, '--identifier', RECEIPT_ID, '--version', version,
        work / COMPONENT_PACKAGE,
    ], check=True)
    distribution_path = work / 'distribution.xml'
    distribution().write(distribution_path, encoding='utf-8', xml_declaration=True)
    subprocess.run([
        '/usr/bin/productbuild', '--distribution', distribution_path,
        '--package-path', work, args.output.resolve(),
    ], check=True)


def verify(args):
  package = args.expanded / COMPONENT_PACKAGE
  root = package / 'Payload'
  verify_payload(root)
  if ET.parse(package / 'PackageInfo').getroot().get('identifier') != RECEIPT_ID:
    raise ValueError('The receipt ID must use the audio edition namespace')
  scripts = [path for path in package.rglob('preinstall') if path.is_file()]
  if len(scripts) != 1 or scripts[0].read_bytes() != PREFLIGHT.read_bytes():
    raise ValueError('The packaged preflight differs from the audio edition preflight')
  if any(package.rglob('postinstall')):
    raise ValueError('The audio edition package unexpectedly runs a postinstall script')

  for bundle in (APP, CAPTURE, UNINSTALLER):
    subprocess.run(['/usr/bin/codesign', '--verify', '--deep', '--strict', root / bundle], check=True)
  binaries = [APP, CAPTURE]
  binaries.extend(APP / f'Contents/Resources/Mozc{component}.app' for component in SERVICES)
  for bundle in binaries:
    contents = root / bundle / 'Contents'
    executable = contents / 'MacOS' / read_plist(contents / 'Info.plist')['CFBundleExecutable']
    subprocess.run(['/usr/bin/lipo', executable, '-verify_arch', 'arm64'], check=True)
    if bundle != CAPTURE and AUDIO_ID.encode() + b'.' not in executable.read_bytes():
      raise ValueError(f'Missing compiled audio edition service prefix in {bundle}')


def main():
  parser = argparse.ArgumentParser(description=__doc__)
  command = parser.add_subparsers(required=True)
  build_command = command.add_parser('build')
  for option in ('input', 'companion', 'version-file', 'output'):
    build_command.add_argument(f'--{option}', type=Path, required=True)
  build_command.set_defaults(run=build)
  verify_command = command.add_parser('verify')
  verify_command.add_argument('--expanded', type=Path, required=True)
  verify_command.set_defaults(run=verify)
  args = parser.parse_args()
  args.run(args)


if __name__ == '__main__':
  main()
