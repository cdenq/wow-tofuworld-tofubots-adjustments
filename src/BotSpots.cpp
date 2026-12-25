/*
 * mod-tofubots-adjustments (Tofu Worldview): see BotSpots.h.
 */

#include "BotSpots.h"

#include "Config.h"
#include "DBCStores.h"
#include "GameObject.h"
#include "Map.h"
#include "Log.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "SharedDefines.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <unordered_map>
#include <utility>
#include <vector>

namespace
{
    constexpr float FIND_RANGE = 60.0f;
    constexpr float WALK_SPEED = 7.0f; // yards per second, run speed on foot
    constexpr uint32 WALK_BASE_MS = 60 * IN_MILLISECONDS;
    constexpr uint32 WALK_MAX_MS = 10 * MINUTE * IN_MILLISECONDS;

    using SpotMap = std::unordered_map<uint32, std::vector<TofuBots::Spots::Spot>>; // by map

    std::array<SpotMap, static_cast<std::size_t>(TofuBots::Spots::Kind::Count)> spots; // written once at startup
    std::atomic<float> searchRange = 1500.0f;

    std::optional<TofuBots::Spots::Kind> KindOf(uint32 objectType)
    {
        switch (objectType)
        {
            case GAMEOBJECT_TYPE_GUILD_BANK:
                return TofuBots::Spots::Kind::GuildVault;
            case GAMEOBJECT_TYPE_MAILBOX:
                return TofuBots::Spots::Kind::Mailbox;
            default:
                return std::nullopt;
        }
    }

    void Load()
    {
        std::array<uint32, static_cast<std::size_t>(TofuBots::Spots::Kind::Count)> found{};
        for (auto const& [spawnId, data] : sObjectMgr->GetAllGOData())
        {
            GameObjectTemplate const* object = sObjectMgr->GetGameObjectTemplate(data.id);
            std::optional<TofuBots::Spots::Kind> const kind = object ? KindOf(object->type) : std::nullopt;
            MapEntry const* map = kind ? sMapStore.LookupEntry(data.mapid) : nullptr;
            if (!map || map->Instanceable())
                continue;
            std::size_t const index = static_cast<std::size_t>(*kind);
            spots[index][data.mapid].push_back({ data.id, data.mapid, data.posX, data.posY, data.posZ });
            ++found[index];
        }
        LOG_INFO("module", "TofuBotsAdjustments: found {} guild vault spawn(s) and {} mailbox spawn(s).", found[0], found[1]);
    }
}

namespace TofuBots::Spots
{
    std::optional<Spot> Nearest(Player* bot, Kind kind)
    {
        SpotMap const& byMap = spots[static_cast<std::size_t>(kind)];
        auto const itr = byMap.find(bot->GetMapId());
        if (itr == byMap.end())
            return std::nullopt;
        std::vector<std::pair<float, Spot const*>> reachable;
        for (Spot const& spot : itr->second)
            if (float const distance = bot->GetExactDist(spot.x, spot.y, spot.z); distance <= searchRange)
                reachable.emplace_back(distance, &spot);
        std::sort(reachable.begin(), reachable.end());
        uint32 const enemy = bot->GetTeamId() == TEAM_ALLIANCE ? AREATEAM_HORDE : AREATEAM_ALLY;
        for (auto const& [distance, spot] : reachable)
        {
            AreaTableEntry const* area = sAreaTableStore.LookupEntry(bot->GetMap()->GetAreaId(bot->GetPhaseMask(), spot->x, spot->y, spot->z));
            if (!area || area->team != enemy)
                return *spot;
        }
        return std::nullopt;
    }

    GameObject* Find(Player* bot, Spot const& spot) { return bot->FindNearestGameObject(spot.entry, FIND_RANGE); }

    std::string RangeText() { return std::to_string(static_cast<uint32>(searchRange.load())) + " yards"; }

    uint32 WalkTime(Player* bot, Spot const& spot)
    {
        return std::min(WALK_MAX_MS, WALK_BASE_MS + static_cast<uint32>(2.0f * bot->GetExactDist(spot.x, spot.y, spot.z) / WALK_SPEED * IN_MILLISECONDS));
    }
}

class TofuBotSpots_WorldScript : public WorldScript
{
public:
    TofuBotSpots_WorldScript() : WorldScript("TofuBotSpots_WorldScript", { WORLDHOOK_ON_AFTER_CONFIG_LOAD, WORLDHOOK_ON_STARTUP }) {}

    void OnAfterConfigLoad(bool /*reload*/) override
    {
        searchRange = std::max(50.0f, sConfigMgr->GetOption<float>("TofuBotsAdjustments.Tools.SearchRange", 1500.0f));
    }

    void OnStartup() override { Load(); }
};

void AddSC_tofubots_spots()
{
    new TofuBotSpots_WorldScript();
}
