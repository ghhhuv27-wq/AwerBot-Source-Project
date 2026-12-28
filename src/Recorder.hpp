#pragma once
// Рендер через FFmpegKit (.so) внутри процесса игры, без внешнего бинарника.
#include <Geode/Geode.hpp>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdarg>
#include <cstdio>
#include <dlfcn.h>
#include <fcntl.h>
#include <filesystem>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace awer {

class Recorder {
    using ExecFn = int (*)(int, char**);
    using LogCb = void (*)(void*, int, const char*, va_list);

    ExecFn m_exec = nullptr;
    std::thread m_thread;
    std::atomic<bool> m_done{true};
    std::atomic<int> m_code{0};
    int m_fd = -1;
    int m_w = 0, m_h = 0;
    GLuint m_fbo = 0, m_tex = 0, m_stencil = 0;
    std::vector<unsigned char> m_pixels;
    std::filesystem::path m_fifo;

    static inline std::FILE* s_log = nullptr;

    static void logCallback(void*, int level, const char* fmt, va_list args) {
        if (level > 32 || !s_log) return; // 32 = AV_LOG_INFO
        std::vfprintf(s_log, fmt, args);
        std::fflush(s_log);
    }

public:
    static std::filesystem::path internalDir() {
        char pkg[256] = {};
        if (auto f = std::fopen("/proc/self/cmdline", "r")) {
            std::fread(pkg, 1, sizeof(pkg) - 1, f);
            std::fclose(f);
        }
        std::string name = pkg;
        name = name.substr(0, name.find(':'));
        return std::filesystem::path("/data/data") / name / "files" / "awerffmpeg";
    }

    int width() const { return m_w; }
    int height() const { return m_h; }

    // Копирует .so во внутреннюю память (из /sdcard Android их не загружает) и открывает
    bool load(std::string& error) {
        if (m_exec) return true;
        namespace fs = std::filesystem;
        const fs::path src = "/storage/emulated/0/AwerRender/lib";
        const fs::path dst = internalDir();
        std::error_code ec;
        fs::create_directories(dst, ec);

        const char* libs[] = {
            "libc++_shared.so", "libavutil.so", "libswresample.so", "libswscale.so",
            "libavcodec.so", "libavformat.so", "libavfilter.so", "libavdevice.so",
            "libffmpegkit.so"
        };
        void* handle = nullptr;
        void* avutil = nullptr;
        for (auto name : libs) {
            auto from = src / name;
            auto to = dst / name;
            ec.clear();
            if (fs::exists(from, ec)) {
                bool same = fs::exists(to, ec) && fs::file_size(to, ec) == fs::file_size(from, ec);
                if (!same) {
                    ec.clear();
                    fs::copy_file(from, to, fs::copy_options::overwrite_existing, ec);
                    if (ec) {
                        error = std::string("copy ") + name + ": " + ec.message();
                        return false;
                    }
                }
            } else if (!fs::exists(to, ec)) {
                error = std::string("no file AwerRender/lib/") + name +
                        (ec ? " (" + ec.message() + ")" : "");
                return false;
            }
            handle = dlopen(to.c_str(), RTLD_NOW | RTLD_GLOBAL);
            if (!handle) {
                const char* e = dlerror();
                error = e ? e : name;
                return false;
            }
            if (std::string(name) == "libavutil.so") avutil = handle;
        }
        if (auto setCb = reinterpret_cast<void (*)(LogCb)>(dlsym(avutil, "av_log_set_callback"))) {
            setCb(&Recorder::logCallback);
        }
        m_exec = reinterpret_cast<ExecFn>(dlsym(handle, "ffmpeg_execute"));
        if (!m_exec) error = "ffmpeg_execute not found";
        return m_exec != nullptr;
    }

    bool start(int targetWidth, int targetHeight, int fps, const std::filesystem::path& out, std::string& error) {
        if (!load(error)) return false;

        auto win = cocos2d::CCDirector::sharedDirector()->getWinSize();
        m_h = targetHeight / 2 * 2;
        // Ширина по соотношению сторон экрана, чтобы картинка не растягивалась
        m_w = (targetWidth > 0 ? targetWidth : static_cast<int>(m_h * win.width / win.height)) / 2 * 2;
        m_pixels.resize(static_cast<size_t>(m_w) * m_h * 4);

        m_fifo = internalDir() / "video.fifo";
        unlink(m_fifo.c_str());
        if (mkfifo(m_fifo.c_str(), 0600) != 0) {
            error = "mkfifo failed";
            return false;
        }

        if (s_log) std::fclose(s_log);
        s_log = std::fopen((out.parent_path() / "ffmpeg.log").c_str(), "w");
        std::signal(SIGPIPE, SIG_IGN);

        std::vector<std::string> args = {
            "ffmpeg", "-hide_banner", "-nostdin", "-nostats", "-y",
            "-f", "rawvideo", "-pix_fmt", "rgba",
            "-s", std::to_string(m_w) + "x" + std::to_string(m_h),
            "-r", std::to_string(fps),
            "-i", m_fifo.string(),
            "-vf", "vflip", "-c:v", "libx264", "-preset", "ultrafast",
            "-crf", "20", "-pix_fmt", "yuv420p", out.string()
        };

        m_done = false;
        m_thread = std::thread([this, args]() mutable {
            std::vector<char*> argv;
            for (auto& a : args) argv.push_back(a.data());
            argv.push_back(nullptr);
            m_code = m_exec(static_cast<int>(args.size()), argv.data());
            m_done = true;
        });

        // Ждём, пока FFmpeg откроет канал (не дольше 5 секунд)
        for (int i = 0; i < 500 && !m_done; ++i) {
            m_fd = open(m_fifo.c_str(), O_WRONLY | O_NONBLOCK);
            if (m_fd >= 0) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        if (m_fd < 0) {
            error = "FFmpeg did not start, see ffmpeg.log";
            stop();
            return false;
        }
        fcntl(m_fd, F_SETFL, O_WRONLY);
        createBuffer();
        return true;
    }

    bool capture(cocos2d::CCNode* node) {
        if (m_fd < 0) return false;

        GLint oldFbo = 0;
        GLint viewport[4];
        glGetIntegerv(GL_FRAMEBUFFER_BINDING, &oldFbo);
        glGetIntegerv(GL_VIEWPORT, viewport);

        glBindFramebuffer(GL_FRAMEBUFFER, m_fbo);
        // на время кадра сообщаем игре, что экран размером с видео:
        // иначе шейдеры уровня рисуют картинку в размере телефона
        auto director = cocos2d::CCDirector::sharedDirector();
        auto view = director->getOpenGLView();
        auto win = director->getWinSize();
        auto oldScreen = view->m_obScreenSize;
        auto oldRect = view->m_obViewPortRect;
        float oldScaleX = view->m_fScaleX, oldScaleY = view->m_fScaleY;
        view->m_obScreenSize = cocos2d::CCSize(static_cast<float>(m_w), static_cast<float>(m_h));
        view->m_obViewPortRect = cocos2d::CCRect(0.f, 0.f, static_cast<float>(m_w), static_cast<float>(m_h));
        view->m_fScaleX = m_w / win.width;
        view->m_fScaleY = m_h / win.height;

        glViewport(0, 0, m_w, m_h);
        glClearColor(0.f, 0.f, 0.f, 1.f);
        glClear(GL_COLOR_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
        node->visit();
        glReadPixels(0, 0, m_w, m_h, GL_RGBA, GL_UNSIGNED_BYTE, m_pixels.data());

        view->m_obScreenSize = oldScreen;
        view->m_obViewPortRect = oldRect;
        view->m_fScaleX = oldScaleX;
        view->m_fScaleY = oldScaleY;

        glBindFramebuffer(GL_FRAMEBUFFER, oldFbo);
        glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);

        size_t sent = 0;
        while (sent < m_pixels.size()) {
            auto n = write(m_fd, m_pixels.data() + sent, m_pixels.size() - sent);
            if (n <= 0) return false;
            sent += static_cast<size_t>(n);
        }
        return true;
    }

    // Склеивает готовое видео и записанный звук
    int mux(const std::filesystem::path& video, const std::filesystem::path& raw,
            int rate, int channels, const std::filesystem::path& out) {
        std::string error;
        if (!load(error)) return -1;
        std::vector<std::string> args = {
            "ffmpeg", "-hide_banner", "-nostdin", "-nostats", "-y",
            "-i", video.string(),
            "-f", "f32le", "-ar", std::to_string(rate), "-ac", std::to_string(channels),
            "-i", raw.string(),
            "-map", "0:v", "-map", "1:a", "-c:v", "copy",
            "-c:a", "aac", "-b:a", "192k", "-shortest", out.string()
        };
        int code = -1;
        std::thread worker([this, &args, &code]() {
            std::vector<char*> argv;
            for (auto& a : args) argv.push_back(a.data());
            argv.push_back(nullptr);
            code = m_exec(static_cast<int>(args.size()), argv.data());
        });
        worker.join();
        return code;
    }

    // Закрывает канал и ждёт, пока FFmpeg допишет MP4
    int stop() {
        if (m_fd >= 0) {
            close(m_fd);
            m_fd = -1;
        } else if (!m_done) {
            // Разблокировать FFmpeg, если он ещё ждёт открытия канала
            int fd = open(m_fifo.c_str(), O_RDWR | O_NONBLOCK);
            if (fd >= 0) close(fd);
        }
        if (m_thread.joinable()) m_thread.join();
        if (m_fbo) glDeleteFramebuffers(1, &m_fbo);
        if (m_tex) glDeleteTextures(1, &m_tex);
        if (m_stencil) glDeleteRenderbuffers(1, &m_stencil);
        m_fbo = m_tex = m_stencil = 0;
        unlink(m_fifo.c_str());
        return m_code;
    }

private:
    void createBuffer() {
        GLint oldFbo = 0, oldTex = 0, oldRb = 0;
        glGetIntegerv(GL_FRAMEBUFFER_BINDING, &oldFbo);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &oldTex);
        glGetIntegerv(GL_RENDERBUFFER_BINDING, &oldRb);

        glGenTextures(1, &m_tex);
        glBindTexture(GL_TEXTURE_2D, m_tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, m_w, m_h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

        glGenRenderbuffers(1, &m_stencil);
        glBindRenderbuffer(GL_RENDERBUFFER, m_stencil);
        glRenderbufferStorage(GL_RENDERBUFFER, GL_STENCIL_INDEX8, m_w, m_h);

        glGenFramebuffers(1, &m_fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, m_fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_tex, 0);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT, GL_RENDERBUFFER, m_stencil);

        glBindFramebuffer(GL_FRAMEBUFFER, oldFbo);
        glBindTexture(GL_TEXTURE_2D, oldTex);
        glBindRenderbuffer(GL_RENDERBUFFER, oldRb);
    }
};

}
