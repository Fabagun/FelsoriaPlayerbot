/*
 * Copyright (C) 2008-2012 TrinityCore <http://www.trinitycore.org/>
 * Copyright (C) 2005-2009 MaNGOS <http://getmangos.com/>
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the
 * Free Software Foundation; either version 2 of the License, or (at your
 * option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public License for
 * more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program. If not, see <http://www.gnu.org/licenses/>.
 */

#include "WorldSession.h"
#include "Containers.h"
#include "HotfixPackets.h"
#include "DB2Store.h"
#include "Configuration/Config.h"
#include "ConditionMgr.h"
#include "Item.h"
#include "Log.h"
#include "Player.h"
#include "UpdateData.h"
#include <map>
#include <set>
#include <utility>

namespace FelsoriaNativeArtifactSkins
{
    namespace
    {
        constexpr uint32 LastSyntheticId = 65520;
        constexpr uint32 QuestBitCount = (PLAYER_FIELD_HONOR - PLAYER_FIELD_QUEST_COMPLETED) * 32u;
        static_assert(QuestBitCount > 1 && QuestBitCount <= 65535, "Quest bit capacity must fit in QuestV2");

        struct Unlock
        {
            PlayerConditionEntry const* Original;
            uint16 QuestBit;
            uint16 Field;
            uint32 Mask;
        };

        // The same synthetic numeric ID identifies the matching QuestV2 and PlayerCondition rows.
        struct UnlockTables
        {
            std::map<uint32, Unlock> BySyntheticId;
            std::map<uint32, uint32> ByAppearance;
            std::map<uint32, std::set<uint32>> ByArtifact;
            std::map<uint16, uint32> ReservedMasks;
        };

        UnlockTables Tables;

        template<typename Entry>
        class HotfixRowWriter : private DB2Storage<Entry>
        {
        public:
            explicit HotfixRowWriter(DB2Storage<Entry> const& source)
                : DB2Storage<Entry>(source.GetFileName().c_str(), source.GetLoadInfo()) { }

            void Write(Entry const& row, uint32 locale, ByteBuffer& data) const
            {
                this->WriteRecordData(reinterpret_cast<char const*>(&row), locale, data);
            }
        };

        template<typename Entry>
        void WriteRow(DB2Storage<Entry> const& source, Entry const& row, uint32 locale, ByteBuffer& data)
        {
            HotfixRowWriter<Entry>(source).Write(row, locale, data);
        }
    }

    void RegisterHotfixes()
    {
        if (!sConfigMgr->GetBoolDefault("Felsoria.NativeArtifactSkins", true) || !Tables.ByAppearance.empty())
            return;

        std::set<uint16> usedQuestBits;
        for (QuestV2Entry const* quest : sQuestV2Store)
            usedQuestBits.insert(quest->UniqueBitFlag);

        UnlockTables pending;
        std::map<uint32, uint32> syntheticIdByCondition;
        uint32 nextId = LastSyntheticId;
        uint32 nextBit = QuestBitCount - 1;
        uint32 missingData = 0;
        for (ArtifactAppearanceEntry const* appearance : sArtifactAppearanceStore)
        {
            if (appearance->ID <= 0 || appearance->UnlockPlayerConditionID <= 0)
                continue;

            auto const* set = sArtifactAppearanceSetStore.LookupEntry(appearance->ArtifactAppearanceSetID);
            auto const* original = sPlayerConditionStore.LookupEntry(appearance->UnlockPlayerConditionID);
            if (!set || !set->ArtifactID || !original || !original->FailureDescription ||
                (original->ModifierTreeID && !sModifierTreeStore.HasRecord(original->ModifierTreeID)))
            {
                ++missingData;
                continue;
            }

            auto condition = syntheticIdByCondition.find(original->ID);
            if (condition == syntheticIdByCondition.end())
            {
                while (nextId && (sQuestV2Store.HasRecord(nextId) || sPlayerConditionStore.HasRecord(nextId)))
                    --nextId;
                while (nextBit && usedQuestBits.count(uint16(nextBit)))
                    --nextBit;
                if (!nextId || !nextBit)
                {
                    TC_LOG_ERROR(LOG_FILTER_SERVER_LOADING, "FELSORIA_ARTIFACT_NATIVE disabled: insufficient free DB2 IDs or quest bits.");
                    return;
                }

                uint16 const field = uint16(PLAYER_FIELD_QUEST_COMPLETED + (nextBit - 1) / 32);
                uint32 const mask = uint32(1) << ((nextBit - 1) % 32);
                pending.BySyntheticId.emplace(nextId, Unlock{original, uint16(nextBit), field, mask});
                pending.ReservedMasks[field] |= mask;
                condition = syntheticIdByCondition.emplace(original->ID, nextId).first;
                --nextId;
                --nextBit;
            }

            pending.ByAppearance.emplace(appearance->ID, condition->second);
            pending.ByArtifact[set->ArtifactID].insert(condition->second);
        }

        if (pending.ByAppearance.empty())
        {
            TC_LOG_ERROR(LOG_FILTER_SERVER_LOADING, "FELSORIA_ARTIFACT_NATIVE disabled: no usable artifact appearance conditions.");
            return;
        }

        Tables = std::move(pending);
        for (auto const& record : Tables.BySyntheticId)
        {
            sDB2Manager.InsertNewHotfix(sQuestV2Store.GetTableHash(), record.first);
            sDB2Manager.InsertNewHotfix(sPlayerConditionStore.GetTableHash(), record.first);
        }
        for (auto const& record : Tables.ByAppearance)
            sDB2Manager.InsertNewHotfix(sArtifactAppearanceStore.GetTableHash(), record.first);

        TC_LOG_INFO(LOG_FILTER_SERVER_LOADING, "FELSORIA_ARTIFACT_NATIVE ready appearances=%u conditions=%u artifacts=%u missing_data=%u.",
            uint32(Tables.ByAppearance.size()), uint32(Tables.BySyntheticId.size()), uint32(Tables.ByArtifact.size()), missingData);
    }

    bool WriteRecord(uint32 tableHash, uint32 id, uint32 locale, ByteBuffer& data)
    {
        if (Tables.ByAppearance.empty())
            return false;

        if (tableHash == sArtifactAppearanceStore.GetTableHash())
        {
            auto const appearance = Tables.ByAppearance.find(id);
            if (appearance == Tables.ByAppearance.end())
                return false;

            ArtifactAppearanceEntry row = *sArtifactAppearanceStore.AssertEntry(id);
            row.UnlockPlayerConditionID = appearance->second;
            WriteRow(sArtifactAppearanceStore, row, locale, data);
            return true;
        }

        bool const isQuest = tableHash == sQuestV2Store.GetTableHash();
        if (!isQuest && tableHash != sPlayerConditionStore.GetTableHash())
            return false;

        auto const unlock = Tables.BySyntheticId.find(id);
        if (unlock == Tables.BySyntheticId.end())
            return false;

        if (isQuest)
        {
            QuestV2Entry row{};
            row.ID = id;
            row.UniqueBitFlag = unlock->second.QuestBit;
            WriteRow(sQuestV2Store, row, locale, data);
        }
        else
        {
            PlayerConditionEntry row{};
            row.ID = id;
            row.FailureDescription = unlock->second.Original->FailureDescription;
            row.Flags = 1; // Client-executable condition.
            row.Gender = row.NativeGender = -1;
            row.MinExpansionLevel = row.MaxExpansionLevel = -1;
            row.MinExpansionTier = row.MaxExpansionTier = -1;
            row.ChrSpecializationIndex = row.ChrSpecializationRole = -1;
            row.PowerType = -1;
            row.PrevQuestID[0] = uint16(id);
            WriteRow(sPlayerConditionStore, row, locale, data);
        }
        return true;
    }

    void SyncEntitlementAtForge(Player& player)
    {
        WorldSession* session = player.GetSession();
        if (Tables.ByAppearance.empty() || !session || player.IsPlayerBot() || session->IsAccountBotSession())
            return;

        Item const* artifact = player.GetArtifactWeapon();
        ItemTemplate const* item = artifact ? artifact->GetTemplate() : nullptr;
        bool const owned = session->HasFelsoriaArtifactSkins();
        std::map<uint16, uint32> wanted;
        auto const family = Tables.ByArtifact.find(item ? item->GetArtifactID() : 0);
        if (family != Tables.ByArtifact.end())
            for (uint32 id : family->second)
            {
                Unlock const& unlock = Tables.BySyntheticId.at(id);
                if (owned || sConditionMgr->IsPlayerMeetingCondition(&player, unlock.Original))
                    wanted[unlock.Field] |= unlock.Mask;
            }

        bool changed = false;
        for (auto const& field : Tables.ReservedMasks)
        {
            auto const bits = wanted.find(field.first);
            uint32 const current = player.GetUInt32Value(field.first);
            uint32 const next = (current & ~field.second) | (bits == wanted.end() ? 0 : bits->second);
            if (next != current)
            {
                player.SetUInt32Value(field.first, next);
                changed = true;
            }
        }

        if (!changed)
            return;

        UpdateData update(player.GetMapId());
        player.BuildValuesUpdateBlockForPlayer(&update, &player);
        WorldPacket packet;
        if (update.BuildPacket(&packet))
            player.SendDirectMessage(&packet);
    }
}

void WorldSession::HandleHotfixRequest(WorldPackets::Hotfix::HotfixRequest& packet)
{
    auto const& hotfixes = sDB2Manager.GetHotfixData();
    WorldPackets::Hotfix::HotfixResponse hotfixQueryResponse;
    hotfixQueryResponse.Hotfixes.reserve(packet.Hotfixes.size());
    for (auto hotfixId : packet.Hotfixes)
    {
        if (auto hotfix = Trinity::Containers::MapGetValuePtr(hotfixes, hotfixId))
        {
            auto storage = sDB2Manager.GetStorage(PAIR64_HIPART(hotfixId));
            if (!storage)
                continue;

            WorldPackets::Hotfix::HotfixData hotfixData;
            hotfixData.ID = hotfixId;
            hotfixData.RecordID = *hotfix;
            hotfixData.Data = boost::in_place();
            if (!FelsoriaNativeArtifactSkins::WriteRecord(storage->GetTableHash(), hotfixData.RecordID,
                GetSessionDbcLocale(), *hotfixData.Data))
            {
                if (storage->HasRecord(hotfixData.RecordID))
                    storage->WriteRecord(hotfixData.RecordID, GetSessionDbcLocale(), *hotfixData.Data);
                else
                    hotfixData.Data = boost::none;
            }

            hotfixQueryResponse.Hotfixes.emplace_back(std::move(hotfixData));
        }
    }

    SendPacket(hotfixQueryResponse.Write());
}

void WorldSession::HandleDBQueryBulk(WorldPackets::Hotfix::DBQueryBulk& packet)
{
    auto store = sDB2Manager.GetStorage(packet.TableHash);
    if (!store)
    {
        TC_LOG_DEBUG(LOG_FILTER_GENERAL, "DBQueryBulk:: client requested unused db2 storage: %u; can by finded in DB2Hashes", packet.TableHash);
        return;
    }

    for (auto const& rec : packet.Queries)
    {
        WorldPackets::Hotfix::DBReply response;
        response.TableHash = packet.TableHash;
        response.RecordID = rec.RecordID;

        bool const pilotRecord = FelsoriaNativeArtifactSkins::WriteRecord(packet.TableHash, rec.RecordID,
            GetSessionDbcLocale(), response.Data);
        if (pilotRecord || store->HasRecord(rec.RecordID))
        {
            response.Allow = true;
            response.Timestamp = sWorld->GetGameTime();
            if (!pilotRecord)
                store->WriteRecord(rec.RecordID, GetSessionDbcLocale(), response.Data);
        }
        else
            response.Timestamp = time(nullptr);

        SendPacket(response.Write());
    }
}

void WorldSession::SendHotfixList(int32 version)
{
    SendPacket(WorldPackets::Hotfix::AvailableHotfixes(version, sDB2Manager.GetHotfixData()).Write());
}
