#pragma once
// Свой микшер кликов: выдерживает тысячи КПС без обрывов звука
#include <Geode/Geode.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace awer {

class ClickMixer {
    struct Voice { const std::vector<float>* buf; double pos; double step; float vol; uint64_t start; };

    static inline ClickMixer* s_self = nullptr;
    std::mutex m_lock;
    std::map<std::string, std::vector<float>> m_cache;
    std::vector<Voice> m_voices;
    std::deque<double> m_recent;
    uint64_t m_clock = 0, m_last = 0;
    int m_rate = 48000;
    FMOD::DSP* m_dsp = nullptr;
    const std::vector<float>* m_noise = nullptr;
    size_t m_noisePos = 0;
    float m_noiseVol = 1.f;

    static FMOD_RESULT F_CALLBACK read(FMOD_DSP_STATE*, float* in, float* out,
                                       unsigned int length, int inCh, int* outCh) {
        std::memcpy(out, in, sizeof(float) * length * inCh);
        *outCh = inCh;
        auto self = s_self;
        std::lock_guard<std::mutex> guard(self->m_lock);
        for (auto& v : self->m_voices) {
            for (unsigned i = 0; i < length; ++i) {
                if (self->m_clock + i < v.start) continue;
                size_t p = static_cast<size_t>(v.pos);
                if (p >= v.buf->size()) break;
                float s = (*v.buf)[p] * v.vol;
                for (int c = 0; c < inCh; ++c) out[i * inCh + c] += s;
                v.pos += v.step;
            }
        }
        if (self->m_noise) {
            for (unsigned i = 0; i < length; ++i) {
                float s = (*self->m_noise)[self->m_noisePos] * self->m_noiseVol;
                for (int c = 0; c < inCh; ++c) out[i * inCh + c] += s;
                self->m_noisePos = (self->m_noisePos + 1) % self->m_noise->size();
            }
        }
        std::erase_if(self->m_voices, [](const Voice& v) { return v.pos >= v.buf->size(); });
        for (size_t i = 0; i < static_cast<size_t>(length) * inCh; ++i) {
            float x = out[i], a = std::fabs(x);
            if (a > 0.8f) out[i] = std::copysign(0.8f + 0.2f * std::tanh((a - 0.8f) * 5.f), x);
        }
        self->m_clock += length;
        return FMOD_OK;
    }

    bool init() {
        if (m_dsp) return true;
        auto system = FMODAudioEngine::sharedEngine()->m_system;
        FMOD::ChannelGroup* master = nullptr;
        if (!system || system->getMasterChannelGroup(&master) != FMOD_OK) return false;
        system->getSoftwareFormat(&m_rate, nullptr, nullptr);
        s_self = this;

        FMOD_DSP_DESCRIPTION desc = {};
        desc.pluginsdkversion = FMOD_PLUGIN_SDK_VERSION;
        std::strncpy(desc.name, "AwerClicks", sizeof(desc.name) - 1);
        desc.numinputbuffers = 1;
        desc.numoutputbuffers = 1;
        desc.read = &ClickMixer::read;
        if (system->createDSP(&desc, &m_dsp) != FMOD_OK) return false;
        return master->addDSP(FMOD_CHANNELCONTROL_DSP_TAIL, m_dsp) == FMOD_OK;
    }

    const std::vector<float>* load(const std::string& path) {
        auto found = m_cache.find(path);
        if (found != m_cache.end()) return &found->second;

        auto system = FMODAudioEngine::sharedEngine()->m_system;
        FMOD::Sound* sound = nullptr;
        std::vector<float> data;
        if (system->createSound(path.c_str(), FMOD_CREATESAMPLE | FMOD_2D, nullptr, &sound) == FMOD_OK) {
            FMOD_SOUND_FORMAT format;
            int ch = 1;
            float freq = static_cast<float>(m_rate);
            unsigned bytes = 0, len1 = 0, len2 = 0;
            void *p1 = nullptr, *p2 = nullptr;
            sound->getFormat(nullptr, &format, &ch, nullptr);
            sound->getDefaults(&freq, nullptr);
            sound->getLength(&bytes, FMOD_TIMEUNIT_PCMBYTES);
            if (ch > 0 && sound->lock(0, bytes, &p1, &p2, &len1, &len2) == FMOD_OK) {
                int size = format == FMOD_SOUND_FORMAT_PCM16 ? 2 : format == FMOD_SOUND_FORMAT_PCM24 ? 3
                         : format == FMOD_SOUND_FORMAT_PCM8 ? 1 : 4;
                auto raw = static_cast<const unsigned char*>(p1);
                auto sample = [&](size_t i) {
                    auto s = raw + i * size;
                    if (format == FMOD_SOUND_FORMAT_PCMFLOAT) { float f; std::memcpy(&f, s, 4); return f; }
                    if (size == 1) return static_cast<signed char>(s[0]) / 128.f;
                    uint32_t v = 0;
                    for (int b = 0; b < size; ++b) v |= static_cast<uint32_t>(s[b]) << (8 * (4 - size + b));
                    return static_cast<int32_t>(v) / 2147483648.f;
                };
                size_t frames = len1 / size / ch;
                double step = freq / m_rate;
                for (double pos = 0; static_cast<size_t>(pos) < frames; pos += step) {
                    size_t f = static_cast<size_t>(pos);
                    float sum = 0.f;
                    for (int c = 0; c < ch; ++c) sum += sample(f * ch + c);
                    data.push_back(sum / ch);
                }
                sound->unlock(p1, p2, len1, len2);
            }
            sound->release();
        }
        std::lock_guard<std::mutex> guard(m_lock);
        return &(m_cache[path] = std::move(data));
    }

public:
    void setNoise(const std::string& path, float volume) {
        const std::vector<float>* buf = nullptr;
        if (!path.empty() && init()) {
            buf = load(path);
            if (buf->empty()) buf = nullptr;
        }
        std::lock_guard<std::mutex> guard(m_lock);
        if (buf != m_noise) m_noisePos = 0;
        m_noise = buf;
        m_noiseVol = volume;
    }

    double registerClick(double now) {
        if (!m_recent.empty() && now < m_recent.back()) m_recent.clear(); // новая попытка
        m_recent.push_back(now);
        while (now - m_recent.front() > 0.1) m_recent.pop_front();
        return m_recent.size() * 10.0;
    }

    void play(const std::string& path, float volume, float pitch, double cps) {
        if (!init()) return;
        auto buf = load(path);
        if (buf->empty()) return;
        float gain = cps > 30 ? std::max(0.12f, static_cast<float>(std::sqrt(30.0 / cps))) : 1.f;

        std::lock_guard<std::mutex> guard(m_lock);
        uint64_t spacing = static_cast<uint64_t>(m_rate / std::max(cps, 1.0));
        uint64_t start = std::max(m_clock, m_last + spacing);
        if (start > m_clock + m_rate / 30) start = m_clock + (start % (m_rate / 60));
        m_last = start;
        if (m_voices.size() >= 256) m_voices.erase(m_voices.begin());
        m_voices.push_back({buf, 0.0, pitch, volume * gain, start});
    }
};

}
