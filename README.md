# Death Recovery

Geode mod for Geometry Dash 2.2091. Gameplay hooks currently target Windows.

## Features in progress

- The pause menu has a Rewind button. It is disabled while alive and enabled after death when a snapshot from about one second before death is available.
- Rewind and automatic checkpoint restore use Geometry Dash's full CheckpointObject state, then show a 3-2-1 countdown before resuming.
- Automatic checkpoints default to every 5 seconds. The interval is configurable from 1 to 60 seconds. Checkpoints remain available to reuse during the run; the pause-menu selector cycles through saved checkpoints.
- The pause menu's Options button opens this mod's Geode settings: Safe Mode, automatic checkpoints, interval, and notifications.
- Safe Mode defaults to on and marks recovery as assisted, blocking completion and new records after recovery.

## Build and validation

The Windows source compiled successfully through GitHub Actions with Geode SDK 6.1.0 and Geometry Dash 2.2091. In-game behavior has not been verified yet. Android gameplay hooks are not implemented yet.
