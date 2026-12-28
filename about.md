# Render Optimizer

Makes heavy levels cheaper to draw without changing how they look:

- Skips sprites that are fully transparent, hidden or outside the screen
- Updates large sprite batches on several CPU cores
- Sorts layers faster when many objects appear at once
- Does not send sprite data again when it did not change, or particles that are not visible
- Avoids waiting for the GPU when sprites and particles change
- Makes game functions changed by other mods cheaper to call (64-bit Android)
- Loads moving objects into the CPU cache ahead of time (Android)
- Keeps the game on the fast CPU cores (Android)

**Particle Amount** is an optional setting that creates fewer particles. It is at 100% by default.

If the game closes inside a level, Android's reason is shown at the next start and risky optimizations are turned off step by step.

It also includes a profiler and a repeatable benchmark so you can check the effect yourself.

Physics, hitboxes, input and TPS are not changed. Multi-core updates, streamed uploads and faster moving objects are measured in every level and only used where they are faster.

- **Windows:** press F9 to benchmark, F8 for stats
- **Android:** use the Bench and Stats buttons in the pause menu. While Stats is on, the mod also finds out which game functions use the most CPU time and saves a report to `Download/render-optimizer-report.txt` when you pause. It lists your phone model, installed mods and parts of the game's code, and is never sent anywhere.

To play with the original renderer, turn off **Enable Optimizations** and restart the game.
