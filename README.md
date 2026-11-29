# Death Recovery

Geode mod for Geometry Dash 2.2091. Gameplay hooks currently target Windows.

## Controls

- The pause menu shows the supplied rewind icon on the right. It is gray during a live run and changes to the bright icon after death.
- Tap the icon after death to restore the saved full game state from about one second before death. Hold it for three seconds to open Death Recovery settings.
- Automatic checkpoints default to every 5 seconds. The interval can be changed from 1 to 60 seconds, and saved checkpoints stay reusable for the run.
- Use the compact CP selector and Restore control on the right side of the pause screen to choose and load an automatic checkpoint.
- Safe Mode defaults to on, marks recovered runs as assisted, and blocks completion and new records after recovery.

## Build and validation

The Windows source is built through GitHub Actions with Geode SDK 6.1.0 and Geometry Dash 2.2091. In-game behavior still needs testing in Geometry Dash. Android gameplay hooks are not implemented yet.
