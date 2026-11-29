#include "FelsoriaResurrectionRecovery.h"
#include "Config.h"
#include "DB2Stores.h"
#include "DB2Structure.h"
#include "DetourNavMeshQuery.h"
#include "Log.h"
#include "MMapFactory.h"
#include "MMapManager.h"
#include "Map.h"
#include "MapManager.h"
#include "ObjectMgr.h"
#include "PathGenerator.h"
#include "Player.h"
#include "PlayerBotMgr.h"
#include "Util.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <exception>
#include <map>
#include <mutex>
#include <string>
#include <tuple>
#include <vector>

namespace FelsoriaResurrectionRecovery
{
namespace
{
std::shared_ptr<Settings const> configuration = std::make_shared<Settings>();
std::atomic<bool> enabled{false};
std::mutex searchLock;
Time nextSearch{};
std::map<std::pair<uint32, uint32>, Time> nextMapSearch;

struct Escorts
{
    std::mutex lock;
    std::map<ObjectGuid, unsigned> counts;
};

Escorts& ActiveEscorts()
{
    static Escorts escorts;
    return escorts;
}

std::string Key(char const* name)
{
    return std::string("LegionForge.DynamicBots.ResurrectionRecovery.") + name;
}

unsigned ReadLimit(char const* name, unsigned fallback, unsigned low, unsigned high)
{
    std::string const key = Key(name);
    std::string const value = sConfigMgr->GetStringDefault(key, std::to_string(fallback));
    try
    {
        size_t used = 0;
        int const parsed = std::stoi(value, &used);
        if (used == value.size() && parsed >= int(low) && parsed <= int(high))
            return unsigned(parsed);
    }
    catch (std::exception const&)
    {
        // Report invalid values once, on configuration load.
    }
    TC_LOG_WARN(LOG_FILTER_PLAYER, "WORLD_BOT_RECOVERY_CONFIG invalid %s, using %u", key.c_str(), fallback);
    return fallback;
}

using GraveCell = std::tuple<uint32, int, int>;
using GraveIndex = std::map<GraveCell, std::vector<Point>>;
constexpr float GraveCellSize = 64.0f;

int GraveCellFor(float coordinate) { return int(std::floor(coordinate / GraveCellSize)); }

GraveIndex const& GraveyardIndex()
{
    // Conservatively exclude all loaded safe locations, including bot-only
    // graveyards and scenario checkpoints that have no graveyard_zone link.
    static GraveIndex const index = []
    {
        GraveIndex result;
        for (WorldSafeLocsEntry const* entry : sWorldSafeLocsStore)
        {
            auto const& loc = entry->Loc;
            if (!MapManager::IsValidMapCoord(entry->MapID, loc.X, loc.Y, loc.Z))
                continue;
            result[{entry->MapID, GraveCellFor(loc.X), GraveCellFor(loc.Y)}].push_back({loc.X, loc.Y, loc.Z});
        }
        return result;
    }();
    return index;
}

bool SameTerrainContext(Player const& bot, uint32 zone, Position const& pos)
{
    Map const* map = bot.GetMap();
    if (map->GetZoneId(pos.GetPositionX(), pos.GetPositionY(), pos.GetPositionZ()) != zone)
        return false;
    uint32 const area = map->GetAreaId(pos.GetPositionX(), pos.GetPositionY(), pos.GetPositionZ());
    uint8 const required = PlayerBotMgr::GetDynamicAreaRequiredClass(bot.GetMapId(), zone, area);
    return (!required || required == bot.getClass()) &&
        PlayerBotMgr::IsDynamicRaceAllowedAt(bot.GetMapId(), zone, area, bot.getRace(), uint8(bot.GetTeamId()));
}
}

void LoadSettings()
{
    auto cfg = std::make_shared<Settings>();
    cfg->enabled = sConfigMgr->GetBoolDefault("LegionForge.DynamicBots.Enable", false) &&
        sConfigMgr->GetBoolDefault(Key("Enable"), false);
    cfg->preferSameZone = sConfigMgr->GetBoolDefault(Key("PreferSameZone"), true);
    cfg->avoidPlayers = sConfigMgr->GetBoolDefault(Key("AvoidPlayerVisibility"), true);
    cfg->campProtection = sConfigMgr->GetBoolDefault(Key("GraveyardCampProtection"), false);
    cfg->debug = sConfigMgr->GetBoolDefault(Key("Debug"), false);
    cfg->timeout = ReadLimit("Timeout", 120, 120, 600);
    cfg->interval = ReadLimit("CheckInterval", 5, 2, 30);
    cfg->attempts = ReadLimit("MaxAttempts", 3, 1, 3);
    cfg->cooldown = ReadLimit("Cooldown", 300, 300, 3600);
    cfg->campDeaths = ReadLimit("GraveyardCampDeaths", 3, 3, 10);
    cfg->campWindow = ReadLimit("GraveyardCampWindow", 300, 120, 900);
    std::atomic_store(&configuration, std::shared_ptr<Settings const>(cfg));
    enabled.store(cfg->enabled, std::memory_order_release);
}

bool Enabled() { return enabled.load(std::memory_order_acquire); }
std::shared_ptr<Settings const> GetSettings() { return std::atomic_load(&configuration); }

bool TakeSearchSlot(uint32 map, uint32 instance, bool camp)
{
    Time const now = Clock::now();
    std::lock_guard<std::mutex> guard(searchLock);
    auto const key = std::make_pair(map, instance);
    if (now < nextSearch)
        return false;
    for (auto it = nextMapSearch.begin(); it != nextMapSearch.end();)
        if (it->second <= now)
            it = nextMapSearch.erase(it);
        else
            ++it;
    if (nextMapSearch.count(key))
        return false;
    nextSearch = now + std::chrono::milliseconds(300);
    nextMapSearch[key] = now + std::chrono::milliseconds(camp ? 500 : 800);
    return true;
}

bool Ground(Player const& bot, Position const& point, float& floor)
{
    Map const* map = bot.GetMap();
    float const x = point.GetPositionX(), y = point.GetPositionY(), z = point.GetPositionZ();
    if (!MapManager::IsValidMapCoord(bot.GetMapId(), x, y, z, point.GetOrientation()) ||
        !map->IsGridLoaded(x, y) || sObjectMgr->IsTransportMap(bot.GetMapId()))
        return false;

    float const staticFloor = map->GetHeight(x, y, z + 2.5f, true, 7.0f);
    floor = map->GetHeight(bot.GetPhases(), x, y, z + 2.5f, true, 7.0f);
    if (!std::isfinite(floor) || !std::isfinite(staticFloor) || floor <= INVALID_HEIGHT ||
        staticFloor <= INVALID_HEIGHT || std::abs(floor - z) > 2.5f || std::abs(floor - staticFloor) > 0.5f)
        return false;

    return !(map->getLiquidStatus(x, y, floor + 0.25f, MAP_ALL_LIQUIDS) &
        (LIQUID_MAP_WATER_WALK | LIQUID_MAP_IN_WATER | LIQUID_MAP_UNDER_WATER));
}

bool NearGraveyard(uint32 map, Position const& pos)
{
    auto const& index = GraveyardIndex();
    Point const point = ToPoint(pos);
    int const cellX = GraveCellFor(point.x);
    int const cellY = GraveCellFor(point.y);
    for (int x = cellX - 1; x <= cellX + 1; ++x)
        for (int y = cellY - 1; y <= cellY + 1; ++y)
        {
            auto const found = index.find({map, x, y});
            if (found != index.end())
                for (Point const& grave : found->second)
                    if (grave.DistanceSq(point) < 32.0f * 32.0f)
                        return true;
        }
    return false;
}

bool SafeRoute(Player const& bot, uint32 zone, Position const& origin, Position const& objective)
{
    dtNavMeshQuery const* query = MMAP::MMapFactory::createOrGetMMapManager()->GetNavMeshQuery(bot.GetMapId(), GetThreadID());
    if (!query)
        return false;
    dtQueryFilter filter;
    filter.setIncludeFlags(NAV_GROUND);
    filter.setExcludeFlags(NAV_WATER | NAV_MAGMA_SLIME);
    float const from[3] = {origin.GetPositionY(), origin.GetPositionZ(), origin.GetPositionX()};
    float const to[3] = {objective.GetPositionY(), objective.GetPositionZ(), objective.GetPositionX()};
    float start[3] = {}, end[3] = {};
    dtPolyRef const fromPoly = PathGenerator::FindWalkPoly(query, from, filter, start, 3.0f);
    dtPolyRef const toPoly = PathGenerator::FindWalkPoly(query, to, filter, end, 3.0f);
    if (!fromPoly || !toPoly)
        return false;
    for (unsigned i = 0; i < 3; ++i)
        if (std::abs(from[i] - start[i]) > 2.0f || std::abs(to[i] - end[i]) > 2.0f)
            return false;

    constexpr int maxPoints = 96;
    dtPolyRef corridor[maxPoints];
    int polys = 0;
    dtStatus const route = query->findPath(fromPoly, toPoly, start, end, &filter, corridor, &polys, maxPoints);
    if (!dtStatusSucceed(route) || polys <= 0 || polys >= maxPoints || corridor[polys - 1] != toPoly)
        return false;

    float points[maxPoints * 3];
    unsigned char flags[maxPoints];
    int count = 0;
    dtStatus const corners = query->findStraightPath(start, end, corridor, polys, points, flags, nullptr, &count, maxPoints);
    if (!dtStatusSucceed(corners) || count < 2 || count >= maxPoints || !(flags[count - 1] & DT_STRAIGHTPATH_END))
        return false;
    float routeLength = 0.0f;
    for (int i = 0; i < count; ++i)
    {
        if (flags[i] & DT_STRAIGHTPATH_OFFMESH_CONNECTION)
            return false;
        float const* point = points + i * 3;
        Position const pos(point[2], point[0], point[1], 0.0f);
        float floor = 0.0f;
        if (!Ground(bot, pos, floor) || !SameTerrainContext(bot, zone, pos))
            return false;
        if (!i)
            continue;
        float const* prev = point - 3;
        float const span = std::hypot(point[2] - prev[2], point[0] - prev[0]);
        routeLength += span;
        if (routeLength > 300.0f)
            return false;
        unsigned const steps = unsigned(std::ceil(span / 12.0f));
        for (unsigned step = 1; step < steps; ++step)
        {
            float const scale = float(step) / float(steps);
            Position const mid(prev[2] + scale * (point[2] - prev[2]), prev[0] + scale * (point[0] - prev[0]),
                prev[1] + scale * (point[1] - prev[1]), 0.0f);
            if (!Ground(bot, mid, floor) || !SameTerrainContext(bot, zone, mid))
                return false;
        }
    }
    return true;
}

bool NearHuman(Player const& bot, Destination const& dest, bool avoidVisibility, bool checkOrigin)
{
    Map const* map = bot.GetMap();
    Position const& point = dest.position;
    float const visibility = map->GetVisibilityRange(dest.zone, dest.area);
    for (auto const& ref : map->GetPlayers())
    {
        Player const* player = ref.getSource();
        if (!player || !player->GetSession() || player->GetSession()->IsBotSession() ||
            !player->IsInWorld() || player->IsTeleportPending() ||
            !bot.InSamePhase(player) || !bot.InSamePhaseId(player))
            continue;
        if (checkOrigin && player->isAlive() && bot.IsValidAttackTarget(player) &&
            bot.GetExactDistSq(player) < 35.0f * 35.0f)
            return true;
        float const distance = player->GetExactDistSq(&point);
        if (distance < 20.0f * 20.0f)
            return true;
        if (avoidVisibility && distance < visibility * visibility &&
            map->isInLineOfSight(point.GetPositionX(), point.GetPositionY(), point.GetPositionZ() + 1.5f,
                player->GetPositionX(), player->GetPositionY(), player->GetPositionZ() + 1.5f, bot.GetPhases()))
            return true;
    }
    return false;
}

void RegisterEscort(ObjectGuid player)
{
    auto& escorts = ActiveEscorts();
    std::lock_guard<std::mutex> guard(escorts.lock);
    ++escorts.counts[player];
}

void UnregisterEscort(ObjectGuid player)
{
    auto& escorts = ActiveEscorts();
    std::lock_guard<std::mutex> guard(escorts.lock);
    auto const found = escorts.counts.find(player);
    if (found != escorts.counts.end() && --found->second == 0)
        escorts.counts.erase(found);
}

bool HasEscort(Player const& bot)
{
    auto& escorts = ActiveEscorts();
    std::lock_guard<std::mutex> guard(escorts.lock);
    return escorts.counts.count(bot.GetGUID()) != 0;
}
}
