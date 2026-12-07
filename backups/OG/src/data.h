// SPDX-License-Identifier: MIT
#pragma once

#include "common.h"

#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

struct LevelData : public LevelInfo {
    ID3D11ShaderResourceView* mapSrv = nullptr;

    bool Load(const std::string& id, const std::wstring& dataDir, ID3D11Device* device);
    void Unload();
};

class DataManager {
public:
    bool Init(const std::wstring& modDir);
    bool SetDevice(ID3D11Device* device);
    bool EnsureLevel(const std::string& id);
    LevelData* level() { return level_.get(); }
    const std::vector<LevelInfo>& siblings() const { return siblings_; }
    const std::set<std::string>& knownLevels() const { return known_; }
    const std::wstring& dataDir() const { return dataDir_; }
    const StringTable& strings() const { return strings_; }
    // Human-readable map name ("Pedro Bay") from data/names.json, or the id.
    const std::string& LevelName(const std::string& id) const;

private:
    std::wstring dataDir_;
    std::set<std::string> known_;
    std::unordered_map<std::string, std::string> levelRegions_;
    StringTable strings_;
    std::unique_ptr<LevelData> level_;
    std::vector<LevelInfo> siblings_;
    std::string loadedId_;
    std::string failedId_;  // do not retry a level whose data failed to load
    ID3D11Device* device_ = nullptr;
};
