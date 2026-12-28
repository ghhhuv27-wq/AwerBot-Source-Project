# AwerBot

Tick-based replay bot for **Geometry Dash 2.2081** (Geode v5.11.2) with an extensible converter/parser SDK, Practice Mode checkpoints, and built-in ClickBot.

## Features
- **240 TPS Binary Format (`.awer`)**: Fast and compact macro recording & playback.
- **Extensible Parser SDK (`src/parsers/`)**: Built-in support for `.awer` and `.txt` macros. Developers can easily register custom converters.
- **Practice Mode Checkpoints**: Seamless frame & action rollback when respawning at checkpoints, with optional Auto-Release.
- **Renderer**: MP4 with game audio, custom resolution and FPS.
- **AutoClicker** with custom CPS and **Layout Mode**.
- **Built-in ClickBot**: Automatic scanning of sound packs from `ClickPacks-ClickBot/` with Press/Release and Player 1/2 support.
- **Safety & Convenience**: Auto-save & auto-disable on level completion, plus **Ignore Inputs** during playback.