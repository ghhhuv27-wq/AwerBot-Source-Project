#include <Geode/Geode.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/modify/CCScheduler.hpp>
#include <Geode/modify/FMODAudioEngine.hpp>
#include <atomic>
#include <Geode/ui/TextInput.hpp>
#include <Geode/utils/web.hpp>
#include <Geode/utils/async.hpp>
#include <Geode/utils/file.hpp>

#include "parsers/ParserAPI.hpp"
#include "parsers/AwerParser.hpp"
#include "parsers/TxtParser.hpp"
#include "Recorder.hpp"
#include "AudioCapture.hpp"
#include "ClickMixer.hpp"
#include "MacroStudio.hpp"

#include <vector>
#include <string>
#include <fstream>
#include <filesystem>
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <cmath>
#include <ctime>
#include <random>
#include <algorithm>
#include <functional>
#include <unordered_map>
#include <sys/stat.h>
#include <dlfcn.h>
#include <thread>
#include <fcntl.h>
#include <unistd.h>

using namespace geode::prelude;
namespace fs = std::filesystem;

// Поле сохраняется, только если оно есть в этой версии Geode: иначе строка пропускается,
// и сборка не ломается
#define AWER_KEEP(name) \
    if constexpr (requires { from->name; from->name = from->name; }) { \
        restore.push_back([value = from->name](PlayerObject* target) { \
            [&](auto* to) { \
                if constexpr (requires { to->name = value; }) to->name = value; \
            }(target); \
        }); \
    }

struct PlayerSnapshot {
    cocos2d::CCPoint pos;
    float rotation = 0.f;
    std::vector<std::function<void(PlayerObject*)>> restore;

    void save(PlayerObject* player) {
        restore.clear();
        if (!player) return;
        pos = player->getPosition();
        rotation = player->getRotation();
        [&](auto* from) {
        AWER_KEEP(m_yVelocity)
        AWER_KEEP(m_platformerXVelocity)
        AWER_KEEP(m_isOnGround)
        AWER_KEEP(m_isOnGround2)
        AWER_KEEP(m_isOnGround3)
        AWER_KEEP(m_isOnGround4)
        AWER_KEEP(m_isShip)
        AWER_KEEP(m_isBird)
        AWER_KEEP(m_isBall)
        AWER_KEEP(m_isDart)
        AWER_KEEP(m_isRobot)
        AWER_KEEP(m_isSpider)
        AWER_KEEP(m_isSwing)
        AWER_KEEP(m_isUpsideDown)
        AWER_KEEP(m_isSideways)
        AWER_KEEP(m_isGoingLeft)
        AWER_KEEP(m_isDashing)
        AWER_KEEP(m_isOnSlope)
        AWER_KEEP(m_wasOnSlope)
        AWER_KEEP(m_isRising)
        AWER_KEEP(m_isRotating)
        AWER_KEEP(m_isBallRotating)
        AWER_KEEP(m_rotationSpeed)
        AWER_KEEP(m_gravity)
        AWER_KEEP(m_gravityMod)
        AWER_KEEP(m_vehicleSize)
        AWER_KEEP(m_playerSpeed)
        AWER_KEEP(m_jumpBuffered)
        AWER_KEEP(m_stateRingJump)
        AWER_KEEP(m_stateRingJump2)
        AWER_KEEP(m_touchedRing)
        AWER_KEEP(m_touchedCustomRing)
        AWER_KEEP(m_touchedGravityPortal)
        AWER_KEEP(m_touchedPad)
        AWER_KEEP(m_hasEverJumped)
        AWER_KEEP(m_fallSpeed)
        AWER_KEEP(m_isAccelerating)
        AWER_KEEP(m_accelerationOrSpeed)
        AWER_KEEP(m_dashX)
        AWER_KEEP(m_dashY)
        AWER_KEEP(m_dashAngle)
        AWER_KEEP(m_dashStartTime)
        AWER_KEEP(m_slopeVelocity)
        AWER_KEEP(m_maybeSlopeForce)
        AWER_KEEP(m_slopeStartTime)
        AWER_KEEP(m_currentSlope)
        AWER_KEEP(m_collidedObject)
        AWER_KEEP(m_lastGroundObject)
        AWER_KEEP(m_lastGroundedPos)
        AWER_KEEP(m_shipRotation)
        AWER_KEEP(m_lastPortalPos)
        AWER_KEEP(m_lastActivatedPortal)
        AWER_KEEP(m_isLocked)
        AWER_KEEP(m_controlsDisabled)
        AWER_KEEP(m_stateScale)
        AWER_KEEP(m_stateBoostX)
        AWER_KEEP(m_stateBoostY)
        AWER_KEEP(m_stateForce)
        AWER_KEEP(m_stateForceVector)
        AWER_KEEP(m_stateOnGround)
        AWER_KEEP(m_affectedByForces)
        }(player);
    }

    void load(PlayerObject* player) const {
        if (!player || restore.empty()) return;
        for (auto const& apply : restore) apply(player);
        player->setPosition(pos);
        player->setRotation(rotation);
    }
};
#undef AWER_KEEP

struct BotCheckpoint {
    PlayerSnapshot player1, player2;
    int32_t frame = 0;
    size_t actionCount = 0;
    bool p1Holding[4] = {false, false, false, false};
    bool p2Holding[4] = {false, false, false, false};
};

struct ClickPack {
    std::string name;
    fs::path folder;
    std::vector<std::string> p1Press;
    std::vector<std::string> p1Release;
    std::vector<std::string> p2Press;
    std::vector<std::string> p2Release;
};

struct MacroEntry {
    std::string fileName;
    std::string stem;
    std::string formatName;
    fs::path path;
    uint64_t actionCount = 0;
    int64_t levelId = 0;
};

enum class BotMode {
    Disabled,
    Record,
    Playback
};

struct BotState {
    BotMode mode = BotMode::Disabled;
    int32_t currentFrame = 0;
    int32_t frameOffset = 0;   // разница между тиком макроса и счётчиком игры после чекпоинта
    std::unordered_map<int32_t, cocos2d::CCPoint> trace; // где был игрок при записи
    bool desyncReported = false;
    // замер TPS Bypass
    int diagSteps = 0, diagFrames = 0;
    float diagStepDt = 0.f, diagLastX = 0.f;
    int diagModifiedCalls = 0;
    float diagModifiedInput = 0.f;
    double diagModifiedOutput = 0.0;
    int diagBaseUpdates = 0;
    int diagProcessCalls = 0;
    int diagHalfCalls = 0;
    double diagStart = 0.0;
    bool inPhysicsStep = false; // идёт processCommands
    size_t replayIndex = 0;
    bool needsRestart = false; // Record/Play всегда начинаются с начала попытки
    std::vector<awer::Action> actions;
    std::vector<BotCheckpoint> checkpoints;

    bool p1Holding[4] = {false, false, false, false};
    bool p2Holding[4] = {false, false, false, false};

    bool autoReleaseOnCheckpoint = true;
    bool autoSaveOnComplete = true;
    bool autoDetectLevelName = true;
    bool ignoreInputs = true;
    bool isBotInjecting = false;
    std::string customFileName = "";

    bool noclipEnabled = false;
    bool tpsBypassEnabled = false;
    uint32_t targetTps = 240;
    uint32_t macroTps = 0;      // TPS загруженного/сохранённого макроса

    void applyMacroTps() {
        if (macroTps < 1) return;
        targetTps = macroTps;
        tpsBypassEnabled = true;
    }
    double physicsRemainder = 0.0;
    // Delta реального кадра от CCScheduler, отдельно от dt игрового слоя.
    // GJBaseGameLayer может получать уже ограниченный/модифицированный dt.
    double tpsFrameDelta = 0.0;
    // Реальные интервалы между вызовами игрового update (scheduler dt может быть ограничен).
    double tpsLastRealTime = 0.0;
    bool tpsClockStarted = false;
    bool inTpsStep = false;
    double tpsDelta = 0.0;

    bool speedHackEnabled = false;
    float speedMultiplier = 1.0f;
    bool speedHackAudio = true;

    bool autoClickEnabled = false;
    double autoClickHoldSec = 0.05;
    double autoClickReleaseSec = 0.05;
    int autoClickTarget = 0;
    double autoClickTimer = 0.0;
    bool autoClickStateDown = false;
    int autoClickCps = 0;          // 0 = режим Hold/Release, 1..100000 = клики в секунду
    double autoClickAcc = 0.0;
    bool layoutMode = false;

    bool stepperFastForward = false;

    bool isRendering = false;
    bool renderAuto = false;    // Auto = 2K (высота 1440, ширина по экрану)
    int renderWidth = 0;        // 0 = по пропорциям экрана
    int renderHeight = 0;       // 0 = 720
    int renderFps = 60;
    uint64_t renderedFrames = 0;
    uint64_t renderEndFrame = 0; // 0 = финиша ещё не было
    awer::Recorder recorder;
    awer::AudioCapture audio;
    bool inlineAudio = false;   // звук пишется тем же проходом, что и видео
    FMOD_OUTPUTTYPE oldOutput = FMOD_OUTPUTTYPE_AUTODETECT;
    awer::ClickMixer mixer;
    double lastPressTime[2] = {0.0, 0.0};
    bool videoArmed = false;
    bool audioArmed = false;
    bool restartPending = false;
    fs::path lastVideoPath;
    std::string lastRenderFile = "";

    int settingsPage = 0;
    awer::FrameStepper frameStepper;

    bool clickBotEnabled = true;
    bool clickBotOnlyInPlayback = false;
    float clickVolume = 1.0f;
    float pitchRandomness = 0.04f;
    std::vector<ClickPack> clickPacks;
    int selectedPackIndex = -1;
    std::mt19937 rng{std::random_device{}()};

    void saveConfig() {
        auto mod = Mod::get();
        if (!mod) return;
        mod->setSavedValue("auto_detect_lvl", autoDetectLevelName);
        mod->setSavedValue("ignore_inputs", ignoreInputs);
        mod->setSavedValue("auto_save_win", autoSaveOnComplete);
        mod->setSavedValue("cp_auto_release", autoReleaseOnCheckpoint);
        mod->setSavedValue("cb_enabled", clickBotEnabled);
        mod->setSavedValue("cb_play_only", clickBotOnlyInPlayback);
        mod->setSavedValue("cb_volume", static_cast<double>(clickVolume));
        mod->setSavedValue("cb_pitch_rand", static_cast<double>(pitchRandomness));
        if (selectedPackIndex >= 0 && selectedPackIndex < static_cast<int>(clickPacks.size())) {
            mod->setSavedValue("cb_pack_name", clickPacks[selectedPackIndex].name);
        }
        mod->setSavedValue("noclip", noclipEnabled);
        mod->setSavedValue("tps_bypass", tpsBypassEnabled);
        mod->setSavedValue("target_tps", static_cast<int64_t>(targetTps));
        mod->setSavedValue("speedhack", speedHackEnabled);
        mod->setSavedValue("speed_mult", static_cast<double>(speedMultiplier));
        mod->setSavedValue("speed_audio", speedHackAudio);
        mod->setSavedValue("ac_hold", autoClickHoldSec);
        mod->setSavedValue("ac_rel", autoClickReleaseSec);
        mod->setSavedValue("ac_target", static_cast<int64_t>(autoClickTarget));
        mod->setSavedValue("ac_cps", static_cast<int64_t>(autoClickCps));
        mod->setSavedValue("layout_mode", layoutMode);
        mod->setSavedValue("render_auto", renderAuto);
        mod->setSavedValue("render_w", static_cast<int64_t>(renderWidth));
        mod->setSavedValue("render_h", static_cast<int64_t>(renderHeight));
        mod->setSavedValue("render_fps", static_cast<int64_t>(renderFps));
    }

    void loadConfig() {
        auto mod = Mod::get();
        if (!mod) return;
        autoDetectLevelName = mod->getSavedValue<bool>("auto_detect_lvl", true);
        ignoreInputs = mod->getSavedValue<bool>("ignore_inputs", true);
        autoSaveOnComplete = mod->getSavedValue<bool>("auto_save_win", true);
        autoReleaseOnCheckpoint = mod->getSavedValue<bool>("cp_auto_release", true);
        clickBotEnabled = mod->getSavedValue<bool>("cb_enabled", true);
        clickBotOnlyInPlayback = mod->getSavedValue<bool>("cb_play_only", false);
        clickVolume = static_cast<float>(mod->getSavedValue<double>("cb_volume", 1.0));
        pitchRandomness = static_cast<float>(mod->getSavedValue<double>("cb_pitch_rand", 0.04));
        noclipEnabled = mod->getSavedValue<bool>("noclip", false);
        tpsBypassEnabled = mod->getSavedValue<bool>("tps_bypass", false);
        targetTps = static_cast<uint32_t>(std::max<int64_t>(1, mod->getSavedValue<int64_t>("target_tps", 240)));
        speedHackEnabled = mod->getSavedValue<bool>("speedhack", false);
        speedMultiplier = static_cast<float>(std::max(0.01, mod->getSavedValue<double>("speed_mult", 1.0)));
        speedHackAudio = mod->getSavedValue<bool>("speed_audio", true);
        autoClickHoldSec = std::clamp(mod->getSavedValue<double>("ac_hold", 0.05), 0.0, 50.0);
        autoClickReleaseSec = std::clamp(mod->getSavedValue<double>("ac_rel", 0.05), 0.0, 50.0);
        autoClickTarget = static_cast<int>(std::clamp<int64_t>(mod->getSavedValue<int64_t>("ac_target", 0), 0, 2));
        renderAuto = mod->getSavedValue<bool>("render_auto", false);
        renderWidth = static_cast<int>(mod->getSavedValue<int64_t>("render_w", 0));
        renderHeight = static_cast<int>(mod->getSavedValue<int64_t>("render_h", 0));
        renderFps = static_cast<int>(std::clamp<int64_t>(mod->getSavedValue<int64_t>("render_fps", 60), 1, 240));
        autoClickCps = static_cast<int>(std::clamp<int64_t>(mod->getSavedValue<int64_t>("ac_cps", 0), 0, 100000));
        layoutMode = mod->getSavedValue<bool>("layout_mode", false);

        std::string savedPack = mod->getSavedValue<std::string>("cb_pack_name", "");
        if (!savedPack.empty()) {
            for (int i = 0; i < static_cast<int>(clickPacks.size()); ++i) {
                if (clickPacks[i].name == savedPack) {
                    selectedPackIndex = i;
                    break;
                }
            }
        }
    }

    void syncAudioPitch() {
        auto engine = FMODAudioEngine::sharedEngine();
        if (!engine || !engine->m_system) return;
        float pitch = 1.0f;
        if (!isRendering && speedHackEnabled && speedHackAudio && speedMultiplier > 0.001f) {
            pitch = speedMultiplier;
        }
        FMOD::ChannelGroup* master = nullptr;
        if (engine->m_system->getMasterChannelGroup(&master) == FMOD_OK && master) {
            master->setPitch(pitch);
        }
        if (engine->m_backgroundMusicChannel) {
            engine->m_backgroundMusicChannel->setPitch(pitch);
        }
    }

    fs::path getMacroDir() {
        auto dir = Mod::get()->getSaveDir() / "macros";
        std::error_code ec;
        fs::create_directories(dir, ec);
        return dir;
    }

    fs::path getRenderOutDir() {
        auto dir = Mod::get()->getSaveDir() / "Renders-AwerBot";
        std::error_code ec;
        fs::create_directories(dir, ec);
        return dir;
    }

    std::vector<fs::path> getClickPackRoots() {
        std::vector<fs::path> roots;
        roots.push_back(Mod::get()->getSaveDir() / "ClickPacks-ClickBot");
        roots.push_back("/storage/emulated/0/ClickPacks-ClickBot");
        std::error_code ec;
        for (const auto& r : roots) {
            fs::create_directories(r, ec);
        }
        return roots;
    }

    static bool isAudioExt(const fs::path& p) {
        auto ext = p.extension().string();
        std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);
        return ext == ".wav" || ext == ".ogg" || ext == ".mp3" || ext == ".flac";
    }

    static std::string toLowerStr(std::string s) {
        std::transform(s.begin(), s.end(), s.begin(), ::tolower);
        return s;
    }

    bool startRender(GJGameLevel* level) {
        if (isRendering) return true;
        std::string lvlName = level ? sanitizeName(level->m_levelName) : "level";
        auto now = static_cast<long long>(std::time(nullptr));
        auto outPath = getRenderOutDir() / fmt::format("{}_{}.mp4", lvlName, now);
        lastRenderFile = outPath.filename().string();
        lastVideoPath = outPath;
        std::string error;
        int width = 0, height = 1440;
        if (!renderAuto) {
            width = renderWidth ? std::clamp(renderWidth, 256, 3840) : 0;
            height = renderHeight ? std::clamp(renderHeight, 144, 2160) : 720;
        }
        renderFps = std::clamp(renderFps, 1, 240);
        if (!recorder.start(width, height, renderFps, outPath, error)) {
            log::error("Render: {}", error);
            Notification::create("Render: " + error, NotificationIcon::Error)->show();
            return false;
        }
        renderedFrames = 0;
        renderEndFrame = 0;
        isRendering = true;
        startInlineAudio();
        Notification::create(fmt::format("Rendering {}x{} {}fps", recorder.width(), recorder.height(), renderFps), NotificationIcon::Success)->show();
        return true;
    }

    // FMOD без вывода на динамики: звук считается только по вызову update(),
    // поэтому медленный рендер не рассинхронивает его с видео
    void startInlineAudio() {
        inlineAudio = false;
        auto system = FMODAudioEngine::sharedEngine()->m_system;
        if (!system || audio.active()) return;
        if (system->getOutput(&oldOutput) != FMOD_OK) return;
        if (system->setOutput(FMOD_OUTPUTTYPE_NOSOUND_NRT) != FMOD_OK) return;
        audio.samples = 0;
        if (!audio.start(audioRawPath())) {
            system->setOutput(oldOutput);
            return;
        }
        inlineAudio = true;
    }

    void stopRender(bool notify = true) {
        if (!isRendering) return;
        isRendering = false;
        int code = recorder.stop();
        if (inlineAudio) {
            inlineAudio = false;
            audio.stop();
            FMODAudioEngine::sharedEngine()->m_system->setOutput(oldOutput);
            if (code == 0) muxAudio();
            else Notification::create("FFmpeg error, see ffmpeg.log", NotificationIcon::Error)->show();
            return;
        }
        if (!notify) return;
        if (code == 0) {
            Notification::create(fmt::format("Saved: {} ({}f)", lastRenderFile, renderedFrames), NotificationIcon::Success)->show();
        } else {
            Notification::create(fmt::format("FFmpeg error {}, see ffmpeg.log", code), NotificationIcon::Error)->show();
        }
    }

    fs::path audioRawPath() {
        return awer::Recorder::internalDir() / "audio.raw";
    }

    void startAudio() {
        if (audio.start(audioRawPath())) {
            Notification::create("Recording game audio...", NotificationIcon::Info)->show();
        } else {
            Notification::create("Audio capture failed", NotificationIcon::Error)->show();
        }
    }

    void finishAudio() {
        if (!audio.active() || inlineAudio) return;
        audio.stop();
        muxAudio();
    }

    void muxAudio() {
        auto out = lastVideoPath.parent_path() / (lastVideoPath.stem().string() + "_sound.mp4");
        int code = recorder.mux(lastVideoPath, audioRawPath(), audio.rate, awer::AudioCapture::channels, out);
        std::error_code ec;
        fs::remove(audioRawPath(), ec);
        if (code == 0) {
            fs::rename(out, lastVideoPath, ec);
            Notification::create("Saved with sound: " + lastRenderFile, NotificationIcon::Success)->show();
        } else {
            Notification::create("Audio merge failed, see ffmpeg.log", NotificationIcon::Error)->show();
        }
    }

    void captureFrame(CCNode* targetLayer) {
        if (!isRendering || !targetLayer) return;
        if (recorder.capture(targetLayer)) {
            renderedFrames++;
            if (renderEndFrame && renderedFrames >= renderEndFrame) stopRender(true);
        } else {
            stopRender(true);
        }
    }
    static void writeClickWav(const fs::path& path, float freq, float volume, uint32_t seed) {
        const uint32_t rate = 44100, samples = rate / 25;
        const uint32_t dataSize = samples * 2, riffSize = 36 + dataSize, fmtSize = 16, byteRate = rate * 2;
        const uint16_t pcm = 1, mono = 1, align = 2, bits = 16;
        std::ofstream f(path, std::ios::binary);
        auto put = [&f](const auto& v) { f.write(reinterpret_cast<const char*>(&v), sizeof(v)); };
        f.write("RIFF", 4); put(riffSize); f.write("WAVEfmt ", 8);
        put(fmtSize); put(pcm); put(mono); put(rate); put(byteRate); put(align); put(bits);
        f.write("data", 4); put(dataSize);
        std::mt19937 gen(seed);
        std::uniform_real_distribution<float> noise(-1.f, 1.f);
        for (uint32_t i = 0; i < samples; ++i) {
            float t = static_cast<float>(i) / rate;
            float wave = 0.6f * noise(gen) * std::exp(-t * 600.f) +
                         0.4f * std::sin(6.2831853f * freq * t) * std::exp(-t * 220.f);
            int16_t sample = static_cast<int16_t>(wave * volume * 32000.f);
            put(sample);
        }
    }

    void createDefaultPack() {
        auto dir = getClickPackRoots().front() / "Default";
        std::error_code ec;
        if (fs::exists(dir, ec)) return;
        fs::create_directories(dir / "clicks", ec);
        fs::create_directories(dir / "releases", ec);
        for (int i = 0; i < 4; ++i) {
            writeClickWav(dir / "clicks" / fmt::format("{}.wav", i + 1), 1700.f + i * 90.f, 0.9f, 10 + i);
            writeClickWav(dir / "releases" / fmt::format("{}.wav", i + 1), 2500.f + i * 90.f, 0.5f, 20 + i);
        }
    }

    static void addSound(ClickPack& pack, const fs::path& rel, const std::string& full) {
        bool isRel = false, isP2 = false;
        for (const auto& part : rel) {
            auto name = toLowerStr(part.string());
            if (name.rfind("rel", 0) == 0 || name.rfind("up", 0) == 0 ||
                name.find("release") != std::string::npos) isRel = true;
            if (name.find("p2") != std::string::npos || name.find("player2") != std::string::npos ||
                name.find("player 2") != std::string::npos) isP2 = true;
        }
        auto& list = isP2 ? (isRel ? pack.p2Release : pack.p2Press)
                          : (isRel ? pack.p1Release : pack.p1Press);
        list.push_back(full);
    }

    void scanClickPacks() {
        createDefaultPack();
        std::string prevName = (selectedPackIndex >= 0 && selectedPackIndex < static_cast<int>(clickPacks.size()))
            ? clickPacks[selectedPackIndex].name : "";
        clickPacks.clear();

        auto roots = getClickPackRoots();
        std::error_code ec;
        for (const auto& root : roots) {
            if (!fs::exists(root, ec)) continue;
            ClickPack loose;
            loose.name = "My Clicks";
            loose.folder = root;

            std::vector<fs::path> zips;
            for (const auto& entry : fs::directory_iterator(root, ec)) {
                auto ext = toLowerStr(entry.path().extension().string());
                if (entry.is_regular_file(ec) && ext == ".zip") zips.push_back(entry.path());
            }
            for (const auto& zip : zips) {
                auto target = root / zip.stem();
                if (fs::exists(target, ec)) continue;
                if (!file::Unzip::intoDir(zip, target)) {
                    log::error("ClickBot: cannot unzip {}", zip.filename().string());
                    fs::remove_all(target, ec);
                }
            }

            for (const auto& entry : fs::directory_iterator(root, ec)) {
                if (entry.is_regular_file(ec) && isAudioExt(entry.path())) {
                    addSound(loose, entry.path().filename(), entry.path().string());
                    continue;
                }
                if (!entry.is_directory(ec)) continue;
                ClickPack pack;
                pack.name = entry.path().filename().string();
                pack.folder = entry.path();

                for (const auto& file : fs::recursive_directory_iterator(entry.path(), ec)) {
                    if (!file.is_regular_file(ec) || !isAudioExt(file.path())) continue;
                    addSound(pack, file.path().lexically_relative(entry.path()), file.path().string());
                }

                if (!pack.p1Press.empty() || !pack.p1Release.empty() ||
                    !pack.p2Press.empty() || !pack.p2Release.empty()) {
                    clickPacks.push_back(std::move(pack));
                }
            }
            if (!loose.p1Press.empty()) clickPacks.push_back(std::move(loose));
        }

        if (clickPacks.empty()) {
            selectedPackIndex = -1;
        } else {
            selectedPackIndex = 0;
            if (!prevName.empty()) {
                for (int i = 0; i < static_cast<int>(clickPacks.size()); ++i) {
                    if (clickPacks[i].name == prevName) {
                        selectedPackIndex = i;
                        break;
                    }
                }
            }
        }
    }

    void updateNoise(bool on) {
        std::string noise;
        if (on && clickBotEnabled && selectedPackIndex >= 0 && selectedPackIndex < static_cast<int>(clickPacks.size())) {
            const auto& pack = clickPacks[selectedPackIndex];
            for (const auto* list : {&pack.p1Press, &pack.p1Release, &pack.p2Press, &pack.p2Release}) {
                for (const auto& path : *list) {
                    auto rel = toLowerStr(fs::path(path).lexically_relative(pack.folder).string());
                    if (noise.empty() && rel.find("noise") != std::string::npos) noise = path;
                }
            }
        }
        mixer.setNoise(noise, clickVolume);
    }

    void playClickSound(bool down, bool isPlayer1) {
        if (!clickBotEnabled || selectedPackIndex < 0 || selectedPackIndex >= static_cast<int>(clickPacks.size())) return;
        if (clickBotOnlyInPlayback && mode != BotMode::Playback) return;

        const auto& pack = clickPacks[selectedPackIndex];
        const std::vector<std::string>* pool = nullptr;

        if (!isPlayer1) {
            if (down) pool = !pack.p2Press.empty() ? &pack.p2Press : &pack.p1Press;
            else pool = !pack.p2Release.empty() ? &pack.p2Release : &pack.p1Release;
        } else {
            pool = down ? &pack.p1Press : &pack.p1Release;
        }

        if (!pool || pool->empty()) return;

        double tps = tpsBypassEnabled && targetTps > 0 ? static_cast<double>(targetTps) : 240.0;
        double now = PlayLayer::get() ? currentFrame / tps
            : std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        double cps = mixer.registerClick(now);
        double gap = now - lastPressTime[isPlayer1 ? 0 : 1];
        if (gap < 0) gap = 10.0; // новая попытка
        if (down) lastPressTime[isPlayer1 ? 0 : 1] = now;
        const char* kind = (cps > 30 || gap < 0.025) ? "micro" : gap < 0.15 ? "soft" : gap > 2.0 ? "hard" : "";

        std::vector<const std::string*> matching, normal;
        for (const auto& path : *pool) {
            auto rel = toLowerStr(fs::path(path).lexically_relative(pack.folder).string());
            if (rel.find("noise") != std::string::npos) continue;
            bool special = false;
            for (const char* k : {"micro", "soft", "hard"}) special |= rel.find(k) != std::string::npos;
            if (!special) normal.push_back(&path);
            if (*kind && rel.find(kind) != std::string::npos) matching.push_back(&path);
        }
        if (matching.empty()) matching = normal;
        if (matching.empty()) return;

        std::uniform_int_distribution<size_t> idxDist(0, matching.size() - 1);
        const std::string& soundPath = *matching[idxDist(rng)];

        float pitch = 1.0f;
        if (pitchRandomness > 0.001f) {
            std::uniform_real_distribution<float> pDist(1.0f - pitchRandomness, 1.0f + pitchRandomness);
            pitch = pDist(rng);
        }

        // как в zcb: при спаме клики тише, плюс лёгкий разброс громкости
        float spam = static_cast<float>(std::clamp((0.3 - gap) / 0.3, 0.0, 1.0));
        std::uniform_real_distribution<float> vDist(0.9f, 1.1f);
        mixer.play(soundPath, clickVolume * (1.f - 0.35f * spam) * vDist(rng), pitch, cps);
    }

    std::string sanitizeName(const std::string& raw) {
        std::string clean;
        for (char c : raw) {
            if (std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_') clean.push_back(c);
            else if (c == ' ') clean.push_back('_');
        }
        return clean.empty() ? "level" : clean;
    }

    fs::path getSavePath(GJGameLevel* level, const std::string& ext = ".awer") {
        std::string custom = sanitizeName(customFileName);
        if (!customFileName.empty() && !custom.empty()) {
            return getMacroDir() / (custom + ext);
        }
        if (!level) return getMacroDir() / ("autosave" + ext);
        if (autoDetectLevelName) {
            return getMacroDir() / (sanitizeName(level->m_levelName) + ext);
        }
        return getMacroDir() / fmt::format("{}_{}{}", sanitizeName(level->m_levelName), level->m_levelID.value(), ext);
    }

    std::vector<MacroEntry> listAvailableMacros(GJGameLevel* currentLevel) {
        std::vector<MacroEntry> list;
        auto dir = getMacroDir();
        std::error_code ec;
        if (!fs::exists(dir, ec)) return list;

        int64_t curId = currentLevel ? currentLevel->m_levelID.value() : -1;

        for (const auto& entry : fs::directory_iterator(dir, ec)) {
            if (!entry.is_regular_file(ec)) continue;
            auto ext = entry.path().extension().string();
            auto parser = awer::ParserRegistry::get().findByExtension(ext);
            if (!parser) continue;

            awer::MacroData parsed;
            if (!parser->parse(entry.path(), parsed)) continue;

            MacroEntry m;
            m.fileName = entry.path().filename().string();
            m.stem = entry.path().stem().string();
            m.formatName = parsed.formatName;
            m.path = entry.path();
            m.actionCount = parsed.actions.size();
            m.levelId = parsed.levelId;
            list.push_back(std::move(m));
        }

        std::sort(list.begin(), list.end(), [curId](const MacroEntry& a, const MacroEntry& b) {
            bool aMatch = (curId > 0 && a.levelId == curId);
            bool bMatch = (curId > 0 && b.levelId == curId);
            if (aMatch != bMatch) return aMatch > bMatch;
            return a.fileName < b.fileName;
        });

        return list;
    }

    void resetRuntimeState(bool clearActions) {
        currentFrame = 0;
        replayIndex = 0;
        needsRestart = false;
        desyncReported = false;
        frameOffset = 0;
        physicsRemainder = 0.0;
        autoClickTimer = 0.0;
        autoClickStateDown = false;
        checkpoints.clear();
        std::memset(p1Holding, 0, sizeof(p1Holding));
        std::memset(p2Holding, 0, sizeof(p2Holding));
        if (clearActions) actions.clear();
    }

    void pushCheckpoint() {

        BotCheckpoint cp;
        cp.frame = currentFrame;
        cp.actionCount = actions.size();
        std::memcpy(cp.p1Holding, p1Holding, sizeof(p1Holding));
        std::memcpy(cp.p2Holding, p2Holding, sizeof(p2Holding));
        checkpoints.push_back(cp);
    }

    void popCheckpoint() {
        if (!checkpoints.empty()) checkpoints.pop_back();
    }

    bool saveMacro(GJGameLevel* level, const std::string& ext = ".awer") {
        auto parser = awer::ParserRegistry::get().findByExtension(ext);
        if (!parser || !parser->canExport()) return false;

        awer::MacroData data;
        data.levelId = level ? level->m_levelID.value() : 0;
        // при выключенном bypass макрос записан на 240, что бы ни стояло в поле TPS
        data.tps = static_cast<uint16_t>(std::min<uint32_t>(tpsBypassEnabled ? targetTps : 240, 65535));
        data.actions = actions;
        macroTps = data.tps;
        return parser->serialize(getSavePath(level, ext), data);
    }

    bool loadMacroFromPath(const fs::path& path, std::string* outFormat = nullptr) {
        auto parser = awer::ParserRegistry::get().findByExtension(path.extension().string());
        if (!parser) return false;

        awer::MacroData parsed;
        if (!parser->parse(path, parsed)) return false;

        actions = std::move(parsed.actions);
        macroTps = parsed.tps;
        applyMacroTps();
        replayIndex = 0;
        if (outFormat) *outFormat = parsed.formatName;
        return true;
    }

    bool loadAwer(GJGameLevel* level) {
        if (loadMacroFromPath(getSavePath(level, ".awer"))) return true;
        if (level) {
            auto legacy = getMacroDir() / fmt::format("{}_{}.awer", sanitizeName(level->m_levelName), level->m_levelID.value());
            if (loadMacroFromPath(legacy)) return true;
        }
        return false;
    }
};

static BotState g_bot;

class MacroEditorPopup : public FLAlertLayer {
    awer::MacroDocument m_document;
    size_t m_index = 0;
    CCLabelBMFont* m_actionLabel = nullptr;
    CCLabelBMFont* m_detailLabel = nullptr;

    void refresh() {
        const auto& actions = m_document.data().actions;
        if (actions.empty()) {
            m_actionLabel->setString("No actions");
            m_detailLabel->setString("Use Add to create the first input");
            return;
        }
        m_index = std::min(m_index, actions.size() - 1);
        const auto& a = actions[m_index];
        m_actionLabel->setString(fmt::format("Action {}/{}", m_index + 1, actions.size()).c_str());
        const char* btn = a.button == 1 ? "Jump" : (a.button == 2 ? "Left" : "Right");
        m_detailLabel->setString(fmt::format("Frame: {} | {} | {} | Player {}",
            a.frame, btn, a.down ? "PRESS" : "RELEASE", a.player2 ? 2 : 1).c_str());
    }

    void changeSelected(const std::function<void(awer::Action&)>& fn) {
        const auto& actions = m_document.data().actions;
        if (actions.empty() || m_index >= actions.size()) return;
        auto action = actions[m_index];
        fn(action);
        if (m_document.setAction(m_index, action)) refresh();
    }
    bool init(const fs::path& path) {
        if (!FLAlertLayer::init(160) || !m_document.open(path)) return false;
        auto ws = CCDirector::sharedDirector()->getWinSize();
        float cx = ws.width / 2.f, cy = ws.height / 2.f;
        auto bg = cocos2d::extension::CCScale9Sprite::create("GJ_square01.png");
        bg->setContentSize({360.f, 220.f}); bg->setPosition({cx, cy}); m_mainLayer->addChild(bg, 1);
        auto title = CCLabelBMFont::create("Macro Studio", "goldFont.fnt");
        title->setScale(.62f); title->setPosition({cx, cy + 86.f}); m_mainLayer->addChild(title, 5);
        m_actionLabel = CCLabelBMFont::create("", "bigFont.fnt");
        m_actionLabel->setScale(.48f); m_actionLabel->setPosition({cx, cy + 48.f}); m_mainLayer->addChild(m_actionLabel, 5);
        m_detailLabel = CCLabelBMFont::create("", "chatFont.fnt");
        m_detailLabel->setScale(.72f); m_detailLabel->setPosition({cx, cy + 20.f}); m_mainLayer->addChild(m_detailLabel, 5);
        m_buttonMenu = CCMenu::create(); m_buttonMenu->setPosition({0,0}); m_mainLayer->addChild(m_buttonMenu, 10);
        auto add = [&](const char* text, CCPoint pos, SEL_MenuHandler cb) {
            auto spr = ButtonSprite::create(text, "goldFont.fnt", "GJ_button_01.png", .55f);
            auto item = CCMenuItemSpriteExtra::create(spr, this, cb); item->setPosition(pos); m_buttonMenu->addChild(item);
        };
        auto closeSpr = CCSprite::createWithSpriteFrameName("GJ_closeBtn_001.png"); closeSpr->setScale(.75f);
        auto close = CCMenuItemSpriteExtra::create(closeSpr, this, menu_selector(MacroEditorPopup::onClose));
        close->setPosition({cx - 170.f, cy + 100.f}); m_buttonMenu->addChild(close);
        add("Prev", {cx-125.f,cy-12.f}, menu_selector(MacroEditorPopup::onPrev));
        add("Next", {cx+125.f,cy-12.f}, menu_selector(MacroEditorPopup::onNext));
        add("Frame -", {cx-115.f,cy-52.f}, menu_selector(MacroEditorPopup::onFrameDown));
        add("Frame +", {cx,cy-52.f}, menu_selector(MacroEditorPopup::onFrameUp));
        add("Button", {cx+115.f,cy-52.f}, menu_selector(MacroEditorPopup::onButton));
        add("State", {cx-115.f,cy-91.f}, menu_selector(MacroEditorPopup::onState));
        add("Player", {cx,cy-91.f}, menu_selector(MacroEditorPopup::onPlayer));
        add("Delete", {cx+115.f,cy-91.f}, menu_selector(MacroEditorPopup::onDelete));
        add("Add", {cx-60.f,cy-120.f}, menu_selector(MacroEditorPopup::onAdd));
        add("Save", {cx+60.f,cy-120.f}, menu_selector(MacroEditorPopup::onSave));
        setTouchEnabled(true); setKeypadEnabled(true); refresh(); return true;
    }
    void onPrev(CCObject*) { if (!m_document.data().actions.empty()) { m_index = (m_index + m_document.data().actions.size()-1)%m_document.data().actions.size(); refresh(); } }
    void onNext(CCObject*) { if (!m_document.data().actions.empty()) { m_index = (m_index+1)%m_document.data().actions.size(); refresh(); } }
    void onFrameDown(CCObject*) { changeSelected([](awer::Action& a){ a.frame = std::max<int32_t>(0,a.frame-1); }); }
    void onFrameUp(CCObject*) { changeSelected([](awer::Action& a){ if(a.frame < INT32_MAX) ++a.frame; }); }
    void onButton(CCObject*) { changeSelected([](awer::Action& a){ a.button = a.button>=3 ? 1 : a.button+1; }); }
    void onState(CCObject*) { changeSelected([](awer::Action& a){ a.down = a.down ? 0 : 1; }); }
    void onPlayer(CCObject*) { changeSelected([](awer::Action& a){ a.player2 = a.player2 ? 0 : 1; }); }
    void onDelete(CCObject*) {
        const auto& actions = m_document.data().actions;
        if (m_index < actions.size()) { m_document.eraseAction(m_index); if(m_index) --m_index; refresh(); }
    }
    void onAdd(CCObject*) {
        awer::Action a{}; a.frame = m_document.data().actions.empty() ? 0 : m_document.data().actions.back().frame + 1;
        a.button = 1; a.down = 1; a.player2 = 0;
        if (m_document.insertAction(a)) { m_index = m_document.data().actions.size()-1; refresh(); }
    }
    void onSave(CCObject*) {
        if (m_document.save()) Notification::create("Macro saved", NotificationIcon::Success)->show();
        else Notification::create("Save failed: unsupported format", NotificationIcon::Error)->show();
    }
    void onClose(CCObject*) { keyBackClicked(); }
public:
    static MacroEditorPopup* create(const fs::path& path) {
        auto ret = new MacroEditorPopup();
        if (ret && ret->init(path)) { ret->autorelease(); return ret; }
        CC_SAFE_DELETE(ret); return nullptr;
    }
};
class MacroSelectPopup : public FLAlertLayer {
protected:
    std::vector<MacroEntry> m_macros;
    int m_index = 0;
    CCLabelBMFont* m_nameLabel = nullptr;
    CCLabelBMFont* m_infoLabel = nullptr;
    CCLabelBMFont* m_formatLabel = nullptr;
    TextInput* m_managerInput = nullptr;
    std::string m_managerText;
    std::function<void()> m_onLoaded;

    bool init(std::function<void()> onLoaded) {
        if (!FLAlertLayer::init(180)) return false;
        m_onLoaded = std::move(onLoaded);

        auto pl = PlayLayer::get();
        m_macros = g_bot.listAvailableMacros(pl ? pl->m_level : nullptr);

        auto winSize = CCDirector::sharedDirector()->getWinSize();
        float cx = winSize.width / 2.f;
        float cy = winSize.height / 2.f;

        auto bg = cocos2d::extension::CCScale9Sprite::create("GJ_square01.png");
        bg->setContentSize({360.f, 250.f});
        bg->setPosition({cx, cy});
        m_mainLayer->addChild(bg, 1);

        auto tint = CCLayerColor::create({24, 30, 78, 195}, 348.f, 238.f);
        tint->setPosition({cx - 174.f, cy - 119.f});
        m_mainLayer->addChild(tint, 2);

        auto title = CCLabelBMFont::create("Select Macro", "goldFont.fnt");
        title->setScale(0.58f);
        title->setPosition({cx, cy + 105.f});
        m_mainLayer->addChild(title, 5);

        m_nameLabel = CCLabelBMFont::create("", "bigFont.fnt");
        m_nameLabel->setScale(0.42f);
        m_nameLabel->setPosition({cx, cy + 62.f});
        m_mainLayer->addChild(m_nameLabel, 5);

        m_formatLabel = CCLabelBMFont::create("", "goldFont.fnt");
        m_formatLabel->setScale(0.38f);
        m_formatLabel->setPosition({cx, cy + 36.f});
        m_mainLayer->addChild(m_formatLabel, 5);

        m_infoLabel = CCLabelBMFont::create("", "chatFont.fnt");
        m_infoLabel->setScale(0.75f);
        m_infoLabel->setColor({180, 210, 255});
        m_infoLabel->setPosition({cx, cy + 14.f});
        m_mainLayer->addChild(m_infoLabel, 5);

        m_buttonMenu = CCMenu::create();
        m_buttonMenu->setPosition({0.f, 0.f});
        m_mainLayer->addChild(m_buttonMenu, 10);

        auto closeSpr = CCSprite::createWithSpriteFrameName("GJ_closeBtn_001.png");
        closeSpr->setScale(0.75f);
        auto closeBtn = CCMenuItemSpriteExtra::create(closeSpr, this, menu_selector(MacroSelectPopup::onClose));
        closeBtn->setPosition({cx - 174.f, cy + 117.f});
        m_buttonMenu->addChild(closeBtn);

        auto prevSpr = CCSprite::createWithSpriteFrameName("edit_leftBtn_001.png");
        auto prevBtn = CCMenuItemSpriteExtra::create(prevSpr, this, menu_selector(MacroSelectPopup::onPrev));
        prevBtn->setPosition({cx - 150.f, cy + 56.f});
        m_buttonMenu->addChild(prevBtn);

        auto nextSpr = CCSprite::createWithSpriteFrameName("edit_rightBtn_001.png");
        auto nextBtn = CCMenuItemSpriteExtra::create(nextSpr, this, menu_selector(MacroSelectPopup::onNext));
        nextBtn->setPosition({cx + 150.f, cy + 56.f});
        m_buttonMenu->addChild(nextBtn);

        auto loadSpr = ButtonSprite::create("Load Selected", "goldFont.fnt", "GJ_button_01.png", 0.7f);
        loadSpr->setScale(0.75f);
        auto loadBtn = CCMenuItemSpriteExtra::create(loadSpr, this, menu_selector(MacroSelectPopup::onConfirmLoad));
        loadBtn->setPosition({cx - 65.f, cy - 20.f});
        m_buttonMenu->addChild(loadBtn);

        auto editSpr = ButtonSprite::create("Edit", "goldFont.fnt", "GJ_button_02.png", 0.7f);
        editSpr->setScale(0.75f);
        auto editBtn = CCMenuItemSpriteExtra::create(editSpr, this, menu_selector(MacroSelectPopup::onEditSelected));
        editBtn->setPosition({cx + 65.f, cy - 20.f});
        m_buttonMenu->addChild(editBtn);

        m_managerInput = TextInput::create(260.f, "Import path or new macro name");
        m_managerInput->setScale(.78f);
        m_managerInput->setCallback([this](std::string const& value) { m_managerText = value; });
        m_managerInput->setPosition({cx, cy - 60.f});
        m_mainLayer->addChild(m_managerInput, 6);

        auto managerButton = [&](const char* text, CCPoint pos, SEL_MenuHandler cb) {
            auto spr = ButtonSprite::create(text, "goldFont.fnt", "GJ_button_02.png", .55f);
            spr->setScale(.78f);
            auto item = CCMenuItemSpriteExtra::create(spr, this, cb);
            item->setPosition(pos); m_buttonMenu->addChild(item);
        };
        managerButton("Import", {cx-120.f,cy-103.f}, menu_selector(MacroSelectPopup::onImport));
        managerButton("Export", {cx-40.f,cy-103.f}, menu_selector(MacroSelectPopup::onExport));
        managerButton("Rename", {cx+45.f,cy-103.f}, menu_selector(MacroSelectPopup::onRename));
        managerButton("Delete", {cx+125.f,cy-103.f}, menu_selector(MacroSelectPopup::onDelete));

        this->setTouchEnabled(true);
        this->setKeypadEnabled(true);
        refresh();
        return true;
    }
    void reloadMacros() {
        auto pl = PlayLayer::get();
        m_macros = g_bot.listAvailableMacros(pl ? pl->m_level : nullptr);
        if (m_index >= static_cast<int>(m_macros.size())) m_index = std::max(0, static_cast<int>(m_macros.size()) - 1);
    }

    void refresh() {
        if (m_macros.empty()) {
            m_nameLabel->setString("No macro files found");
            m_formatLabel->setString("Supported: .awer, .txt");
            m_infoLabel->setString("Put macros into save/macros/");
            return;
        }
        const auto& m = m_macros[m_index];
        m_nameLabel->setString(m.fileName.c_str());
        m_formatLabel->setString(m.formatName.c_str());
        m_infoLabel->setString(fmt::format("[{}/{}] Actions: {} | Level ID: {}",
            m_index + 1, m_macros.size(), m.actionCount, m.levelId).c_str());
    }

    void onPrev(CCObject*) {
        if (!m_macros.empty()) {
            m_index = (m_index - 1 + static_cast<int>(m_macros.size())) % static_cast<int>(m_macros.size());
            refresh();
        }
    }

    void onNext(CCObject*) {
        if (!m_macros.empty()) {
            m_index = (m_index + 1) % static_cast<int>(m_macros.size());
            refresh();
        }
    }

    void onConfirmLoad(CCObject*) {
        if (m_macros.empty()) {
            this->keyBackClicked();
            return;
        }
        const auto& m = m_macros[m_index];
        std::string fmtName;
        if (g_bot.loadMacroFromPath(m.path, &fmtName)) {
            g_bot.customFileName = m.stem;
            g_bot.mode = BotMode::Playback;
            g_bot.needsRestart = true;
            Notification::create(fmt::format("Loaded {} ({} acts)", m.fileName, g_bot.actions.size()), NotificationIcon::Success)->show();
            if (m_onLoaded) m_onLoaded();
            this->keyBackClicked();
        } else {
            Notification::create("Failed to parse macro", NotificationIcon::Error)->show();
        }
    }

    void onImport(CCObject*) {
        if (m_managerText.empty()) { Notification::create("Enter the full source path", NotificationIcon::Warning)->show(); return; }
        if (awer::MacroFileManager::importFile(fs::path(m_managerText), g_bot.getMacroDir())) {
            reloadMacros(); refresh(); Notification::create("Macro imported", NotificationIcon::Success)->show();
        } else Notification::create("Import failed: unsupported or existing file", NotificationIcon::Error)->show();
    }
    void onExport(CCObject*) {
        if (m_macros.empty()) return;
        auto out = Mod::get()->getSaveDir() / "exports";
        std::error_code ec; fs::create_directories(out, ec);
        if (!ec && awer::MacroFileManager::exportFile(m_macros[m_index].path, out / m_macros[m_index].fileName))
            Notification::create("Exported to save/exports", NotificationIcon::Success)->show();
        else Notification::create("Export failed", NotificationIcon::Error)->show();
    }
    void onRename(CCObject*) {
        if (m_macros.empty() || m_managerText.empty()) return;
        if (awer::MacroFileManager::renameFile(m_macros[m_index].path, m_managerText)) {
            reloadMacros(); refresh(); Notification::create("Macro renamed", NotificationIcon::Success)->show();
        } else Notification::create("Rename failed", NotificationIcon::Error)->show();
    }
    void onDelete(CCObject*) {
        if (m_macros.empty()) return;
        if (awer::MacroFileManager::deleteFile(m_macros[m_index].path)) {
            reloadMacros(); refresh(); Notification::create("Macro deleted", NotificationIcon::Success)->show();
        } else Notification::create("Delete failed", NotificationIcon::Error)->show();
    }

    void onEditSelected(CCObject*) {
        if (m_macros.empty()) return;
        auto popup = MacroEditorPopup::create(m_macros[m_index].path);
        if (popup) popup->show();
        else Notification::create("Could not open macro editor", NotificationIcon::Error)->show();
    }

    void onClose(CCObject*) {
        g_bot.saveConfig();
        this->keyBackClicked();
    }

public:
    static MacroSelectPopup* create(std::function<void()> onLoaded = nullptr) {
        auto ret = new MacroSelectPopup();
        if (ret && ret->init(std::move(onLoaded))) {
            ret->autorelease();
            return ret;
        }
        CC_SAFE_DELETE(ret);
        return nullptr;
    }
};

static const char* FFMPEG_URL = "https://github.com/ghhhuv27-wq/FFmpeg-libries/raw/main/ffmpeg-libs.zip";

namespace ffdl {
    static bool busy = false;

    static void fail(const std::string& why) {
        busy = false;
        log::error("FFmpeg download: {}", why);
        Notification::create("Download failed: " + why, NotificationIcon::Error)->show();
    }

    static void start() {
        if (busy) {
            Notification::create("Still downloading...", NotificationIcon::Loading)->show();
            return;
        }
        busy = true;
        static auto* holder = new async::TaskHolder<web::WebResponse>();
        Notification::create("Downloading FFmpeg...", NotificationIcon::Loading)->show();

        holder->spawn(web::WebRequest().get(FFMPEG_URL), [](web::WebResponse res) {
            if (!res.ok()) return fail(fmt::format("HTTP {}", res.code()));
            auto dir = awer::Recorder::internalDir();
            std::error_code ec;
            fs::create_directories(dir, ec);
            auto zip = dir / "ffmpeg-libs.zip";
            if (!res.into(zip)) return fail("cannot save zip");
            if (!file::Unzip::intoDir(zip, dir, true)) return fail("cannot unzip");
            if (!fs::exists(dir / "libffmpegkit.so", ec)) return fail("no libffmpegkit.so in zip");
            busy = false;
            Notification::create("FFmpeg downloaded!", NotificationIcon::Success)->show();
        });
    }
}
class AwerPopup : public FLAlertLayer {
protected:
    static constexpr int kPageCount = 5;

    CCLabelBMFont* m_actionsLabel = nullptr;
    CCLabelBMFont* m_packLabel = nullptr;
    CCLabelBMFont* m_volLabel = nullptr;
    CCLabelBMFont* m_pitchLabel = nullptr;
    CCLabelBMFont* m_tpsLabel = nullptr;
    CCLabelBMFont* m_rightTitleLabel = nullptr;
    CCLabelBMFont* m_pageDotsLabel = nullptr;
    TextInput* m_nameInput = nullptr;

    CCMenuItemToggler* m_recToggler = nullptr;
    CCMenuItemToggler* m_playToggler = nullptr;
    CCMenuItemToggler* m_cbEnableToggler = nullptr;

    CCNode* m_pageNodes[kPageCount] = {nullptr, nullptr, nullptr, nullptr};
    CCMenu* m_pageMenus[kPageCount] = {nullptr, nullptr, nullptr, nullptr};

    CCMenuItemToggler* m_ignoreInpToggler = nullptr;
    CCMenuItemToggler* m_autoSaveToggler = nullptr;
    CCMenuItemToggler* m_cpRelToggler = nullptr;
    CCMenuItemToggler* m_cbOnlyPlayToggler = nullptr;
    CCMenuItemToggler* m_stepperToggler = nullptr;

    CCMenuItemToggler* m_noclipToggler = nullptr;
    CCMenuItemToggler* m_tpsToggler = nullptr;
    TextInput* m_tpsInput = nullptr;
    CCMenuItemToggler* m_speedToggler = nullptr;
    TextInput* m_speedInput = nullptr;
    CCMenuItemToggler* m_speedAudioToggler = nullptr;

    CCMenuItemToggler* m_renderToggler = nullptr;
    CCMenuItemToggler* m_audioToggler = nullptr;
    CCMenuItemToggler* m_autoResToggler = nullptr;
    CCLabelBMFont* m_renderStatusLabel = nullptr;

    CCMenuItemToggler* m_acEnableToggler = nullptr;
    TextInput* m_acHoldInput = nullptr;
    TextInput* m_acRelInput = nullptr;
    CCLabelBMFont* m_acTargetLabel = nullptr;
    CCMenuItemToggler* m_layoutToggler = nullptr;

    CCMenuItemToggler* createXdCheckbox(CCMenu* targetMenu, CCPoint pos, SEL_MenuHandler cb, bool initial) {
        auto offSpr = CCSprite::createWithSpriteFrameName("GJ_checkOff_001.png");
        auto onSpr = CCSprite::createWithSpriteFrameName("GJ_checkOn_001.png");
        offSpr->setScale(0.72f);
        onSpr->setScale(0.72f);
        auto tog = CCMenuItemToggler::create(offSpr, onSpr, this, cb);
        tog->setPosition(pos);
        tog->toggle(initial);
        targetMenu->addChild(tog);
        return tog;
    }

    CCLabelBMFont* addLabel(CCNode* parent, const char* text, const char* font, float scale, CCPoint pos, ccColor3B color = {255, 255, 255}) {
        auto lbl = CCLabelBMFont::create(text, font);
        lbl->setScale(scale);
        lbl->setPosition(pos);
        lbl->setColor(color);
        parent->addChild(lbl, 5);
        return lbl;
    }

    bool init() override {
        if (!FLAlertLayer::init(160)) return false;

        auto winSize = CCDirector::sharedDirector()->getWinSize();
        float cx = winSize.width / 2.f;
        float cy = winSize.height / 2.f;

        float totalW = 440.f;
        float totalH = 265.f;
        float leftX = cx - 108.f;
        float rightX = cx + 108.f;

        auto outerBg = cocos2d::extension::CCScale9Sprite::create("GJ_square01.png");
        outerBg->setContentSize({totalW, totalH});
        outerBg->setPosition({cx, cy});
        outerBg->setOpacity(235);
        m_mainLayer->addChild(outerBg, 1);

        auto tint = CCLayerColor::create({28, 36, 92, 185}, totalW - 12.f, totalH - 12.f);
        tint->setPosition({cx - (totalW - 12.f) / 2.f, cy - (totalH - 12.f) / 2.f});
        m_mainLayer->addChild(tint, 2);

        auto divider = CCLayerColor::create({120, 140, 220, 140}, 2.f, totalH - 22.f);
        divider->setPosition({cx - 1.f, cy - (totalH - 22.f) / 2.f});
        m_mainLayer->addChild(divider, 3);

        auto macroBox = cocos2d::extension::CCScale9Sprite::create("square02_001.png");
        macroBox->setContentSize({202.f, 122.f});
        macroBox->setPosition({leftX, cy + 56.f});
        macroBox->setOpacity(75);
        m_mainLayer->addChild(macroBox, 3);

        auto clickBox = cocos2d::extension::CCScale9Sprite::create("square02_001.png");
        clickBox->setContentSize({202.f, 130.f});
        clickBox->setPosition({leftX, cy - 66.f});
        clickBox->setOpacity(75);
        m_mainLayer->addChild(clickBox, 3);

        auto rightBox = cocos2d::extension::CCScale9Sprite::create("square02_001.png");
        rightBox->setContentSize({202.f, 236.f});
        rightBox->setPosition({rightX, cy - 5.f});
        rightBox->setOpacity(75);
        m_mainLayer->addChild(rightBox, 3);

        m_buttonMenu = CCMenu::create();
        m_buttonMenu->setPosition({0.f, 0.f});
        m_mainLayer->addChild(m_buttonMenu, 10);

        auto closeSpr = CCSprite::createWithSpriteFrameName("GJ_closeBtn_001.png");
        closeSpr->setScale(0.8f);
        auto closeBtn = CCMenuItemSpriteExtra::create(closeSpr, this, menu_selector(AwerPopup::onClose));
        closeBtn->setPosition({cx - totalW / 2.f + 4.f, cy + totalH / 2.f - 4.f});
        m_buttonMenu->addChild(closeBtn);
        addLabel(m_mainLayer, "Macro", "goldFont.fnt", 0.58f, {leftX, cy + 105.f}, {255, 130, 80});
        m_actionsLabel = addLabel(m_mainLayer, "Actions: 0", "chatFont.fnt", 0.65f, {leftX - 65.f, cy + 104.f}, {200, 210, 255});

        m_recToggler = createXdCheckbox(m_buttonMenu, {leftX - 45.f, cy + 78.f}, menu_selector(AwerPopup::onToggleRecord), g_bot.mode == BotMode::Record);
        addLabel(m_mainLayer, "Record", "chatFont.fnt", 0.65f, {leftX - 45.f, cy + 58.f});

        m_playToggler = createXdCheckbox(m_buttonMenu, {leftX + 45.f, cy + 78.f}, menu_selector(AwerPopup::onTogglePlay), g_bot.mode == BotMode::Playback);
        addLabel(m_mainLayer, "Play", "chatFont.fnt", 0.65f, {leftX + 45.f, cy + 58.f});

        auto makeSmallBtn = [&](CCMenu* targetMenu, const char* text, CCPoint pos, SEL_MenuHandler cb) {
            auto spr = ButtonSprite::create(text, "goldFont.fnt", "GJ_button_04.png", 0.65f);
            spr->setScale(0.65f);
            auto btn = CCMenuItemSpriteExtra::create(spr, this, cb);
            btn->setPosition(pos);
            targetMenu->addChild(btn);
        };

        makeSmallBtn(m_buttonMenu, "Save", {leftX - 62.f, cy + 36.f}, menu_selector(AwerPopup::onSave));
        makeSmallBtn(m_buttonMenu, "Load", {leftX, cy + 36.f}, menu_selector(AwerPopup::onLoad));
        makeSmallBtn(m_buttonMenu, "Clear", {leftX + 62.f, cy + 36.f}, menu_selector(AwerPopup::onClear));

        m_nameInput = TextInput::create(180.f, "File name (.awer)");
        m_nameInput->setScale(0.82f);
        m_nameInput->setString(g_bot.customFileName);
        m_nameInput->setCallback([](std::string const& str) { g_bot.customFileName = str; });
        m_nameInput->setPosition({leftX, cy + 10.f});
        m_mainLayer->addChild(m_nameInput, 6);

        addLabel(m_mainLayer, "ClickBot", "goldFont.fnt", 0.56f, {leftX, cy - 20.f}, {255, 130, 80});

        auto prevSpr = CCSprite::createWithSpriteFrameName("edit_leftBtn_001.png");
        prevSpr->setScale(0.8f);
        auto prevBtn = CCMenuItemSpriteExtra::create(prevSpr, this, menu_selector(AwerPopup::onPrevPack));
        prevBtn->setPosition({leftX - 82.f, cy - 46.f});
        m_buttonMenu->addChild(prevBtn);

        m_packLabel = addLabel(m_mainLayer, "No ClickPacks", "bigFont.fnt", 0.34f, {leftX, cy - 46.f});

        auto nextSpr = CCSprite::createWithSpriteFrameName("edit_rightBtn_001.png");
        nextSpr->setScale(0.8f);
        auto nextBtn = CCMenuItemSpriteExtra::create(nextSpr, this, menu_selector(AwerPopup::onNextPack));
        nextBtn->setPosition({leftX + 82.f, cy - 46.f});
        m_buttonMenu->addChild(nextBtn);

        m_cbEnableToggler = createXdCheckbox(m_buttonMenu, {leftX - 65.f, cy - 76.f}, menu_selector(AwerPopup::onToggleClickBot), g_bot.clickBotEnabled);
        addLabel(m_mainLayer, "Enable", "chatFont.fnt", 0.62f, {leftX - 30.f, cy - 76.f});

        auto volMinus = CCMenuItemSpriteExtra::create(CCLabelBMFont::create("-", "goldFont.fnt"), this, menu_selector(AwerPopup::onVolDown));
        volMinus->setScale(0.75f); volMinus->setPosition({leftX + 12.f, cy - 76.f}); m_buttonMenu->addChild(volMinus);
        m_volLabel = addLabel(m_mainLayer, "100%", "chatFont.fnt", 0.62f, {leftX + 44.f, cy - 76.f});
        auto volPlus = CCMenuItemSpriteExtra::create(CCLabelBMFont::create("+", "goldFont.fnt"), this, menu_selector(AwerPopup::onVolUp));
        volPlus->setScale(0.75f); volPlus->setPosition({leftX + 76.f, cy - 76.f}); m_buttonMenu->addChild(volPlus);

        auto pitchMinus = CCMenuItemSpriteExtra::create(CCLabelBMFont::create("-", "goldFont.fnt"), this, menu_selector(AwerPopup::onPitchDown));
        pitchMinus->setScale(.72f); pitchMinus->setPosition({leftX - 55.f, cy - 99.f}); m_buttonMenu->addChild(pitchMinus);
        m_pitchLabel = addLabel(m_mainLayer, "Pitch ±4%", "chatFont.fnt", .55f, {leftX, cy - 99.f});
        auto pitchPlus = CCMenuItemSpriteExtra::create(CCLabelBMFont::create("+", "goldFont.fnt"), this, menu_selector(AwerPopup::onPitchUp));
        pitchPlus->setScale(.72f); pitchPlus->setPosition({leftX + 55.f, cy - 99.f}); m_buttonMenu->addChild(pitchPlus);

        makeSmallBtn(m_buttonMenu, "Rescan", {leftX - 45.f, cy - 121.f}, menu_selector(AwerPopup::onRescan));
        makeSmallBtn(m_buttonMenu, "Test", {leftX + 45.f, cy - 121.f}, menu_selector(AwerPopup::onTestClick));

        m_rightTitleLabel = addLabel(m_mainLayer, "Settings", "goldFont.fnt", 0.56f, {rightX, cy + 100.f}, {255, 130, 80});
        m_pageDotsLabel = addLabel(m_mainLayer, "[1/4]", "chatFont.fnt", 0.6f, {rightX, cy + 83.f}, {160, 180, 255});

        auto prevPageLbl = CCLabelBMFont::create("<", "goldFont.fnt"); prevPageLbl->setScale(0.6f);
        auto prevPageBtn = CCMenuItemSpriteExtra::create(prevPageLbl, this, menu_selector(AwerPopup::onPrevPage));
        prevPageBtn->setPosition({rightX - 78.f, cy + 98.f}); m_buttonMenu->addChild(prevPageBtn);

        auto nextPageLbl = CCLabelBMFont::create(">", "goldFont.fnt"); nextPageLbl->setScale(0.6f);
        auto nextPageBtn = CCMenuItemSpriteExtra::create(nextPageLbl, this, menu_selector(AwerPopup::onNextPage));
        nextPageBtn->setPosition({rightX + 78.f, cy + 98.f}); m_buttonMenu->addChild(nextPageBtn);

        for (int p = 0; p < kPageCount; ++p) {
            m_pageNodes[p] = CCNode::create();
            m_mainLayer->addChild(m_pageNodes[p], 6);
            m_pageMenus[p] = CCMenu::create();
            m_pageMenus[p]->setPosition({0.f, 0.f});
            m_pageNodes[p]->addChild(m_pageMenus[p], 10);
        }

        auto addRowToPage = [&](int p, const char* name, float yPos, SEL_MenuHandler cb, bool initial) {
            auto lbl = CCLabelBMFont::create(name, "chatFont.fnt");
            lbl->setScale(0.64f); lbl->setAnchorPoint({0.f, 0.5f}); lbl->setPosition({rightX - 88.f, yPos});
            m_pageNodes[p]->addChild(lbl, 5);
            return createXdCheckbox(m_pageMenus[p], {rightX + 74.f, yPos}, cb, initial);
        };

        m_ignoreInpToggler = addRowToPage(0, "Ignore Inputs", cy + 56.f, menu_selector(AwerPopup::onToggleIgnoreInputs), g_bot.ignoreInputs);
        m_autoSaveToggler = addRowToPage(0, "Auto-Save on Win", cy + 28.f, menu_selector(AwerPopup::onToggleAutoSave), g_bot.autoSaveOnComplete);
        m_cpRelToggler = addRowToPage(0, "CP Auto-Release", cy + 0.f, menu_selector(AwerPopup::onToggleCpRelease), g_bot.autoReleaseOnCheckpoint);
        m_cbOnlyPlayToggler = addRowToPage(0, "ClickBot Play Only", cy - 28.f, menu_selector(AwerPopup::onToggleCbOnlyPlay), g_bot.clickBotOnlyInPlayback);
        m_stepperToggler = addRowToPage(0, "Frame Stepper", cy - 56.f, menu_selector(AwerPopup::onToggleFrameStepper), g_bot.frameStepper.enabled());

        auto infoBg = cocos2d::extension::CCScale9Sprite::create("square02_001.png");
        infoBg->setContentSize({180.f, 22.f}); infoBg->setPosition({rightX, cy - 82.f}); infoBg->setOpacity(90);
        m_pageNodes[0]->addChild(infoBg, 4);
        m_tpsLabel = addLabel(m_pageNodes[0], "Tick: 0 | CPs: 0", "chatFont.fnt", 0.58f, {rightX, cy - 82.f}, {190, 220, 255});

        makeSmallBtn(m_pageMenus[0], "Reset Ticks", {rightX - 48.f, cy - 108.f}, menu_selector(AwerPopup::onResetTicks));
        makeSmallBtn(m_pageMenus[0], "Parsers", {rightX + 48.f, cy - 108.f}, menu_selector(AwerPopup::onParsersInfo));
        m_noclipToggler = addRowToPage(1, "Noclip", cy + 60.f, menu_selector(AwerPopup::onToggleNoclip), g_bot.noclipEnabled);

        m_tpsToggler = addRowToPage(1, "TPS Bypass", cy + 34.f, menu_selector(AwerPopup::onToggleTpsBypass), g_bot.tpsBypassEnabled);
        m_tpsInput = TextInput::create(165.f, "TPS (e.g. 240, 1000)");
        m_tpsInput->setScale(0.75f);
        m_tpsInput->setFilter("0123456789");
        m_tpsInput->setString(fmt::format("{}", g_bot.targetTps));
        m_tpsInput->setCallback([](std::string const& str) {
            if (str.empty()) return;
            try {
                unsigned long val = std::stoul(str);
                if (val >= 1) g_bot.targetTps = static_cast<uint32_t>(std::min<unsigned long>(val, 1000000));
            } catch (...) {}
        });
        m_tpsInput->setPosition({rightX, cy + 10.f});
        m_pageNodes[1]->addChild(m_tpsInput, 6);

        m_speedToggler = addRowToPage(1, "SpeedHack", cy - 18.f, menu_selector(AwerPopup::onToggleSpeedHack), g_bot.speedHackEnabled);
        m_speedInput = TextInput::create(165.f, "Speed (e.g. 0.5, 2.5)");
        m_speedInput->setScale(0.75f);
        m_speedInput->setFilter("0123456789.");
        m_speedInput->setString(fmt::format("{:.2f}", g_bot.speedMultiplier));
        m_speedInput->setCallback([](std::string const& str) {
            if (str.empty()) return;
            try {
                float val = std::stof(str);
                if (val > 0.001f) {
                    g_bot.speedMultiplier = val;
                    g_bot.syncAudioPitch();
                }
            } catch (...) {}
        });
        m_speedInput->setPosition({rightX, cy - 42.f});
        m_pageNodes[1]->addChild(m_speedInput, 6);

        m_speedAudioToggler = addRowToPage(1, "SpeedHack Audio", cy - 70.f, menu_selector(AwerPopup::onToggleSpeedHackAudio), g_bot.speedHackAudio);
        makeSmallBtn(m_pageMenus[1], "Reset Hacks", {rightX, cy - 102.f}, menu_selector(AwerPopup::onResetHacks));

        m_renderToggler = addRowToPage(2, "Render Video", cy + 60.f, menu_selector(AwerPopup::onToggleRender), g_bot.isRendering || g_bot.videoArmed);
        m_autoResToggler = addRowToPage(2, "Auto (2K)", cy + 36.f, menu_selector(AwerPopup::onToggleAutoRes), g_bot.renderAuto);
        m_audioToggler = addRowToPage(2, "Record Audio", cy + 12.f, menu_selector(AwerPopup::onToggleAudio), g_bot.audio.active() || g_bot.audioArmed);

        // свои ширина, высота и FPS
        auto addNumber = [&](const char* hint, int value, float x, std::function<void(int)> apply) {
            auto input = TextInput::create(90.f, hint);
            input->setScale(0.65f);
            input->setFilter("0123456789");
            if (value > 0) input->setString(fmt::format("{}", value));
            input->setCallback([apply](std::string const& str) {
                int number = 0;
                for (char c : str) {
                    if (c >= '0' && c <= '9') number = std::min(number * 10 + (c - '0'), 100000);
                }
                apply(number);
                g_bot.saveConfig();
            });
            input->setPosition({x, cy - 14.f});
            m_pageNodes[2]->addChild(input, 6);
        };
        addNumber("Width", g_bot.renderWidth, rightX - 62.f, [](int v) { g_bot.renderWidth = v; });
        addNumber("Height", g_bot.renderHeight, rightX, [](int v) { g_bot.renderHeight = v; });
        addNumber("FPS", g_bot.renderFps, rightX + 62.f, [](int v) { g_bot.renderFps = v > 0 ? std::min(v, 240) : 60; });

        auto rInfoBg = cocos2d::extension::CCScale9Sprite::create("square02_001.png");
        rInfoBg->setContentSize({182.f, 38.f}); rInfoBg->setPosition({rightX, cy - 44.f}); rInfoBg->setOpacity(90);
        m_pageNodes[2]->addChild(rInfoBg, 4);
        m_renderStatusLabel = addLabel(m_pageNodes[2], "Out: Renders-AwerBot\n720p 60fps MP4", "chatFont.fnt", 0.56f, {rightX, cy - 44.f}, {190, 220, 255});

        makeSmallBtn(m_pageMenus[2], "Check FFmpeg", {rightX, cy - 78.f}, menu_selector(AwerPopup::onCheckFfmpeg));
        makeSmallBtn(m_pageMenus[2], "Download FFmpeg", {rightX, cy - 107.f}, menu_selector(AwerPopup::onDownloadFfmpeg));

        m_acEnableToggler = addRowToPage(3, "AutoClicker", cy + 60.f, menu_selector(AwerPopup::onToggleAutoClick), g_bot.autoClickEnabled);

        auto holdLbl = CCLabelBMFont::create("Hold (0-50s):", "chatFont.fnt");
        holdLbl->setScale(0.58f); holdLbl->setAnchorPoint({0.f, 0.5f}); holdLbl->setPosition({rightX - 88.f, cy + 32.f});
        m_pageNodes[3]->addChild(holdLbl, 5);

        m_acHoldInput = TextInput::create(95.f, "0.05");
        m_acHoldInput->setScale(0.72f); m_acHoldInput->setFilter("0123456789.");
        m_acHoldInput->setString(fmt::format("{:.2f}", g_bot.autoClickHoldSec));
        m_acHoldInput->setCallback([](std::string const& str) {
            if (str.empty()) return;
            try { g_bot.autoClickHoldSec = std::clamp(std::stod(str), 0.0, 50.0); } catch (...) {}
        });
        m_acHoldInput->setPosition({rightX + 52.f, cy + 32.f});
        m_pageNodes[3]->addChild(m_acHoldInput, 6);

        auto relLbl = CCLabelBMFont::create("Rel (0-50s):", "chatFont.fnt");
        relLbl->setScale(0.58f); relLbl->setAnchorPoint({0.f, 0.5f}); relLbl->setPosition({rightX - 88.f, cy + 4.f});
        m_pageNodes[3]->addChild(relLbl, 5);

        m_acRelInput = TextInput::create(95.f, "0.05");
        m_acRelInput->setScale(0.72f); m_acRelInput->setFilter("0123456789.");
        m_acRelInput->setString(fmt::format("{:.2f}", g_bot.autoClickReleaseSec));
        m_acRelInput->setCallback([](std::string const& str) {
            if (str.empty()) return;
            try { g_bot.autoClickReleaseSec = std::clamp(std::stod(str), 0.0, 50.0); } catch (...) {}
        });
        m_acRelInput->setPosition({rightX + 52.f, cy + 4.f});
        m_pageNodes[3]->addChild(m_acRelInput, 6);

        auto targetTitle = CCLabelBMFont::create("Target:", "chatFont.fnt");
        targetTitle->setScale(0.6f); targetTitle->setAnchorPoint({0.f, 0.5f}); targetTitle->setPosition({rightX - 88.f, cy - 28.f});
        m_pageNodes[3]->addChild(targetTitle, 5);

        auto prevTgt = CCMenuItemSpriteExtra::create(CCLabelBMFont::create("<", "goldFont.fnt"), this, menu_selector(AwerPopup::onPrevAcTarget));
        prevTgt->setScale(0.72f); prevTgt->setPosition({rightX + 4.f, cy - 28.f}); m_pageMenus[3]->addChild(prevTgt);

        m_acTargetLabel = addLabel(m_pageNodes[3], "P1", "goldFont.fnt", 0.45f, {rightX + 42.f, cy - 28.f}, {160, 255, 190});

        auto nextTgt = CCMenuItemSpriteExtra::create(CCLabelBMFont::create(">", "goldFont.fnt"), this, menu_selector(AwerPopup::onNextAcTarget));
        nextTgt->setScale(0.72f); nextTgt->setPosition({rightX + 80.f, cy - 28.f}); m_pageMenus[3]->addChild(nextTgt);

        auto cpsInput = TextInput::create(165.f, "CPS 1-100000");
        cpsInput->setScale(0.72f); cpsInput->setFilter("0123456789");
        if (g_bot.autoClickCps > 0) cpsInput->setString(fmt::format("{}", g_bot.autoClickCps));
        cpsInput->setCallback([](std::string const& str) {
            long value = 0;
            for (char c : str) {
                if (c >= '0' && c <= '9') value = std::min(value * 10 + (c - '0'), 100000L);
            }
            g_bot.autoClickCps = static_cast<int>(value);
            g_bot.autoClickAcc = 0.0;
            g_bot.saveConfig();
        });
        cpsInput->setPosition({rightX, cy - 62.f});
        m_pageNodes[3]->addChild(cpsInput, 6);

        addLabel(m_pageNodes[3], "CPS empty = use Hold/Rel", "chatFont.fnt", 0.52f, {rightX, cy - 92.f}, {180, 205, 255});

        m_layoutToggler = addRowToPage(4, "Layout Mode", cy + 60.f, menu_selector(AwerPopup::onToggleLayout), g_bot.layoutMode);
        addLabel(m_pageNodes[4], "Hides decoration.\nRe-enter the level\nto apply.", "chatFont.fnt", 0.56f, {rightX, cy + 10.f}, {180, 205, 255});

        this->setTouchEnabled(true);
        this->setKeypadEnabled(true);
        refreshUI();
        return true;
    }
    void onClose(CCObject*) {
        this->keyBackClicked();
    }

    void refreshUI() {
        applyUI();
        queueInMainThread([self = Ref<AwerPopup>(this)] { self->applyUI(); });
    }

    void applyUI() {
        m_actionsLabel->setString(fmt::format("Actions: {}", g_bot.actions.size()).c_str());
        m_tpsLabel->setString(fmt::format("Tick: {} | CPs: {}", g_bot.currentFrame, g_bot.checkpoints.size()).c_str());
        m_volLabel->setString(fmt::format("{}%", static_cast<int>(g_bot.clickVolume * 100.f)).c_str());
        if (m_pitchLabel) m_pitchLabel->setString(fmt::format("Pitch ±{}%", static_cast<int>(g_bot.pitchRandomness * 100.f)).c_str());

        if (m_nameInput) m_nameInput->setString(g_bot.customFileName);
        if (m_recToggler) m_recToggler->toggle(g_bot.mode == BotMode::Record);
        if (m_playToggler) m_playToggler->toggle(g_bot.mode == BotMode::Playback);
        if (m_cbEnableToggler) m_cbEnableToggler->toggle(g_bot.clickBotEnabled);

        for (int p = 0; p < kPageCount; ++p) {
            if (m_pageNodes[p]) m_pageNodes[p]->setVisible(p == g_bot.settingsPage);
        }

        if (g_bot.settingsPage == 0) m_rightTitleLabel->setString("Settings");
        else if (g_bot.settingsPage == 1) m_rightTitleLabel->setString("Hacks");
        else if (g_bot.settingsPage == 2) m_rightTitleLabel->setString("Render (FFmpeg)");
        else if (g_bot.settingsPage == 3) m_rightTitleLabel->setString("AutoClicker");
        else m_rightTitleLabel->setString("Layout");
        m_pageDotsLabel->setString(fmt::format("[{}/{}]", g_bot.settingsPage + 1, kPageCount).c_str());

        if (m_ignoreInpToggler) m_ignoreInpToggler->toggle(g_bot.ignoreInputs);
        if (m_autoSaveToggler) m_autoSaveToggler->toggle(g_bot.autoSaveOnComplete);
        if (m_cpRelToggler) m_cpRelToggler->toggle(g_bot.autoReleaseOnCheckpoint);
        if (m_cbOnlyPlayToggler) m_cbOnlyPlayToggler->toggle(g_bot.clickBotOnlyInPlayback);
        if (m_stepperToggler) m_stepperToggler->toggle(g_bot.frameStepper.enabled());

        if (m_noclipToggler) m_noclipToggler->toggle(g_bot.noclipEnabled);
        if (m_tpsToggler) m_tpsToggler->toggle(g_bot.tpsBypassEnabled);
        if (m_tpsInput) m_tpsInput->setString(fmt::format("{}", g_bot.targetTps));
        if (m_speedToggler) m_speedToggler->toggle(g_bot.speedHackEnabled);
        if (m_speedAudioToggler) m_speedAudioToggler->toggle(g_bot.speedHackAudio);

        if (m_renderToggler) m_renderToggler->toggle(g_bot.isRendering || g_bot.videoArmed);
        if (m_audioToggler) m_audioToggler->toggle(g_bot.audio.active() || g_bot.audioArmed);
        if (m_autoResToggler) m_autoResToggler->toggle(g_bot.renderAuto);
        if (m_renderStatusLabel) {
            if (g_bot.isRendering) {
                m_renderStatusLabel->setString(fmt::format("RECORDING MP4\nFrames: {}", g_bot.renderedFrames).c_str());
            } else {
                m_renderStatusLabel->setString(fmt::format("Out: Renders-AwerBot\n{} MP4", g_bot.renderAuto ? "Auto 2K" : "W x H + FPS").c_str());
            }
        }

        if (m_acEnableToggler) m_acEnableToggler->toggle(g_bot.autoClickEnabled);
        if (m_layoutToggler) m_layoutToggler->toggle(g_bot.layoutMode);
        if (m_acTargetLabel) {
            const char* tgt = g_bot.autoClickTarget == 0 ? "P1" : (g_bot.autoClickTarget == 1 ? "P2" : "P1+P2");
            m_acTargetLabel->setString(tgt);
        }

        g_bot.saveConfig();
        if (g_bot.clickPacks.empty() || g_bot.selectedPackIndex < 0) {
            m_packLabel->setString("No ClickPacks");
        } else {
            const auto& p = g_bot.clickPacks[g_bot.selectedPackIndex];
            m_packLabel->setString(fmt::format("{} ({}/{})", p.name, p.p1Press.size(), p.p1Release.size()).c_str());
        }
    }

    void onPrevPage(CCObject*) { g_bot.settingsPage = (g_bot.settingsPage + kPageCount - 1) % kPageCount; refreshUI(); }
    void onNextPage(CCObject*) { g_bot.settingsPage = (g_bot.settingsPage + 1) % kPageCount; refreshUI(); }

    void onToggleRecord(CCObject*) {
        auto pl = PlayLayer::get();
        if (g_bot.mode == BotMode::Record) {
            g_bot.mode = BotMode::Disabled;
        } else {
            g_bot.mode = BotMode::Record;
            if (!pl || !pl->m_isPracticeMode) g_bot.resetRuntimeState(true);
            g_bot.needsRestart = true;
            Notification::create("AwerBot: RECORD", NotificationIcon::Info)->show();
        }
        refreshUI();
    }

    void onTogglePlay(CCObject*) {
        auto pl = PlayLayer::get();
        if (g_bot.mode == BotMode::Playback) {
            g_bot.mode = BotMode::Disabled;
        } else {
            if (g_bot.mode == BotMode::Record && pl) g_bot.saveMacro(pl->m_level, ".awer");
            g_bot.mode = BotMode::Playback;
            g_bot.replayIndex = 0;
            g_bot.needsRestart = true;
            Notification::create("AwerBot: PLAY", NotificationIcon::Success)->show();
        }
        refreshUI();
    }

    void onToggleIgnoreInputs(CCObject*) { g_bot.ignoreInputs = !g_bot.ignoreInputs; refreshUI(); }
    void onToggleAutoSave(CCObject*) { g_bot.autoSaveOnComplete = !g_bot.autoSaveOnComplete; refreshUI(); }
    void onToggleCpRelease(CCObject*) { g_bot.autoReleaseOnCheckpoint = !g_bot.autoReleaseOnCheckpoint; refreshUI(); }
    void onToggleClickBot(CCObject*) { g_bot.clickBotEnabled = !g_bot.clickBotEnabled; refreshUI(); }
    void onToggleCbOnlyPlay(CCObject*) { g_bot.clickBotOnlyInPlayback = !g_bot.clickBotOnlyInPlayback; refreshUI(); }

    void onToggleFrameStepper(CCObject*) {
        bool next = !g_bot.frameStepper.enabled();
        g_bot.frameStepper.enable(next);
        g_bot.stepperFastForward = false;
        Notification::create(next ? "Frame Stepper ON (level paused)" : "Frame Stepper OFF", NotificationIcon::Info)->show();
        refreshUI();
    }

    void onToggleNoclip(CCObject*) { g_bot.noclipEnabled = !g_bot.noclipEnabled; refreshUI(); }
    void onToggleTpsBypass(CCObject*) { g_bot.tpsBypassEnabled = !g_bot.tpsBypassEnabled; refreshUI(); }
    void onToggleSpeedHack(CCObject*) { g_bot.speedHackEnabled = !g_bot.speedHackEnabled; g_bot.syncAudioPitch(); refreshUI(); }
    void onToggleSpeedHackAudio(CCObject*) { g_bot.speedHackAudio = !g_bot.speedHackAudio; g_bot.syncAudioPitch(); refreshUI(); }
    void onToggleLayout(CCObject*) {
        g_bot.layoutMode = !g_bot.layoutMode;
        Notification::create("Re-enter the level to apply", NotificationIcon::Info)->show();
        refreshUI();
    }

    void onToggleAutoClick(CCObject*) {
        g_bot.autoClickEnabled = !g_bot.autoClickEnabled;
        g_bot.autoClickTimer = 0.0;
        if (!g_bot.autoClickEnabled && g_bot.autoClickStateDown) {
            if (auto pl = PlayLayer::get()) {
                g_bot.isBotInjecting = true;
                if (g_bot.autoClickTarget == 0 || g_bot.autoClickTarget == 2) pl->handleButton(false, 1, true);
                if (g_bot.autoClickTarget == 1 || g_bot.autoClickTarget == 2) pl->handleButton(false, 1, false);
                g_bot.isBotInjecting = false;
            }
            g_bot.autoClickStateDown = false;
        }
        refreshUI();
    }

    void onPrevAcTarget(CCObject*) { g_bot.autoClickTarget = (g_bot.autoClickTarget + 2) % 3; refreshUI(); }
    void onNextAcTarget(CCObject*) { g_bot.autoClickTarget = (g_bot.autoClickTarget + 1) % 3; refreshUI(); }

    void onResetHacks(CCObject*) {
        g_bot.noclipEnabled = false;
        g_bot.tpsBypassEnabled = false;
        g_bot.targetTps = 240;
        g_bot.speedHackEnabled = false;
        g_bot.speedMultiplier = 1.0f;
        g_bot.speedHackAudio = true;
        g_bot.syncAudioPitch();
        if (m_tpsInput) m_tpsInput->setString("240");
        if (m_speedInput) m_speedInput->setString("1.00");
        Notification::create("Hacks reset to default", NotificationIcon::Info)->show();
        refreshUI();
    }

    void onToggleRender(CCObject*) {
        if (g_bot.isRendering) g_bot.stopRender(true);
        else if (g_bot.videoArmed) g_bot.videoArmed = false;
        else if (!PlayLayer::get()) Notification::create("Enter a level to render!", NotificationIcon::Warning)->show();
        else {
            g_bot.videoArmed = true;
            g_bot.audioArmed = false;
            Notification::create("Press Restart to start video", NotificationIcon::Info)->show();
        }
        refreshUI();
    }

    void onToggleAudio(CCObject*) {
        if (g_bot.audio.active()) g_bot.finishAudio();
        else if (g_bot.audioArmed) g_bot.audioArmed = false;
        else if (!PlayLayer::get() || g_bot.lastVideoPath.empty() || g_bot.isRendering) Notification::create("Render the video first!", NotificationIcon::Warning)->show();
        else {
            g_bot.audioArmed = true;
            g_bot.videoArmed = false;
            g_bot.speedHackEnabled = false;
            g_bot.syncAudioPitch();
            if (!g_bot.actions.empty()) g_bot.mode = BotMode::Playback;
            Notification::create("Press Restart to record audio", NotificationIcon::Info)->show();
        }
        refreshUI();
    }

    void onToggleAutoRes(CCObject*) { g_bot.renderAuto = !g_bot.renderAuto; g_bot.saveConfig(); refreshUI(); }
    void onDownloadFfmpeg(CCObject*) { ffdl::start(); }

    void onCheckFfmpeg(CCObject*) {
        std::string error;
        if (g_bot.recorder.load(error)) Notification::create("FFmpeg ready!", NotificationIcon::Success)->show();
        else {
            log::error("FFmpeg load: {}", error);
            Notification::create("FFmpeg: " + error, NotificationIcon::Error)->show();
        }
    }

    void onResetTicks(CCObject*) {
        g_bot.resetRuntimeState(false);
        Notification::create("Ticks & CPs reset", NotificationIcon::Info)->show();
        refreshUI();
    }

    void onParsersInfo(CCObject*) {
        std::string list;
        for (const auto& p : awer::ParserRegistry::get().all()) {
            if (!list.empty()) list += ", ";
            list += p->extension();
        }
        Notification::create(fmt::format("Active parsers: {}", list), NotificationIcon::Info)->show();
    }

    void onSave(CCObject*) {
        auto pl = PlayLayer::get();
        if (pl && g_bot.saveMacro(pl->m_level, ".awer")) Notification::create("Saved .awer!", NotificationIcon::Success)->show();
        else Notification::create("Save failed", NotificationIcon::Error)->show();
        refreshUI();
    }

    void onLoad(CCObject*) {
        this->retain();
        if (auto selector = MacroSelectPopup::create([this]() {
            this->refreshUI();
            this->release();
        })) selector->show();
        else this->release();
    }

    void onClear(CCObject*) {
        g_bot.resetRuntimeState(true);
        Notification::create("Macro cleared", NotificationIcon::Info)->show();
        refreshUI();
    }

    void onPrevPack(CCObject*) {
        if (!g_bot.clickPacks.empty()) {
            g_bot.selectedPackIndex = (g_bot.selectedPackIndex - 1 + static_cast<int>(g_bot.clickPacks.size())) % static_cast<int>(g_bot.clickPacks.size());
            g_bot.playClickSound(true, true);
        }
        refreshUI();
    }

    void onNextPack(CCObject*) {
        if (!g_bot.clickPacks.empty()) {
            g_bot.selectedPackIndex = (g_bot.selectedPackIndex + 1) % static_cast<int>(g_bot.clickPacks.size());
            g_bot.playClickSound(true, true);
        }
        refreshUI();
    }

    void onTestClick(CCObject*) { g_bot.playClickSound(true, true); }
    void onVolDown(CCObject*) { g_bot.clickVolume = std::max(0.0f, g_bot.clickVolume - 0.1f); refreshUI(); }
    void onVolUp(CCObject*) { g_bot.clickVolume = std::min(2.0f, g_bot.clickVolume + 0.1f); refreshUI(); }
    void onPitchDown(CCObject*) { g_bot.pitchRandomness = std::max(0.0f, g_bot.pitchRandomness - 0.01f); refreshUI(); }
    void onPitchUp(CCObject*) { g_bot.pitchRandomness = std::min(0.25f, g_bot.pitchRandomness + 0.01f); refreshUI(); }

    void onRescan(CCObject*) {
        g_bot.scanClickPacks();
        Notification::create(fmt::format("Found {} clickpacks", g_bot.clickPacks.size()), NotificationIcon::Info)->show();
        refreshUI();
    }

public:
    static AwerPopup* create() {
        auto ret = new AwerPopup();
        if (ret && ret->init()) { ret->autorelease(); return ret; }
        CC_SAFE_DELETE(ret);
        return nullptr;
    }
};

$on_mod(Loaded) {
    g_bot.scanClickPacks();
    g_bot.loadConfig();
}

$on_mod(DataSaved) {
    g_bot.saveConfig();
}

class $modify(BotAudioEngine, FMODAudioEngine) {
    void update(float dt) {
        if (!g_bot.inlineAudio) {
            FMODAudioEngine::update(dt);
            return;
        }
        // ровно столько звука, сколько уже отрендерено видео
        uint64_t target = static_cast<uint64_t>(g_bot.renderedFrames) * g_bot.audio.rate / g_bot.renderFps;
        if (g_bot.audio.samples >= target) return;
        FMODAudioEngine::update(dt);
        for (int i = 0; i < 64 && g_bot.audio.samples < target; ++i) {
            m_system->update();
        }
    }
};

class $modify(BotScheduler, CCScheduler) {
    void update(float dt) {
        if (g_bot.audio.active() && !g_bot.inlineAudio) {
            std::this_thread::sleep_for(std::chrono::milliseconds(28));
        }
        if (g_bot.isRendering) {
            dt = 1.0f / static_cast<float>(g_bot.renderFps);
        } else if (g_bot.speedHackEnabled && g_bot.speedMultiplier > 0.001f) {
            dt *= g_bot.speedMultiplier;
        }
        // Сохраняем длительность именно кадра расписания до игровых update-callbacks.
        // TPS Bypass использует её для расчёта количества физических тиков.
        g_bot.tpsFrameDelta = static_cast<double>(dt);
        CCScheduler::update(dt);
    }
};
class $modify(BotGameLayer, GJBaseGameLayer) {
    void update(float dt) {
        if (g_bot.frameStepper.enabled()) {
            if (g_bot.stepperFastForward) {
                g_bot.stepperFastForward = false;
                for (int i = 0; i < 4; ++i) {
                    GJBaseGameLayer::update(1.0f / 240.0f);
                }
                return;
            }
            if (!g_bot.frameStepper.consumeTick()) {
                return;
            }
            dt = 1.0f / static_cast<float>(g_bot.tpsBypassEnabled && g_bot.targetTps >= 1 ? g_bot.targetTps : 240);
        }

        if (auto pl = PlayLayer::get(); g_bot.autoClickEnabled && g_bot.autoClickCps <= 0 && pl && !pl->m_isPaused) {
            double holdDur = std::clamp(g_bot.autoClickHoldSec, 0.0, 50.0);
            double relDur = std::clamp(g_bot.autoClickReleaseSec, 0.0, 50.0);
            if (holdDur + relDur > 0.0) {
                g_bot.autoClickTimer += static_cast<double>(dt);
                double limit = g_bot.autoClickStateDown ? holdDur : relDur;
                if (g_bot.autoClickTimer >= limit) {
                    g_bot.autoClickTimer = 0.0;
                    g_bot.autoClickStateDown = !g_bot.autoClickStateDown;
                    g_bot.isBotInjecting = true;
                    if (g_bot.autoClickTarget == 0 || g_bot.autoClickTarget == 2) {
                        GJBaseGameLayer::handleButton(g_bot.autoClickStateDown, 1, true);
                    }
                    if (g_bot.autoClickTarget == 1 || g_bot.autoClickTarget == 2) {
                        GJBaseGameLayer::handleButton(g_bot.autoClickStateDown, 1, false);
                    }
                    g_bot.isBotInjecting = false;
                }
            }
        }

        auto pl = PlayLayer::get();
        bool bypass = g_bot.tpsBypassEnabled && g_bot.targetTps != 240 && g_bot.targetTps >= 1 &&
            !g_bot.frameStepper.enabled() && pl && static_cast<GJBaseGameLayer*>(pl) == this;
        // пауза, смерть и задержка после resume идут обычным путём игры
        if (!bypass || pl->m_isPaused || pl->m_hasCompletedLevel || m_resumeTimer > 0 ||
            !m_player1 || m_player1->m_isDead) {
            g_bot.physicsRemainder = 0.0;
            g_bot.tpsClockStarted = false;
            g_bot.tpsFrameDelta = 0.0;
            GJBaseGameLayer::update(dt);
            return;
        }

        double step = 1.0 / static_cast<double>(g_bot.targetTps);
        // Берём монотонное реальное время между внешними вызовами update.
        // Scheduler dt в этой сборке уже ограничен примерно 1/240, поэтому
        // он давал только 2 физических шага при 120 FPS вместо 4 при 480 TPS.
        const double now = std::chrono::duration<double>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        double frameDelta = 0.0;
        if (g_bot.tpsClockStarted) {
            frameDelta = now - g_bot.tpsLastRealTime;
        } else {
            g_bot.tpsClockStarted = true;
        }
        g_bot.tpsLastRealTime = now;
        g_bot.tpsFrameDelta = 0.0;
        if (!std::isfinite(frameDelta) || frameDelta < 0.0) frameDelta = 0.0;
        // Не догоняем бесконечно после долгого зависания/переключения приложения.
        frameDelta = std::min(frameDelta, 1.0 / 15.0);
        g_bot.physicsRemainder += frameDelta;
        int ticks = static_cast<int>(g_bot.physicsRemainder / step);
        // не больше 1/15 секунды за кадр: после фриза лишнее время отбрасываем
        int maxTicks = std::max(1, static_cast<int>(g_bot.targetTps / 15));
        if (ticks > maxTicks) {
            ticks = maxTicks;
            g_bot.physicsRemainder = 0.0;
        } else {
            g_bot.physicsRemainder -= static_cast<double>(ticks) * step;
        }

        if (ticks <= 0) return;

        // Time Warp не трогаем: он только замедляет игрока. Вместо этого каждый тик -
        // отдельный update длиной 1/TPS, игра делает на него один шаг физики
        g_bot.tpsDelta = step;
        g_bot.inTpsStep = true;
        for (int i = 0; i < ticks; ++i) {
            g_bot.diagBaseUpdates++;
            GJBaseGameLayer::update(static_cast<float>(step));
            if (pl->m_isPaused || pl->m_hasCompletedLevel || !m_player1 || m_player1->m_isDead) break;
        }
        g_bot.inTpsStep = false;
    }

    double getModifiedDelta(float dt) {
        double result;
        if (g_bot.inTpsStep) {
            result = g_bot.tpsDelta;
        } else {
            result = GJBaseGameLayer::getModifiedDelta(dt);
        }

        g_bot.diagModifiedCalls++;
        g_bot.diagModifiedInput = dt;
        g_bot.diagModifiedOutput = result;
        return result;
    }

    void handleButton(bool down, int button, bool isPlayer1) {
        if (g_bot.mode == BotMode::Playback && g_bot.ignoreInputs && !g_bot.isBotInjecting) {
            return;
        }

        if (button >= 1 && button <= 3) {
            bool prev = isPlayer1 ? g_bot.p1Holding[button] : g_bot.p2Holding[button];
            if (prev != down) {
                g_bot.playClickSound(down, isPlayer1);
            }

            if (isPlayer1) g_bot.p1Holding[button] = down;
            else g_bot.p2Holding[button] = down;

            if (g_bot.mode == BotMode::Record) {
                if (!g_bot.inPhysicsStep) g_bot.currentFrame = static_cast<decltype(g_bot.currentFrame)>(m_gameState.m_currentProgress) + g_bot.frameOffset;
                g_bot.actions.push_back({
                    g_bot.currentFrame,
                    static_cast<uint8_t>(button),
                    static_cast<uint8_t>(down ? 1 : 0),
                    static_cast<uint8_t>(isPlayer1 ? 0 : 1),
                    0
                });
            }
        }
        GJBaseGameLayer::handleButton(down, button, isPlayer1);
    }

    void processCommands(float dt, bool isHalfTick, bool isLastTick) {
        g_bot.diagProcessCalls++;
        if (isHalfTick) g_bot.diagHalfCalls++;
        g_bot.currentFrame = static_cast<decltype(g_bot.currentFrame)>(m_gameState.m_currentProgress) + g_bot.frameOffset;

        // запоминаем путь при записи и ищем первое расхождение при повторе
        if (!isHalfTick && m_player1 && !m_player1->m_isDead && PlayLayer::get()) {
            auto pos = m_player1->getPosition();
            if (g_bot.mode == BotMode::Record) {
                g_bot.trace[g_bot.currentFrame] = pos;
            } else if (g_bot.mode == BotMode::Playback && !g_bot.needsRestart && !g_bot.desyncReported) {
                auto it = g_bot.trace.find(g_bot.currentFrame);
                if (it != g_bot.trace.end() && ccpDistance(it->second, pos) > 1.f) {
                    g_bot.desyncReported = true;
                    auto text = fmt::format("DESYNC tick {} ({:.1f}%) x {:.1f} y {:.1f} click {}",
                        g_bot.currentFrame, PlayLayer::get()->getCurrentPercent(),
                        pos.x - it->second.x, pos.y - it->second.y, g_bot.replayIndex);
                    log::warn("{}", text);
                    Notification::create(text, NotificationIcon::Warning, 8.f)->show();
                }
            }
        }

        if (g_bot.mode == BotMode::Playback && !g_bot.needsRestart) {
            while (g_bot.replayIndex < g_bot.actions.size() &&
                   g_bot.actions[g_bot.replayIndex].frame <= g_bot.currentFrame) {
                const auto& act = g_bot.actions[g_bot.replayIndex];
                bool down = act.down != 0;
                bool isP1 = act.player2 == 0;
                g_bot.playClickSound(down, isP1);
                if (act.button >= 1 && act.button <= 3) {
                    if (isP1) g_bot.p1Holding[act.button] = down;
                    else g_bot.p2Holding[act.button] = down;
                }
                g_bot.isBotInjecting = true;
                GJBaseGameLayer::handleButton(down, act.button, isP1);
                g_bot.isBotInjecting = false;
                g_bot.replayIndex++;
            }
        }

        if (!isHalfTick && g_bot.autoClickEnabled && g_bot.autoClickCps > 0 &&
            g_bot.mode != BotMode::Playback && PlayLayer::get()) {
            double tps = g_bot.tpsBypassEnabled ? static_cast<double>(g_bot.targetTps) : 240.0;
            g_bot.autoClickAcc += 2.0 * g_bot.autoClickCps / tps;
            int events = static_cast<int>(g_bot.autoClickAcc);
            g_bot.autoClickAcc -= events;
            events = std::min(events, 100); // защита от зависания: до 50 кликов за тик
            bool slow = 2.0 * g_bot.autoClickCps <= tps;
            for (int i = 0; i < events; ++i) {
                bool down = g_bot.autoClickStateDown = !g_bot.autoClickStateDown;
                for (int player = 0; player < 2; ++player) {
                    if (g_bot.autoClickTarget != 2 && g_bot.autoClickTarget != player) continue;
                    g_bot.isBotInjecting = true;
                    // быстрые клики не пишем в макрос и не озвучиваем, иначе игра встанет
                    if (slow) this->handleButton(down, 1, player == 0);
                    else GJBaseGameLayer::handleButton(down, 1, player == 0);
                    g_bot.isBotInjecting = false;
                }
            }
        }

        // Keep the 480-Hz command cadence, but give each command its real
        // target-TPS delta so simulated time does not run twice as fast.
        float physicsDt = dt;
        if (g_bot.tpsBypassEnabled && g_bot.targetTps > 240 &&
            g_bot.inTpsStep && g_bot.targetTps >= 1) {
            physicsDt = 1.0f / static_cast<float>(g_bot.targetTps);
        }

        if (!isHalfTick) {
            g_bot.diagSteps++;
            g_bot.diagStepDt = physicsDt;
        }
        g_bot.inPhysicsStep = true;
        GJBaseGameLayer::processCommands(physicsDt, isHalfTick, isLastTick);
        g_bot.inPhysicsStep = false;
    }
};
class $modify(BotPlayLayer, PlayLayer) {
    struct Fields {
        CCMenu* overlayMenu = nullptr;
        CCMenu* stepperMenu = nullptr;
    };

    bool init(GJGameLevel* level, bool useReplay, bool dontCreateObjects) {
        if (!PlayLayer::init(level, useReplay, dontCreateObjects)) return false;

        g_bot.resetRuntimeState(false);
        g_bot.syncAudioPitch();
        if (g_bot.autoDetectLevelName && level) {
            g_bot.customFileName = g_bot.sanitizeName(level->m_levelName);
        }
        if (g_bot.loadAwer(level)) {
            Notification::create(fmt::format("Loaded .awer ({} acts)", g_bot.actions.size()), NotificationIcon::Info)->show();
        }

        auto winSize = CCDirector::sharedDirector()->getWinSize();

        auto overlayMenu = CCMenu::create();
        overlayMenu->setPosition({winSize.width - 72.f, winSize.height - 26.f});
        this->addChild(overlayMenu, 999);
        m_fields->overlayMenu = overlayMenu;

        auto abLbl = CCLabelBMFont::create("AB", "goldFont.fnt");
        auto btnSpr = CircleButtonSprite::create(
            abLbl, CircleBaseColor::DarkPurple, CircleBaseSize::Small
        );
        btnSpr->setScale(0.75f);
        auto openBtn = CCMenuItemSpriteExtra::create(btnSpr, this, menu_selector(BotPlayLayer::onOpenPopup));
        overlayMenu->addChild(openBtn);

        auto stepperMenu = CCMenu::create();
        stepperMenu->setPosition({110.f, winSize.height - 34.f});
        stepperMenu->setVisible(g_bot.frameStepper.enabled());
        this->addChild(stepperMenu, 1000);
        m_fields->stepperMenu = stepperMenu;

        auto makeStepBtn = [&](const char* icon, CCPoint pos, ccColor3B color, SEL_MenuHandler cb) {
            auto lbl = CCLabelBMFont::create(icon, "bigFont.fnt");
            lbl->setScale(0.75f);
            lbl->setColor(color);
            auto btn = CCMenuItemSpriteExtra::create(lbl, this, cb);
            btn->setPosition(pos);
            stepperMenu->addChild(btn);
        };

        makeStepBtn("X", {-48.f, 0.f}, {255, 255, 255}, menu_selector(BotPlayLayer::onStepperOff));
        makeStepBtn(">", {0.f, 0.f}, {255, 255, 255}, menu_selector(BotPlayLayer::onStepOnce));
        makeStepBtn(">>", {48.f, 0.f}, {160, 220, 255}, menu_selector(BotPlayLayer::onStepFast));

        g_bot.updateNoise(true);
        this->schedule(schedule_selector(BotPlayLayer::onOverlayTick));
        return true;
    }

    void onOverlayTick(float) {
        // TPS diagnostic file logging is disabled.
        if (g_bot.needsRestart && !m_isPaused) {
            g_bot.needsRestart = false;
            if (!m_isPracticeMode) this->resetLevel();
        }
        if (m_fields->stepperMenu) {
            m_fields->stepperMenu->setVisible(g_bot.frameStepper.enabled() && !m_isPaused);
        }
        if (g_bot.isRendering && !m_isPaused) {
            auto menu = m_fields->overlayMenu;
            auto sMenu = m_fields->stepperMenu;
            if (menu) menu->setVisible(false);
            if (sMenu) sMenu->setVisible(false);
            // после финиша снимаем всю сцену, чтобы окно Level Complete точно попало в кадр
            CCNode* target = this;
            if (g_bot.renderEndFrame) target = CCDirector::sharedDirector()->getRunningScene();
            g_bot.captureFrame(target);
            if (menu) menu->setVisible(true);
            if (sMenu) sMenu->setVisible(g_bot.frameStepper.enabled());
        }
    }

    void onStepperOff(CCObject*) {
        g_bot.frameStepper.enable(false);
        g_bot.stepperFastForward = false;
        if (m_fields->stepperMenu) m_fields->stepperMenu->setVisible(false);
    }

    void onStepOnce(CCObject*) {
        g_bot.frameStepper.step(1);
    }

    void onStepFast(CCObject*) {
        g_bot.stepperFastForward = true;
    }

    void onOpenPopup(CCObject*) {
        if (auto popup = AwerPopup::create()) {
            popup->show();
        }
    }

    void addObject(GameObject* object) {
        if (g_bot.layoutMode && object) {
            auto type = object->m_objectType;
            bool solid = type == GameObjectType::Solid || type == GameObjectType::Slope;
            bool danger = type == GameObjectType::Hazard || type == GameObjectType::AnimatedHazard;
            if (type == GameObjectType::Decoration || (solid && object->m_isNoTouch)) {
                object->m_isHide = true;
            } else if (solid || danger) {
                object->m_isHide = false;   // показываем и скрытые автором блоки
                object->m_hasNoGlow = true;
            }
        }
        PlayLayer::addObject(object);
    }

    void destroyPlayer(PlayerObject* player, GameObject* object) {
        if (g_bot.noclipEnabled) return;
        PlayLayer::destroyPlayer(player, object);
    }

    void storeCheckpoint(CheckpointObject* cp) {
        PlayLayer::storeCheckpoint(cp);
        if (m_isPracticeMode && g_bot.mode != BotMode::Disabled) {
            g_bot.currentFrame = static_cast<decltype(g_bot.currentFrame)>(m_gameState.m_currentProgress) + g_bot.frameOffset;
            g_bot.pushCheckpoint();
            g_bot.checkpoints.back().player1.save(m_player1);
            g_bot.checkpoints.back().player2.save(m_player2);
        }
    }

    void removeCheckpoint(bool first) {
        PlayLayer::removeCheckpoint(first);
        if (m_isPracticeMode && !first) {
            g_bot.popCheckpoint();
        }
    }

    void resetLevel() {
        PlayLayer::resetLevel();
        g_bot.syncAudioPitch();
        if (g_bot.mode == BotMode::Playback) g_bot.applyMacroTps();

        if (m_isPracticeMode && !g_bot.checkpoints.empty()) {
            const auto& cp = g_bot.checkpoints.back();
            // если игра восстановила свой счётчик, верим ему
            auto restored = static_cast<decltype(g_bot.currentFrame)>(m_gameState.m_currentProgress);
            auto cut = restored > 0 ? restored : cp.frame;
            g_bot.currentFrame = cut;
            g_bot.frameOffset = cut - restored;
            cp.player1.load(m_player1);
            cp.player2.load(m_player2);

            if (g_bot.mode == BotMode::Record) {
                // стираем всё из мёртвой попытки по номеру тика, а не по количеству
                std::erase_if(g_bot.actions, [cut](auto const& a) { return a.frame >= cut; });

                for (int btn = 1; btn <= 3; ++btn) {
                    if (g_bot.autoReleaseOnCheckpoint) {
                        if (cp.p1Holding[btn] || g_bot.p1Holding[btn]) {
                            g_bot.actions.push_back({g_bot.currentFrame, static_cast<uint8_t>(btn), 0, 0, 0});
                            g_bot.isBotInjecting = true;
                            GJBaseGameLayer::handleButton(false, btn, true);
                            g_bot.isBotInjecting = false;
                            g_bot.p1Holding[btn] = false;
                        }
                        if (cp.p2Holding[btn] || g_bot.p2Holding[btn]) {
                            g_bot.actions.push_back({g_bot.currentFrame, static_cast<uint8_t>(btn), 0, 1, 0});
                            g_bot.isBotInjecting = true;
                            GJBaseGameLayer::handleButton(false, btn, false);
                            g_bot.isBotInjecting = false;
                            g_bot.p2Holding[btn] = false;
                        }
                    } else {
                        g_bot.isBotInjecting = true;
                        GJBaseGameLayer::handleButton(cp.p1Holding[btn], btn, true);
                        GJBaseGameLayer::handleButton(cp.p2Holding[btn], btn, false);
                        g_bot.isBotInjecting = false;
                        g_bot.p1Holding[btn] = cp.p1Holding[btn];
                        g_bot.p2Holding[btn] = cp.p2Holding[btn];
                    }
                }
            } else if (g_bot.mode == BotMode::Playback) {
                g_bot.replayIndex = 0;
                while (g_bot.replayIndex < g_bot.actions.size() &&
                       g_bot.actions[g_bot.replayIndex].frame < g_bot.currentFrame) {
                    g_bot.replayIndex++;
                }
            }
        } else {
            if (g_bot.mode == BotMode::Playback) {
                g_bot.isBotInjecting = true;
                for (int btn = 1; btn <= 3; ++btn) {
                    if (g_bot.p1Holding[btn]) GJBaseGameLayer::handleButton(false, btn, true);
                    if (g_bot.p2Holding[btn]) GJBaseGameLayer::handleButton(false, btn, false);
                }
                g_bot.isBotInjecting = false;
            }
            g_bot.resetRuntimeState(g_bot.mode == BotMode::Record);
        }

        if (g_bot.videoArmed) {
            g_bot.videoArmed = false;
            g_bot.startRender(m_level);
        } else if (g_bot.audioArmed) {
            g_bot.audioArmed = false;
            g_bot.startAudio();
        }
    }

    void levelComplete() {
        if (g_bot.restartPending) return;
        if (g_bot.mode == BotMode::Record) {
            bool saved = g_bot.autoSaveOnComplete && g_bot.saveMacro(m_level, ".awer");
            g_bot.mode = BotMode::Disabled;
            if (saved) {
                Notification::create("Saved .awer & Bot OFF!", NotificationIcon::Success)->show();
            } else {
                Notification::create("Level complete: Bot OFF!", NotificationIcon::Info)->show();
            }
        }
        // не обрываем видео на финише: ещё 6 секунд с экраном Level Complete
        if (g_bot.isRendering && g_bot.inlineAudio) {
            g_bot.renderEndFrame = g_bot.renderedFrames + g_bot.renderFps * 6;
            PlayLayer::levelComplete();
            return;
        }
        if (g_bot.isRendering) {
            g_bot.stopRender(false);
            if (!m_isPracticeMode && !g_bot.actions.empty()) {
                g_bot.mode = BotMode::Playback;
                g_bot.speedHackEnabled = false;
                g_bot.syncAudioPitch();
                g_bot.audioArmed = true;
                g_bot.restartPending = true;
                Notification::create("Step 2/2: recording audio...", NotificationIcon::Info)->show();
                queueInMainThread([self = Ref<PlayLayer>(this)] {
                    g_bot.restartPending = false;
                    if (PlayLayer::get() == self.data()) self->resetLevel();
                });
                return;
            }
            Notification::create("Saved without sound (need a macro, normal mode)", NotificationIcon::Warning)->show();
        }
        g_bot.finishAudio();
        PlayLayer::levelComplete();
    }

    void pauseGame(bool unfocused) {
        awer::AudioCapture::paused = true;
        g_bot.updateNoise(false);
        PlayLayer::pauseGame(unfocused);
    }

    void resume() {
        PlayLayer::resume();
        awer::AudioCapture::paused = false;
        g_bot.updateNoise(true);
        g_bot.syncAudioPitch();
    }

    void onQuit() {
        if (g_bot.isRendering) {
            g_bot.stopRender(true);
        }
        g_bot.updateNoise(false);
        g_bot.finishAudio();
        g_bot.videoArmed = g_bot.audioArmed = g_bot.restartPending = false;
        PlayLayer::onQuit();
    }
};

class $modify(BotPauseLayer, PauseLayer) {
    struct Fields {
        CCLabelBMFont* statusLabel = nullptr;
    };

    void customSetup() {
        PauseLayer::customSetup();

        auto bottomLeftMenu = CCMenu::create();
        bottomLeftMenu->setPosition({36.f, 36.f});
        this->addChild(bottomLeftMenu, 10);

        auto abLbl = CCLabelBMFont::create("AB", "goldFont.fnt");
        auto circleSpr = CircleButtonSprite::create(
            abLbl, CircleBaseColor::DarkPurple, CircleBaseSize::Medium
        );
        circleSpr->setScale(0.85f);

        auto menuBtn = CCMenuItemSpriteExtra::create(circleSpr, this, menu_selector(BotPauseLayer::onOpenMenu));
        bottomLeftMenu->addChild(menuBtn);

        auto statusMenu = CCMenu::create();
        statusMenu->setPosition({118.f, 36.f});
        this->addChild(statusMenu, 10);

        auto statusLbl = CCLabelBMFont::create(getModeText().c_str(), "goldFont.fnt");
        statusLbl->setScale(0.42f);
        m_fields->statusLabel = statusLbl;

        auto toggleBtn = CCMenuItemSpriteExtra::create(statusLbl, this, menu_selector(BotPauseLayer::onToggleBot));
        statusMenu->addChild(toggleBtn);
    }

    std::string getModeText() {
        switch (g_bot.mode) {
            case BotMode::Record: return fmt::format("REC [CP:{}]", g_bot.checkpoints.size());
            case BotMode::Playback: return fmt::format("PLAY [{}]", g_bot.actions.size());
            default: return "BOT: OFF";
        }
    }


    void onToggleBot(CCObject*) {
        auto pl = PlayLayer::get();
        if (g_bot.mode == BotMode::Disabled) {
            g_bot.mode = BotMode::Record;
            if (!pl || !pl->m_isPracticeMode) g_bot.resetRuntimeState(true);
            g_bot.needsRestart = true;
            Notification::create("AwerBot: RECORD", NotificationIcon::Info)->show();
        } else if (g_bot.mode == BotMode::Record) {
            if (pl) g_bot.saveMacro(pl->m_level, ".awer");
            g_bot.mode = BotMode::Playback;
            g_bot.replayIndex = 0;
            g_bot.needsRestart = true;
            Notification::create("AwerBot: PLAY", NotificationIcon::Success)->show();
        } else {
            g_bot.mode = BotMode::Disabled;
            Notification::create("AwerBot: OFF", NotificationIcon::None)->show();
        }
        if (m_fields->statusLabel) m_fields->statusLabel->setString(getModeText().c_str());
    }

    void onOpenMenu(CCObject*) {
        if (auto popup = AwerPopup::create()) {
            popup->show();
        }
    }
};
