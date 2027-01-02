# TagoPitch 1.2.1

Fixes for the bypass switch.

## Fixed

- **Bypass stays in time.** With the switch in the plugin on bypass, the vocal
  came out 120 ms too early. It now stays exactly where it was, and switching
  while the track plays doesn't click.
- **The switch can't get stuck anymore.** If you closed the plugin window while
  bypassed and opened it again, the switch could show the wrong state and stop
  reacting to clicks.

## Good to know

- TagoPitch keeps running in the background while bypassed, otherwise you would
  hear a bit of old audio when you switch it back on. So bypass doesn't save
  CPU anymore.

## Install

- **macOS 11+:** run the `.pkg` and pick the formats you want (AU + VST3 + AAX,
  notarized).
- **Windows:** unzip and drop the `.vst3` into your VST3 folder.

The sound is unchanged. Settings and presets from earlier versions carry over.
