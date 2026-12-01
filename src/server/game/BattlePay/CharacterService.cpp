#include "CharacterService.h"
#include "QuestData.h"
#include "DatabaseEnv.h"
#include "DB2Stores.h"
#include "Log.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Player.h"
#include "WorldSession.h"
#include "BattlePayMgr.h"
#include "Chat.h" // FELSORIA_BOOST100_CLAIM_HOTFIX_V1
#include "ObjectMgr.h"
#include "Item.h"
#include "Bag.h"
#include "Mail.h"
#include "Map.h"
#include <algorithm>
#include <array>
#include <memory>
extern DB2Storage<CharacterLoadoutEntry> sCharacterLoadoutStore;
extern DB2Storage<CharacterLoadoutItemEntry> sCharacterLoadoutItemStore;

constexpr uint32 CharacterService::Level100ProductId;
constexpr uint32 CharacterService::Level110ProductId;

CharacterService* CharacterService::instance()
{
    static CharacterService instance;
    return &instance;
}

void CharacterService::SetRename(Player* player)
{
    player->SetAtLoginFlag(AT_LOGIN_RENAME);

    auto stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_ADD_AT_LOGIN_FLAG);
    stmt->setUInt16(0, AT_LOGIN_RENAME);
    stmt->setUInt64(1, player->GetGUID().GetCounter());
    CharacterDatabase.Execute(stmt);
}

void CharacterService::ChangeFaction(Player* player)
{
    player->SetAtLoginFlag(AT_LOGIN_CHANGE_FACTION);

    auto stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_ADD_AT_LOGIN_FLAG);
    stmt->setUInt16(0, AT_LOGIN_CHANGE_FACTION);
    stmt->setUInt64(1, player->GetGUID().GetCounter());
    CharacterDatabase.Execute(stmt);
}

void CharacterService::ChangeRace(Player* player)
{
    player->SetAtLoginFlag(AT_LOGIN_CHANGE_RACE);

    auto stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_ADD_AT_LOGIN_FLAG);
    stmt->setUInt16(0, AT_LOGIN_CHANGE_RACE);
    stmt->setUInt64(1, player->GetGUID().GetCounter());
    CharacterDatabase.Execute(stmt);
}

void CharacterService::Customize(Player* player)
{
    player->SetAtLoginFlag(AT_LOGIN_CUSTOMIZE);

    auto stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_ADD_AT_LOGIN_FLAG);
    stmt->setUInt16(0, AT_LOGIN_CUSTOMIZE);
    stmt->setUInt64(1, player->GetGUID().GetCounter());
    CharacterDatabase.Execute(stmt);
}

void CharacterService::Boost(Player* player)
{
    player->GetSession()->AddAuthFlag(AT_AUTH_FLAG_90_LVL_UP);
}

void CharacterService::RestoreDeletedCharacter(WorldSession* session)
{
    session->AddAuthFlag(AT_AUTH_FLAG_RESTORE_DELETED_CHARACTER);
}

namespace
{
    void LearnBoostSkillLineSpells(Player* player, uint32 skillLineId)
    {
        if (!player || !skillLineId)
            return;

        uint64 const raceMask = player->getRaceMask();
        uint32 const classMask = player->getClassMask();

        for (SkillLineAbilityEntry const* ability :
             sDB2Manager._skillLineAbilityContainer[skillLineId])
        {
            if (!ability || !ability->Spell)
                continue;

            SpellInfo const* spellInfo =
                sSpellMgr->GetSpellInfo(ability->Spell);

            if (!spellInfo ||
                player->HasSpell(ability->Spell) ||
                !SpellMgr::IsSpellValid(spellInfo, player, false))
            {
                continue;
            }

            if (ability->AcquireMethod !=
                    SKILL_LINE_ABILITY_LEARNED_ON_SKILL_VALUE &&
                ability->AcquireMethod !=
                    SKILL_LINE_ABILITY_LEARNED_ON_SKILL_LEARN &&
                ability->AcquireMethod !=
                    SKILL_LINE_ABILITY_NOT_AUTO_LEARN)
            {
                continue;
            }

            if (ability->RaceMask &&
                !(ability->RaceMask & raceMask))
            {
                continue;
            }

            if (ability->ClassMask &&
                !(ability->ClassMask & classMask))
            {
                continue;
            }

            if (player->getLevel() < spellInfo->SpellLevel)
                continue;

            player->learnSpell(
                ability->Spell,
                true,
                ability->SkillLine);
        }
    }

    void LearnBoostClassSpells(Player* player)
    {
        if (!player)
            return;

        uint32 generalSkillLine = 0;
        uint32 classSkillLine = 0;

        switch (player->getClass())
        {
            case CLASS_WARRIOR:
                generalSkillLine = SKILL_GENERAL_WARRIOR;
                classSkillLine = SKILL_WARRIOR;
                break;
            case CLASS_PALADIN:
                generalSkillLine = SKILL_GENERAL_PALADIN;
                break;
            case CLASS_HUNTER:
                generalSkillLine = SKILL_GENERAL_HUNTER;
                break;
            case CLASS_ROGUE:
                generalSkillLine = SKILL_GENERAL_ROGUE;
                classSkillLine = SKILL_ROGUE;
                break;
            case CLASS_PRIEST:
                generalSkillLine = SKILL_GENERAL_PRIEST;
                break;
            case CLASS_DEATH_KNIGHT:
                generalSkillLine = SKILL_GENERAL_DEATH_KNIGHT;
                break;
            case CLASS_SHAMAN:
                generalSkillLine = SKILL_GENERAL_SHAMAN;
                classSkillLine = SKILL_SHAMAN;
                break;
            case CLASS_MAGE:
                generalSkillLine = SKILL_GENERAL_MAGE;
                classSkillLine = SKILL_MAGE;
                break;
            case CLASS_WARLOCK:
                generalSkillLine = SKILL_GENERAL_WARLOCK;
                classSkillLine = SKILL_WARLOCK;
                break;
            case CLASS_MONK:
                classSkillLine = SKILL_MONK;
                break;
            case CLASS_DRUID:
                generalSkillLine = SKILL_GENERAL_DRUID;
                break;
            case CLASS_DEMON_HUNTER:
                classSkillLine = SKILL_DEMON_HUNTER;
                break;
            default:
                return;
        }

        LearnBoostSkillLineSpells(player, generalSkillLine);

        if (classSkillLine != generalSkillLine)
            LearnBoostSkillLineSpells(player, classSkillLine);

        player->LearnSpecializationSpells();
    }
    #include "FelsoriaBoost100.inc"

    using Level110BoostBags = std::array<std::unique_ptr<Item>, INVENTORY_SLOT_BAG_END - INVENTORY_SLOT_BAG_START>;

    bool CreateLevel110BoostBags(Player* player, Level110BoostBags& bags)
    {
        for (auto& reward : bags)
        {
            reward.reset(Item::CreateItem(41599, 1, player));
            Bag* bag = reward ? reward->ToBag() : nullptr;
            if (!bag || bag->GetBagSize() != 20)
                return false;
        }
        return true;
    }

    bool CanReplaceLevel110BoostBag(Bag* oldBag, Bag* newBag)
    {
        if (!oldBag)
            return true;
        if (oldBag->GetBagSize() >= newBag->GetBagSize() || oldBag->IsInTrade() || oldBag->IsInUse())
            return false;

        for (uint32 index = 0; index < oldBag->GetBagSize(); ++index)
            if (Item* item = oldBag->GetItemByPos(index))
                if (item->IsInTrade() || item->IsInUse() || item->m_lootGenerated || !item->GetTemplate() ||
                    !ItemCanGoIntoBag(item->GetTemplate(), newBag->GetTemplate()))
                    return false;
        return true;
    }

    void DeliverLevel110BoostBags(Player* player, Level110BoostBags& bags, SQLTransaction& transaction)
    {
        MailDraft mail("Felsoria Level 110 Boost", "Here are your spare boost bags or the bags replaced by the boost.");
        bool hasAttachments = false;
        for (uint8 slot = INVENTORY_SLOT_BAG_START; slot < INVENTORY_SLOT_BAG_END; ++slot)
        {
            auto& reward = bags[slot - INVENTORY_SLOT_BAG_START];
            Bag* newBag = reward->ToBag();
            Item* equipped = player->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
            Bag* oldBag = equipped ? equipped->ToBag() : nullptr;
            uint16 destination = 0;
            bool const canEquip = (!equipped || oldBag) && CanReplaceLevel110BoostBag(oldBag, newBag) &&
                player->CanEquipItem(slot, destination, newBag, oldBag != nullptr) == EQUIP_ERR_OK &&
                destination == uint16((INVENTORY_SLOT_BAG_0 << 8) | slot);
            Item* attachment = nullptr;
            if (canEquip)
            {
                if (oldBag)
                {
                    // Match the inventory bag swap: keep each item and its slot in the new bag.
                    for (uint8 index = 0; index < oldBag->GetBagSize(); ++index)
                        if (Item* item = oldBag->GetItemByPos(index))
                        {
                            oldBag->RemoveItem(index, true);
                            newBag->StoreItem(index, item, true);
                            item->SetState(ITEM_CHANGED, player);
                        }
                    player->MoveItemFromInventory(oldBag, true);
                    oldBag->DeleteFromInventoryDB(transaction);
                    attachment = oldBag;
                }
                player->EquipItem(destination, reward.release(), true);
            }
            else
                attachment = reward.release();

            if (attachment)
            {
                // Save owner change, item and mail together with the boost inventory.
                attachment->SetState(ITEM_CHANGED, nullptr);
                attachment->SetOwnerGUID(ObjectGuid::Empty);
                attachment->SaveToDB(transaction);
                mail.AddItem(attachment);
                hasAttachments = true;
            }
        }

        if (hasAttachments)
            mail.SendMailTo(transaction, MailReceiver(player), MailSender(MAIL_NORMAL, 0, MAIL_STATIONERY_GM));
    }

    void TeleportBoostedCharacter(Player* player, uint32 productId)
    {
        bool const isDemonHunter = player->getClass() == CLASS_DEMON_HUNTER;
        bool const deathKnightStart = player->getClass() == CLASS_DEATH_KNIGHT && player->GetMapId() == 609;
        bool const demonHunterStart = isDemonHunter &&
            (player->GetMapId() == 1481 || player->GetMapId() == 1494);
        bool const leavingStarterZone = deathKnightStart || demonHunterStart;
        if (!leavingStarterZone && (productId != CharacterService::Level110ProductId || isDemonHunter))
            return;

        bool const alliance = player->GetTeamId() == TEAM_ALLIANCE;
        WorldLocation const destination = alliance ?
            WorldLocation(0, -8543.563477f, 461.028870f, 104.730820f, 5.350924f) :
            WorldLocation(1, 1465.133179f, -4416.354492f, 25.454123f, 0.180618f);
        if (leavingStarterZone)
            player->SetHomebind(destination, alliance ? 5390 : 1637);
        if (!player->TeleportTo(destination))
            TC_LOG_ERROR(LOG_FILTER_CHARACTER, "FELSORIA_BOOST_TELEPORT_FAILED guid=" UI64FMTD " product=%u",
                player->GetGUID().GetCounter(), productId);
    }

    void ConfirmLevel110Boost(Player* player, uint32 accountId, uint64 entitlementId, uint64 distributionId,
        FelsoriaDynamicLifecycle::Receipt const& saved, uint32 attempt)
    {
        WorldSession* session = player->GetSession();
        if (!session || session->GetAccountId() != accountId)
            return;

        int const saveStatus = saved->load();
        if (saveStatus == 1 && !player->IsBeingTeleported())
        {
            LoginDatabase.DirectPExecute("UPDATE account_character_boost SET state=2,completed_at=NOW() "
                "WHERE id=" UI64FMTD " AND account_id=%u AND state=1", entitlementId, accountId);
            if (LoginDatabase.PQuery("SELECT id FROM account_character_boost WHERE id=" UI64FMTD
                " AND account_id=%u AND state=2", entitlementId, accountId))
            {
                TeleportBoostedCharacter(player, CharacterService::Level110ProductId);
                session->GetBattlePayMgr()->SendBattlePayDistribution(CharacterService::Level110ProductId,
                    Battlepay::DistributionStatus::BATTLE_PAY_DIST_STATUS_FINISHED,
                    distributionId, player->GetGUID());
                ChatHandler(session).SendSysMessage("Level 110 boost completed.");
                TC_LOG_INFO(LOG_FILTER_CHARACTER, "FELSORIA_BOOST110_COMPLETE account=%u guid=" UI64FMTD
                    " entitlement=" UI64FMTD, accountId, player->GetGUID().GetCounter(), entitlementId);
                return;
            }
        }

        if (saveStatus >= 0 && attempt < 120)
        {
            player->AddDelayedEvent(500, [player, accountId, entitlementId, distributionId, saved, attempt]()
            {
                ConfirmLevel110Boost(player, accountId, entitlementId, distributionId, saved, attempt + 1);
            });
            return;
        }

        TC_LOG_ERROR(LOG_FILTER_CHARACTER,
            "FELSORIA_BOOST110_SAVE_NOT_CONFIRMED account=%u entitlement=" UI64FMTD " status=%d",
            accountId, entitlementId, saveStatus);
        ChatHandler(session).SendSysMessage(
            "Level 110 boost completion could not be confirmed. Report this message before purchasing another boost.");
    }

    void FinishCharacterBoostGear(
        Player* player,
        uint32 accountId,
        uint64 characterGuid,
        uint64 entitlementId,
        uint32 specializationId,
        uint32 productId,
        uint64 distributionId,
        uint32 attempt)
    {
        if (!player || !player->IsInWorld() || !player->GetSession())
            return;

        if (player->GetSession()->GetAccountId() != accountId ||
            player->GetGUID().GetCounter() != characterGuid)
            return;

        bool const level110 = productId == CharacterService::Level110ProductId;
        if (!player->IsSettingFinish() || (level110 && player->IsBeingTeleported()))
        {
            if (attempt >= 240)
            {
                TC_LOG_ERROR(LOG_FILTER_CHARACTER,
                    "CHARACTER_BOOST_RESET_TIMEOUT account=%u guid=" UI64FMTD
                    " entitlement=" UI64FMTD " attempts=%u",
                    accountId, characterGuid, entitlementId, attempt);
                return;
            }

            player->AddDelayedEvent(250,
                [player, accountId, characterGuid, entitlementId,
                 specializationId, productId, distributionId, attempt]()
                {
                    FinishCharacterBoostGear(
                        player, accountId, characterGuid,
                        entitlementId, specializationId, productId, distributionId, attempt + 1);
                });
            return;
        }

        Level110BoostBags bags;
        if (level110 && !CreateLevel110BoostBags(player, bags))
        {
            TC_LOG_ERROR(LOG_FILTER_CHARACTER,
                "FELSORIA_BOOST110_BAGS_UNAVAILABLE guid=" UI64FMTD " entitlement=" UI64FMTD,
                characterGuid, entitlementId);
            return;
        }

        if (!player->EquipCharacterBoostGear())
        {
            TC_LOG_ERROR(LOG_FILTER_CHARACTER,
                "CHARACTER_BOOST_GEAR_FAILED account=%u guid=" UI64FMTD
                " entitlement=" UI64FMTD " specialization=%u",
                accountId, characterGuid, entitlementId, specializationId);
            return;
        }

        // Restore the normal level and specialization spell set after the
        // PlayerBot reset removed and rebuilt the character spells.
        player->UpdateSkillsForLevel();
        player->LearnDefaultSkills();
        player->LearnDefaultSpells();
        player->InitTalentForLevel();
        player->LearnSpecializationSpells();
        LearnBoostClassSpells(player);
        player->SendTalentsInfoData(false);
        player->UpdateAllStats();
        player->SetFullHealth();

        // Grant gold only after the Marks of Honor fit in inventory.
        static uint32 const MarkOfHonorItemId = 137642;
        static uint32 const MarkOfHonorCount = 12;
        if (!player->AddItem(MarkOfHonorItemId, MarkOfHonorCount))
        {
            TC_LOG_ERROR(LOG_FILTER_CHARACTER,
                "CHARACTER_BOOST_MARK_OF_HONOR_FAILED account=%u guid=" UI64FMTD
                " entitlement=" UI64FMTD,
                accountId, characterGuid, entitlementId);
            return;
        }

        static int64 const BoostGold = 30000LL * GOLD;
        player->ModifyMoney(BoostGold);

        TC_LOG_INFO(
            LOG_FILTER_CHARACTER,
            "CHARACTER_BOOST_GOLD_GRANTED account=%u guid=" UI64FMTD
            " entitlement=" UI64FMTD " copper=" UI64FMTD,
            accountId,
            characterGuid,
            entitlementId,
            uint64(BoostGold));
        if (!level110)
            TeleportBoostedCharacter(player, productId);

        // The boost skips the Demon Hunter starting-zone finale.
        // Persist the faction-specific terminal quest so Legion-intro phasing
        // starts at Khadgar instead of sending the boosted DH back through the starter zone.
        if (player->getClass() == CLASS_DEMON_HUNTER)
        {
            player->SetIllidariChoice(40374, true);

            uint32 terminalQuestId = player->GetTeamId() == TEAM_ALLIANCE ? 39689 : 39690;

            if (!player->GetQuestRewardStatus(terminalQuestId))
            {
                if (Quest const* quest = sQuestDataStore->GetQuestTemplate(terminalQuestId))
                {
                    if (player->GetQuestStatus(terminalQuestId) == QUEST_STATUS_NONE)
                        player->AddQuest(quest, nullptr);

                    if (player->GetQuestStatus(terminalQuestId) != QUEST_STATUS_REWARDED)
                    {
                        player->CompleteQuest(terminalQuestId);
                        player->RewardQuest(quest, 0, player);
                    }
                }
            }
        }

        if (level110)
        {
            SQLTransaction transaction = CharacterDatabase.BeginTransaction();
            DeliverLevel110BoostBags(player, bags, transaction);
            auto const saved = std::make_shared<std::atomic<int>>(0);
            player->SaveToDB(false, 0, transaction, saved);
            player->AddDelayedEvent(250, [player, accountId, entitlementId, distributionId, saved]()
            {
                ConfirmLevel110Boost(player, accountId, entitlementId, distributionId, saved, 1);
            });
            return;
        }

        player->SaveToDB();

        // Consume the entitlement only after every required operation succeeded.
        LoginDatabase.PExecute(
            "UPDATE account_character_boost "
            "SET state = 2, completed_at = NOW() "
            "WHERE id = " UI64FMTD " AND account_id = %u AND state = 1",
            entitlementId, accountId);
        TC_LOG_INFO(LOG_FILTER_CHARACTER,
            "CHARACTER_BOOST_CORE_READY account=%u guid=" UI64FMTD
            " entitlement=" UI64FMTD " specialization=%u level=%u attempts=%u",
            accountId, characterGuid, entitlementId,
            specializationId, player->getLevel(), attempt);
    }
}

uint32 CharacterService::GetBoostLevel(uint32 productId)
{
    switch (productId)
    {
        case Level100ProductId: return 100;
        case Level110ProductId: return 110;
        default: return 0;
    }
}

bool CharacterService::HasLevel100BoostSchema() const
{
    return bool(CharacterDatabase.Query("SELECT version FROM felsoria_boost100_schema WHERE id=1 AND version=1"));
}

bool CharacterService::HasLevel100BoostReceipt(uint32 accountId, uint64 guid, uint64 entitlementId) const
{
    return bool(CharacterDatabase.PQuery("SELECT entitlement_id FROM felsoria_boost100_completed "
        "WHERE entitlement_id=" UI64FMTD " AND guid=" UI64FMTD " AND account_id=%u", entitlementId, guid, accountId));
}

bool CharacterService::CanStartLevelBoost(Player* player, uint32 productId, bool rewardsSaved) const
{
    uint32 const level = GetBoostLevel(productId);
    if (!level || !player || !player->GetSession() || player->GetSession()->IsAccountBotSession() ||
        player->GetSession()->IsBotSession() || player->IsPlayerBot() || player->GetSession()->GetPlayer() != player ||
        (player->getLevel() >= level && !rewardsSaved) || !player->IsInWorld() || !player->isAlive() ||
        player->IsBeingTeleported() || player->isInCombat() || player->InBattleground() ||
        player->GetTransport() || player->GetVehicleBase() || player->isInFlight() || !player->IsSettingFinish())
        return false;

    return productId != Level100ProductId ||
        (!player->FelsoriaBoost100InProgress && !player->GetMap()->IsDungeon() &&
         !player->HasUnitState(UNIT_STATE_STUNNED | UNIT_STATE_CASTING));
}

uint32 CharacterService::ResolveLevelBoostSpec(Player const* player) const
{
    uint32 const currentSpec = player->GetSpecializationId();
    uint32 const primarySpec = player->GetPrimarySpecialization();
    uint32 fallbackSpec = 0;
    for (uint32 i = 0; i < MAX_SPECIALIZATIONS; ++i)
        if (ChrSpecializationEntry const* spec = sDB2Manager.GetChrSpecializationByIndex(player->getClass(), i))
        {
            if (spec->ID == currentSpec)
                return currentSpec;
            if (!fallbackSpec || spec->ID == primarySpec)
                fallbackSpec = spec->ID;
        }
    return fallbackSpec;
}

void CharacterService::ApplyPendingBoost(Player* player)
{
    if (!player || !player->GetSession() || player->GetSession()->IsBotSession())
        return;

    uint32 const accountId = player->GetSession()->GetAccountId();
    uint64 const characterGuid = player->GetGUID().GetCounter();

    // Repair old Demon Hunter boosts by entitlement, including during login recovery.
    if (player->getClass() == CLASS_DEMON_HUNTER)
    {
        QueryResult completedBoost = LoginDatabase.PQuery(
            "SELECT id FROM account_character_boost WHERE account_id = %u "
            "AND target_guid = " UI64FMTD " AND state = 2 LIMIT 1", accountId, characterGuid);
        if (completedBoost)
        {
            if (player->SetIllidariChoice(40374, true))
                player->SaveToDB();
        }
        else if (uint32 marker = player->GetIllidariChoice())
        {
            if (player->SetIllidariChoice(marker))
                player->SaveToDB();
        }
    }

    QueryResult result = LoginDatabase.PQuery(
        "SELECT id, specialization_id, state, product_id, distribution_id "
        "FROM account_character_boost "
        "WHERE account_id = %u AND target_guid = " UI64FMTD " "
        "AND state = 1 "
        "ORDER BY id LIMIT 1",
        accountId, characterGuid);

    if (!result)
        return;

    Field* fields = result->Fetch();
    uint64 const entitlementId = fields[0].GetUInt64();
    uint32 specializationId = fields[1].GetUInt32();
    uint8 const previousState = fields[2].GetUInt8();
    uint32 const productId = fields[3].GetUInt32();
    uint64 const distributionId = fields[4].GetUInt64();

    if (!specializationId && GetBoostLevel(productId))
        specializationId = ResolveLevelBoostSpec(player);

    ChrSpecializationEntry const* selectedSpec = nullptr;
    uint32 selectedIndex = MAX_SPECIALIZATIONS;

    for (uint32 index = 0; index < MAX_SPECIALIZATIONS; ++index)
    {
        ChrSpecializationEntry const* specialization =
            sDB2Manager.GetChrSpecializationByIndex(player->getClass(), index);

        if (specialization && specialization->ID == specializationId)
        {
            selectedSpec = specialization;
            selectedIndex = index;
            break;
        }
    }

    if (!selectedSpec)
    {
        TC_LOG_ERROR(LOG_FILTER_CHARACTER,
            "CHARACTER_BOOST_INVALID_SPEC account=%u guid=" UI64FMTD
            " entitlement=" UI64FMTD " specialization=%u class=%u",
            accountId, characterGuid, entitlementId,
            specializationId, player->getClass());
        return;
    }

    if (productId == Level100ProductId)
    {
        if (player->FelsoriaBoost100InProgress)
        {
            ChatHandler(player->GetSession()).SendSysMessage("Boost 100 is already processing. Please wait.");
            return;
        }
        player->FelsoriaBoost100InProgress = true;
        ChatHandler(player->GetSession()).SendSysMessage("Boost 100: pending purchase found; checking rewards.");
        player->AddDelayedEvent(500,
            [player, accountId, characterGuid, entitlementId, distributionId, specializationId, selectedIndex]()
            {
                ApplyFelsoriaLevel100Boost(player, accountId, characterGuid, entitlementId, distributionId,
                    specializationId, selectedIndex, 1);
            });
        return;
    }

    player->ActivateTalentGroup(selectedSpec);

    if (!player->ResetPlayerToLevel(110, selectedIndex, false))
    {
        TC_LOG_ERROR(LOG_FILTER_CHARACTER,
            "CHARACTER_BOOST_RESET_START_FAILED account=%u guid=" UI64FMTD
            " entitlement=" UI64FMTD " specialization=%u previousState=%u",
            accountId, characterGuid, entitlementId,
            specializationId, previousState);
        return;
    }

    TC_LOG_INFO(LOG_FILTER_CHARACTER,
        "CHARACTER_BOOST_RESET_STARTED account=%u guid=" UI64FMTD
        " entitlement=" UI64FMTD " specialization=%u specIndex=%u",
        accountId, characterGuid, entitlementId,
        specializationId, selectedIndex);

    player->AddDelayedEvent(250,
        [player, accountId, characterGuid, entitlementId, specializationId, productId, distributionId]()
        {
            FinishCharacterBoostGear(
                player, accountId, characterGuid,
                entitlementId, specializationId, productId, distributionId, 1);
        });
}

