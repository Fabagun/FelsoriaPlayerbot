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

#include "Common.h"
#include "ObjectMgr.h"
#include "BattlePayMgr.h"
#include "FelsoriaArtifactShopPolicy.h"
#include "WorldSession.h"
#include "Player.h"
#include "BattlePayData.h"
#include "DB2Stores.h"
#include "DatabaseEnv.h"
#include "World.h"
#include "Configuration/Config.h"
#include "QuestData.h"
#include "LoginQueryHolder.h"
#include "ScriptMgr.h"
#include "AccountMgr.h"
#include "PetBattle.h"
#include "BattlePetData.h"
#include "CharacterService.h"
#include "CollectionMgr.h"

#include <atomic>
#include <chrono>

namespace
{
    constexpr uint64 BattlePayIdPrefix = 0x1E77800000000000ULL;
    constexpr uint64 BattlePayIdMask = 0x00007FFFFFFFFFFFULL;

    uint64 const BattlePayIdSeed =
        uint64(std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count()) &
        BattlePayIdMask;

    std::atomic<uint64> NextBattlePayId(BattlePayIdSeed);

    uint64 GenerateUniqueBattlePayId()
    {
        uint64 const value =
            NextBattlePayId.fetch_add(1, std::memory_order_relaxed) &
            BattlePayIdMask;

        return BattlePayIdPrefix | value;
    }
}

using namespace Battlepay;

BattlepayManager::BattlepayManager(WorldSession* session)
{
    _session = session;
    _walletName = "Donation points";
}

BattlepayManager::~BattlepayManager() = default;

void BattlepayManager::RegisterStartPurchase(Purchase purchase)
{
    _actualTransaction = purchase;
}

uint64 BattlepayManager::GenerateNewPurchaseID()
{
    return GenerateUniqueBattlePayId();
}

uint64 BattlepayManager::GenerateNewDistributionId()
{
    return GenerateUniqueBattlePayId();
}

Purchase* BattlepayManager::GetPurchase()
{
    return &_actualTransaction;
}

std::string const& BattlepayManager::GetDefaultWalletName() const
{
    return _walletName;
}

BattlePayCurrency BattlepayManager::GetShopCurrency() const
{
    /// @TODO: Move that to config files
    return Krw;
}

bool BattlepayManager::IsAvailable() const
{
    if (AccountMgr::IsModeratorAccount(_session->GetSecurity()))
        return true;

    return sWorld->getBoolConfig(CONFIG_FEATURE_SYSTEM_BPAY_STORE_ENABLED);
}

std::string Product::Serialize() const
{
    std::string res;
    res += "Expansion: " + std::to_string(CURRENT_EXPANSION);
    res += ", Type: " + std::to_string(WebsiteType);
    res += ", Quantity: " + std::to_string(1);
    res += ", IngameShop: " + std::to_string(1);
    res += ", CustomData: " + sScriptMgr->BattlePayGetCustomData(*this);

    uint32 idx = 0;
    for (auto const& itr : Items)
    {
        std::string iconName;
        if (auto itemTemplate = sObjectMgr->GetItemTemplate(itr.ItemID))
        {
            if (auto fileDataId = sDB2Manager.GetItemDIconFileDataId(itr.ItemID))
                iconName = std::to_string(fileDataId);

            switch (WebsiteType)
            {
            case Item:
                res += ", Item(ItemID: " + std::to_string(itr.ItemID) + ", Quality: " + std::to_string(itemTemplate->GetQuality()) + ", Icon: " + iconName + ")";
                break;
            case PackItems:
                res += ", Pack(Icon: " + iconName + ", ItemsEntry: " + std::to_string(itr.ItemID) + ", Num: " + std::to_string(idx) + ")";
                break;
            default:
                break;
            }
        }

        idx++;
    }

    return res;
}

void BattlepayManager::ProcessDelivery(Purchase* purchase)
{
    // _existProducts.insert
    auto player = _session->GetPlayer(); // atm only ingame shop -_-

    auto const& product = sBattlePayDataStore->GetProduct(purchase->ProductID);
    switch (product.WebsiteType)
    {
    case Battlepay::Item:
        for (auto const& itr : product.Items)
            if (player)
                player->AddItem(itr.ItemID, itr.Quantity);
        break;
    case Battlepay::BattlePet:
        if (player)
            for (auto const& itr : product.Items)
                player->AddBattlePetByCreatureId(itr.ItemID, true, true);
        break;
    case Rename:
        if (player)
            sCharacterService->SetRename(player);
        break;
    case Faction:
        if (player)
            sCharacterService->ChangeFaction(player);
        break;
    case DeletedCharacter:
        sCharacterService->RestoreDeletedCharacter(_session);
        break;
    case Customization:
        if (player)
            sCharacterService->Customize(player);
        break;
    case Race:
        if (player)
            sCharacterService->ChangeRace(player);
        break;
    case CharacterBoost:
    {
        uint32 const accountId = _session->GetAccountId();

        LoginDatabase.DirectPExecute(
            "INSERT IGNORE INTO account_character_boost "
            "(account_id, product_id, purchase_id, distribution_id, state) "
            "VALUES (%u, %u, " UI64FMTD ", " UI64FMTD ", 0)",
            accountId,
            purchase->ProductID,
            purchase->PurchaseID,
            purchase->DistributionId);

        QueryResult savedBoost = LoginDatabase.PQuery(
            "SELECT id FROM account_character_boost "
            "WHERE account_id = %u AND distribution_id = " UI64FMTD " "
            "AND product_id = %u AND state = 0",
            accountId,
            purchase->DistributionId,
            purchase->ProductID);

        if (!savedBoost)
        {
            TC_LOG_ERROR(
                LOG_FILTER_SQL,
                "Character boost entitlement could not be saved for account %u; refunding " UI64FMTD " Battle Coins.",
                accountId,
                purchase->CurrentPrice);

            if (player)
                player->ChangeDonateTokenCount(
                    purchase->CurrentPrice,
                    Battlepay::BattlepayCustomType::BattlePayShop,
                    purchase->ProductID);

            break;
        }

        _session->AddAuthFlag(AT_AUTH_FLAG_90_LVL_UP);

        purchase->Status =
            DistributionStatus::BATTLE_PAY_DIST_STATUS_AVAILABLE;

        SendBattlePayDistribution(
            purchase->ProductID,
            purchase->Status,
            purchase->DistributionId);

        TC_LOG_INFO(
            LOG_FILTER_SQL,
            "Character boost purchased: account %u, product %u, distribution " UI64FMTD ".",
            accountId,
            purchase->ProductID,
            purchase->DistributionId);

        break;
    }
    //case Category:
    //    break;
    //case Battlepay::Spell:
    //    break;
    //case Currency:
    //    break;
    //case GuildRename:
    //    break;
    //case Gold:
    //    break;
    //case Level:
    //    break;
    //case PremadeCharacter:
    //    break;
    //case RealmTransfer:
    //    break;
    //case ExpansionTransfer:
    //    break;
    //case Premium:
    //    break;
    //case PackItems:
    //    break;
    //case ItemProfession:
    //    break;
    //case Transmogrification:
    //    break;
    //case CategoryProfession:
    //    break;
    //case CategoryPremade:
    //    break;
    //case ItemMount:
    //    break;
    //case CategoryCharacterManagement:
    //    break;
    //case CategoryRealmTransfer:
    //    break;
    //case CategoryExpansionTransfer:
    //    break;
    //case CategoryGold:
    //    break;
    default:
        break;
    }

    if (!product.ScriptName.empty())
        sScriptMgr->OnBattlePayProductDelivery(_session, product);
}

bool BattlepayManager::AlreadyOwnProduct(uint32 itemId) const
{
    //if (_existProducts.find(productId) != _existProducts.end())
    //    return turue;

    auto const& player = _session->GetPlayer();
    if (player)
    {
        auto itemTemplate = sObjectMgr->GetItemTemplate(itemId);
        if (!itemTemplate)
            return true;

        for (auto itr : itemTemplate->Effects)
            if (itr->TriggerType == ITEM_SPELLTRIGGER_LEARN_SPELL_ID && player->HasSpell(itr->SpellID))
                return true;

        if (player->GetCollectionMgr()->HasToy(itemId))
            return true;
    }

    return false;
}

auto GroupFilterForSession = [](uint32 groupId) -> bool
{
    switch (groupId)
    {
    case ProductGroups::Mount:
    case ProductGroups::Pets:
    case ProductGroups::Services:
    case ProductGroups::Boosts:
    case ProductGroups::Heirlooms:
        return true;
    default:
        return false;
    }
};

auto BattlepayManager::ProductFilter(Product product) -> bool
{
    auto player = _session->GetPlayer();
    if (!player)
    {
        switch (product.WebsiteType)
        {
        case Battlepay::BattlePet:
        case Rename:
        case Faction:
        case DeletedCharacter:
        case Customization:
        case Race:
        case CharacterBoost:
            //case Category:
            //    break;
            //case Battlepay::Spell:
            //    break;
            //case Currency:
            //    break;
            //case GuildRename:
            //    break;
            //case Gold:
            //    break;
            //case Level:
            //    break;
        case PremadeCharacter:
            //    break;
            //case RealmTransfer:
            //    break;
            //case ExpansionTransfer:
            //    break;
        case Premium:
            //    break;
            //case PackItems:
            //    break;
            //case ItemProfession:
            //    break;
            //case Transmogrification:
            //    break;
            //case CategoryProfession:
            //    break;
            //case CategoryPremade:
            //    break;
        case ItemMount:
            //    break;
            //case CategoryCharacterManagement:
            //    break;
            //case CategoryRealmTransfer:
            //    break;
            //case CategoryExpansionTransfer:
            //    break;
            //case CategoryGold:
            //    break;
            return true;
        default:
            return false;
        }
    }

    if (product.ClassMask && (player->getClassMask() & product.ClassMask) == 0)
        return false;

    if (CharacterService::GetBoostLevel(product.ProductID) && product.WebsiteType == CharacterBoost)
        return !player->IsPlayerBot() && !_session->IsAccountBotSession();

    for (auto& itr : product.Items)
    {
        if (AlreadyOwnProduct(itr.ItemID))
            return false;

        if (auto itemTemplate = sObjectMgr->GetItemTemplate(itr.ItemID))
        {
            if (itemTemplate->AllowableClass && (itemTemplate->AllowableClass & player->getClassMask()) == 0)
                return false;

            if (itemTemplate->AllowableRace && (itemTemplate->AllowableRace & player->getRaceMask()) == 0)
                return false;

            if (itemTemplate->GetMinFactionID() && uint32(player->GetReputationRank(itemTemplate->GetMinFactionID())) < itemTemplate->GetMinReputation())
                return false;

            for (auto effectData : itemTemplate->Effects)
            {
                if (effectData->SpellID != 0 && effectData->TriggerType == ITEM_SPELLTRIGGER_LEARN_SPELL_ID)
                {
                    if (auto spellInfo = sSpellMgr->GetSpellInfo(effectData->SpellID))
                    {
                        if (spellInfo->HasAttribute(SPELL_ATTR7_HORDE_ONLY) && (player->getRaceMask() & RACEMASK_HORDE) == 0)
                            return false;

                        if (spellInfo->HasAttribute(SPELL_ATTR7_ALLIANCE_ONLY) && (player->getRaceMask() & RACEMASK_ALLIANCE) == 0)
                            return false;
                    }
                }
            }
        }
    }

    return true;
};

void BattlepayManager::SendProductList()
{
    _session->SetFelsoriaArtifactCatalogAvailable(false);
    WorldPackets::BattlePay::ProductListResponse response;
    if (!IsAvailable())
    {
        response.Result = ProductListResult::LockUnk1;
        _session->SendPacket(response.Write());
        return;
    }

    auto const& player = _session->GetPlayer();
    auto const& localeIndex = _session->GetSessionDbLocaleIndex();

    response.Result = ProductListResult::Available;
    response.ProductList.CurrencyID = GetShopCurrency();

    for (auto& itr : sBattlePayDataStore->GetProductGroups())
    {
        if (!player && !GroupFilterForSession(itr.GroupID))
            continue;

        WorldPackets::BattlePay::BattlePayProductGroup pGroup;
        pGroup.GroupID = itr.GroupID;
        pGroup.IconFileDataID = itr.IconFileDataID;
        pGroup.Ordering = itr.Ordering;
        pGroup.UnkInt = 0;
        pGroup.IsAvailableDescription = "";
        pGroup.DisplayType = itr.DisplayType;

        auto name = itr.Name;
        if (auto productLocale = sBattlePayDataStore->GetProductGroupLocale(itr.GroupID))
            ObjectMgr::GetLocaleString(productLocale->Name, localeIndex, name);
        name = sObjectMgr->GetFelsoriaLocalizedText(name, localeIndex);
        pGroup.Name = name;
        response.ProductList.ProductGroup.emplace_back(pGroup);
    }

    for (auto const& itr : sBattlePayDataStore->GetShopEntries())
    {
        if (!player && !GroupFilterForSession(itr.GroupID))
            continue;

        WorldPackets::BattlePay::BattlePayShopEntry sEntry;
        sEntry.EntryID = itr.EntryID;
        sEntry.GroupID = itr.GroupID;
        sEntry.ProductID = itr.ProductID;
        sEntry.Ordering = itr.Ordering;
        sEntry.VasServiceType = itr.Flags;
        sEntry.StoreDeliveryType = itr.BannerType;

        auto data = WriteDisplayInfo(itr.DisplayInfoID, localeIndex);
        if (std::get<0>(data))
        {
            sEntry.DisplayInfo = boost::in_place();
            sEntry.DisplayInfo = std::get<1>(data);
        }

        response.ProductList.Shop.emplace_back(sEntry);
    }

    for (auto const& itr : sBattlePayDataStore->GetProducts())
    {
        auto const& product = itr.second;
        if (!ProductFilter(product))
            continue;

        if (!player && !GroupFilterForSession(sBattlePayDataStore->GetProductGroupId(product.ProductID)))
            continue;

        WorldPackets::BattlePay::ProductInfoStruct pInfo;
        pInfo.NormalPriceFixedPoint = product.NormalPriceFixedPoint * g_CurrencyPrecision;
        pInfo.CurrentPriceFixedPoint = product.CurrentPriceFixedPoint * g_CurrencyPrecision;
        pInfo.ProductID = product.ProductID;
        pInfo.ChoiceType = product.ChoiceType;
        pInfo.ProductIDs.emplace_back(product.ProductID);
        //std::vector<uint32> UnkInts;
        pInfo.UnkInt2 = 47; // 2 ?

        auto dataPI = WriteDisplayInfo(product.DisplayInfoID, localeIndex);
        if (std::get<0>(dataPI))
        {
            pInfo.DisplayInfo = boost::in_place();
            pInfo.DisplayInfo = std::get<1>(dataPI);
        }

        response.ProductList.ProductInfo.emplace_back(pInfo);

        WorldPackets::BattlePay::BattlePayProduct pProduct;
        pProduct.ProductID = product.ProductID;
        pProduct.Flags = product.Flags;
        pProduct.Type = product.Type;
        //pProduct.UnkBits Optional<uint16> ;
        //pProduct.UnkInt1 = 0;
        //pProduct.DisplayId = 0;
        //pProduct.ItemId = 0;
        //pProduct.UnkInt4 = 0;
        //pProduct.UnkInt5 = 0;
        //pProduct.UnkString = "";
        //pProduct.UnkBit = false;

        for (auto& item : product.Items)
        {
            WorldPackets::BattlePay::ProductItem pItem;
            pItem.ID = item.ID;
            pItem.ItemID = product.Items.size() > 1 ? 0 : item.ItemID; ///< Disable tooltip for packs (client handle only one tooltip).
            pItem.Quantity = item.Quantity;
            //pItem.UnkInt1 = 0;
            //pItem.UnkInt2 = 0;
            //pItem.UnkByte = 0;
            pItem.HasPet = AlreadyOwnProduct(item.ItemID);
            pItem.PetResult = item.PetResult;

            auto dataP = WriteDisplayInfo(item.DisplayInfoID, localeIndex);
            if (std::get<0>(dataP))
            {
                pItem.DisplayInfo = boost::in_place();
                pItem.DisplayInfo = std::get<1>(dataP);
            }

            pProduct.Items.emplace_back(pItem);
        }

        auto dataP = WriteDisplayInfo(product.DisplayInfoID, localeIndex);
        if (std::get<0>(dataP))
        {
            pProduct.DisplayInfo = boost::in_place();
            pProduct.DisplayInfo = std::get<1>(dataP);
        }

        response.ProductList.Product.emplace_back(pProduct);
    }


    // Dedicated runtime catalog entry: no existing catalog IDs are overwritten.
    if (player && !player->IsPlayerBot() && !_session->IsAccountBotSession() &&
        _session->RefreshFelsoriaArtifactSkins())
    {
        _session->SendFelsoriaArtifactSkinsState();
        if (!_session->HasFelsoriaArtifactSkins() &&
            sConfigMgr->GetBoolDefault("Felsoria.ArtifactSkinsShop.Enable", true))
        {
            using namespace FelsoriaArtifactShop;
            bool collision = sBattlePayDataStore->ProductExist(ProductID);
            for (auto const& group : response.ProductList.ProductGroup)
                collision = collision || group.GroupID == GroupID;
            for (auto const& entry : response.ProductList.Shop)
                collision = collision || entry.EntryID == EntryID || entry.ProductID == ProductID;
            if (collision)
                TC_LOG_ERROR(LOG_FILTER_SQL, "FELSORIA_ARTIFACT_SHOP_CATALOG_COLLISION product=890201 group=8902 entry=890201");
            else
            {
                WorldPackets::BattlePay::ProductDisplayInfo display;
                display.Name1 = "All Artifact Appearances";
                display.Name2 = "Permanently unlock every artifact appearance for all current and future characters on this account. One purchase: 25 Battle Coins.";
                display.Flags = 4;
                display.VisualsId = 94022;
                WorldPackets::BattlePay::BattlePayProductGroup group;
                group.GroupID = GroupID;
                group.Name = "Cosmetics";
                group.Ordering = 98;
                group.IconFileDataID = 94022;
                response.ProductList.ProductGroup.emplace_back(group);
                WorldPackets::BattlePay::ProductInfoStruct info;
                info.ProductID = ProductID;
                info.NormalPriceFixedPoint = FixedPrice;
                info.CurrentPriceFixedPoint = FixedPrice;
                info.ProductIDs.emplace_back(ProductID);
                info.UnkInt2 = 47;
                info.DisplayInfo = display;
                response.ProductList.ProductInfo.emplace_back(info);
                WorldPackets::BattlePay::BattlePayProduct product;
                product.ProductID = ProductID;
                product.DisplayInfo = display;
                response.ProductList.Product.emplace_back(product);
                WorldPackets::BattlePay::BattlePayShopEntry entry;
                entry.EntryID = EntryID;
                entry.GroupID = GroupID;
                entry.ProductID = ProductID;
                entry.DisplayInfo = display;
                response.ProductList.Shop.emplace_back(entry);
                _session->SetFelsoriaArtifactCatalogAvailable(true);
            }
        }
    }

    _session->SetFelsoriaTransferCatalogAvailable(false);
    // Felsoria P05: native realm transfer, fixed price 1 Battle Coin.
    if (!player && ! _session->IsAccountBotSession() &&
        sConfigMgr->GetBoolDefault("Felsoria.VirtualRealms.Transfer.Enable", false) &&
        sWorld->FelsoriaPlayerRealmsEnabled())
    {
        bool collision = sBattlePayDataStore->ProductExist(189) || sBattlePayDataStore->ProductExist(239);
        for (auto const& group : response.ProductList.ProductGroup)
            collision = collision || group.GroupID == 8901;
        for (auto const& entry : response.ProductList.Shop)
            collision = collision || entry.EntryID == 890101;
        if (collision)
            TC_LOG_ERROR(LOG_FILTER_WORLDSERVER, "FELSORIA_TRANSFER_CATALOG_COLLISION: reserved product/group/entry ID already exists; transfer not injected.");
        else
        {
            _session->SetFelsoriaTransferCatalogAvailable(true);
            WorldPackets::BattlePay::ProductDisplayInfo display;
            display.Name1 = "Character Realm Transfer";
            display.Name2 = "Move your character to another Felsoria realm for 1 Battle Coin. Your progress, items and guild remain unchanged. Faction and account changes are unavailable.";
            display.Flags = 4;
            display.VisualsId = 94022;
            WorldPackets::BattlePay::BattlePayProductGroup group;
            group.GroupID = 8901;
            group.Name = "Character Services";
            group.Ordering = 99;
            group.IconFileDataID = 94022;
            response.ProductList.ProductGroup.emplace_back(group);
            for (uint32 id : {189u, 239u})
            {
                WorldPackets::BattlePay::ProductInfoStruct info;
                info.ProductID = id;
                info.NormalPriceFixedPoint = 10000;
                info.CurrentPriceFixedPoint = 10000;
                info.ProductIDs.emplace_back(id);
                info.UnkInt2 = 47;
                info.ChoiceType = id == 189 ? 15 : 16;
                info.DisplayInfo = display;
                response.ProductList.ProductInfo.emplace_back(info);
                WorldPackets::BattlePay::BattlePayProduct product;
                product.ProductID = id;
                product.DisplayInfo = display;
                response.ProductList.Product.emplace_back(product);
            }
            // Product 239 is metadata for the Legion client's built-in bundle checkbox.
            // It has no independent shop entry; faction/account bundles are rejected.
            WorldPackets::BattlePay::BattlePayShopEntry entry;
            entry.EntryID = 890101;
            entry.GroupID = 8901;
            entry.ProductID = 189;
            entry.VasServiceType = 4;
            entry.StoreDeliveryType = 2;
            entry.DisplayInfo = display;
            response.ProductList.Shop.emplace_back(entry);
        }
    }

    _session->SendPacket(response.Write());
}

std::tuple<bool, WorldPackets::BattlePay::ProductDisplayInfo> BattlepayManager::WriteDisplayInfo(uint32 displayInfoID, LocaleConstant localeIndex, uint32 productId /*= 0*/)
{
    auto GeneratePackDescription = [localeIndex](Product const& product) -> std::string
    {
        auto getQualityColor = [](uint32 quality) -> std::string
        {
            switch (quality)
            {
            case ITEM_QUALITY_POOR:
                return "|cff9d9d9d";
            case ITEM_QUALITY_NORMAL:
                return "|cffffffff";
            case ITEM_QUALITY_UNCOMMON:
                return "|cff1eff00";
            case ITEM_QUALITY_RARE:
                return "|cff0070dd";
            case ITEM_QUALITY_EPIC:
                return "|cffa335ee";
            case ITEM_QUALITY_LEGENDARY:
                return "|cffff8000";
            case ITEM_QUALITY_ARTIFACT:
                return "|cffe5cc80";
            case ITEM_QUALITY_HEIRLOOM:
                return "|cffe5cc80";
            default:
                return "|cffe5cc80";
            }
        };

        std::string res;
        for (auto itr : product.Items)
            if (auto itemTemplate = sObjectMgr->GetItemTemplate(itr.ItemID))
                res += getQualityColor(itemTemplate->GetQuality()) + itemTemplate->GetName()->Get(localeIndex) + "\n";
        return res;
    };

    auto info = WorldPackets::BattlePay::ProductDisplayInfo();
    if (!displayInfoID)
        return std::make_tuple(false, info);

    auto displayInfo = sBattlePayDataStore->GetDisplayInfo(displayInfoID);
    if (!displayInfo)
        return std::make_tuple(false, info);

    auto displayLocale = sBattlePayDataStore->GetDisplayInfoLocale(displayInfoID);

    info.Name1 = displayInfo->Name1;
    if (displayLocale)
        ObjectMgr::GetLocaleString(displayLocale->Name1, localeIndex, info.Name1);

    info.Name2 = displayInfo->Name2;
    if (displayLocale)
        ObjectMgr::GetLocaleString(displayLocale->Name2, localeIndex, info.Name2);

    info.Name3 = displayInfo->Name3;
    if (productId)
    {
        auto product = sBattlePayDataStore->GetProduct(productId);
        if (!product.Items.empty())
            info.Name3 = GeneratePackDescription(product);
    }
    else if (displayLocale)
        ObjectMgr::GetLocaleString(displayLocale->Name3, localeIndex, info.Name3);

    info.Name4 = displayInfo->Name4;
    if (displayLocale)
        ObjectMgr::GetLocaleString(displayLocale->Name4, localeIndex, info.Name4);

    if (displayInfo->CreatureDisplayInfoID != 0)
        info.CreatureDisplayInfoID = displayInfo->CreatureDisplayInfoID;

    if (auto visualsId = displayInfo->VisualsId)
    {
        if (auto visuals = sBattlePayDataStore->GetDisplayInfoVisuals(displayInfoID))
        {
            info.VisualsId = displayInfo->VisualsId;

            for (auto const& itr : *visuals)
            {
                WorldPackets::BattlePay::ProductDisplayVisualData visual;
                visual.DisplayId = itr.DisplayId;
                visual.VisualId = itr.VisualId;
                visual.ProductName = itr.ProductName;
                info.Visuals.emplace_back(visual);
            }
        }
    }

    if (displayInfo->Flags != 0)
        info.Flags = displayInfo->Flags;

    //Optional<uint32> UnkInt1;
    //Optional<uint32> UnkInt2;
    //Optional<uint32> UnkInt3;

    return std::make_tuple(true, info);
}

void BattlepayManager::SendPointsBalance()
{
    if (auto player = _session->GetPlayer())
    {
        std::ostringstream dataName;
        dataName << _session->GetAccountName();
        player->SendCustomMessage(GetCustomMessage(CustomMessage::AccountName), dataName);

        std::ostringstream dataBalance;
        dataBalance << _session->GetBattlePayBalance();
        player->SendCustomMessage(GetCustomMessage(CustomMessage::StoreBalance), dataBalance);
    }
}

void BattlepayManager::SendBattlePayDistribution(uint32 productId, uint8 status, uint64 distributionId, ObjectGuid targetGuid)
{
    WorldPackets::BattlePay::DistributionUpdate distributionBattlePay;
    auto product = sBattlePayDataStore->GetProduct(productId);
    if (!product.ProductID)
        return;

    auto const& localeIndex = _session->GetSessionDbLocaleIndex();
    distributionBattlePay.DistributionObject.DistributionID = distributionId;
    distributionBattlePay.DistributionObject.Status = status;
    distributionBattlePay.DistributionObject.ProductID = productId;
    distributionBattlePay.DistributionObject.Revoked = false; // not needed for us

    if (!targetGuid.IsEmpty())
    {
        distributionBattlePay.DistributionObject.TargetPlayer = targetGuid;
        distributionBattlePay.DistributionObject.TargetVirtualRealm = GetVirtualRealmAddress();
        distributionBattlePay.DistributionObject.TargetNativeRealm = GetVirtualRealmAddress();
    }

    WorldPackets::BattlePay::BattlePayProduct productData;

    for (auto const& item : product.Items)
    {
        WorldPackets::BattlePay::ProductItem productItem;

        auto dataP = WriteDisplayInfo(item.DisplayInfoID, localeIndex);
        if (std::get<0>(dataP))
        {
            productItem.DisplayInfo = boost::in_place();
            productItem.DisplayInfo = std::get<1>(dataP);
        }

        productItem.PetResult = item.PetResult;
        productItem.ID = item.ID;
        productItem.ItemID = item.ItemID;
        productItem.Quantity = item.Quantity;
        productItem.UnkInt1 = item.DisplayInfoID;
        productItem.UnkInt2 = 0;
        productItem.PetResult = 0;
        productItem.HasPet = item.HasPet;
        productData.Items.emplace_back(productItem);
    }

    auto dataP = WriteDisplayInfo(product.DisplayInfoID, localeIndex);
    if (std::get<0>(dataP))
    {
        productData.DisplayInfo = boost::in_place();
        productData.DisplayInfo = std::get<1>(dataP);
    }

    //productData.UnkBits       Optional<uint16> ;
    productData.ProductID = product.ProductID;
    productData.Flags = product.Flags;
    productData.UnkInt1 = 0;
    productData.DisplayId = 0;
    productData.ItemId = 0;
    productData.UnkInt4 = 0;
    productData.UnkInt5 = 0;
    productData.UnkString = "";
    productData.Type = 0;
    productData.UnkBit = false;

    distributionBattlePay.DistributionObject.Product = std::move(productData);
    _session->SendPacket(distributionBattlePay.Write());
}

bool BattlepayManager::AssignDistributionToCharacter(ObjectGuid const& targetCharGuid, uint64 distributionId, uint32 productId, uint16 specId, uint16 choiceId)
{
    uint32 const accountId = _session->GetAccountId();
    Player* onlineBoostTarget = _session->GetPlayer();
    bool const levelBoost = CharacterService::GetBoostLevel(productId) != 0;
    bool const applyInGame = levelBoost && onlineBoostTarget && onlineBoostTarget->GetGUID() == targetCharGuid;
    auto const characterInfo = sWorld->GetCharacterInfo(targetCharGuid);

    if (!applyInGame && (!characterInfo || characterInfo->AccountId != accountId))
    {
        TC_LOG_ERROR(
            LOG_FILTER_SQL,
            "Character boost assignment rejected: account %u does not own character " UI64FMTD ".",
            accountId,
            targetCharGuid.GetCounter());
        return false;
    }

    if (levelBoost && (_session->IsAccountBotSession() || _session->IsBotSession()))
        return false;

    if (levelBoost && LoginDatabase.PQuery("SELECT id FROM account_character_boost WHERE account_id=%u "
        "AND target_guid=" UI64FMTD " AND state=1 LIMIT 1", accountId, targetCharGuid.GetCounter()))
        return false;

    if (applyInGame)
    {
        if (!sCharacterService->CanStartLevelBoost(onlineBoostTarget, productId))
            return false;
        if (!specId)
            specId = uint16(sCharacterService->ResolveLevelBoostSpec(onlineBoostTarget));
        ChrSpecializationEntry const* spec = sChrSpecializationStore.LookupEntry(specId);
        if (!spec || spec->ClassID != onlineBoostTarget->getClass())
            return false;
    }

    if (productId == CharacterService::Level100ProductId && !applyInGame)
    {
        QueryResult levelResult=CharacterDatabase.PQuery("SELECT level FROM characters WHERE guid=" UI64FMTD
            " AND account=%u",targetCharGuid.GetCounter(),accountId);
        Player* online=ObjectAccessor::GetObjectInOrOutOfWorld(targetCharGuid,static_cast<Player*>(nullptr));
        if (!levelResult || (online ? online->getLevel() : levelResult->Fetch()[0].GetUInt8()) >= 100)
        {
            TC_LOG_ERROR(LOG_FILTER_CHARACTER,"FELSORIA_BOOST100_ASSIGN_REJECTED_ALREADY_LEVEL100 account=%u",accountId);
            return false;
        }
    }

    QueryResult entitlement = LoginDatabase.PQuery(
        "SELECT id FROM account_character_boost "
        "WHERE account_id = %u AND product_id = %u "
        "AND distribution_id = " UI64FMTD " AND state = 0",
        accountId,
        productId,
        distributionId);

    if (!entitlement)
    {
        TC_LOG_ERROR(
            LOG_FILTER_SQL,
            "Character boost assignment rejected: no available entitlement for account %u, distribution " UI64FMTD ".",
            accountId,
            distributionId);
        return false;
    }

    // FELSORIA_BOOST100_CLAIM_HOTFIX_V1: finish assignment before verification.
    LoginDatabase.DirectPExecute(
        "UPDATE account_character_boost SET "
        "state = 1, target_guid = " UI64FMTD ", "
        "specialization_id = %u, choice_id = %u, "
        "assigned_at = CURRENT_TIMESTAMP "
        "WHERE account_id = %u AND product_id = %u "
        "AND distribution_id = " UI64FMTD " AND state = 0",
        targetCharGuid.GetCounter(),
        uint32(specId),
        uint32(choiceId),
        accountId,
        productId,
        distributionId);

    QueryResult assigned = LoginDatabase.PQuery(
        "SELECT id FROM account_character_boost "
        "WHERE account_id = %u AND product_id = %u "
        "AND distribution_id = " UI64FMTD " "
        "AND target_guid = " UI64FMTD " "
        "AND specialization_id = %u AND state = 1",
        accountId,
        productId,
        distributionId,
        targetCharGuid.GetCounter(),
        uint32(specId));

    if (!assigned)
    {
        TC_LOG_ERROR(
            LOG_FILTER_SQL,
            "Character boost assignment was not confirmed for account %u, distribution " UI64FMTD ".",
            accountId,
            distributionId);
        return false;
    }

    WorldPackets::BattlePay::UpgradeStarted upgrade;
    upgrade.CharacterGUID = targetCharGuid;
    _session->SendPacket(upgrade.Write());

    WorldPackets::BattlePay::BattlePayStartDistributionAssignToTargetResponse assignResponse;
    assignResponse.DistributionID = distributionId;
    assignResponse.unkint1 = 0;
    assignResponse.unkint2 = 0;
    _session->SendPacket(assignResponse.Write());

    if (levelBoost)
        SendBattlePayDistribution(productId, DistributionStatus::BATTLE_PAY_DIST_STATUS_ADD_TO_PROCESS,
            distributionId, targetCharGuid);
    else
    {
        auto purchase = GetPurchase();
        purchase->ProductID = productId;
        purchase->DistributionId = distributionId;
        purchase->TargetCharacter = targetCharGuid;
        purchase->Status =
            DistributionStatus::BATTLE_PAY_DIST_STATUS_ADD_TO_PROCESS;

        SendBattlePayDistribution(
            productId,
            purchase->Status,
            distributionId,
            targetCharGuid);
    }

    TC_LOG_INFO(
        LOG_FILTER_SQL,
        "Character boost assigned: account %u, character " UI64FMTD ", specialization %u.",
        accountId,
        targetCharGuid.GetCounter(),
        uint32(specId));
    if (applyInGame)
        sCharacterService->ApplyPendingBoost(onlineBoostTarget);
    return true;
}
void BattlepayManager::Update(uint32 diff)
{
    auto& data = _actualTransaction;
    if (CharacterService::GetBoostLevel(data.ProductID) || _session->IsFelsoriaArtifactPurchase(data.PurchaseID))
        return;
    auto& product = sBattlePayDataStore->GetProduct(data.ProductID);

    switch (data.Status)
    {
    case DistributionStatus::BATTLE_PAY_DIST_STATUS_ADD_TO_PROCESS:
    {
        switch (product.WebsiteType)
        {
        case CharacterBoost:
        {
            auto const& player = ObjectAccessor::GetObjectInOrOutOfWorld(data.TargetCharacter, static_cast<Player*>(nullptr));
            if (!player)
                break;

            WorldPackets::BattlePay::BattlePayCharacterUpgradeQueued responseQueued;
            responseQueued.EquipmentItems = sDB2Manager.GetItemLoadOutItemsByClassID(player->getClass(), 3)[0];
            responseQueued.Character = data.TargetCharacter;
            _session->SendPacket(responseQueued.Write());

            data.Status = DistributionStatus::BATTLE_PAY_DIST_STATUS_PROCESS_COMPLETE;
            SendBattlePayDistribution(data.ProductID, data.Status, data.DistributionId, data.TargetCharacter);
            break;
        }
        default:
            break;
        }
        break;
    }
    case DistributionStatus::BATTLE_PAY_DIST_STATUS_PROCESS_COMPLETE: //send SMSG_BATTLE_PAY_VAS_PURCHASE_STARTED
    {
        switch (product.WebsiteType)
        {
        case CharacterBoost:
        {
            data.Status = DistributionStatus::BATTLE_PAY_DIST_STATUS_FINISHED;
            SendBattlePayDistribution(data.ProductID, data.Status, data.DistributionId, data.TargetCharacter);
            break;
        }
        default:
            break;
        }
        break;
    }
    case DistributionStatus::BATTLE_PAY_DIST_STATUS_FINISHED:
    {
        switch (product.WebsiteType)
        {
        case CharacterBoost:
            SendBattlePayDistribution(data.ProductID, data.Status, data.DistributionId, data.TargetCharacter);
            break;
        default:
            break;
        }
        break;
    }
    case DistributionStatus::BATTLE_PAY_DIST_STATUS_AVAILABLE:
    case DistributionStatus::BATTLE_PAY_DIST_STATUS_NONE:
    default:
        break;
    }
}
