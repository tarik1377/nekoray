#include "Database.hpp"
#include "ProfileOrder.hpp"

#include "fmt/includes.h"
#include "ui/Palette.hpp"

#include <QFile>
#include <QDir>
#include <QColor>
#include <QMutexLocker>
#include <limits>

namespace NekoGui {

    ProfileManager *profileManager = new ProfileManager();

    ProfileManager::ProfileManager() : JsonStore("groups/pm.json") {
        _add(new configItem("groups", &groupsTabOrder, itemType::integerList));
    }

    QList<int> filterIntJsonFile(const QString &path) {
        QList<int> result;
        QDir dr(path);
        auto entryList = dr.entryList(QDir::Files);
        for (auto e: entryList) {
            e = e.toLower();
            if (!e.endsWith(".json", Qt::CaseInsensitive)) continue;
            e = e.remove(".json", Qt::CaseInsensitive);
            bool ok;
            auto id = e.toInt(&ok);
            if (ok) {
                result << id;
            }
        }
        std::sort(result.begin(), result.end());
        return result;
    }

    void ProfileManager::LoadManager() {
        QMutexLocker locker(&mutex);
        JsonStore::Load();
        //
        profiles = {};
        groups = {};
        profilesIdOrder = filterIntJsonFile("profiles");
        if (!profilesIdOrder.isEmpty())
            highestAllocatedProfileId = std::max(highestAllocatedProfileId, profilesIdOrder.last());
        groupsIdOrder = filterIntJsonFile("groups");
        // Load Proxys
        QList<int> delProfile;
        for (auto id: profilesIdOrder) {
            auto ent = LoadProxyEntity(QStringLiteral("profiles/%1.json").arg(id));
            // Corrupted profile?
            if (ent == nullptr || ent->bean == nullptr || ent->bean->version == -114514) {
                delProfile << id;
                continue;
            }
            // The filename is the store key. A stale embedded ID must not
            // redirect edits or order entries to another profile's file.
            ent->id = id;
            profiles[id] = ent;
        }
        // Clear Corrupted profile
        for (auto id: delProfile) {
            DeleteProfile(id);
        }
        // Load Groups
        auto loadedOrder = groupsTabOrder;
        groupsTabOrder = {};
        for (auto id: groupsIdOrder) {
            auto ent = LoadGroup(QStringLiteral("groups/%1.json").arg(id));
            // Corrupted group?
            if (ent->id != id) {
                continue;
            }
            // Ensure order contains every group
            if (!loadedOrder.contains(id)) {
                loadedOrder << id;
            }
            groups[id] = ent;
        }
        // Ensure groups contains order
        for (auto id: loadedOrder) {
            if (groups.count(id)) {
                groupsTabOrder << id;
            }
        }
        // First setup
        if (groups.empty()) {
            auto defaultGroup = NekoGui::ProfileManager::NewGroup();
            defaultGroup->name = QObject::tr("Default");
            NekoGui::profileManager->AddGroup(defaultGroup);
        }
        //
        if (dataStore->flag_reorder) {
            {
                // remove all (contains orphan)
                for (const auto &profile: profiles) {
                    QFile::remove(profile.second->fn);
                }
            }
            std::map<int, int> gidOld2New;
            {
                int i = 0;
                int ii = 0;
                QList<int> newProfilesIdOrder;
                std::map<int, std::shared_ptr<ProxyEntity>> newProfiles;
                for (auto gid: groupsTabOrder) {
                    auto group = GetGroup(gid);
                    gidOld2New[gid] = ii++;
                    for (auto const &profile: group->ProfilesWithOrder()) {
                        auto oldId = profile->id;
                        auto newId = i++;
                        profile->id = newId;
                        profile->gid = gidOld2New[gid];
                        profile->fn = QStringLiteral("profiles/%1.json").arg(newId);
                        profile->Save();
                        newProfiles[newId] = profile;
                        newProfilesIdOrder << newId;
                    }
                    group->order = {};
                    group->Save();
                }
                profiles = newProfiles;
                profilesIdOrder = newProfilesIdOrder;
            }
            {
                QList<int> newGroupsIdOrder;
                std::map<int, std::shared_ptr<Group>> newGroups;
                for (auto oldGid: groupsTabOrder) {
                    auto newId = gidOld2New[oldGid];
                    auto group = groups[oldGid];
                    QFile::remove(group->fn);
                    group->id = newId;
                    group->fn = QStringLiteral("groups/%1.json").arg(newId);
                    group->Save();
                    newGroups[newId] = group;
                    newGroupsIdOrder << newId;
                }
                groups = newGroups;
                groupsIdOrder = newGroupsIdOrder;
                groupsTabOrder = newGroupsIdOrder;
            }
            MessageBoxInfo(software_name, "Profiles and groups reorder complete.");
        }
    }

    void ProfileManager::SaveManager() {
        JsonStore::Save();
    }

    std::shared_ptr<ProxyEntity> ProfileManager::LoadProxyEntity(const QString &jsonPath) {
        // Load type
        ProxyEntity ent0(nullptr, nullptr);
        ent0.fn = jsonPath;
        auto validJson = ent0.Load();
        auto type = ent0.type;

        // Load content
        std::shared_ptr<ProxyEntity> ent;
        bool validType = validJson;

        if (validType) {
            ent = NewProxyEntity(type);
            validType = ent->bean->version != -114514;
        }

        if (validType) {
            ent->load_control_must = true;
            ent->fn = jsonPath;
            ent->Load();
        }
        return ent;
    }

    //  新建的不给 fn 和 id

    std::shared_ptr<ProxyEntity> ProfileManager::NewProxyEntity(const QString &type) {
        NekoGui_fmt::AbstractBean *bean;

        if (type == "socks") {
            bean = new NekoGui_fmt::SocksHttpBean(NekoGui_fmt::SocksHttpBean::type_Socks5);
        } else if (type == "http") {
            bean = new NekoGui_fmt::SocksHttpBean(NekoGui_fmt::SocksHttpBean::type_HTTP);
        } else if (type == "shadowsocks") {
            bean = new NekoGui_fmt::ShadowSocksBean();
        } else if (type == "chain") {
            bean = new NekoGui_fmt::ChainBean();
        } else if (type == "vmess") {
            bean = new NekoGui_fmt::VMessBean();
        } else if (type == "trojan") {
            bean = new NekoGui_fmt::TrojanVLESSBean(NekoGui_fmt::TrojanVLESSBean::proxy_Trojan);
        } else if (type == "vless") {
            bean = new NekoGui_fmt::TrojanVLESSBean(NekoGui_fmt::TrojanVLESSBean::proxy_VLESS);
        } else if (type == "naive") {
            bean = new NekoGui_fmt::NaiveBean();
        } else if (type == "hysteria2") {
            bean = new NekoGui_fmt::QUICBean(NekoGui_fmt::QUICBean::proxy_Hysteria2);
        } else if (type == "tuic") {
            bean = new NekoGui_fmt::QUICBean(NekoGui_fmt::QUICBean::proxy_TUIC);
        } else if (type == "custom") {
            bean = new NekoGui_fmt::CustomBean();
        } else if (type == "relay") {
            bean = new NekoGui_fmt::RelayBean();
        } else {
            bean = new NekoGui_fmt::AbstractBean(-114514);
        }

        auto ent = std::make_shared<ProxyEntity>(bean, type);
        return ent;
    }

    std::shared_ptr<Group> ProfileManager::NewGroup() {
        auto ent = std::make_shared<Group>();
        return ent;
    }

    // ProxyEntity

    ProxyEntity::ProxyEntity(NekoGui_fmt::AbstractBean *bean, const QString &type_) {
        if (type_ != nullptr) this->type = type_;

        _add(new configItem("type", &type, itemType::string));
        _add(new configItem("id", &id, itemType::integer));
        _add(new configItem("gid", &gid, itemType::integer));
        _add(new configItem("profile_origin", &origin, itemType::integer));
        _add(new configItem("yc", &latency, itemType::integer));
        _add(new configItem("report", &full_test_report, itemType::string));

        // 可以不关联 bean，只加载 ProxyEntity 的信息
        if (bean != nullptr) {
            this->bean = std::shared_ptr<NekoGui_fmt::AbstractBean>(bean);
            // 有虚函数就要在这里 dynamic_cast
            _add(new configItem("bean", dynamic_cast<JsonStore *>(bean), itemType::jsonStore));
            _add(new configItem("traffic", dynamic_cast<JsonStore *>(traffic_data.get()), itemType::jsonStore));
        }
    };

    QString ProxyEntity::DisplayLatency() const {
        if (latency < 0) {
            return QObject::tr("Unavailable");
        } else if (latency > 0) {
            return UNICODE_LRO + QStringLiteral("%1 ms").arg(latency);
        } else {
            return "";
        }
    }

    QColor ProxyEntity::DisplayLatencyColor() const {
        // 3-tier, bright enough to read on the dark GreenRhythm Modern theme.
        if (latency < 0) return QColor(GreenRhythm::Palette::kRed);      // timeout/unavailable — red
        if (latency == 0) return {};                                     // untested — default text colour
        if (latency < 100) return QColor(GreenRhythm::Palette::kAccent); // fast — accent
        if (latency < 300) return QColor(GreenRhythm::Palette::kAmber);  // ok — amber
        return QColor(GreenRhythm::Palette::kRed);                       // slow — red
    }

    // Profile

    int ProfileManager::NewProfileID() const {
        const int highest = std::max(highestAllocatedProfileId, profiles.empty() ? -1 : profiles.rbegin()->first);
        for (qint64 id = qint64(highest) + 1; id <= std::numeric_limits<int>::max(); ++id) {
            const QFileInfo file(QStringLiteral("profiles/%1.json").arg(id));
            if (!file.exists() && !file.isSymLink()) return int(id);
        }
        return -1;
    }

    bool ProfileManager::AddProfile(const std::shared_ptr<ProxyEntity> &ent, int gid) {
        QMutexLocker locker(&mutex);
        if (!ent || ent->id >= 0) return false;
        const int target = gid < 0 ? dataStore->current_group : gid;
        if (!groups.count(target)) return false;
        const int id = NewProfileID();
        if (id < 0) return false;
        const int previousGroup = ent->gid;
        const int previousOrigin = ent->origin;
        const QString previousPath = ent->fn;
        const QByteArray previousContent = ent->last_save_content;
        ent->gid = target;
        ent->id = id;
        if (ent->origin == ProxyEntity::Unclassified) ent->origin = ProxyEntity::Manual;
        ent->fn = QStringLiteral("profiles/%1.json").arg(id);
        ent->last_save_content.clear();
        if (!ent->Save()) {
            ent->fn = previousPath;
            ent->last_save_content = previousContent;
            ent->id = -1;
            ent->gid = previousGroup;
            ent->origin = previousOrigin;
            return false;
        }
        profiles.emplace(id, ent);
        profilesIdOrder.append(id);
        highestAllocatedProfileId = id;
        return true;
    }

    void ProfileManager::DeleteProfile(int id) {
        QMutexLocker locker(&mutex);
        if (id < 0) return;
        if (dataStore->started_id == id) return;
        const QString path = QStringLiteral("profiles/%1.json").arg(id);
        if (QFileInfo::exists(path) && !QFile::remove(path)) return;
        if (profiles.count(id)) profiles.at(id)->save_control_no_save = true;
        profiles.erase(id);
        profilesIdOrder.removeAll(id);
    }

    void ProfileManager::MoveProfile(const std::shared_ptr<ProxyEntity> &ent, int gid) {
        QMutexLocker locker(&mutex);
        if (gid == ent->gid || !groups.count(gid) || GetProfile(ent->id) != ent) return;
        auto oldGroup = GetGroup(ent->gid);
        const int oldGid = ent->gid;
        const int oldOrigin = ent->origin;
        ent->gid = gid;
        ent->origin = ProxyEntity::Manual;
        if (!ent->Save()) {
            ent->gid = oldGid;
            ent->origin = oldOrigin;
            return;
        }
        if (oldGroup != nullptr && !oldGroup->order.isEmpty()) {
            oldGroup->order.removeAll(ent->id);
            oldGroup->Save();
        }
        auto newGroup = GetGroup(gid);
        if (newGroup != nullptr && !newGroup->order.isEmpty()) {
            newGroup->order.push_back(ent->id);
            newGroup->Save();
        }
    }

    std::shared_ptr<ProxyEntity> ProfileManager::GetProfile(int id) {
        QMutexLocker locker(&mutex);
        return profiles.count(id) ? profiles[id] : nullptr;
    }

    // Group

    Group::Group() {
        _add(new configItem("id", &id, itemType::integer));
        _add(new configItem("front_proxy_id", &front_proxy_id, itemType::integer));
        _add(new configItem("archive", &archive, itemType::boolean));
        _add(new configItem("skip_auto_update", &skip_auto_update, itemType::boolean));
        _add(new configItem("name", &name, itemType::string));
        _add(new configItem("order", &order, itemType::integerList));
        _add(new configItem("url", &url, itemType::string));
        _add(new configItem("info", &info, itemType::string));
        _add(new configItem("lastup", &sub_last_update, itemType::integer64));
        _add(new configItem("manually_column_width", &manually_column_width, itemType::boolean));
        _add(new configItem("column_width", &column_width, itemType::integerList));
    }

    std::shared_ptr<Group> ProfileManager::LoadGroup(const QString &jsonPath) {
        auto ent = std::make_shared<Group>();
        ent->fn = jsonPath;
        ent->Load();
        return ent;
    }

    int ProfileManager::NewGroupID() const {
        const int highest = groups.empty() ? -1 : groups.rbegin()->first;
        for (qint64 id = qint64(highest) + 1; id <= std::numeric_limits<int>::max(); ++id) {
            const QFileInfo file(QStringLiteral("groups/%1.json").arg(id));
            if (!file.exists() && !file.isSymLink()) return int(id);
        }
        return -1;
    }

    bool ProfileManager::AddGroup(const std::shared_ptr<Group> &ent) {
        QMutexLocker locker(&mutex);
        if (ent->id >= 0) {
            return false;
        }

        const int id = NewGroupID();
        if (id < 0) return false;
        const QString previousPath = ent->fn;
        const QByteArray previousContent = ent->last_save_content;
        ent->id = id;
        ent->fn = QStringLiteral("groups/%1.json").arg(id);
        ent->last_save_content.clear();
        if (!ent->Save()) {
            ent->id = -1;
            ent->fn = previousPath;
            ent->last_save_content = previousContent;
            return false;
        }
        groups[ent->id] = ent;
        groupsIdOrder.push_back(ent->id);
        groupsTabOrder.push_back(ent->id);

        return true;
    }

    bool ProfileManager::DeleteGroup(int gid) {
        QMutexLocker locker(&mutex);
        if (!groups.count(gid)) return false;
        const auto removed = groups.at(gid);
        if (groups.size() == 1 && removed->url.isEmpty()) return false;
        const auto active = GetProfile(dataStore->started_id);
        if (active && active->gid == gid) return false;
        QList<int> toDelete;
        for (const auto &[id, profile]: profiles) {
            if (profile->gid == gid) toDelete += id; // map访问中，不能操作
        }
        // The UI needs one tab, but the last subscription must be removable.
        // Persist the empty local group before touching any subscribed profiles.
        std::shared_ptr<Group> replacement;
        if (groups.size() == 1) {
            replacement = NewGroup();
            replacement->name = QObject::tr("Default");
            if (!AddGroup(replacement)) return false;
        }
        const auto rollbackReplacement = [&] {
            if (replacement) DeleteGroup(replacement->id);
            return false;
        };
        for (const auto &id: toDelete) {
            DeleteProfile(id);
            if (profiles.count(id)) return rollbackReplacement();
        }
        const QString path = QStringLiteral("groups/%1.json").arg(gid);
        if (QFileInfo::exists(path) && !QFile::remove(path)) return rollbackReplacement();
        removed->save_control_no_save = true;
        groups.erase(gid);
        groupsIdOrder.removeAll(gid);
        groupsTabOrder.removeAll(gid);
        if (dataStore->current_group == gid) {
            dataStore->current_group = groupsTabOrder.first();
            dataStore->Save();
        }
        SaveManager();
        return true;
    }

    std::shared_ptr<Group> ProfileManager::GetGroup(int id) {
        QMutexLocker locker(&mutex);
        return groups.count(id) ? groups[id] : nullptr;
    }

    std::shared_ptr<Group> ProfileManager::CurrentGroup() {
        return GetGroup(dataStore->current_group);
    }

    std::shared_ptr<ProxyEntity> ProfileManager::AutoConnectProfile(int preferredGroup) const {
        QMutexLocker locker(&mutex);
        auto order = groupsTabOrder;
        order.removeAll(dataStore->current_group);
        order.prepend(dataStore->current_group);
        order.removeAll(preferredGroup);
        order.prepend(preferredGroup);
        std::shared_ptr<ProxyEntity> previousFailure;
        for (int gid : order) {
            const auto entry = groups.find(gid);
            if (entry == groups.end() || entry->second->archive) continue;
            std::shared_ptr<ProxyEntity> fastest, untested;
            for (const auto &profile : entry->second->ProfilesWithOrder()) {
                if (profile->latency > 0 && (!fastest || profile->latency < fastest->latency))
                    fastest = profile;
                if (profile->latency == 0 && !untested) untested = profile;
                if (profile->latency < 0 && !previousFailure) previousFailure = profile;
            }
            if (fastest) return fastest;
            if (untested) return untested;
        }
        return previousFailure;
    }

    QList<std::shared_ptr<ProxyEntity>> Group::Profiles() const {
        // Central reader — most profile-list access funnels through here (UI refresh,
        // config build, subscription workers). Lock so it can't iterate the shared map
        // while a worker-thread import mutates it. Recursive mutex → safe if a locked
        // writer calls this indirectly.
        QMutexLocker locker(&profileManager->mutex);
        QList<std::shared_ptr<ProxyEntity>> ret;
        for (const auto &[_, profile]: profileManager->profiles) {
            if (id == profile->gid) ret += profile;
        }
        return ret;
    }

    QList<std::shared_ptr<ProxyEntity>> Group::ProfilesWithOrder() const {
        QMutexLocker locker(&profileManager->mutex);
        QList<int> ids;
        for (const auto &[profileId, profile] : profileManager->profiles)
            if (profile->gid == id) ids.append(profileId);
        QList<std::shared_ptr<ProxyEntity>> result;
        for (const int profileId : CompleteProfileOrder(order, ids))
            result.append(profileManager->profiles.at(profileId));
        return result;
    }

} // namespace NekoGui
