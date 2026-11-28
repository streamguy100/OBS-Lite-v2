# Overlay Stuff — GTA 6 OBS kit

One plugin, one DLL, for OBS Studio 33.0.3. See `SPEC.md` for the
locked spec (sir, 2026-11-28).

## Files

| File | What it is |
| --- | --- |
| `plugin/overlay-stuff.cpp` | The whole plugin: source + Tools pop-out controls + all animations |
| `plugin/CMakeLists.txt` | CMake target `overlay-stuff` (Qt6 Widgets, OBS frontend-api + libobs) |
| `plugin/cmake/windows/obs-module.rc.in` | Windows version info |
| `plugin/data/locale/en-US.ini` | Locale strings |
| `plugin/data/jason.png` | Approved Jason pfp (name built in) |
| `plugin/data/lucia.png` | Approved Lucia pfp (name built in) |
| `.github/workflows/build-overlay-stuff.yml` | GitHub Actions build (Windows) — ready to run, not run yet |
| `SPEC.md` | Locked spec |

## Use (once built)

1. Close OBS.
2. Copy the built folder to `C:\ProgramData\obs-studio\plugins\overlay-stuff\`
   (`overlay-stuff.dll` + `data\locale\en-US.ini` + `data\jason.png` + `data\lucia.png`).
3. Restart OBS. Sources + > Overlay Stuff, pick Jason / Lucia /
   Stars / Countdown / Timer. Open Tools > Overlay Stuff Controls.
4. Add one Overlay Stuff source per type you want to use
   (e.g. one set to Jason, one set to Stars, one set to Countdown).
   A button whose source is not in any scene is still clickable
   but does nothing.

## Build (CI)

Push this folder to a repo branch and run the workflow
`build-overlay-stuff.yml` (workflow_dispatch or push). It clones
OBS 33.0.3, copies the plugin in as a core module, builds on
`windows-2025-vs2026`, checks `core/overlay-stuff/overlay-stuff.dll`
exists and contains the `overlay_stuff` source id and the
"Overlay Stuff Controls" Tools menu string, then uploads
`overlay-stuff.zip` (the ProgramData folder) as an artifact and
publishes it to release tag `v1.0.0-overlay-stuff`.

## Local verification on this VM (no Windows DLL yet)

- `g++ -std=c++17 -fsyntax-only` against the real OBS 33.0.3
  headers in `~/workspace/obs-ps5-lite-build/upstream-33.0.3/`
  plus minimal Qt stubs (no Qt6 headers exist on this VM, so
  the check uses stub headers for the Qt classes used — see
  `verify/` notes in the build report; it is a syntax/API check,
  not a full compile).
- `python3 -c "import yaml"` parse of the workflow file.
- No Windows DLL exists until the CI run succeeds — do not claim
  otherwise.

## Honest limits

- Pfps are the approved image files in `plugin/data/` (Jason
  blue/orange, Lucia pink/purple, names built into the images).
  No name text is drawn under them. Not the user's poster.
- The source only renders while it is in a scene and visible;
  the controls window works even with no source, but its buttons
  do nothing until an Overlay Stuff source is added.
- One animation per type at a time (clicking Jason again while
  his fly is running restarts it from the bottom-right).
