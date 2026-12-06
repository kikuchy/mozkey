"""Exercise the parallel package layout and its installer guard without installing."""

from pathlib import Path
import re
import shlex
import subprocess
import tempfile
import unittest

from mac.audio_context import build_side_by_side as package


class ParallelPackageTest(unittest.TestCase):

  def setUp(self):
    scratch = tempfile.TemporaryDirectory()
    self.addCleanup(scratch.cleanup)
    self.directory = Path(scratch.name)
    self.system = self.directory / 'system'
    self.system.mkdir()
    self.companion = self.directory / 'companion.app'
    self.stock = self.system / 'Library/Input Methods/Mozc.app'
    self.stock_uninstaller = self.system / 'Applications/Mozc/UninstallMozc.app'
    self.payload = self.directory / 'audio'

    self.bundle(self.stock, package.STANDARD_ID, {
        'InputMethodConnectionName': 'Mozc_1_Connection',
        'ComponentInputModeDict': {'tsInputModeListKey': {
            'com.apple.inputmethod.Japanese': {'TISInputSourceID': package.STANDARD_ID + '.base'},
        }},
    })
    for component in ('Converter', 'Renderer'):
      self.bundle(self.stock / f'Contents/Resources/Mozc{component}.app',
                  f'{package.STANDARD_ID}.{component}')
    self.bundle(self.stock / 'Contents/Resources/DictionaryTool.app',
                package.STANDARD_ID + '.Tool.DictionaryTool')
    self.bundle(self.stock_uninstaller, package.STANDARD_ID + '.UninstallMozc')
    self.bundle(self.companion, package.CAPTURE_ID)
    localized = self.stock / 'Contents/Resources/Japanese.lproj/InfoPlist.strings'
    localized.parent.mkdir()
    package.write_plist(localized, {'com.apple.inputmethod.Japanese': 'ひらがな (Mozkey)'})

    self.stock_agent = self.system / package.AGENTS / f'{package.STANDARD_ID}.Converter.plist'
    self.stock_agent.parent.mkdir(parents=True)
    package.write_plist(self.stock_agent, {'Label': package.STANDARD_ID + '.Converter'})
    self.plist_buddy = self.directory / 'plist-buddy'
    self.plist_buddy.write_text('''#!/usr/bin/env python3
import plistlib, sys
with open(sys.argv[3], 'rb') as stream:
    print(plistlib.load(stream)[sys.argv[2].split(':', 1)[1]])
''')
    self.plist_buddy.chmod(0o755)

  def bundle(self, app, identifier, extra=None):
    contents = app / 'Contents'
    contents.mkdir(parents=True)
    package.write_plist(contents / 'Info.plist', {
        'CFBundleIdentifier': identifier, **(extra or {}),
    })

  def preflight(self, destination='/'):
    body = package.PREFLIGHT.read_text()
    body = re.sub(r'/(Library|Applications)(?=[/\'\"])',
                  lambda match: str(self.system) + match.group(), body)
    body = body.replace('/usr/libexec/PlistBuddy', shlex.quote(str(self.plist_buddy)))
    return subprocess.run(['/bin/sh', '-s', '--', '', '', destination],
                          input=body, text=True, capture_output=True)

  def test_stage_namespaces_the_input_source_tools_and_launch_agents(self):
    package.stage_payload(self.system, self.companion, self.payload)
    main = package.read_plist(self.payload / package.APP / 'Contents/Info.plist')
    self.assertEqual(main['CFBundleIdentifier'], package.AUDIO_ID)
    self.assertEqual(main['InputMethodConnectionName'], 'MozkeyAudioContext_1_Connection')
    localized = self.payload / package.APP / 'Contents/Resources/Japanese.lproj/InfoPlist.strings'
    self.assertEqual(package.read_plist(localized)['com.apple.inputmethod.Japanese'],
                     'ひらがな (Mozkey 音声版)')
    tool = self.payload / package.APP / 'Contents/Resources/DictionaryTool.app/Contents/Info.plist'
    self.assertEqual(package.read_plist(tool)['CFBundleIdentifier'],
                     package.AUDIO_ID + '.Tool.DictionaryTool')
    self.assertEqual(package.read_plist(self.stock / 'Contents/Info.plist')['CFBundleIdentifier'],
                     package.STANDARD_ID)
    self.assertTrue(self.stock_agent.is_file())
    with self.assertRaises(ValueError):
      (self.payload / 'Library/Input Methods/Mozc.app').mkdir()
      package.verify_payload(self.payload)

  def test_preflight_accepts_the_existing_standard_edition_and_audio_upgrade(self):
    self.assertEqual(self.preflight().returncode, 0)
    self.bundle(self.system / package.APP, package.AUDIO_ID)
    agent = self.system / package.AGENTS / f'{package.AUDIO_ID}.Converter.plist'
    package.write_plist(agent, {'Label': package.AUDIO_ID + '.Converter'})
    self.assertEqual(self.preflight().returncode, 0)
    self.assertEqual(package.read_plist(self.stock_agent)['Label'],
                     package.STANDARD_ID + '.Converter')

  def test_preflight_rejects_a_different_bundle_at_the_audio_path(self):
    self.bundle(self.system / package.APP, package.STANDARD_ID)
    result = self.preflight()
    self.assertNotEqual(result.returncode, 0)
    self.assertIn('unexpected bundle ID', result.stderr)

  def test_preflight_rejects_redirected_audio_installation(self):
    (self.system / package.SUPPORT).symlink_to(self.stock_uninstaller.parent)
    result = self.preflight()
    self.assertNotEqual(result.returncode, 0)
    self.assertIn('unexpected symbolic link', result.stderr)

  def test_preflight_rejects_a_different_agent_at_the_audio_path(self):
    agent = self.system / package.AGENTS / f'{package.AUDIO_ID}.Converter.plist'
    package.write_plist(agent, {'Label': package.STANDARD_ID + '.Converter'})
    result = self.preflight()
    self.assertNotEqual(result.returncode, 0)
    self.assertIn('unexpected launch agent label', result.stderr)

  def test_preflight_rejects_a_different_installation_volume(self):
    self.assertNotEqual(self.preflight('/Volumes/Other').returncode, 0)


if __name__ == '__main__':
  unittest.main()
