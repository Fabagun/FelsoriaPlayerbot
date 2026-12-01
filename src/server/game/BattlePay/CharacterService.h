
#ifndef _sCharService
#define _sCharService

class CharacterService
{
	CharacterService() = default;
	~CharacterService() = default;
	
public:
    void SetRename(Player* player);
    void ChangeFaction(Player* player);
    void ChangeRace(Player* player);
    void Customize(Player* player);
    void Boost(Player* player);
    static constexpr uint32 Level100ProductId = 100;
    static constexpr uint32 Level110ProductId = 109;
    static uint32 GetBoostLevel(uint32 productId);
    bool HasLevel100BoostSchema() const;
    bool HasLevel100BoostReceipt(uint32 accountId, uint64 guid, uint64 entitlementId) const;
    bool CanStartLevelBoost(Player* player, uint32 productId, bool rewardsSaved = false) const;
    uint32 ResolveLevelBoostSpec(Player const* player) const;
    void ApplyPendingBoost(Player* player);
    void RestoreDeletedCharacter(WorldSession* session);

	static CharacterService* instance();
};

#define sCharacterService CharacterService::instance()

#endif
