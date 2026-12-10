// SPDX-License-Identifier: MIT
#include "types.h"

#include <cctype>
#include <cstring>

#include "json.hpp"

using json = nlohmann::json;

namespace {

bool AllDigits(const std::string& s) {
    if (s.empty()) return false;
    for (unsigned char c : s) {
        if (c < '0' || c > '9') return false;
    }
    return true;
}

// US, RU, PROG, ... — a 2-3 letter region token, any case.
bool IsRegionToken(const std::string& s) {
    if (s.size() < 2 || s.size() > 3) return false;
    for (unsigned char c : s) {
        if (!std::isalpha(c)) return false;
    }
    return true;
}

std::string TitleToken(const std::string& t) {
    if (t.empty()) return t;
    bool hasLower = false;
    for (unsigned char c : t) hasLower = hasLower || (c >= 'a' && c <= 'z');
    std::string r = t;
    if (!hasLower) {
        for (char& c : r) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    if (std::isalpha(static_cast<unsigned char>(r[0]))) {
        r[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(r[0])));
    }
    return r;
}

void ReadStringMap(const json& obj, std::unordered_map<std::string, std::string>& out) {
    if (!obj.is_object()) return;
    for (auto it = obj.begin(); it != obj.end(); ++it) {
        if (it.value().is_string()) {
            out[it.key()] = it.value().get<std::string>();
        }
    }
}

}  // namespace

std::string PrettifyName(const std::string& id) {
    if (id.empty()) return id;
    std::string s = id;
    bool stripped = true;
    while (stripped) {
        stripped = false;
        for (const char* suffix : {"_DESCRIPTION", "_DESC", "_REWARD", "_NAME", "_CNT", "_OBJ", "_TSK"}) {
            const size_t n = std::strlen(suffix);
            if (s.size() > n && s.compare(s.size() - n, n, suffix) == 0) {
                s.resize(s.size() - n);
                stripped = true;
                break;
            }
        }
    }
    for (char& c : s) {
        if (c == '_') c = ' ';
    }
    // Split camelCase words ("CargoConcreteBlocks" -> "Cargo Concrete Blocks").
    std::string spaced;
    spaced.reserve(s.size() + 8);
    for (size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        if (i > 0 && c >= 'A' && c <= 'Z') {
            const char prev = s[i - 1];
            const bool prevLower = (prev >= 'a' && prev <= 'z') || (prev >= '0' && prev <= '9');
            const bool prevUpper = prev >= 'A' && prev <= 'Z';
            const bool nextLower = i + 1 < s.size() && s[i + 1] >= 'a' && s[i + 1] <= 'z';
            if (prevLower || (prevUpper && nextLower)) spaced += ' ';
        }
        spaced += c;
    }
    std::vector<std::string> tokens;
    size_t begin = 0;
    while (begin <= spaced.size()) {
        const size_t end = spaced.find(' ', begin);
        tokens.push_back(spaced.substr(begin, end == std::string::npos ? std::string::npos
                                                                      : end - begin));
        if (end == std::string::npos) break;
        begin = end + 1;
    }
    // Drop the region prefix ("US_02_04_"), even behind mini-objective words
    // such as "MINI_OBJ_VISIT_ALL_ZONES_US_19_02_...".
    size_t start = 0;
    for (size_t i = 0; i + 2 < tokens.size() && i < 8; ++i) {
        if (IsRegionToken(tokens[i]) && AllDigits(tokens[i + 1]) && AllDigits(tokens[i + 2])) {
            start = i + 3;
            break;
        }
    }
    std::string out;
    for (size_t i = start; i < tokens.size(); ++i) {
        if (tokens[i].empty()) continue;
        if (!out.empty()) out += ' ';
        out += TitleToken(tokens[i]);
    }
    if (out.empty()) return id;
    if (out.rfind("Cargo ", 0) == 0 && out.size() > 6) out.erase(0, 6);
    if (out.rfind("Ui Common ", 0) == 0 && out.size() > 10) out.erase(0, 10);
    return out;
}

bool StringTable::LoadStringsJsonText(const std::string& jsonText) {
    if (jsonText.empty()) return false;
    json j = json::parse(jsonText, nullptr, false);
    if (j.is_discarded() || !j.is_object()) return false;
    cargos.clear();
    cargoSlots.clear();
    quests.clear();
    zones.clear();
    if (j.contains("cargos")) ReadStringMap(j["cargos"], cargos);
    if (j.contains("slots") && j["slots"].is_object()) {
        for (auto it = j["slots"].begin(); it != j["slots"].end(); ++it) {
            if (it.value().is_number_integer()) {
                cargoSlots[it.key()] = it.value().get<int>();
            }
        }
    }
    if (j.contains("quests")) ReadStringMap(j["quests"], quests);
    if (j.contains("zones")) ReadStringMap(j["zones"], zones);
    return true;
}

bool StringTable::HasCargoSlotEntry(const std::string& cargoId) const {
    return cargoSlots.find(cargoId) != cargoSlots.end();
}

int StringTable::CargoSlots(const std::string& cargoId) const {
    if (const auto it = cargoSlots.find(cargoId); it != cargoSlots.end()) {
        return it->second;
    }
    return 1;
}

bool StringTable::LoadNamesJsonText(const std::string& jsonText) {
    if (jsonText.empty()) return false;
    json j = json::parse(jsonText, nullptr, false);
    if (j.is_discarded() || !j.is_object()) return false;
    levels.clear();
    ReadStringMap(j, levels);
    return true;
}

std::string StringTable::CargoName(const std::string& cargoId) const {
    if (const auto it = cargos.find(cargoId); it != cargos.end() && !it->second.empty()) {
        return it->second;
    }
    return PrettifyName(cargoId);
}

std::string StringTable::QuestName(const std::string& questId,
                                   const std::string& fallbackName) const {
    if (const auto it = quests.find(questId); it != quests.end() && !it->second.empty()) {
        return it->second;
    }
    if (!fallbackName.empty()) {
        if (const auto it = quests.find(fallbackName); it != quests.end() && !it->second.empty()) {
            return it->second;
        }
        return PrettifyName(fallbackName);
    }
    return PrettifyName(questId);
}

std::string StringTable::ZoneName(const Zone& z) const {
    if (!z.label.empty()) {
        if (const auto it = zones.find(z.label); it != zones.end() && !it->second.empty()) {
            return it->second;
        }
    }
    if (!z.name.empty()) {
        if (const auto it = zones.find(z.name); it != zones.end() && !it->second.empty()) {
            return it->second;
        }
    }
    return PrettifyName(!z.label.empty() ? z.label : z.name);
}

std::string StringTable::ZoneIdName(const std::string& zoneId) const {
    if (const auto it = zones.find(zoneId); it != zones.end() && !it->second.empty()) {
        return it->second;
    }
    return PrettifyName(zoneId);
}

std::string StringTable::LevelName(const std::string& levelId) const {
    if (const auto it = levels.find(levelId); it != levels.end() && !it->second.empty()) {
        return it->second;
    }
    return levelId;
}
