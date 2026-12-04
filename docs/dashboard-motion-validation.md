# Dashboard motion on Xbox

Open **Settings → Appearance → Animations**. Moving through Backgrounds changes
the live draft. The five tiles below the Home preview use the same D3D11 shaders
as the dashboard. Interactions, Motion, Advanced, and Presets edit the same draft.
Apply persists it. Cancel discards it. Saving a preset writes its own slot.

An initial install uses the Champagne theme and Classic background. The
animation modules preserve the Home feature, library and storage widgets,
Continue Playing cards, and the five dashboard tabs. The host suspends motion
resources while a guest owns the swapchain. A system or dashboard reduced-motion
preference freezes procedural motion, settles dashboard transitions, and skips
the separate startup animation on the next launch.

## Series S verification

The 0.0.5.0 Motion Preview MSIX was built and signed from the resumed source,
then installed as the existing private preview package. The package includes
development-only D3D11 timestamp queries and an offscreen Direct2D comparison
test. The standard host excludes both with the build flags left unset.

- The hardware render test drew all 20 interactions with their flag off and on.
  All 20 returned `S_OK` and produced distinct pixels. Physics scrolling drew
  664,115 changed pixels with a six-row test shelf. The earlier twelve-item
  fixture filled the three visible rows and never requested a scroll.
- All 20 shader backgrounds changed pixels outside the preview tiles. Median
  measured background passes ranged from about 0.04 to 0.19 ms at the preview's
  stock settings. The samples cover the shader pass, including particles where
  applicable.
- The reduced-motion test sampled a stationary region on the dashboard and
  found zero changed pixels. The active configuration survived a cold restart,
  and the next session omitted the startup animation. Cancel preserved the
  previously applied configuration.
- The normal Home Play control launched the packaged PE fixture. Runtime logs
  recorded its `0x1DEA` marker and `rc=OK`, followed by a return to the shelf.
  These are launch-path checks using a small fixture.
- Keyboard and pointer navigation were exercised through the existing LAN input
  path. The render fixture exercised controller focus rendering. Physical input
  devices and a retail game session remain outside these measurements.

The Linux test gate includes `tests/test_dashboard_motion.cpp`. The standalone
test uses the standard C++ compiler.

```sh
c++ -std=c++20 -O2 tests/test_dashboard_motion.cpp -o /tmp/test-dashboard-motion
/tmp/test-dashboard-motion
```

To reproduce the console checks, build a private package with
`TRT_DASHBOARD_MOTION_BENCH` and `TRT_DASHBOARD_MOTION_VISUAL_TEST` in the host
compiler defines. Supply the bundled PE fixture and at least one library entry.
Read `motion-gpu.csv` and `motion-interactions.csv` from the preview package's
LocalState. The timestamps measure background rendering and its particle pass.
The offscreen interaction timings also include pixel readback.

## Existing library deployment

The 0.2.9.3 local update uses the Xbox package identity already assigned to the
keyboard and mouse build. It retains the 13 game folders and the recovered
appearance presets. The library lists 12 entries. The BAPBAP folder contains game
data and needs its executable before it can appear in the shelf.

Real cover art exposed a Direct2D failure in the animation preview. Perspective
cover draws now use linear interpolation, and the dashboard logs the first
failure if Direct2D rejects a frame. The Series S check used the actual library
and confirmed both the covers and the editor controls render together.
