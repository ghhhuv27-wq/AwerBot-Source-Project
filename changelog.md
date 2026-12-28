# AwerBot Changelog

## v1.0.1

### Macros
- Ticks now come from the game itself, for recording, playback and checkpoints
- Fixed clicks that could be recorded one step late
- Record and Play restart the attempt when enabled in the middle of a level
- Held buttons are released when playback restarts
- The TPS of a loaded macro is turned on automatically
- Fixed the wrong TPS being saved when TPS Bypass was off

### Practice mode
- Checkpoints now keep much more of the player state: in mid-air, on orbs and near portals
- The tick counter continues correctly from a checkpoint

### Renderer
- Video and game audio (music, SFX, clicks) are recorded in one pass (experimental)
- Keeps recording for 6 seconds after Level Complete
- Custom width, height and FPS, plus Auto (2K)
- Fix attempt for the small picture on levels with shaders

### ClickBot and AutoClicker
- Click types follow game time, so renders sound right
- Volume variation, quieter spam clicks, background noise from clickpacks
- Custom CPS from 1 to 100000

### New
- Layout Mode: hides decoration
- Macro Studio, Macro Manager, Frame Stepper, click pitch randomness

### Known issues
- TPS Bypass can slow the game down at high values
- Practice macros can still desync: recording from 0% without practice is the most reliable
- Turn off Click Between Frames / Click on Steps before recording
- Re-record macros made with older builds
