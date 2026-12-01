/*
 * Copyright (C) 2008-2018 TrinityCore <https://www.trinitycore.org/>
 * Copyright (C) 2005-2010 MaNGOS <http://getmangos.com/>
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

#include <iostream>
#include <iomanip>
#include <string>
#include <sstream>
#include "VMapManager2.h"
#include "MapTree.h"
#include "ModelInstance.h"
#include "WorldModel.h"
#include <G3D/Vector3.h>
#include "Log.h"
#include "VMapDefinitions.h"
#include "Errors.h"

using G3D::Vector3;

typedef std::lock_guard<std::recursive_mutex> RecursiveGuard;

namespace VMAP
{
    VMapManager2::VMapManager2()
    {
        GetLiquidFlagsPtr = &GetLiquidFlagsDummy;
        IsVMAPDisabledForPtr = &IsVMAPDisabledForDummy;
        thread_safe_environment = true;
    }

    VMapManager2::~VMapManager2()
    {
        iInstanceMapTrees.clear();

        for (auto i = iLoadedModelFiles.begin(); i != iLoadedModelFiles.end(); ++i)
            delete i->second.getModel();
    }

    VMapManager2::MapTreeSlot* VMapManager2::FindMapTreeSlot(uint32 mapId) const
    {
        MapTreeReadLock guard(MapTreeRegistryLock);
        auto slot = iInstanceMapTrees.find(mapId);
        return slot != iInstanceMapTrees.end() ? slot->second.get() : nullptr;
    }

    VMapManager2::LockedMapTree::LockedMapTree(MapTreeSlot const* slot)
        : _lock(slot ? MapTreeReadLock(slot->Mutex) : MapTreeReadLock()), _slot(slot)
    {
    }

    VMapManager2::LockedMapTree VMapManager2::ReadMapTree(uint32 mapId) const
    {
        return LockedMapTree(FindMapTreeSlot(mapId));
    }

    void VMapManager2::InitializeThreadUnsafe(std::unordered_map<uint32, std::vector<uint32>> const& mapData)
    {
        std::lock_guard<MapTreeMutex> guard(MapTreeRegistryLock);
        // The caller supplies the map IDs that the world server will use.
        for (auto const& map : mapData)
            iInstanceMapTrees.emplace(map.first, std::unique_ptr<MapTreeSlot>(new MapTreeSlot));

        thread_safe_environment = false;
    }

    Vector3 VMapManager2::convertPositionToInternalRep(float x, float y, float z) const
    {
        Vector3 pos;
        const float mid = 0.5f * 64.0f * 533.33333333f;
        pos.x = mid - x;
        pos.y = mid - y;
        pos.z = z;

        return pos;
    }

    // move to MapTree too?
    std::string VMapManager2::getMapFileName(unsigned int mapId)
    {
        std::stringstream fname;
        fname.width(4);
        fname << std::setfill('0') << mapId << std::string(MAP_FILENAME_EXTENSION2);

        return fname.str();
    }

    int VMapManager2::loadMap(const char* basePath, unsigned int mapId, int x, int y)
    {
        int result = VMAP_LOAD_RESULT_IGNORED;
        if (isMapLoadingEnabled())
        {
            if (loadSingleMap(mapId, basePath, x, y))
            {
                result = VMAP_LOAD_RESULT_OK;
                // auto childMaps = iChildMapData.find(mapId);
                // if (childMaps != iChildMapData.end())
                    // for (uint32 childMapId : childMaps->second)
                        // if (!loadSingleMap(childMapId, basePath, x, y))
                            // result = VMAP_LOAD_RESULT_ERROR;
            }
            else
                result = VMAP_LOAD_RESULT_ERROR;
        }

        return result;
    }

    // load one tile (internal use only)
    bool VMapManager2::loadSingleMap(uint32 mapId, const std::string& basePath, uint32 tileX, uint32 tileY)
    {
        MapTreeSlot* slot = FindMapTreeSlot(mapId);
        if (!slot)
        {
            std::lock_guard<MapTreeMutex> guard(MapTreeRegistryLock);
            auto entry = iInstanceMapTrees.find(mapId);
            if (entry == iInstanceMapTrees.end())
            {
                ASSERT(thread_safe_environment, "Invalid mapId %u tile [%u, %u] passed to VMapManager2 after startup in thread unsafe environment",
                    mapId, tileX, tileY);
                entry = iInstanceMapTrees.emplace(mapId, std::unique_ptr<MapTreeSlot>(new MapTreeSlot)).first;
            }
            slot = entry->second.get();
        }

        std::lock_guard<MapTreeMutex> guard(slot->Mutex);
        if (!slot->Tree)
        {
            std::unique_ptr<StaticMapTree> tree(new StaticMapTree(mapId, basePath));
            if (!tree->InitMap(getMapFileName(mapId)))
                return false;
            slot->Tree = std::move(tree);
        }

        return slot->Tree->LoadMapTile(tileX, tileY, this);
    }

    void VMapManager2::unloadMap(unsigned int mapId, int x, int y)
    {
        // auto childMaps = iChildMapData.find(mapId);
        // if (childMaps != iChildMapData.end())
            // for (uint32 childMapId : childMaps->second)
                // unloadSingleMap(childMapId, x, y);

        unloadSingleMap(mapId, x, y);
    }

    void VMapManager2::unloadSingleMap(uint32 mapId, int x, int y)
    {
        MapTreeSlot* slot = FindMapTreeSlot(mapId);
        if (!slot)
            return;

        std::lock_guard<MapTreeMutex> guard(slot->Mutex);
        if (slot->Tree)
        {
            slot->Tree->UnloadMapTile(x, y, this);
            if (slot->Tree->numLoadedTiles() == 0)
                slot->Tree.reset();
        }
    }

    void VMapManager2::unloadMap(unsigned int mapId)
    {
        // auto childMaps = iChildMapData.find(mapId);
        // if (childMaps != iChildMapData.end())
            // for (uint32 childMapId : childMaps->second)
                // unloadSingleMap(childMapId);

        unloadSingleMap(mapId);
    }

    void VMapManager2::unloadSingleMap(uint32 mapId)
    {
        MapTreeSlot* slot = FindMapTreeSlot(mapId);
        if (!slot)
            return;

        std::lock_guard<MapTreeMutex> guard(slot->Mutex);
        if (slot->Tree)
        {
            slot->Tree->UnloadMap(this);
            if (slot->Tree->numLoadedTiles() == 0)
                slot->Tree.reset();
        }
    }

    bool VMapManager2::isInLineOfSightForBFGExit(unsigned int mapId, float x1, float y1, float z1,
        float x2, float y2, float z2, uint32 grave)
    {
        // Ignore only the matching graveyard boundary, on map 761. The caller
        // additionally requires the recorded outward takeoff and landing.
        if (mapId != 761 || (grave != 0 && grave != 2))
            return isInLineOfSight(mapId, x1, y1, z1, x2, y2, z2);
        if (!isLineOfSightCalcEnabled() || IsVMAPDisabledForPtr(mapId, VMAP_DISABLE_LOS))
            return false;
        auto tree = ReadMapTree(mapId);
        if (!tree)
            return false;
        Vector3 pos1 = convertPositionToInternalRep(x1, y1, z1);
        Vector3 pos2 = convertPositionToInternalRep(x2, y2, z2);
        char const* boundary = grave == 0 ? "Bfg_Lighthouse_Collision.wmo" : "Bfg_Mine_Collision.wmo";
        return tree->isInLineOfSight(pos1, pos2, boundary);
    }

    bool VMapManager2::isInLineOfSight(unsigned int mapId, float x1, float y1, float z1, float x2, float y2, float z2)
    {
        if (!isLineOfSightCalcEnabled() || IsVMAPDisabledForPtr(mapId, VMAP_DISABLE_LOS))
            return true;

        auto tree = ReadMapTree(mapId);
        if (tree)
        {
            Vector3 pos1 = convertPositionToInternalRep(x1, y1, z1);
            Vector3 pos2 = convertPositionToInternalRep(x2, y2, z2);
            if (pos1 != pos2)
                return tree->isInLineOfSight(pos1, pos2);
        }

        return true;
    }

    /**
    get the hit position and return true if we hit something
    otherwise the result pos will be the dest pos
    */
    bool VMapManager2::getObjectHitPos(unsigned int mapId, float x1, float y1, float z1, float x2, float y2, float z2, float& rx, float &ry, float& rz, float modifyDist)
    {
        if (isLineOfSightCalcEnabled() && !IsVMAPDisabledForPtr(mapId, VMAP_DISABLE_LOS))
        {
            auto tree = ReadMapTree(mapId);
            if (tree)
            {
                Vector3 pos1 = convertPositionToInternalRep(x1, y1, z1);
                Vector3 pos2 = convertPositionToInternalRep(x2, y2, z2);
                Vector3 resultPos;
                bool result = tree->getObjectHitPos(pos1, pos2, resultPos, modifyDist);
                resultPos = convertPositionToInternalRep(resultPos.x, resultPos.y, resultPos.z);
                rx = resultPos.x;
                ry = resultPos.y;
                rz = resultPos.z;
                return result;
            }
        }

        rx = x2;
        ry = y2;
        rz = z2;

        return false;
    }

    /**
    get height or INVALID_HEIGHT if no height available
    */

    float VMapManager2::getHeight(unsigned int mapId, float x, float y, float z, float maxSearchDist)
    {
        if (isHeightCalcEnabled() && !IsVMAPDisabledForPtr(mapId, VMAP_DISABLE_HEIGHT))
        {
            auto tree = ReadMapTree(mapId);
            if (tree)
            {
                Vector3 pos = convertPositionToInternalRep(x, y, z);
                float height = tree->getHeight(pos, maxSearchDist);
                if (!(height < G3D::finf()))
                    return height = VMAP_INVALID_HEIGHT_VALUE; // No height

                return height;
            }
        }

        return VMAP_INVALID_HEIGHT_VALUE;
    }

    bool VMapManager2::getAreaInfo(unsigned int mapId, float x, float y, float& z, uint32& flags, int32& adtId, int32& rootId, int32& groupId) const
    {
        if (!IsVMAPDisabledForPtr(mapId, VMAP_DISABLE_AREAFLAG))
        {
            auto tree = ReadMapTree(mapId);
            if (tree)
            {
                Vector3 pos = convertPositionToInternalRep(x, y, z);
                bool result = tree->getAreaInfo(pos, flags, adtId, rootId, groupId);
                // z is not touched by convertPositionToInternalRep(), so just copy
                z = pos.z;
                return result;
            }
        }

        return false;
    }

    bool VMapManager2::GetLiquidLevel(uint32 mapId, float x, float y, float z, uint8 reqLiquidType, float& level, float& floor, uint32& type) const
    {
        if (!IsVMAPDisabledForPtr(mapId, VMAP_DISABLE_LIQUIDSTATUS))
        {
            auto tree = ReadMapTree(mapId);
            if (tree)
            {
                LocationInfo info;
                Vector3 pos = convertPositionToInternalRep(x, y, z);
                if (tree->GetLocationInfo(pos, info))
                {
                    floor = info.ground_Z;
                    ASSERT(floor < std::numeric_limits<float>::max());
                    ASSERT(info.hitModel);
                    type = info.hitModel->GetLiquidType();  // entry from LiquidType.dbc
                    if (reqLiquidType && !(GetLiquidFlagsPtr(type) & reqLiquidType))
                        return false;
                    ASSERT(info.hitInstance);
                    if (info.hitInstance->GetLiquidLevel(pos, info, level))
                        return true;
                }
            }
        }

        return false;
    }

    WorldModel* VMapManager2::acquireModelInstance(const std::string& basepath, const std::string& filename)
    {
        //! Critical section, thread safe access to iLoadedModelFiles
        RecursiveGuard guard(LoadedModelFilesLock);

        auto model = iLoadedModelFiles.find(filename);
        if (model == iLoadedModelFiles.end())
        {
            WorldModel* worldmodel = new WorldModel();
            if (!worldmodel->readFile(basepath + filename + ".vmo"))
            {
                TC_LOG_DEBUG(LOG_FILTER_VMAPS, "VMapManager2: could not load '%s%s.vmo'", basepath.c_str(), filename.c_str());
                delete worldmodel;
                return NULL;
            }
            TC_LOG_DEBUG(LOG_FILTER_VMAPS, "VMapManager2: loading file '%s%s'", basepath.c_str(), filename.c_str());
            model = iLoadedModelFiles.insert(std::pair<std::string, ManagedModel>(filename, ManagedModel())).first;
            model->second.setModel(worldmodel);
        }
        model->second.incRefCount();
        return model->second.getModel();
    }

    void VMapManager2::releaseModelInstance(const std::string &filename)
    {
        //! Critical section, thread safe access to iLoadedModelFiles
        RecursiveGuard guard(LoadedModelFilesLock);

        auto model = iLoadedModelFiles.find(filename);
        if (model == iLoadedModelFiles.end())
        {
            TC_LOG_DEBUG(LOG_FILTER_VMAPS, "VMapManager2: trying to unload non-loaded file '%s'", filename.c_str());
            return;
        }
        if (model->second.decRefCount() == 0)
        {
            TC_LOG_DEBUG(LOG_FILTER_VMAPS, "VMapManager2: unloading file '%s'", filename.c_str());
            delete model->second.getModel();
            iLoadedModelFiles.erase(model);
        }
    }

    bool VMapManager2::existsMap(const char* basePath, unsigned int mapId, int x, int y)
    {
        return StaticMapTree::CanLoadMap(std::string(basePath), mapId, x, y, this);
    }

    int32 VMapManager2::getParentMapId(uint32 mapId) const
    {
        // auto itr = iParentMapData.find(mapId);
        // if (itr != iParentMapData.end())
            // return int32(itr->second);

        return -1;
    }

} // namespace VMAP
