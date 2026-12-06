#!/bin/sh
set -eu

fail() {
  echo "Mozkey Audio Context: $*" >&2
  exit 1
}

[ "${3:-}" = / ] || fail 'the destination must be the running system volume'

for parent in '/Library' '/Library/Input Methods' '/Library/LaunchAgents' \
    '/Applications' '/Applications/MozkeyAudioContext'; do
  [ ! -L "$parent" ] || fail "unexpected symbolic link: $parent"
  [ ! -e "$parent" ] || [ -d "$parent" ] || fail "not a directory: $parent"
done

check_bundle() {
  bundle=$1
  expected=$2
  [ ! -L "$bundle" ] || fail "unexpected symbolic link: $bundle"
  [ -e "$bundle" ] || return 0
  plist="$bundle/Contents/Info.plist"
  [ ! -L "$bundle/Contents" ] && [ ! -L "$plist" ] && [ -f "$plist" ] || \
    fail "cannot verify the existing bundle: $bundle"
  id=$(/usr/libexec/PlistBuddy -c 'Print :CFBundleIdentifier' "$plist") || \
    fail "cannot read the existing bundle ID: $bundle"
  [ "$id" = "$expected" ] || fail "unexpected bundle ID: $bundle"
}

check_bundle '/Library/Input Methods/MozkeyAudioContext.app' 'jp.mozkey.inputmethod.AudioContext'
check_bundle '/Applications/MozkeyAudioContext/Mozkey Audio Context.app' 'jp.mozkey.audio.context.capture'
check_bundle '/Applications/MozkeyAudioContext/UninstallMozkeyAudioContext.app' \
  'jp.mozkey.inputmethod.AudioContext.UninstallMozc'

for component in Converter Renderer; do
  label="jp.mozkey.inputmethod.AudioContext.$component"
  agent="/Library/LaunchAgents/$label.plist"
  [ ! -L "$agent" ] || fail "unexpected symbolic link: $agent"
  if [ -e "$agent" ]; then
    [ -f "$agent" ] || fail "not a regular file: $agent"
    actual=$(/usr/libexec/PlistBuddy -c 'Print :Label' "$agent") || \
      fail "cannot read the launch agent label: $agent"
    [ "$actual" = "$label" ] || fail "unexpected launch agent label: $agent"
  fi
done
