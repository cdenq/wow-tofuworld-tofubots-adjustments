/*
 * mod-tofubots-adjustments (Tofu Worldview): per-character bot toggles, in memory only.
 */

#include "BotToggles.h"

#include <mutex>
#include <set>
#include <unordered_map>

namespace
{
    // Bots update on their maps' threads, so every access takes the lock.
    std::mutex toggleLock;
    std::unordered_map<uint32, std::set<std::string>> toggles;
}

namespace TofuBots::Toggles
{
    void Load()
    {
    }

    bool IsOn(uint32 guidLow, std::string const& toggle)
    {
        std::lock_guard<std::mutex> guard(toggleLock);
        auto itr = toggles.find(guidLow);
        return itr != toggles.end() && itr->second.count(toggle) != 0;
    }

    void Set(uint32 guidLow, std::string const& toggle, bool on)
    {
        std::lock_guard<std::mutex> guard(toggleLock);
        if (on)
        {
            toggles[guidLow].insert(toggle);
            return;
        }
        auto itr = toggles.find(guidLow);
        if (itr == toggles.end())
            return;
        itr->second.erase(toggle);
        if (itr->second.empty())
            toggles.erase(itr);
    }

    void Forget(uint32 guidLow)
    {
        std::lock_guard<std::mutex> guard(toggleLock);
        toggles.erase(guidLow);
    }
}
