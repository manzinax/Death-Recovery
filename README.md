# Death Recovery

Geode mod for Geometry Dash 2.2091 (Windows and Android).

## Current stage

The project now has a minimal Geode mod entry point and settings for Safe Mode and automatic checkpoints. Safe Mode defaults to on. Automatic checkpoints default to on and the interval defaults to 5 seconds, adjustable from 1 to 60 seconds.

The gameplay systems are still under development. This stage does not add the pause-menu Rewind button, capture game-state snapshots, restore a snapshot from one second before death, show the 3-2-1 countdown, or enforce assisted-run completion rules. It does not move the player as a substitute for restoring game state.

## Build

Run `geode build` from this folder after installing the Geode SDK, CMake, and a compatible C++ toolchain. The current development environment has the SDK, but CMake is not available on PATH, so a local build has not yet been verified.
