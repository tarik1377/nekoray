#pragma once

#include "db/Database.hpp"

namespace NekoGui_sub {
    class RawUpdater {
    public:
        void updateClash(const QString &str);

        void update(const QString &str);

        int gid_add_to = -1; // 导入到指定组 -1 为当前选中组
        // Subscription updates validate the entire response before changing the store.
        bool collect_only = false;

        QList<std::shared_ptr<NekoGui::ProxyEntity>> updated_order; // 新增的配置，按照导入时处理的先后排序

    private:
        void AddParsed(const std::shared_ptr<NekoGui::ProxyEntity> &ent);
    };

    class GroupUpdater : public QObject {
        Q_OBJECT

    public:
        void AsyncUpdate(const QString &str, int _sub_gid = -1, const std::function<void()> &finish = nullptr);
        void RefreshSubscription(const QString &url, int groupId, const std::function<void()> &finish = {});

        void Update(const QString &_str, int _sub_gid = -1, bool _not_sub_as_url = false);

    signals:

        void asyncUpdateCallback(int gid);
        void subscriptionImportFinished(int gid);
        void serverOperationStatusChanged(const QString &message, bool warning);

    private:
        struct ImportResult {
            int groupId = -1;
            int added = 0;
            QString problem;
        };
        ImportResult updateGroup(const QString &source, std::shared_ptr<NekoGui::Group> group,
                                 bool subscription, bool newGroup, bool refresh);
        void refreshSubscription(const QString &url, int groupId, const std::function<void()> &finish,
                                 bool reportResult);
    };

    extern GroupUpdater *groupUpdater;
    void MigrateStoredManagedPorts();
} // namespace NekoGui_sub

// 更新所有订阅 关闭分组窗口时 更新动作继续执行
void UI_update_all_groups(bool onlyAllowed = false, qint64 cutoff = 0);
void UI_update_due_subscriptions();
