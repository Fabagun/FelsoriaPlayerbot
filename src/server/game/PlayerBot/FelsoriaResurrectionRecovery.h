#ifndef FELSORIA_RESURRECTION_RECOVERY_H
#define FELSORIA_RESURRECTION_RECOVERY_H

#include "FelsoriaResurrectionRecoveryPolicy.h"
#include "ObjectGuid.h"
#include "Position.h"
#include <memory>

class Creature;
class Player;

namespace FelsoriaResurrectionRecovery
{
struct Destination
{
    Position position;
    Position objective;
    std::uint32_t map = 0, zone = 0, area = 0, instance = 0, observer = 0;
};

void LoadSettings();
bool Enabled();
std::shared_ptr<Settings const> GetSettings();
bool TakeSearchSlot(std::uint32_t map, std::uint32_t instance, bool camp);
bool Ground(Player const& bot, Position const& point, float& floor);
bool NearGraveyard(std::uint32_t map, Position const& point);
bool SafeRoute(Player const& bot, std::uint32_t zone, Position const& origin, Position const& objective);
bool NearHuman(Player const& bot, Destination const& destination, bool avoidVisibility, bool checkOrigin);
void RegisterEscort(ObjectGuid player);
void UnregisterEscort(ObjectGuid player);
bool HasEscort(Player const& bot);

inline Point ToPoint(Position const& pos) { return {pos.GetPositionX(), pos.GetPositionY(), pos.GetPositionZ()}; }
}

#endif
