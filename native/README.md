# native/: the VIBE CODE app

- `ui/src/`: the GTK4 shell in C (window, title bar, panels, Plugins window, process tree), and `main.zig`, its entry point.
- `src/ui_bridge.zig`: the functions the shell calls (`vibe_cmd` runs a command by name; the sampler and plugin host functions).
- `src/commands/`: the command layer in Zig. `registry.zig` lists the commands the shell can run by name.

Build and run: `zig build run-ui`. Test: `zig build test`. See `../docs/native-ui-plan.md`.
