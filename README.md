# OBS Toggle — build

Official OBS Studio 33.0.3, whole, plus Settings > Feature Toggles
(GPU switch, Eco / Mobile Mode CPU savers), the Canvas Chatbox +
Style Chatbox plugin, the Stream Shower source + Stream Watcher
pop-out window (Tools > Stream Watcher), the GTA 6 Overlay Stuff
source + Controls pop-out window (Tools > Overlay Stuff Controls),
and the PC Tester output tester (Tools > PC Tester - output tests
only, no canvas test, auto-applies the best passing settings),
and the Technical Difficulties Watcher (Technical Difficulties
source + Tools > Technical Difficulties Watcher - stats-triggered
technical screen, real stream still playing small 25% bottom
left, viewer stats panel top left),
and the SRT Sender built-in output (Tools > SRT Sender - OBS sends
SRT out on this PC, the in-plugin converter turns it into RTMP
inside OBS and pushes to Twitch and Kick at the same time, no
cloud, no re-encode).
No removals, no Stinger Maker. Full spec:
`OBS-TOGGLE-SPEC.md`.

## Files in this folder

- `apply-toggle-patch.py` — applies the patch to a pristine upstream
  33.0.3 tree. Fails loudly if any anchor is missing; refuses to run
  twice on the same tree.
- `FeatureToggles.hpp` — the one toggle table (copied into
  `frontend/` by the patch script). Now 62 entries — Stream Shower
  is toggleable under Plugins.
- `canvas-chatbox/` — the chatbox plugin (copied into `plugins/` by
  the patch script).
- `stream-shower/` — the Stream Shower source + Stream Watcher
  pop-out window (copied into `plugins/` by the patch script,
  registered as a core module after `check_obs_browser()` because it
  links `OBS::browser-panels`).
- `overlay-stuff/` — the GTA 6 Overlay Stuff source + Controls
  pop-out window (copied into `plugins/` by the patch script,
  registered as a core module after `obs-transitions`; always-on,
  no Feature Toggles entry, like canvas-chatbox). Pfps are the
  approved generated images `data/jason.png` / `data/lucia.png`
  (names built into the images, no separate text under the pfp).
- `pc-tester/` — the PC Tester output tester (copied into
  `plugins/` by the patch script, registered as a core module
  after `overlay-stuff`; always-on, no Feature Toggles entry).
  Tests encoder / bitrate / fps only - no canvas test - and
  auto-applies the best passing settings to Settings > Output.
  As-is rule: no driver update needed - step 1 always tests the
  current system as it is, with the drivers as they are, then
  every encoder actually on the PC is tested at every bitrate,
  nothing skipped, and x264 is never used as a substitute for
  a failing encoder.
- `tech-watcher/` — the Technical Difficulties Watcher (copied into
  `plugins/` by the patch script, registered as a core module
  after `pc-tester`; always-on, no Feature Toggles entry).
  "Technical Difficulties" source + Tools > Technical Difficulties
  Watcher window. Stats panel top left and mini canvas bottom
  left 25% are untouchable - no properties for them.
- `srt-sender/` — the SRT Sender built-in output (copied into
  `plugins/` by the patch script, registered as a core module
  after `tech-watcher`; always-on, no Feature Toggles entry).
  Tools > SRT Sender window. Links FFmpeg avformat / avcodec /
  avutil for the in-plugin SRT -> RTMP converter (stream copy,
  no re-encode, no cloud).
- `verify-srt-sender.sh` — local syntax check for srt-sender
  (real OBS headers + Qt stubs + minimal FFmpeg stubs in
  `~/workspace/gta6-overlay/stubs/ffmpeg-stubs/`; NOT a compile -
  the Windows DLL only exists after CI).
- `build-obs-toggle.yml` — GitHub Actions workflow (Windows x64).
  Lives in `.github/workflows/` on the `official-toggle` branch.
- `OBS-TOGGLE-SPEC.md` — the locked spec.

## Build it (CI, the real route)

1. Push this folder's source files to branch `official-toggle` in
   `streamguy100/OBS-Lite-v2` (patch script, spec, README, header,
   canvas-chatbox, stream-shower, overlay-stuff, pc-tester,
   tech-watcher).
2. Push `build-obs-toggle.yml` to `.github/workflows/` on the same
   branch (via the browser — the API route 403s on workflow files).
3. The workflow clones upstream OBS 33.0.3 (HEAD pinned:
   `f2aa9ce69caa7239ef26660b5889de4f53d9880e`), inits the
   obs-browser / obs-websocket / libdshowcapture submodules, runs
   `apply-toggle-patch.py`, applies the ATL header copy fix, builds
   with `Build-Windows.ps1` (RelWithDebInfo, x64), verifies nothing
   was removed and the toggle code is present, restores the two
   runtime DLLs cmake --install does not copy (`libx264-164.dll`,
   `datachannel.dll`), and zips the install tree as
   `OBS-Toggle-Ready.zip` (obs64.exe at
   `OBS-Toggle/bin/64bit/obs64.exe`).
4. The workflow also publishes GitHub release tag
   `v33.0.3-obs-toggle` with the zip.

## Test the patch locally (no C++ compile on this VM)

```sh
git clone --depth 1 --branch 33.0.3 https://github.com/obsproject/obs-studio.git upstream
python3 apply-toggle-patch.py upstream
```

Expected: exit 0, ending with `TOGGLE PATCH OK`. Then check:

```sh
test -d upstream/plugins/obs-x264 && echo "x264 kept"
test -d upstream/plugins/vlc-video && echo "vlc kept"
test -d upstream/plugins/decklink && echo "decklink kept"
test ! -e upstream/plugins/stinger-maker && echo "no stinger maker"
grep -c "obs_add_disabled_feature" upstream/libobs/obs-module.c
```

No local C++ compile is possible on this VM (no MSVC/Windows
toolchain), so the compile check happens in CI — the workflow fails
the run if the build breaks.

## Run it (after the CI zip lands)

Unzip `OBS-Toggle-Ready.zip` to a fresh folder and run
`OBS-Toggle/bin/64bit/obs64.exe`. First checks:

1. Settings opens without crashing (even with encoders toggled off).
2. Settings has a **Feature Toggles** page at the bottom of the list,
   GPU switch at the top, all toggles ON by default.
3. Turn a toggle OFF (e.g. VLC Video Source), Apply → OBS restarts
   by itself in normal mode, no Safe Mode prompt, and the thing is
   gone from the Sources menu.
4. Canvas Chatbox dock is right of the canvas, Style Chatbox on the
   left (View > Docks if hidden).
5. Settings > Stream > Service offers WHIP (obs-webrtc, stock).
6. Add a **Stream Shower** source to a scene: put in Twitch / Kick
   links (up to 10, in order — only `twitch.tv/<name>` or
   `kick.com/<name>`, any other link is rejected) with a timer per
   link — it plays them fullscreen, no chat, and auto-switches. Open
   the **Stream Watcher** window from Tools > Stream Watcher (or the
   button in the source properties) — it shows the same stream, with
   Prev / Next and a countdown. If a link goes offline, it is skipped
   — by the API live check, or by the offline-screen watch once the
   official Twitch / Kick offline screen shows for ~3 seconds (that
   path works even without Twitch Helix credentials).
7. Add an **Overlay Stuff** source to a scene (sub-dropdown: Jason,
   Lucia, Stars, Countdown, Timer) and open **Tools > Overlay Stuff
   Controls**: Jason / Lucia buttons fly the approved pfp from the
   bottom-right to the middle for 3 seconds and back; Stars 0–6 pops
   all 6 stars in the middle for 1 second with only that many filled;
   Countdown takes hr / min / sec (max 60/60/60, hr 60 locks min/sec
   at 0) and a Start button, a Stop button, and a "Pick music..."
   picker — the picked music file plays looped while the countdown
   runs and stops when it ends or is stopped; Timer counts up with Start / Stop /
   Reset. If a source is not in any scene its buttons are still
   clickable but do nothing. It loads from
   `OBS-Toggle/core/overlay-stuff/` — NOT from `bin/64bit/`, which
   OBS never scans for plugins.
8. Open **Tools > PC Tester** and click **Run PC Test** (stop any
   stream / recording first): it uses your drivers as they are -
   no update needed - and tests your current specs as-is,
   everything, nothing skipped. Step 1 is your current system
   as-is (encoder + bitrate + fps already in the profile), then
   it records locally for 8 seconds per step, pushing bitrate up
   2500 -> 4500 -> 6000 -> 8000 kbps across every encoder on the
   PC, and auto-applies the best settings that pass PC under
   50%, OBS CPU under 10%, 0 dropped frames. If an encoder will
   not start on your current drivers that step is still tested
   as a full 8-second system-only measurement and marked FAIL -
   it is never skipped, never replaced by x264, never a driver
   update demand. No canvas test - canvas, scenes and sources
   are never touched. Use **Check while live** (10 seconds,
   changes nothing) to sample WiFi dropped frames on a live
   stream.
9. Add a **Technical Difficulties** source to a scene, as the TOP
   layer. While stats are OK it draws nothing. Open **Tools >
   Technical Difficulties Watcher** to see live status and stats.
   If stats go bad for 3 seconds (dropped frames, high CPU,
   bitrate crash) the Technical screen takes over the picture
   going out until stats are good for 10 seconds - real stream
   still playing small 25% bottom left, viewer stats panel top
   left showing how close to back to full stream you are. Edit
   the Technical look (title, message, colours as hex) in the
   source properties - the stats panel and mini canvas have no
   settings and cannot be changed. Use **Test technical screen
   (5s)** in the Tools window to preview it.
10. Open **Tools > SRT Sender**, pick Twitch / Kick / Both, paste
    the stream keys, and click **Start SRT Sender**. OBS sends SRT
    out on this PC (port 9000, latency 120 ms by default) and the
    converter in the plugin turns it into RTMP inside OBS and
    pushes to Twitch and Kick at the same time - no cloud, no
    re-encode. SRT adds delay, not speed. Use H.264, not AV1.
    Do not also stream to the same destination from Settings >
    Stream with the same key at the same time.
