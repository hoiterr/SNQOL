// SPDX-License-Identifier: MIT
#include "data.h"

#include <algorithm>

#include "json.hpp"
#include "level_loader.h"
#include "road_graph.h"

#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

using json = nlohmann::json;

namespace {

std::string ReadText(const std::wstring& path) { return ReadFileTextUtf8(Narrow(path)); }

bool LoadLevelJsonInfoLogged(LevelInfo& self, const std::string& levelId,
                             const std::wstring& dataDir, bool loadRoadGrid = false) {
    std::string err;
    const bool ok = LoadLevelJsonInfo(self, levelId, Narrow(dataDir), loadRoadGrid, &err);
    if (!err.empty()) Log("data: %s", err.c_str());
    return ok;
}

ID3D11ShaderResourceView* UploadRgbaTextureSrv(const unsigned char* pixels, int w, int h,
                                               ID3D11Device* device, const std::string& imageLabel) {
    if (!pixels || w <= 0 || h <= 0 || !device) return nullptr;
    // Prefer mipmapped GPU texture so zooming/scaling stays crisp and shimmer-free;
    // fall back to 1-mip immutable if rejected.
    ID3D11ShaderResourceView* srv = nullptr;
    {
        D3D11_TEXTURE2D_DESC mipDesc{};
        mipDesc.Width = static_cast<UINT>(w);
        mipDesc.Height = static_cast<UINT>(h);
        mipDesc.MipLevels = 0;
        mipDesc.ArraySize = 1;
        mipDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        mipDesc.SampleDesc.Count = 1;
        mipDesc.Usage = D3D11_USAGE_DEFAULT;
        mipDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        mipDesc.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
        ID3D11Texture2D* mipTex = nullptr;
        ID3D11DeviceContext* ctx = nullptr;
        device->GetImmediateContext(&ctx);
        if (ctx && SUCCEEDED(device->CreateTexture2D(&mipDesc, nullptr, &mipTex))) {
            D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
            srvDesc.Format = mipDesc.Format;
            srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            srvDesc.Texture2D.MostDetailedMip = 0;
            srvDesc.Texture2D.MipLevels = static_cast<UINT>(-1);
            if (SUCCEEDED(device->CreateShaderResourceView(mipTex, &srvDesc, &srv))) {
                ctx->UpdateSubresource(mipTex, 0, nullptr, pixels,
                                       static_cast<UINT>(w * 4), 0);
                ctx->GenerateMips(srv);
            }
            mipTex->Release();
        }
        if (ctx) ctx->Release();
    }

    if (!srv) {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = static_cast<UINT>(w);
        desc.Height = static_cast<UINT>(h);
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_IMMUTABLE;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA sub{};
        sub.pSysMem = pixels;
        sub.SysMemPitch = static_cast<UINT>(w * 4);
        ID3D11Texture2D* texture = nullptr;
        if (SUCCEEDED(device->CreateTexture2D(&desc, &sub, &texture))) {
            D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
            srvDesc.Format = desc.Format;
            srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            srvDesc.Texture2D.MipLevels = 1;
            device->CreateShaderResourceView(texture, &srvDesc, &srv);
            texture->Release();
        } else {
            Log("data: CreateTexture2D failed for %s", imageLabel.c_str());
        }
    }
    return srv;
}

void UploadMapTexture(LevelData& self, const unsigned char* pixels, int w, int h,
                      ID3D11Device* device, const std::string& imageLabel) {
    if (self.mapSrv) {
        self.mapSrv->Release();
        self.mapSrv = nullptr;
    }
    self.mapSrv = UploadRgbaTextureSrv(pixels, w, h, device, imageLabel);
    if (self.mapSrv) {
        self.texW = w;
        self.texH = h;
    }
}

unsigned char* DecodeMapImageWide(const std::wstring& imagePath, int& w, int& h) {
    w = 0;
    h = 0;
    FILE* fp = _wfopen(imagePath.c_str(), L"rb");
    if (!fp) return nullptr;
    std::vector<unsigned char> bytes;
    if (std::fseek(fp, 0, SEEK_END) == 0) {
        const long sz = std::ftell(fp);
        if (sz > 0 && sz < (64L << 20)) {
            std::rewind(fp);
            bytes.resize(static_cast<size_t>(sz));
            const size_t got = std::fread(bytes.data(), 1, static_cast<size_t>(sz), fp);
            bytes.resize(got);
        }
    }
    std::fclose(fp);
    if (bytes.empty()) return nullptr;
    int channels = 0;
    return stbi_load_from_memory(bytes.data(), static_cast<int>(bytes.size()), &w, &h, &channels, 4);
}

bool LoadLevel(LevelData& self, const std::string& levelId, const std::wstring& dataDir,
               ID3D11Device* device) {
    self.Unload();
    if (!LoadLevelJsonInfoLogged(self, levelId, dataDir, true)) {
        self.Unload();
        return false;
    }

    if (!self.image.empty() && device) {
        const std::wstring imagePath = PathJoin(dataDir, Widen(self.image));
        int w = 0, h = 0;
        unsigned char* pixels = DecodeMapImageWide(imagePath, w, h);
        if (!pixels) {
            Log("data: map image not readable: %s", Narrow(imagePath).c_str());
        } else {
            UploadMapTexture(self, pixels, w, h, device, Narrow(imagePath));
            stbi_image_free(pixels);
        }
    }

    self.loaded = true;
    Log("data: %s region=%s zones=%zu quests=%zu roadGrid=%s map=%dx%d", self.id.c_str(),
        self.region.c_str(), self.zones.size(), self.quests.size(),
        (self.roadGrid && self.roadGrid->loaded()) ? "ok" : "none", self.texW, self.texH);
    return true;
}

}  // namespace

bool LevelData::Load(const std::string& levelId, const std::wstring& dataDir,
                     ID3D11Device* device) {
    try {
        return LoadLevel(*this, levelId, dataDir, device);
    } catch (const std::exception& e) {
        Log("data: %s load exception: %s", levelId.c_str(), e.what());
        Unload();
        return false;
    } catch (...) {
        Log("data: %s load unknown exception", levelId.c_str());
        Unload();
        return false;
    }
}

void LevelData::Unload() {
    if (mapSrv) {
        mapSrv->Release();
        mapSrv = nullptr;
    }
    texW = texH = 0;
    zones.clear();
    quests.clear();
    zoneIndex.clear();
    questIndex.clear();
    roadGrid.reset();
    loaded = false;
}

bool DataManager::Init(const std::wstring& modDir) {
    dataDir_ = PathJoin(modDir, L"data");
    known_.clear();
    levelRegions_.clear();
    worldVehicles_.clear();
    const std::wstring index = PathJoin(dataDir_, L"index.json");
    const std::string text = ReadText(index);
    if (!text.empty()) {
        json j = json::parse(text, nullptr, false);
        if (!j.is_discarded() && j.contains("levels") && j["levels"].is_object()) {
            for (auto it = j["levels"].begin(); it != j["levels"].end(); ++it) {
                known_.insert(it.key());
                if (it.value().is_object()) {
                    const auto regIt = it.value().find("region");
                    if (regIt != it.value().end() && regIt->is_string()) {
                        const std::string reg = regIt->get<std::string>();
                        if (!reg.empty()) levelRegions_[it.key()] = reg;
                    }
                }
            }
        }
    }

    if (known_.empty()) {
        const std::wstring pattern = PathJoin(PathJoin(dataDir_, L"levels"), L"*.json");
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                std::wstring name = fd.cFileName;
                const size_t dot = name.find_last_of(L'.');
                if (dot != std::wstring::npos) name.resize(dot);
                known_.insert(Narrow(name));
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
    }

    const std::string namesText = ReadText(PathJoin(dataDir_, L"names.json"));
    if (!namesText.empty() && !strings_.LoadNamesJsonText(namesText)) {
        Log("data: invalid names.json");
    }
    const std::string stringsText = ReadText(PathJoin(dataDir_, L"strings.json"));
    if (!stringsText.empty() && !strings_.LoadStringsJsonText(stringsText)) {
        Log("data: invalid strings.json");
    }
    std::string trucksErr;
    if (!LoadWorldVehiclesFromDataDir(Narrow(dataDir_), worldVehicles_, &trucksErr)) {
        if (!trucksErr.empty() && trucksErr.rfind("missing ", 0) != 0) {
            Log("data: %s", trucksErr.c_str());
        }
    }

    Log("data: %zu known levels, %zu display names, %zu quests, %zu cargos, %zu vehicle maps from "
        "%s",
        known_.size(), strings_.levels.size(), strings_.quests.size(), strings_.cargos.size(),
        worldVehicles_.size(), Narrow(dataDir_).c_str());
    return !known_.empty();
}

const std::string& DataManager::LevelName(const std::string& id) const {
    const auto it = strings_.levels.find(id);
    return it == strings_.levels.end() ? id : it->second;
}

const std::vector<WorldVehicleEntry>* DataManager::WorldVehiclesFor(
    const std::string& levelId) const {
    const auto it = worldVehicles_.find(levelId);
    return it == worldVehicles_.end() ? nullptr : &it->second;
}

DataManager::~DataManager() { Shutdown(); }

void DataManager::FreePending(PendingLevelLoad& p) {
    if (p.rgbaPixels) {
        stbi_image_free(p.rgbaPixels);
        p.rgbaPixels = nullptr;
    }
    p.imgW = 0;
    p.imgH = 0;
    p.level.reset();
    p.siblings.reset();
    p.levelId.clear();
    p.ok = false;
}

void DataManager::StopLoader() {
    if (g_processExiting.load(std::memory_order_relaxed)) {
        if (loaderThread_.joinable()) loaderThread_.detach();
        loaderRunning_ = false;
        return;
    }
    {
        std::lock_guard<std::mutex> lock(loadMu_);
        if (loaderRunning_) {
            loaderStopping_ = true;
            requestedId_.clear();
        }
    }
    loadCv_.notify_all();
    if (loaderThread_.joinable()) loaderThread_.join();
    std::lock_guard<std::mutex> lock(loadMu_);
    loaderRunning_ = false;
    loaderStopping_ = false;
    inFlightId_.clear();
    requestedId_.clear();
    if (hasCompleted_) {
        FreePending(completed_);
        hasCompleted_ = false;
    }
}

void DataManager::Shutdown() {
    StopLoader();
    if (g_processExiting.load(std::memory_order_relaxed)) {
        level_.reset();
        siblings_.reset();
        hudAtlasSrv_ = nullptr;
        device_ = nullptr;
        return;
    }
    if (level_ && level_->mapSrv) {
        level_->mapSrv->Release();
        level_->mapSrv = nullptr;
    }
    if (hudAtlasSrv_) {
        hudAtlasSrv_->Release();
        hudAtlasSrv_ = nullptr;
    }
    level_.reset();
    siblings_.reset();
    loadedId_.clear();
    failedId_.clear();
    device_ = nullptr;
}

void DataManager::LoaderLoop() {
    for (;;) {
        std::string levelId;
        {
            std::unique_lock<std::mutex> lock(loadMu_);
            loadCv_.wait(lock, [&]() { return loaderStopping_ || !requestedId_.empty(); });
            if (loaderStopping_) return;
            levelId = std::move(requestedId_);
            requestedId_.clear();
            inFlightId_ = levelId;
        }

        PendingLevelLoad res;
        res.levelId = levelId;
        try {
            auto next = std::make_shared<LevelData>();
            if (LoadLevelJsonInfoLogged(*next, levelId, dataDir_, true)) {
                if (!next->image.empty()) {
                    const std::wstring imagePath = PathJoin(dataDir_, Widen(next->image));
                    int w = 0, h = 0;
                    res.rgbaPixels = DecodeMapImageWide(imagePath, w, h);
                    if (!res.rgbaPixels) {
                        Log("data: map image not readable: %s", Narrow(imagePath).c_str());
                    } else {
                        res.imgW = w;
                        res.imgH = h;
                    }
                }
                auto sibs = std::make_shared<std::vector<LevelInfo>>();
                if (!next->region.empty()) {
                    std::vector<std::string> sibIds;
                    for (const auto& [sibId, reg] : levelRegions_) {
                        if (sibId != levelId && reg == next->region) sibIds.push_back(sibId);
                    }
                    std::sort(sibIds.begin(), sibIds.end());
                    for (const std::string& sibId : sibIds) {
                        LevelInfo info;
                        if (LoadLevelJsonInfoLogged(info, sibId, dataDir_)) {
                            sibs->push_back(std::move(info));
                        }
                    }
                }
                res.level = std::move(next);
                res.siblings = std::move(sibs);
                res.ok = true;
            }
        } catch (const std::exception& e) {
            Log("data: %s async load exception: %s", levelId.c_str(), e.what());
            FreePending(res);
            res.levelId = levelId;
        } catch (...) {
            Log("data: %s async load unknown exception", levelId.c_str());
            FreePending(res);
            res.levelId = levelId;
        }

        {
            std::lock_guard<std::mutex> lock(loadMu_);
            inFlightId_.clear();
            if (loaderStopping_ || !requestedId_.empty()) {
                // Superseded by shutdown or a newer level request.
                FreePending(res);
            } else {
                if (hasCompleted_) FreePending(completed_);
                completed_ = std::move(res);
                hasCompleted_ = true;
            }
        }
    }
}

bool DataManager::SetDevice(ID3D11Device* device) {
    if (device == device_) return device_ != nullptr;
    if (level_ && level_->mapSrv) {
        level_->mapSrv->Release();
        level_->mapSrv = nullptr;
    }
    if (hudAtlasSrv_) {
        hudAtlasSrv_->Release();
        hudAtlasSrv_ = nullptr;
    }
    level_.reset();
    siblings_.reset();
    loadedId_.clear();
    failedId_.clear();
    if (!device) {
        StopLoader();
    } else {
        std::lock_guard<std::mutex> lock(loadMu_);
        if (hasCompleted_) {
            FreePending(completed_);
            hasCompleted_ = false;
        }
    }
    device_ = device;
    if (device_ && !dataDir_.empty()) {
        const std::wstring atlasPath = PathJoin(dataDir_, L"hud_atlas.png");
        int w = 0, h = 0;
        if (unsigned char* px = DecodeMapImageWide(atlasPath, w, h)) {
            hudAtlasSrv_ = UploadRgbaTextureSrv(px, w, h, device_, "hud_atlas.png");
            stbi_image_free(px);
            if (hudAtlasSrv_) {
                Log("data: hud_atlas.png loaded %dx%d", w, h);
            }
        } else {
            Log("data: hud_atlas.png not found at %s (using vector fallback)",
                Narrow(atlasPath).c_str());
        }
    }
    return device_ != nullptr;
}

bool DataManager::EnsureLevel(const std::string& levelId) {
    if (levelId.empty() || !known_.count(levelId)) return false;
    if (loadedId_ == levelId && level_ && level_->loaded) return true;
    // A level whose JSON fails to load must not be retried every frame.
    if (failedId_ == levelId) return false;
    if (!device_) return false;

    // 1. Check if the background loader finished a level load.
    PendingLevelLoad done;
    bool gotCompleted = false;
    {
        std::lock_guard<std::mutex> lock(loadMu_);
        if (hasCompleted_) {
            done = std::move(completed_);
            hasCompleted_ = false;
            gotCompleted = true;
        }
    }

    if (gotCompleted) {
        if (done.levelId == levelId) {
            if (!done.ok || !done.level) {
                FreePending(done);
                failedId_ = levelId;
                return false;
            }
            if (done.rgbaPixels) {
                UploadMapTexture(*done.level, done.rgbaPixels, done.imgW, done.imgH, device_,
                                 done.level->image);
                stbi_image_free(done.rgbaPixels);
                done.rgbaPixels = nullptr;
            }
            // Release old D3D11 SRV on the render thread before dropping our reference
            // (the async logistics worker only reads LevelInfo base data and never touches mapSrv).
            if (level_ && level_->mapSrv) {
                level_->mapSrv->Release();
                level_->mapSrv = nullptr;
            }
            failedId_.clear();
            siblings_ = std::move(done.siblings);
            level_ = std::move(done.level);
            loadedId_ = levelId;
            Log("data: %s region=%s zones=%zu quests=%zu roadGrid=%s map=%dx%d siblings=%zu",
                level_->id.c_str(), level_->region.c_str(), level_->zones.size(),
                level_->quests.size(),
                (level_->roadGrid && level_->roadGrid->loaded()) ? "ok" : "none", level_->texW,
                level_->texH, siblings_ ? siblings_->size() : 0);
            return true;
        }
        // Completed load belongs to a superseded level; discard its decoded pixels.
        FreePending(done);
    }

    // 2. Otherwise schedule async background load (non-blocking on render thread).
    {
        std::lock_guard<std::mutex> lock(loadMu_);
        if (!loaderRunning_) {
            loaderStopping_ = false;
            loaderRunning_ = true;
            loaderThread_ = std::thread(&DataManager::LoaderLoop, this);
        }
        if (inFlightId_ != levelId && requestedId_ != levelId) {
            requestedId_ = levelId;
            loadCv_.notify_one();
        }
    }
    return false;
}


