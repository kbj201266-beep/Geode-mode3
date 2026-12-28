# Render Optimizer

Makes heavy levels cheaper to draw without changing how they look:

- Skips sprites that are fully transparent, hidden or outside the screen
- Updates large sprite batches on several CPU cores
- Sorts layers faster when many objects appear at once
- Avoids waiting for the GPU when sprites and particles change
- Keeps the game on the fast CPU cores (Android)

Two optional settings trade picture quality for speed and are off by default: **Level Resolution** and **Particle Amount**.

If the game closes inside a level, Android's reason is shown at the next start and risky optimizations are turned off step by step.

It also includes a profiler and a repeatable benchmark so you can check the effect yourself.

Physics, hitboxes, input and TPS are not changed. Multi-core updates and streamed uploads are measured in every level and only used where they are faster.

- **Windows:** press F9 to benchmark, F8 for stats
- **Android:** use the Bench and Stats buttons in the pause menu

To play with the original renderer, turn off **Enable Optimizations** and restart the game.
