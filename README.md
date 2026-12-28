# AwerBot v1.0.1

Geometry Dash 2.2081 / Geode SDK 5.11.2.

## Build (Termux)

```bash
cd ~/gd-bot && geode build -p android64 -- -DANDROID_PLATFORM=android-24 -DCMAKE_BUILD_TYPE=Release -DGEODE_CODEGEN_CMAKE_ARGS="-DCMAKE_C_COMPILER=cc;-DCMAKE_CXX_COMPILER=c++"
```

Install after a successful build:

```bash
cp ~/gd-bot/build-android64/awer.gdbot.geode /storage/emulated/0/Android/media/com.geode.launche2/game/geode/mods/
```

Keep the existing `build-android64` directory for faster incremental builds unless CMake configuration changes.
