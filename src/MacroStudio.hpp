#pragma once

// AwerBot 1.0.0 - Macro Studio core utilities.
// UI integration is intentionally kept separate from this header.
#include "parsers/ParserAPI.hpp"
#include <algorithm>
#include <system_error>

namespace awer {

class MacroDocument {
    MacroData m_data;
    fs::path m_path;
    bool m_dirty = false;

    static bool validAction(const Action& a) {
        return a.frame >= 0 && a.button >= 1 && a.button <= 3 &&
               a.down <= 1 && a.player2 <= 1;
    }

public:
    const MacroData& data() const { return m_data; }
    MacroData& dataForEdit() { m_dirty = true; return m_data; }
    const fs::path& path() const { return m_path; }
    bool dirty() const { return m_dirty; }

    bool open(const fs::path& path) {
        auto parser = ParserRegistry::get().findByExtension(path.extension().string());
        if (!parser) return false;
        MacroData parsed;
        if (!parser->parse(path, parsed)) return false;
        for (const auto& action : parsed.actions) if (!validAction(action)) return false;
        std::stable_sort(parsed.actions.begin(), parsed.actions.end(),
            [](const Action& a, const Action& b) { return a.frame < b.frame; });
        m_data = std::move(parsed);
        m_path = path;
        m_dirty = false;
        return true;
    }

    bool setAction(size_t index, const Action& action) {
        if (index >= m_data.actions.size() || !validAction(action)) return false;
        m_data.actions[index] = action;
        m_dirty = true;
        return true;
    }

    bool insertAction(const Action& action) {
        if (!validAction(action)) return false;
        auto it = std::upper_bound(m_data.actions.begin(), m_data.actions.end(), action.frame,
            [](int32_t frame, const Action& a) { return frame < a.frame; });
        m_data.actions.insert(it, action);
        m_dirty = true;
        return true;
    }

    bool eraseAction(size_t index) {
        if (index >= m_data.actions.size()) return false;
        m_data.actions.erase(m_data.actions.begin() + static_cast<std::ptrdiff_t>(index));
        m_dirty = true;
        return true;
    }

    bool moveAction(size_t index, int32_t newFrame) {
        if (index >= m_data.actions.size() || newFrame < 0) return false;
        auto action = m_data.actions[index];
        m_data.actions.erase(m_data.actions.begin() + static_cast<std::ptrdiff_t>(index));
        action.frame = newFrame;
        return insertAction(action);
    }

    bool save(const fs::path& destination = {}) {
        fs::path target = destination.empty() ? m_path : destination;
        if (target.empty()) return false;
        auto parser = ParserRegistry::get().findByExtension(target.extension().string());
        if (!parser || !parser->canExport()) return false;
        if (!parser->serialize(target, m_data)) return false;
        m_path = target;
        m_dirty = false;
        return true;
    }
};

class MacroFileManager {
public:
    static bool importFile(const fs::path& source, const fs::path& macroDirectory) {
        std::error_code ec;
        fs::create_directories(macroDirectory, ec);
        if (ec || !fs::is_regular_file(source, ec)) return false;
        auto parser = ParserRegistry::get().findByExtension(source.extension().string());
        if (!parser) return false;
        MacroData check;
        if (!parser->parse(source, check)) return false;
        auto destination = macroDirectory / source.filename();
        if (fs::exists(destination, ec)) return false;
        fs::copy_file(source, destination, fs::copy_options::none, ec);
        return !ec;
    }

    static bool exportFile(const fs::path& source, const fs::path& destination) {
        std::error_code ec;
        if (!fs::is_regular_file(source, ec)) return false;
        auto parser = ParserRegistry::get().findByExtension(source.extension().string());
        MacroData check;
        if (!parser || !parser->parse(source, check)) return false;
        fs::copy_file(source, destination, fs::copy_options::overwrite_existing, ec);
        return !ec;
    }

    static bool renameFile(const fs::path& source, const std::string& newStem) {
        if (newStem.empty() || newStem.find_first_of("/\\") != std::string::npos) return false;
        std::error_code ec;
        auto target = source.parent_path() / (newStem + source.extension().string());
        if (fs::exists(target, ec)) return false;
        fs::rename(source, target, ec);
        return !ec;
    }

    static bool deleteFile(const fs::path& source) {
        std::error_code ec;
        return fs::is_regular_file(source, ec) && fs::remove(source, ec) && !ec;
    }
};

// A gate for a tick-driven stepper. The game hook must call consumeTick()
// immediately before a physics tick; this class does not hook the game itself.
class FrameStepper {
    bool m_enabled = false;
    uint32_t m_pending = 0;
public:
    void enable(bool value) { m_enabled = value; if (!value) m_pending = 0; }
    bool enabled() const { return m_enabled; }
    void step(uint32_t count = 1) {
        if (m_enabled) m_pending = std::min<uint32_t>(m_pending + count, 1000000);
    }
    bool consumeTick() {
        if (!m_enabled) return true;
        if (!m_pending) return false;
        --m_pending;
        return true;
    }
    uint32_t pending() const { return m_pending; }
};

} // namespace awer
