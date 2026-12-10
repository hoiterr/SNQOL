// SPDX-License-Identifier: MIT
#pragma once

#include "common.h"
#include "progression.h"

#include <condition_variable>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

struct LevelData : public LevelInfo {
    ID3D11ShaderResourceView* mapSrv = nullptr;

    ~LevelData() { Unload(); }

    bool Load(const std::string& id, const std::wstring& dataDir, ID3D11Device* device);
    void Unload();
};

class DataManager {
public:
    ~DataManager();

    bool Init(const std::wstring& modDir);
    bool SetDevice(ID3D11Device* device);
    void Shutdown();
    bool EnsureLevel(const std::string& id);
    ID3D11ShaderResourceView* hudAtlasSrv() const { return hudAtlasSrv_; }
    LevelData* level() { return level_.get(); }
    std::shared_ptr<const LevelData> levelShared() const { return level_; }
    const std::vector<LevelInfo>& siblings() const {
        static const std::vector<LevelInfo> kEmpty;
        return siblings_ ? *siblings_ : kEmpty;
    }
    std::shared_ptr<const std::vector<LevelInfo>> siblingsShared() const { return siblings_; }
    const std::set<std::string>& knownLevels() const { return known_; }
    const std::wstring& dataDir() const { return dataDir_; }
    const StringTable& strings() const { return strings_; }
    // Human-readable map name ("Pedro Bay") from data/names.json, or the id.
    const std::string& LevelName(const std::string& id) const;
    const std::vector<WorldVehicleEntry>* WorldVehiclesFor(const std::string& levelId) const;

private:
    struct PendingLevelLoad {
        std::string levelId;
        std::shared_ptr<LevelData> level;
        std::shared_ptr<std::vector<LevelInfo>> siblings;
        unsigned char* rgbaPixels = nullptr;
        int imgW = 0;
        int imgH = 0;
        bool ok = false;
    };

    void LoaderLoop();
    void StopLoader();
    static void FreePending(PendingLevelLoad& p);

    std::wstring dataDir_;
    std::set<std::string> known_;
    std::unordered_map<std::string, std::string> levelRegions_;
    std::unordered_map<std::string, std::vector<WorldVehicleEntry>> worldVehicles_;
    StringTable strings_;
    std::shared_ptr<LevelData> level_;
    std::shared_ptr<const std::vector<LevelInfo>> siblings_;
    std::string loadedId_;
    std::string failedId_;  // do not retry a level whose data failed to load
    ID3D11Device* device_ = nullptr;
    ID3D11ShaderResourceView* hudAtlasSrv_ = nullptr;

    std::mutex loadMu_;
    std::condition_variable loadCv_;
    std::thread loaderThread_;
    bool loaderRunning_ = false;
    bool loaderStopping_ = false;
    std::string requestedId_;
    std::string inFlightId_;
    bool hasCompleted_ = false;
    PendingLevelLoad completed_;
};
