#!/bin/bash
# Local syntax check for overlay-stuff.cpp (no Qt6 / no Windows on this VM).
# Uses the real OBS 33.0.3 headers + minimal Qt stubs in /tmp/qt-stubs
# (stub headers mirror the real Qt APIs used; they are NOT part of the
# deliverable). A clean run means: C++17 syntax OK, OBS API calls OK.
# It is NOT a full compile - the Windows DLL only exists after CI.
set -e
cd "$(dirname "$0")"
g++ -std=c++17 -fsyntax-only \
  -I/tmp/qt-stubs \
  -I/tmp/obs-gen \
  -I/home/hatch/workspace/obs-ps5-lite-build/upstream-33.0.3/libobs \
  -I/home/hatch/workspace/obs-ps5-lite-build/upstream-33.0.3/frontend/api \
  plugin/overlay-stuff.cpp
python3 -c "import yaml; yaml.safe_load(open('.github/workflows/build-overlay-stuff.yml')); print('workflow YAML parses OK')"
echo "VERIFY OK"
