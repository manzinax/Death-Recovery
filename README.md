# Death Recovery

Geode mod for Geometry Dash 2.2091. Gameplay hooks currently target Windows.

## Controls

- The pause menu shows only the supplied rewind icon. It is larger and set in from the right edge; its gray image is used during a live run and its bright image after death.
- Tap it after death to restore the full state saved one second before death, then wait through the visible 3-2-1 countdown. The setting `Recover from latest automatic checkpoint` switches recovery to the newest automatic checkpoint when one exists.
- Hold the icon for three seconds to open Death Recovery settings, including the automatic checkpoint interval (5 seconds by default; configurable from 1 to 60 seconds).
- Automatic checkpoints remain saved and can be reused during the run. Safe Mode defaults to on, marks recovered runs as assisted, and blocks completion and new records after recovery.

## Build and validation

The Windows source is built through GitHub Actions with Geode SDK 6.1.0 and Geometry Dash 2.2091. In-game behavior still needs testing in Geometry Dash. Android gameplay hooks are not implemented yet.
