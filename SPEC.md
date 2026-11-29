# Overlay Stuff — GTA 6 OBS kit (locked spec, 2026-11-28, sir)

One plugin, one DLL file, all parts in it. OBS Studio 33.0.3.
Source tree: `~/workspace/gta6-overlay/plugin/`

## What is in it (and only this)

1. **Source "Overlay Stuff"** — id `overlay_stuff`, Add Source dropdown.
   Sub-dropdown property "Overlay type": Jason, Lucia, Stars,
   Countdown, Timer. Renders whichever sub-type is selected,
   fullscreen 1920x1080, transparent background.
2. **Tools pop-out "Overlay Stuff Controls"** — Tools menu item
   added on `OBS_FRONTEND_EVENT_FINISHED_LOADING`, separate
   top-level window, NOT a dock (same proven pattern as Stream
   Shower's Tools > Stream Watcher). Usable even when no Overlay
   Stuff source is in any scene.
3. **Controls:**
   - Jason button, Lucia button
   - Stars: buttons 0, 1, 2, 3, 4, 5, 6
   - Countdown: Hr / Minutes / Seconds inputs + Start. Max 60 hr,
     60 min, 60 sec. Hr = 60 locks Minutes and Seconds at 0.
     Stop button stops the countdown (and its music).
   - Countdown music (2026-11-28): "Pick music..." file picker in
     the Countdown box. The picked file (MP3, WAV, OGG, FLAC, M4A,
     AAC) plays, looped, while the countdown runs, and stops when
     the countdown ends or is stopped. Path is remembered in the
     OBS global config (`OverlayStuff` / `CountdownMusic`), so it
     survives restarts. Playback is OBS's own `ffmpeg_source` as a
     private source, attached as an active child of the Overlay
     Stuff source — no Qt Multimedia, no new dependency. No new
     countdown types, no change to the 60/60/60 rule.
   - Timer: count-up, Start / Stop / Reset.
   - If the matching source is NOT in any scene, buttons are still
     clickable but do nothing (guarded by `hasOverlaySource()` —
     `obs_enum_sources` looking for id `overlay_stuff`). No crash,
     no error.
4. **Animations (rendered by the source):**
   - Jason: pfp image flies from bottom-right, getting
     bigger, to centre, stays 3 seconds, shrinks back to
     bottom-right and disappears. Same for Lucia. NO name text
     is drawn under the pfp - the names are already built into
     the pfp images.
   - Pfps are the **approved image files** `plugin/data/jason.png`
     (blue/orange) and `plugin/data/lucia.png` (pink/purple),
     approved by sir 2026-11-28, loaded at runtime with
     `obs_module_file()` and drawn with `QPainter::drawImage`.
     NOT the user's GTA 6 poster (poster explicitly ruled out),
     no poster image embedded anywhere.
   - Stars: click N (0-6): all 6 stars pop up centre for exactly
     1 second, only N filled, rest outlined, then disappear.
   - Countdown: counts down HH:MM:SS centre until 0, shows
     00:00:00 for 2 seconds, hides.
   - Timer: counts up from 00:00:00 while running.
5. **NOT in this plugin:** Streamlabs alerts (CSS only, separate,
   deferred), replay buffer, chat commands, LUTs, health / armor /
   cash / location, lower thirds, or any other feature.

## How it renders

- The source builds a 1920x1080 transparent QImage for the
  current frame and uploads it to a dynamic `GS_BGRA` gs texture
  (`gs_texture_set_image`, QImage `Format_ARGB32` is BGRA byte
  order on little-endian), then draws it with `obs_source_draw()`.
- Animation timing is computed from `std::chrono::steady_clock`
  in `video_render`; `video_tick` only flips expired states
  (countdown done, fly/star finished).
- No child source, so `obs_source_add_active_child` is NOT needed
  — except for countdown music, which is a private `ffmpeg_source`
  attached as an active child of the Overlay Stuff source (and
  reported via `enum_active_sources`), same pattern as Stream
  Shower's browser child.
- No QCefWidget, so AUTOMOC is NOT needed (no `Q_OBJECT` in the
  file; lambdas only).
- C++17 only: no designated initializers; `obs_source_info`
  filled field-by-field.

## Install (once a Windows DLL is built)

Standalone plugin folder — drop into the proven third-party
location, no full OBS rebuild needed:

```
C:\ProgramData\obs-studio\plugins\overlay-stuff\
    overlay-stuff.dll
    data\locale\en-US.ini
    data\jason.png
    data\lucia.png
```

Close OBS first, copy the folder in, restart OBS. Then:
Sources + > Overlay Stuff (pick the type), and
Tools > Overlay Stuff Controls.

## Build

GitHub Actions workflow: `.github/workflows/build-overlay-stuff.yml`
— clones upstream OBS 33.0.3, copies this plugin in as a core
module, builds OBS on Windows, verifies
`core/overlay-stuff/overlay-stuff.dll` exists, packages
`overlay-stuff.zip` (the ProgramData folder above) as the
release asset. It has NOT been run yet — no Windows DLL exists
until that run succeeds. See README.md.
