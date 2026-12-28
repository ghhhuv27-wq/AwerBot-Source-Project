#pragma once
// Пишет весь звук игры (музыка, эффекты, клики) с мастер-канала FMOD
#include <Geode/Geode.hpp>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <mutex>

namespace awer {

class AudioCapture {
    static inline std::mutex s_lock;
    static inline std::FILE* s_file = nullptr;

    FMOD::DSP* m_dsp = nullptr;

    static FMOD_RESULT F_CALLBACK read(FMOD_DSP_STATE*, float* in, float* out,
                                       unsigned int length, int inCh, int* outCh) {
        std::memcpy(out, in, sizeof(float) * length * inCh);
        *outCh = inCh;
        std::lock_guard<std::mutex> guard(s_lock);
        if (s_file && !paused) {
            channels = inCh;
            std::fwrite(in, sizeof(float), static_cast<size_t>(length) * inCh, s_file);
            samples += length;
        }
        return FMOD_OK;
    }

public:
    static inline std::atomic<bool> paused{false};
    static inline std::atomic<uint64_t> samples{0}; // сколько звука уже записано
    static inline std::atomic<int> channels{2};
    int rate = 48000;

    bool active() const { return m_dsp != nullptr; }

    bool start(const std::filesystem::path& raw) {
        auto system = FMODAudioEngine::sharedEngine()->m_system;
        FMOD::ChannelGroup* master = nullptr;
        if (!system || system->getMasterChannelGroup(&master) != FMOD_OK) return false;
        system->getSoftwareFormat(&rate, nullptr, nullptr);

        FMOD_DSP_DESCRIPTION desc = {};
        desc.pluginsdkversion = FMOD_PLUGIN_SDK_VERSION;
        std::strncpy(desc.name, "AwerCapture", sizeof(desc.name) - 1);
        desc.numinputbuffers = 1;
        desc.numoutputbuffers = 1;
        desc.read = &AudioCapture::read;
        if (system->createDSP(&desc, &m_dsp) != FMOD_OK) {
            m_dsp = nullptr;
            return false;
        }
        {
            std::lock_guard<std::mutex> guard(s_lock);
            s_file = std::fopen(raw.c_str(), "wb");
        }
        paused = false;
        if (!s_file || master->addDSP(FMOD_CHANNELCONTROL_DSP_HEAD, m_dsp) != FMOD_OK) {
            stop();
            return false;
        }
        return true;
    }

    void stop() {
        if (m_dsp) {
            FMOD::ChannelGroup* master = nullptr;
            auto system = FMODAudioEngine::sharedEngine()->m_system;
            if (system->getMasterChannelGroup(&master) == FMOD_OK) master->removeDSP(m_dsp);
            m_dsp->release();
            m_dsp = nullptr;
        }
        std::lock_guard<std::mutex> guard(s_lock);
        if (s_file) std::fclose(s_file);
        s_file = nullptr;
    }
};

}
