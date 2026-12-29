#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "db/ConfigBuilder.hpp"
#include "fmt/includes.h"
#include "main/HTTPRequestHelper.hpp"
#include "main/RouteState.hpp"
#include "main/RuRoutingPolicy.hpp"
#include "main/GameVoiceRouting.hpp"
#include "main/ProgramRouting.hpp"
#include "main/SiteRouting.hpp"
#include "main/SiteServices.hpp"
#include "main/HealthProfiles.hpp"
#include "sub/GroupUpdater.hpp"
#include "ui/widget/MyTableWidget.h"

#include <QApplication>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QInputDialog>
#include <QNetworkProxy>
#include <QTemporaryDir>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QUrlQuery>
#include <iostream>

namespace {
int failures = 0, checks = 0;
void check(bool ok, const char *name) {
    ++checks;
    if (!ok) ++failures;
    std::cout << (ok ? "PASS " : "FAIL ") << name << '\n';
}
QString fixture(const QString &name = "fixture") {
    return QStringLiteral("vless://11111111-1111-4111-8111-111111111111@203.0.113.1:443?security=reality&type=tcp&flow=xtls-rprx-vision&sni=example.com&fp=chrome&pbk=AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA&sid=0123456789abcdef#") + name;
}
int importSubscriptionInteractively(const QString &url, QString *message = nullptr, bool *warning = nullptr) {
    QEventLoop loop;
    int groupId = -2;
    int events = 0;
    QObject::connect(NekoGui_sub::groupUpdater, &NekoGui_sub::GroupUpdater::subscriptionImportFinished,
                     &loop, [&](int gid) {
        groupId = gid;
    });
    QObject::connect(NekoGui_sub::groupUpdater, &NekoGui_sub::GroupUpdater::serverOperationStatusChanged,
                     &loop, [&](const QString &text, bool isWarning) {
        ++events;
        if (groupId == -2) return; // initial progress and retry notices
        if (message) *message = text;
        if (warning) *warning = isWarning;
        loop.quit();
    });
    QTimer::singleShot(0, &loop, [] {
        if (auto *dialog = qobject_cast<QInputDialog *>(QApplication::activeModalWidget())) dialog->accept();
    });
    QTimer::singleShot(25000, &loop, &QEventLoop::quit);
    NekoGui_sub::groupUpdater->AsyncUpdate(url);
    if (events < 2) loop.exec();
    return groupId;
}
QByteArray read(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    return f.readAll();
}
void write(const QString &path, const QByteArray &bytes) {
    QFile f(path);
    check(f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size(), "private runtime config written");
}
struct FixtureStore : JsonStore {
    QString known;
    int number = 0;
    QString nestedKnown;
    JsonStore nested;
    explicit FixtureStore(const QString &path) : JsonStore(path) {
        _add(new configItem("known", &known, itemType::string));
        _add(new configItem("number", &number, itemType::integer));
        _add(new configItem("nested", &nested, itemType::jsonStore));
        nested._add(new configItem("known", &nestedKnown, itemType::string));
    }
};
void testJsonStoreRoundTrip() {
    const auto path = QStringLiteral("groups/jsonstore-fixture.json");
    const QJsonObject future{{"object", QJsonObject{{"opaque", 42}}},
        {"array", QJsonArray{1, QStringLiteral("keep"), QJsonValue::Null}}};
    const QJsonObject nestedFuture{{"deep", QJsonArray{true, 3.5}}};
    const QJsonObject input{{"known", "before"}, {"number", 7}, {"future", future},
        {"nested", QJsonObject{{"known", "nested-before"}, {"future", nestedFuture}}}};
    write(path, QJsonDocument(input).toJson());
    FixtureStore store(path);
    check(store.Load() && store.known == "before", "actual JsonStore loads known and future settings from isolated file");
    store.known = "after"; store.nestedKnown = "nested-after";
    check(store.Save(), "actual JsonStore commits changed known values atomically");
    const auto saved = QJsonDocument::fromJson(read(path)).object();
    check(saved.value("known") == "after" && saved.value("future") == future,
          "load-edit-save keeps unknown object and array fields");
    check(saved.value("nested").toObject().value("known") == "nested-after"
        && saved.value("nested").toObject().value("future") == nestedFuture,
          "nested JsonStore preserves its own unknown fields");
    store.known.clear(); store.nestedKnown.clear();
    const auto emptyKnown = store.ToJson();
    check(!emptyKnown.contains("known") && !emptyKnown.value("nested").toObject().contains("known"),
          "known empty strings are removed instead of restored from old JSON");
    check(!store.ToJson({"future", "nested"}).contains("future") && !store.ToJson({"future", "nested"}).contains("nested"),
          "without suppresses unknown fields and registered nested values");
    store.FromJson(QJsonObject{{"known", "replacement"}, {"nested", QJsonObject{{"known", "fresh"}}}, {"new-future", QJsonArray{4}}});
    const auto replacement = store.ToJson();
    check(!replacement.contains("future") && replacement.value("new-future").isArray()
        && !replacement.value("nested").toObject().contains("future"),
          "repeated FromJson replaces unknown fields without retaining stale root or nested data");
    store.FromJson(QJsonObject{{"late-known", "old-value"}});
    QString lateKnown;
    store._add(new configItem("late-known", &lateKnown, itemType::string));
    check(!store.ToJson().contains("late-known"), "newly registered empty value supersedes a former unknown field");
    store.known = "durable";
    check(store.Save() && !store.Save(), "Save preserves legacy changed versus unchanged result after successful commit");
    const auto durableBytes = read(path);
    const auto durableLastSave = store.last_save_content;
    store.known = "retry-value";
#ifdef Q_OS_WIN
    const auto nativePath = QDir::toNativeSeparators(QFileInfo(path).absoluteFilePath());
    const HANDLE handle = CreateFileW(reinterpret_cast<LPCWSTR>(nativePath.utf16()), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    check(handle != INVALID_HANDLE_VALUE, "Windows fixture holds target against replacement without blocking reads");
    if (handle != INVALID_HANDLE_VALUE) {
        check(!store.Save() && read(path) == durableBytes && store.last_save_content == durableLastSave,
              "failed atomic replacement preserves existing bytes and committed-content marker");
        CloseHandle(handle);
        check(store.Save() && QJsonDocument::fromJson(read(path)).object().value("known") == "retry-value"
            && store.last_save_content != durableLastSave, "Save retries the pending change after releasing Windows lock");
    }
#endif
    const auto lastSuccessful = store.last_save_content;
    store.known = "cannot-write";
    store.fn = "nonexistent-parent/jsonstore.json";
    check(!store.Save() && store.last_save_content == lastSuccessful && !QFileInfo::exists(store.fn),
          "failed open never claims content was saved or creates a partial target");
    store.fn = path;
    check(store.Save(), "retry after failed open still commits a real pending change");
}
}

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    QTemporaryDir temp;
    check(temp.isValid() && QDir::setCurrent(temp.path()), "isolated store created");
    if (failures) return 1;
    for (const auto &dir : {"groups", "profiles", "temp", "routes_box"}) QDir().mkdir(dir);
    MW_show_log = [](QString) {};
    MW_dialog_message = [](QString, QString) {};
    {
        JsonStore legacy;
        QString oldCIDRs;
        legacy._add(new configItem("vpn_route_exclude_extra", &oldCIDRs, itemType::string));
        const QJsonObject newerSettings{{"vpn_route_exclude_extra", "10.20.0.0/16\n"}, {"vpn_gateway_exclusions", "gateway.example.org"}};
        legacy.FromJson(newerSettings);
        check(oldCIDRs == "10.20.0.0/16\n", "a CIDR-only settings reader never receives new gateway DNS syntax");
        const auto retained = legacy.ToJson();
        check(retained.value("vpn_gateway_exclusions") == newerSettings.value("vpn_gateway_exclusions")
              && retained.value("vpn_route_exclude_extra") == newerSettings.value("vpn_route_exclude_extra"),
              "older settings serialization preserves the separate unknown gateway preference");
    }
    NekoGui::dataStore->current_group = 0;
    NekoGui::dataStore->routing = std::make_unique<NekoGui::Routing>();
    NekoGui::profileManager->LoadManager();
    {
        MyTableWidget table;
        table.setRowCount(3);
        table.row2Id = {0, 1, 2};
        table.order = {2, 2, 99, 0};
        table.update_order(false);
        check(table.row2Id == QList<int>{2, 0, 1} && table.id2Row.size() == 3,
              "an incomplete saved order displays every profile exactly once");
    }

    // Exercise the same complete snapshot and replacement helpers used by the
    // route dialog, with the real Routing constructor/JsonStore implementation.
    const QJsonObject savedRoute{{"def_outbound", "proxy"}, {"future", QJsonObject{{"keep", 7}}},
        {"proxy_domain", "full:old-proxy.example"}, {"custom", "{\"rules\":[{\"process_name\":\"old.exe\",\"outbound\":\"proxy\"}]}"},
        {"local_dns_domains", "domain:office.example"}, {"local_dns_server", "10.60.0.53"},
        {"local_dns_hosts", "git.office.example=10.60.1.10"}};
    NekoGui::Routing cleared(0);
    cleared.custom.clear();
    const auto mergedClears = GreenRhythm::RouteState::mergeEditor(savedRoute, cleared);
    for (const auto &field : {"proxy_domain", "custom", "local_dns_domains", "local_dns_server", "local_dns_hosts"})
        check(mergedClears.contains(field) && mergedClears.value(field).isString() && mergedClears.value(field).toString().isEmpty(),
              "route-editor clearing remains an explicit empty saved value");
    check(mergedClears.value("future") == savedRoute.value("future"), "route-editor merging retains unknown saved fields");
    // Use the same preview entry point as the real dialog, with the actual
    // factory preset. Its JsonStore serialization omits empty string defaults.
    NekoGui::Routing standard(1);
    auto customized = GreenRhythm::RouteState::completeSnapshot(standard);
    for (const auto &field : {"proxy_domain", "proxy_ip", "block_ip", "dns_object"})
        customized.insert(field, QStringLiteral("user-choice"));
    customized.insert("future", savedRoute.value("future"));
    customized.insert("local_dns_server", QStringLiteral("10.60.0.53"));
    const auto fullReset = GreenRhythm::RouteState::defaultsPreview(customized, standard,
        GreenRhythm::RouteDefaultsPolicy::Mode::ResetRoutes);
    for (const auto &field : {"proxy_domain", "proxy_ip", "block_ip", "dns_object"})
        check(fullReset.changedFields.contains(field) && fullReset.after.value(field).isString()
              && fullReset.after.value(field).toString().isEmpty(),
              "real preset reset clears custom values whose defaults serialize as absent");
    check(fullReset.after.value("local_dns_server") == customized.value("local_dns_server")
          && fullReset.after.value("future") == customized.value("future"),
          "full preset reset preserves local work DNS and unknown settings");
    const auto alreadyStandard = GreenRhythm::RouteState::completeSnapshot(standard);
    check(GreenRhythm::RouteState::defaultsPreview(alreadyStandard, standard,
          GreenRhythm::RouteDefaultsPolicy::Mode::ResetRoutes).changedFields.isEmpty(),
          "complete factory preset produces no spurious reset changes");
    const auto safeDefaults = GreenRhythm::RouteState::defaultsPreview(customized, standard,
        GreenRhythm::RouteDefaultsPolicy::Mode::SafeUpgrade);
    check(safeDefaults.after.value("proxy_domain") == customized.value("proxy_domain")
          && safeDefaults.after.value("proxy_ip") == customized.value("proxy_ip")
          && safeDefaults.after.value("block_ip") == customized.value("block_ip"),
          "safe defaults preview still preserves explicit user lists");
    auto restoredMemory = std::make_unique<NekoGui::Routing>(1);
    restoredMemory->FromJson(savedRoute);
    const QJsonObject absentFields{{"def_outbound", "proxy"}, {"future", QJsonObject{{"keep", 7}}}};
    GreenRhythm::RouteState::installSaved(restoredMemory, absentFields, "routes_box/Restored");
    check(restoredMemory->proxy_domain.isEmpty() && restoredMemory->custom == "{\"rules\": []}"
          && restoredMemory->direct_domain.isEmpty() && restoredMemory->local_dns_server.isEmpty()
          && restoredMemory->local_dns_domains.isEmpty() && restoredMemory->local_dns_hosts.isEmpty(),
          "restore starts from empty Routing schema and never retains absent old rules or scoped DNS");
    check(restoredMemory->fn == "routes_box/Restored", "replacement retains the committed scheme path");
    GreenRhythm::RouteState::installSaved(restoredMemory, {}, "routes_box/EmptyRestored");
    check(restoredMemory->direct_domain.isEmpty() && restoredMemory->proxy_domain.isEmpty()
          && restoredMemory->custom == "{\"rules\": []}", "valid empty snapshot also resets all prior route state");
    GreenRhythm::RouteState::installSaved(restoredMemory, mergedClears, "routes_box/Cleared");
    check(restoredMemory->custom.isEmpty() && restoredMemory->proxy_domain.isEmpty()
          && restoredMemory->local_dns_server.isEmpty(), "explicit empty fields are also empty in active memory");
    const auto existingPath = QStringLiteral("routes_box/ExistingMissingFields");
    write(existingPath, QJsonDocument(absentFields).toJson());
    auto afterRestart = GreenRhythm::RouteState::initialForPath(existingPath);
    check(afterRestart->Load() && afterRestart->custom == "{\"rules\": []}"
          && afterRestart->direct_domain.isEmpty() && afterRestart->proxy_domain.isEmpty(),
          "startup of existing scheme does not reinsert omitted bundled rules");
    auto freshScheme = GreenRhythm::RouteState::initialForPath("routes_box/NeverCreated");
    check(freshScheme->direct_domain.contains("domain:ru") && freshScheme->custom.contains("Squad")
          && freshScheme->dns_final_out == "proxy", "new scheme still starts with the current bundled preset");

    testJsonStoreRoundTrip();

    auto plain = NekoGui::ProfileManager::NewProxyEntity("vless");
    check(plain->TrojanVLESSBean()->TryParseLink(fixture()), "plain REALITY link parses");
    check(plain->TrojanVLESSBean()->flow == "xtls-rprx-vision", "Vision flow survives import");
    auto encoded = NekoGui::ProfileManager::NewProxyEntity("vless");
    check(encoded->TrojanVLESSBean()->TryParseLink(fixture() .replace("#fixture", "&spx=%2Fwatch%3Fa%3D1%26b%3D2#fixture")), "encoded query link parses");
    check(encoded->TrojanVLESSBean()->stream->reality_spx == "/watch?a=1&b=2", "encoded ampersand is not a query separator");
    auto quantum = NekoGui::ProfileManager::NewProxyEntity("vless");
    const QString pqv = QString(2603, 'A');
    check(quantum->TrojanVLESSBean()->TryParseLink(fixture().replace("#fixture", "&pqv=" + pqv + "#fixture")), "post-quantum REALITY link parses");
    check(quantum->TrojanVLESSBean()->stream->ToJson().value("pqv").toString() == pqv, "post-quantum verifier is stored");
    check(QUrlQuery(QUrl(quantum->bean->ToShareLink())).queryItemValue("pqv") == pqv, "post-quantum verifier survives export");
    check(quantum->bean->NeedExternal(true) == 0, "post-quantum verifier uses the native core");
    auto quantumOutbound = quantum->bean->BuildCoreObjSingBox();
    check(quantumOutbound.outbound.value("tls").toObject().value("reality").toObject()
              .value("mldsa65_verify").toString() == pqv,
          "native core config retains the post-quantum verifier");

    const auto profilesBeforeAudit = NekoGui::profileManager->profiles.size();
    const auto filesBeforeAudit = QDir("profiles").entryList(QDir::Files);
    NekoGui_sub::RawUpdater audit; audit.collect_only = true;
    audit.update(QString::fromUtf8((fixture("audit-a") + "\n" + fixture("audit-b")).toUtf8().toBase64()));
    check(audit.updated_order.size() == 2 && NekoGui::profileManager->profiles.size() == profilesBeforeAudit
          && QDir("profiles").entryList(QDir::Files) == filesBeforeAudit,
          "diagnostic subscription validation parses real profiles without changing the store or profile files");

    const auto beanBefore = plain->bean->ToJson();
    const auto trafficBefore = plain->traffic_data->ToJson();
    auto currentCandidate = GreenRhythm::healthCandidate(plain);
    check(!currentCandidate.outbound.isEmpty() && plain->bean->ToJson() == beanBefore
          && plain->traffic_data->ToJson() == trafficBefore, "health candidate clones the native builder without mutating active bean or traffic tags");
    const auto freshA = fixture("renamed-current");
    const auto freshB = fixture("new-b").replace("203.0.113.1", "203.0.113.2");
    const auto freshC = fixture("new-c").replace("203.0.113.1", "203.0.113.3");
    const auto freshD = fixture("new-d").replace("203.0.113.1", "203.0.113.4");
    auto comparison = GreenRhythm::healthSubscription((freshA + '\n' + freshB + '\n' + freshB + '\n' + freshC + '\n' + freshD).toUtf8().toBase64(), currentCandidate);
    check(comparison.count == 5 && comparison.currentPresence == "present" && comparison.alternatives.size() == 2,
          "fresh snapshot deduplicates current and repeated profiles and caps alternatives at two");
    check(comparison.alternatives[0].outbound.value("server") == "203.0.113.2"
          && comparison.alternatives[1].outbound.value("server") == "203.0.113.3", "only fresh subscription entries become alternatives in subscription order");
    comparison = GreenRhythm::healthSubscription(freshB.toUtf8(), currentCandidate);
    check(comparison.currentPresence == "absent" && comparison.alternatives.size() == 1, "deleted current profile is explicitly absent and not inherited as a fresh alternative");
    const auto rotated = freshA; auto rotatedEntity = NekoGui::ProfileManager::NewProxyEntity("vless");
    rotatedEntity->TrojanVLESSBean()->TryParseLink(rotated);
    rotatedEntity->TrojanVLESSBean()->password = "22222222-2222-4222-8222-222222222222";
    comparison = GreenRhythm::healthSubscription(rotatedEntity->bean->ToShareLink().toUtf8(), currentCandidate);
    check(comparison.currentPresence == "absent" && comparison.alternatives.size() == 1, "rotated credentials at the same endpoint remain a distinct fresh candidate");
    check(GreenRhythm::healthCandidate(plain, true).unavailable == "front_proxy", "group front-proxy topology is reported unsupported rather than silently bypassed as the same profile");
    plain->bean->custom_config = "{\"inbounds\":[]}";
    check(GreenRhythm::healthCandidate(plain).outbound.isEmpty(), "arbitrary custom config cannot inject TUN or hooks into diagnostics");
    plain->bean->custom_config.clear();
    comparison = GreenRhythm::healthSubscription("<html>not a subscription</html>", currentCandidate);
    check(comparison.count == 0 && comparison.alternatives.isEmpty(), "malformed fresh response never falls back to cached profiles");
    check(NekoGui::profileManager->profiles.size() == profilesBeforeAudit && QDir("profiles").entryList(QDir::Files) == filesBeforeAudit,
          "comparison of real subscription profiles preserves the profile store and files");

    NekoGui_sub::RawUpdater raw;
    raw.update(QString::fromUtf8((fixture("base64-a") + "\n" + fixture("base64-b")).toUtf8().toBase64()));
    check(raw.updated_order.size() == 2, "base64 subscription imports both profiles");
    NekoGui_sub::RawUpdater bom;
    bom.update(QString(QChar(0xfeff)) + fixture("bom"));
    check(bom.updated_order.size() == 1, "UTF-8 BOM does not make import silently empty");

    QTcpServer http;
    check(http.listen(QHostAddress::LocalHost), "local subscription fixture listens");
    QByteArray body = fixture("subscription").toUtf8().toBase64();
    int status = 200;
    int requests = 0;
    int transientFailures = 0;
    bool stallNext = false;
    QObject::connect(&http, &QTcpServer::newConnection, &http, [&] {
        while (auto *s = http.nextPendingConnection()) {
            QObject::connect(s, &QTcpSocket::disconnected, s, &QObject::deleteLater);
            auto respond = [&, s] {
                if (!s->bytesAvailable()) return;
                const auto request = s->readAll();
                ++requests;
                if (stallNext) {
                    stallNext = false;
                    return;
                }
                int responseCode = request.startsWith("GET /batch-missing?") ? 404 : status;
                if (transientFailures > 0) {
                    --transientFailures;
                    responseCode = 502;
                }
                s->write("HTTP/1.1 " + QByteArray::number(responseCode) + " Result\r\nContent-Type: text/plain\r\nContent-Length: " + QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
                s->disconnectFromHost();
            };
            QObject::connect(s, &QTcpSocket::readyRead, s, respond);
            if (s->bytesAvailable()) respond();
        }
    });
    const auto url = QStringLiteral("http://127.0.0.1:%1/sub").arg(http.serverPort());
    NekoGui_sub::groupUpdater->Update(QString(QChar(0xfeff)) + url, -1, true);
    auto group = NekoGui::profileManager->CurrentGroup();
    check(group->url == url, "import stores a subscription URL without a clipboard BOM");
    auto profiles = group->Profiles();
    check(profiles.size() >= 1, "downloaded subscription imports profiles");
    int firstId = -1;
    for (const auto &p : profiles) if (p->bean->name == "subscription") firstId = p->id;
    check(firstId >= 0, "downloaded profile is present");
    const auto manual = raw.updated_order.first();
    const auto manualBytes = read(manual->fn);
    check(manual->origin == NekoGui::ProxyEntity::Manual && profiles.contains(manual),
          "attaching a subscription to a group preserves manual profiles");
    NekoGui_sub::groupUpdater->Update(url, group->id, true);
    check(NekoGui::profileManager->GetProfile(firstId) != nullptr, "first unchanged profile keeps identity on refresh");
    const auto count = group->Profiles().size();
    for (bool stall : {false, true}) {
        const int before = requests;
        transientFailures = stall ? 0 : 1;
        stallNext = stall;
        QEventLoop retry;
        QObject::connect(NekoGui_sub::groupUpdater, &NekoGui_sub::GroupUpdater::asyncUpdateCallback,
                         &retry, [&](int gid) { if (gid == group->id) retry.quit(); });
        NekoGui_sub::groupUpdater->RefreshSubscription(url, group->id);
        QTimer::singleShot(25000, &retry, &QEventLoop::quit);
        retry.exec();
        check(requests == before + 2 && group->Profiles().size() == count &&
              NekoGui::profileManager->GetProfile(firstId) && group->last_update_outcome != 2,
              stall ? "subscription timeout retries once and preserves saved profiles"
                    : "transient HTTP failure retries once and preserves saved profiles");
    }
    group->sub_last_update = 123;
    const auto stamp = group->sub_last_update;
    body = "<html>upstream maintenance</html>";
    NekoGui::dataStore->sub_clear = true;
    NekoGui_sub::groupUpdater->Update(url, group->id, true);
    check(group->Profiles().size() == count, "invalid HTTP 200 preserves profiles even with clear mode");
    check(group->sub_last_update == stamp, "invalid response is not a successful refresh");
    status = 503;
    NekoGui_sub::groupUpdater->Update(url, group->id, true);
    check(group->Profiles().size() == count, "HTTP failure preserves profiles");
    {
        QEventLoop loop;
        QString refreshError;
        QObject::connect(NekoGui_sub::groupUpdater, &NekoGui_sub::GroupUpdater::serverOperationStatusChanged,
                         &loop, [&](const QString &message, bool warning) {
            if (!warning) return;
            refreshError = message;
            loop.quit();
        });
        QTimer::singleShot(15000, &loop, &QEventLoop::quit);
        NekoGui_sub::groupUpdater->RefreshSubscription(url, group->id);
        loop.exec();
        check(refreshError.contains("503") && group->Profiles().size() == count,
              "manual refresh reports the server failure and preserves existing profiles");
    }
    {
        status = 200;
        const auto secondUrl = url + "2";
        const auto firstBytes = read(NekoGui::profileManager->GetProfile(firstId)->fn);
        body = fixture("second-subscription").toUtf8().toBase64();
        stallNext = true;
        const int beforePaste = requests;
        const auto second = NekoGui::profileManager->GetGroup(importSubscriptionInteractively(
            QString(QChar(0xfeff)) + "<" + secondUrl + ">\r\n"));
        check(requests == beforePaste + 2 && second && second->url == secondUrl,
              "first paste retries a stalled feed exactly once and stores the unwrapped URL");
        check(second && second != group && second->Profiles().size() == 1
              && second->url == secondUrl && group->url == url
              && read(NekoGui::profileManager->GetProfile(firstId)->fn) == firstBytes,
              "interactive second subscription reports its new group and preserves the first");
        status = 503;
        const auto groupsBeforeError = NekoGui::profileManager->groups.size();
        const int beforeError = requests;
        check(importSubscriptionInteractively(url + "-failed") == -1 &&
              requests == beforeError + 2 && NekoGui::profileManager->groups.size() == groupsBeforeError &&
              read(NekoGui::profileManager->GetProfile(firstId)->fn) == firstBytes,
              "failed interactive import reports failure to the window");
        status = 200;
        const int beforeMissing = requests;
        const auto missing = QStringLiteral("http://127.0.0.1:%1/batch-missing?private=secret").arg(http.serverPort());
        QString message;
        check(importSubscriptionInteractively(missing, &message) == -1 && requests == beforeMissing + 1 &&
              message.contains(QString::number(http.serverPort())) && !message.contains("secret"),
              "paste reports port without token and never retries a 404");
        if (second && !second->Profiles().isEmpty()) {
            const auto old = second->Profiles().first();
            NekoGui::dataStore->started_id = old->id;
            check(!NekoGui::profileManager->DeleteGroup(second->id)
                  && NekoGui::profileManager->GetGroup(second->id) == second
                  && QFileInfo::exists(second->fn) && QFileInfo::exists(old->fn),
                  "deleting a group with the connected profile preserves the group and profile");
            NekoGui::dataStore->started_id = -1;
            auto emptyGroup = NekoGui::ProfileManager::NewGroup();
            check(NekoGui::profileManager->AddGroup(emptyGroup), "empty group created for repeat import");
            NekoGui::dataStore->current_group = emptyGroup->id;
            old->latency = 25;
            check(NekoGui::profileManager->AutoConnectProfile(emptyGroup->id) != nullptr,
                  "Auto can find a profile while an empty group is open");
            const auto first = NekoGui::profileManager->GetProfile(firstId);
            first->latency = -1;
            check(NekoGui::profileManager->AutoConnectProfile(second->id) == old,
                  "Auto selects a healthy profile in its preferred group");
            second->archive = true;
            check(NekoGui::profileManager->AutoConnectProfile(second->id) != old,
                  "Auto skips archived groups");
            second->archive = false;
            check(importSubscriptionInteractively(secondUrl) == second->id && emptyGroup->Profiles().isEmpty(),
                  "reimporting the same subscription from an empty group selects the existing group");
            NekoGui::dataStore->current_group = group->id;
            check(NekoGui::profileManager->DeleteGroup(emptyGroup->id) && !QFileInfo::exists(emptyGroup->fn),
                  "unused group is removed from disk");
            const auto localBase = QStringLiteral("http://127.0.0.1:%1").arg(http.serverPort());
            QString result;
            bool warning = false;
            const auto batchGroup = importSubscriptionInteractively(
                localBase + "/batch-a\r\n\r\n" + localBase + "/batch-missing?key=private-fixture-token\r\n"
                + localBase + "/batch-b\r\n" + fixture("batch-manual"),
                &result, &warning);
            const auto last = NekoGui::profileManager->GetGroup(batchGroup);
            int batchGroups = 0;
            for (const auto &[_, candidate] : NekoGui::profileManager->groups) {
                if (candidate->url == localBase + "/batch-a" || candidate->url == localBase + "/batch-b")
                    batchGroups += candidate->ProfilesWithOrder().size() == 1;
            }
            check(last && last->url == localBase + "/batch-b" && batchGroups == 2
                  && group->url == url && second->url == secondUrl,
                  "batch import keeps each successful subscription visible even when another fails");
            check(warning && result.contains("404") && !result.contains("private-fixture-token"),
                  "batch reports the HTTP failure without disclosing the subscription token");
            bool manualImported = false;
            for (const auto &profile : group->Profiles())
                manualImported |= profile->bean->DisplayName() == QStringLiteral("batch-manual")
                    && profile->origin == NekoGui::ProxyEntity::Manual;
            check(manualImported, "mixed batch imports manual server in original group");
            auto local = NekoGui::ProfileManager::NewProxyEntity("vless");
            local->TrojanVLESSBean()->TryParseLink(fixture("local-server"));
            check(NekoGui::profileManager->AddProfile(local, second->id)
                  && second->ProfilesWithOrder().contains(local),
                  "a manually added profile is visible in a subscription's saved order");
            const auto localBytes = read(local->fn);
            body = fixture("rotated-subscription").toUtf8().toBase64();
            NekoGui_sub::groupUpdater->Update(secondUrl, second->id, true);
            check(!NekoGui::profileManager->GetProfile(old->id) && second->Profiles().size() == 2
                  && second->Profiles().contains(local) && read(local->fn) == localBytes
                  && read(manual->fn) == manualBytes,
                  "clear and refresh replace only managed profiles and keep manual files");
            const auto order = second->order;
            const auto groupBytes = read(second->fn);
            const auto profilesBefore = second->Profiles();
            const auto profilesPath = temp.filePath("profiles");
            const auto offlinePath = temp.filePath("profiles-offline");
            check(QDir().rename(profilesPath, offlinePath), "temporarily make isolated profile directory unavailable");
            body = fixture("must-not-replace-on-save-error").toUtf8().toBase64();
            NekoGui_sub::groupUpdater->Update(secondUrl, second->id, true);
            check(QDir().rename(offlinePath, profilesPath), "restore isolated profile directory");
            check(second->Profiles() == profilesBefore && second->order == order && read(second->fn) == groupBytes,
                  "failed profile save preserves the existing subscription and its order");
            NekoGui::dataStore->sub_clear = false;
            const auto duplicate = fixture("rotated-subscription");
            body = (duplicate + "\n" + duplicate).toUtf8().toBase64();
            NekoGui_sub::groupUpdater->Update(secondUrl, second->id, true);
            const auto duplicateOrder = second->order;
            NekoGui_sub::groupUpdater->Update(secondUrl, second->id, true);
            check(second->ProfilesWithOrder().size() == 3 && second->order == duplicateOrder,
                  "repeated subscription entries retain separate stable IDs through refresh");
            NekoGui::dataStore->sub_clear = true;
        }
    }

    auto originalRouting = std::move(NekoGui::dataStore->routing);
    NekoGui::dataStore->routing = std::make_unique<NekoGui::Routing>(1);
    check(NekoGui::dataStore->routing->dns_final_out == "proxy", "new RU preset resolves unmatched VPN names through the VPN DNS");
    NekoGui::Routing::MigrateOne(NekoGui::dataStore->routing.get());
    check(NekoGui::dataStore->routing->dns_final_out == "proxy", "legacy QUIC migration retains the DNS final choice");
    const auto defaultConfig = NekoGui::BuildConfig(NekoGui::profileManager->GetProfile(firstId), false, false);
    const auto defaultServers = defaultConfig->coreConfig.value("dns").toObject().value("servers").toArray();
    check(!defaultServers.isEmpty() && defaultServers.first().toObject().value("tag") == "dns-remote", "actual config chooses remote DNS as its unmatched default");
    bool directDoH = false, remoteDetour = false;
    for (const auto &entry : defaultServers) {
        const auto server = entry.toObject();
        if (server.value("tag") == "dns-direct") directDoH = server.value("address") == "https://1.1.1.1/dns-query" && server.value("detour") == "direct";
        if (server.value("tag") == "dns-remote") remoteDetour = server.value("detour") == "proxy";
    }
    check(directDoH && remoteDetour, "direct DNS uses HTTPS while VPN DNS keeps its VPN detour");

    const auto runtimeRules = [](const std::shared_ptr<NekoGui::BuildConfigResult> &built) {
        return built->coreConfig.value("route").toObject().value("rules").toArray();
    };
    const auto ruleIndex = [](const QJsonArray &rules, const QJsonObject &expected) {
        for (int i = 0; i < rules.size(); ++i) if (rules[i].toObject() == expected) return i;
        return -1;
    };
    const auto ruIndex = [](const QJsonArray &rules) {
        for (int i = 0; i < rules.size(); ++i) {
            const auto rule = rules[i].toObject();
            if (rule.value("outbound") == "bypass" && rule.value("geoip").toArray().contains("ru")) return i;
        }
        return -1;
    };
    const auto buildCurrent = [&]() { return NekoGui::BuildConfig(NekoGui::profileManager->GetProfile(firstId), false, false); };
    check(defaultConfig->coreConfig.value("direct_dns_fallback").toBool(), "standard direct DNS enables local recovery");
    auto &dnsRoute = *NekoGui::dataStore->routing;
    dnsRoute.direct_dns_fallback = false;
    check(!buildCurrent()->coreConfig.contains("direct_dns_fallback")
          && dnsRoute.ToJson().value("direct_dns_fallback").isBool()
          && !dnsRoute.ToJson().value("direct_dns_fallback").toBool(), "strict DNS preference persists and disables recovery");
    dnsRoute.direct_dns_fallback = true;
    dnsRoute.direct_dns = "https://8.8.8.8/dns-query";
    check(!buildCurrent()->coreConfig.contains("direct_dns_fallback"), "custom direct DNS preserves its own policy");
    dnsRoute.direct_dns = "https://1.1.1.1/dns-query";
    dnsRoute.use_dns_object = true;
    dnsRoute.dns_object = "{}";
    check(!buildCurrent()->coreConfig.contains("direct_dns_fallback"), "custom DNS object has no implicit local fallback");
    dnsRoute.use_dns_object = false;
    dnsRoute.dns_object.clear();
    const auto standardProcessProxy = GreenRhythm::RuRoutingPolicy::standardProcessProxyRule();
    const auto originalChoice = NekoGui::dataStore->routing_defaults_choice;
    NekoGui::dataStore->routing_defaults_choice.clear();
    const auto defaultRules = runtimeRules(buildCurrent());
    check(ruIndex(defaultRules) >= 0 && ruleIndex(defaultRules, standardProcessProxy) > ruIndex(defaultRules),
          "actual RU preset sends Russian destinations before the shipped Codex and Telegram proxy fallback");
    const auto factoryCustom = NekoGui::dataStore->routing->custom;
    for (const auto &choice : {QStringLiteral("keep"), QStringLiteral("restored")}) {
        NekoGui::dataStore->routing_defaults_choice = choice;
        const auto keptRules = runtimeRules(buildCurrent());
        check(ruleIndex(keptRules, standardProcessProxy) >= 0
              && ruleIndex(keptRules, standardProcessProxy) < ruIndex(keptRules),
              "actual builder honors keep and restored route choices without reordering factory-looking rules");
    }
    NekoGui::dataStore->routing_defaults_choice.clear();
    auto customDocument = QJsonDocument::fromJson(factoryCustom.toUtf8()).object();
    auto customRules = customDocument.value("rules").toArray();
    auto qualified = standardProcessProxy;
    qualified.insert("network", "tcp");
    for (int i = 0; i < customRules.size(); ++i)
        if (customRules[i].toObject() == standardProcessProxy) customRules.replace(i, qualified);
    const QJsonObject explicitBlock{{"ip_cidr", QJsonArray{"192.0.2.0/24"}}, {"outbound", "block"}};
    customRules.append(explicitBlock);
    customDocument.insert("rules", customRules);
    NekoGui::dataStore->routing->custom = QString::fromUtf8(QJsonDocument(customDocument).toJson(QJsonDocument::Compact));
    const auto qualifiedRules = runtimeRules(buildCurrent());
    check(ruleIndex(qualifiedRules, qualified) >= 0 && ruleIndex(qualifiedRules, qualified) < ruIndex(qualifiedRules),
          "actual builder preserves edited custom process VPN exceptions ahead of Russian addresses");
    check(ruleIndex(qualifiedRules, explicitBlock) >= 0 && ruleIndex(qualifiedRules, explicitBlock) < ruIndex(qualifiedRules),
          "actual builder preserves custom block exceptions ahead of Russian addresses");
    NekoGui::dataStore->routing->custom = factoryCustom;
    const auto previousTun = NekoGui::dataStore->vpn_internal_tun;
    const auto previousVpn = NekoGui::dataStore->spmode_vpn;
    const auto previousProxyProcesses = NekoGui::dataStore->vpn_rule_process_proxy;
    NekoGui::dataStore->vpn_internal_tun = true;
    NekoGui::dataStore->spmode_vpn = true;
    NekoGui::dataStore->vpn_rule_process_proxy = "Telegram.exe\nCodex.exe";
    const QJsonObject explicitProcesses{{"outbound", "proxy"}, {"process_name", QJsonArray{"Telegram.exe", "Codex.exe"}}};
    const auto selectedRules = runtimeRules(buildCurrent());
#ifdef Q_OS_MACOS
    // macOS always uses the privileged external TUN helper. A persisted true
    // preference cannot opt its ordinary core into internal-TUN-only rules.
    check(!NekoGui::PlatformSupportsInternalTun() && !NekoGui::UseInternalTun()
          && ruleIndex(selectedRules, explicitProcesses) < 0 && ruIndex(selectedRules) >= 0
          && ruleIndex(selectedRules, standardProcessProxy) > ruIndex(selectedRules),
          "macOS excludes the internal TUN process list while preserving the RU default and application fallback");
#else
    check(ruIndex(selectedRules) >= 0 && ruleIndex(selectedRules, explicitProcesses) >= 0
          && ruleIndex(selectedRules, explicitProcesses) < ruIndex(selectedRules),
          "actual user process VPN list retains priority over the RU default");
#endif
    check(NekoGui::dataStore->vpn_internal_tun
          && NekoGui::dataStore->vpn_rule_process_proxy == QStringLiteral("Telegram.exe\nCodex.exe"),
          "actual builder preserves saved TUN preference and process selection on every platform");
    NekoGui::dataStore->vpn_internal_tun = false;
    const auto externalRules = runtimeRules(buildCurrent());
    check(ruleIndex(externalRules, explicitProcesses) < 0 && ruIndex(externalRules) >= 0
          && ruleIndex(externalRules, standardProcessProxy) > ruIndex(externalRules),
          "external TUN mode excludes internal-only process settings without losing RU and application fallback rules");
#ifdef Q_OS_WIN
    {
        const auto previousExclusions = NekoGui::dataStore->vpn_route_exclude_extra;
        const auto previousGateways = NekoGui::dataStore->vpn_gateway_exclusions;
        const auto previousInternal = NekoGui::dataStore->vpn_internal_tun;
        const auto beforeScheme = GreenRhythm::RouteState::completeSnapshot(*NekoGui::dataStore->routing);
        NekoGui::dataStore->vpn_internal_tun = true;
        NekoGui::dataStore->vpn_route_exclude_extra = "10.20.0.0/16";
        NekoGui::dataStore->vpn_gateway_exclusions = "mks-racceess.rtk-it.ru\n212.164.137.29";
        check(NekoGui::dataStore->ToJson().value("vpn_gateway_exclusions").toString() == NekoGui::dataStore->vpn_gateway_exclusions,
              "normal settings save registers and retains the gateway preference independently of old CIDRs");
        const auto gatewayBuild = buildCurrent();
        QJsonArray excluded;
        for (const auto &value : gatewayBuild->coreConfig.value("inbounds").toArray())
            if (value.toObject().value("type") == "tun") excluded = value.toObject().value("route_exclude_address").toArray();
        // This serialization fixture deliberately has no packaged geo databases.
        // Compare against the existing baseline and check the generated routes
        // independently, rather than mistaking that fixture limitation for a
        // gateway build error.
        check(gatewayBuild->error == defaultConfig->error, "gateway policy introduces no error beyond the known geo fixture baseline");
        check(excluded.contains("10.20.0.0/16") && excluded.contains("mks-racceess.rtk-it.ru")
              && excluded.contains("212.164.137.29/32") && excluded.contains("192.168.0.0/16"),
              "real builder puts saved gateway names and IPs into OS exclusions while retaining existing LAN ranges");
        check(GreenRhythm::RouteState::completeSnapshot(*NekoGui::dataStore->routing) == beforeScheme
              && NekoGui::dataStore->vpn_gateway_exclusions.endsWith("212.164.137.29")
              && NekoGui::dataStore->vpn_route_exclude_extra == "10.20.0.0/16",
              "building a gateway exclusion never rewrites the saved scheme or preference");
        NekoGui::dataStore->vpn_gateway_exclusions = "*.invalid";
        check(!buildCurrent()->error.isEmpty(), "invalid gateway entry is rejected before starting any core");
        NekoGui::dataStore->vpn_route_exclude_extra = previousExclusions;
        NekoGui::dataStore->vpn_gateway_exclusions = previousGateways;
        NekoGui::dataStore->vpn_internal_tun = previousInternal;
    }
#endif
#ifdef Q_OS_WIN
    {
        const auto beforeRoute = GreenRhythm::RouteState::completeSnapshot(*NekoGui::dataStore->routing);
        const auto previousBypass = NekoGui::dataStore->vpn_rule_process;
        const auto previousGames = NekoGui::dataStore->games_via_tunnel;
        const auto previousWhite = NekoGui::dataStore->vpn_rule_white;
        NekoGui::dataStore->vpn_internal_tun = true;
        NekoGui::dataStore->vpn_rule_process.clear();
        NekoGui::dataStore->vpn_rule_process_proxy.clear();
        NekoGui::dataStore->vpn_rule_white = false;
        const auto originalGlobals = NekoGui::dataStore->custom_route_global;
        NekoGui::dataStore->custom_route_global.clear();
        const auto routeFor = [](const QJsonArray &rules, const QString &process) {
            for (const auto &value : rules) {
                const auto rule = value.toObject();
                if (rule.contains("outbound") && rule.value("process_name").toArray().contains(process)) return rule.value("outbound").toString();
            }
            return QString();
        };
        for (bool games : {false, true}) {
            NekoGui::dataStore->games_via_tunnel = games;
            const auto built = buildCurrent();
            const auto rules = runtimeRules(built);
            bool legacyTunSniff = false;
            for (const auto &value : built->coreConfig.value("inbounds").toArray()) {
                const auto inbound = value.toObject();
                if (inbound.value("tag") == "tun-in") legacyTunSniff |= inbound.value("sniff").toBool();
            }
            check(!legacyTunSniff && std::any_of(rules.begin(), rules.end(), [](const QJsonValue &value) {
                const auto rule = value.toObject();
                return rule.value("action") == "sniff" && rule.value("inbound").toArray().contains("tun-in");
            }), "actual TUN config scopes sniffing without a legacy global action");
            // The serialization fixture has no packaged geo databases. A new
            // process policy must not introduce an error beyond that baseline.
            check(built->error == defaultConfig->error, "game/voice policy introduces no additional builder errors");
            const auto guards = GreenRhythm::GameVoiceRouting::defaults(
                QJsonDocument::fromJson(factoryCustom.toUtf8()).object().value("rules").toArray(),
                QJsonDocument::fromJson(factoryCustom.toUtf8()).object().value("rules").toArray(), {}, {}, games);
            for (const auto &guard : guards)
                check(ruleIndex(rules, guard.toObject()) >= 0 && ruleIndex(rules, guard.toObject()) < ruIndex(rules),
                      "actual game and voice guards precede broad country rules");
            int udpBlock = -1;
            for (int i = 0; i < rules.size(); ++i)
                if (rules[i].toObject().value("outbound") == "block" && rules[i].toObject().value("port").toInt() == 443) { udpBlock = i; break; }
            check(udpBlock >= 0 && ruleIndex(rules, guards.last().toObject()) < udpBlock,
                  "Discord UDP/443 reaches the VPN before the general QUIC restriction");
            for (const auto &name : GreenRhythm::GameVoiceRouting::directProcesses())
                check(routeFor(rules, name) == (games && !GreenRhythm::GameCatalog::alwaysDirect().contains(name, Qt::CaseInsensitive) ? "proxy" : "bypass"),
                      "actual internal TUN keeps CS2/Dota/Steam direct and honors the games switch for other games");
            for (const auto &name : GreenRhythm::GameVoiceRouting::voiceProcesses())
                check(routeFor(rules, name) == "proxy", "actual internal TUN forces Discord voice before country and QUIC rules");
        }
        // Exercise a profile saved before CS2 was added to the preset.
        auto legacy = QJsonDocument::fromJson(factoryCustom.toUtf8()).object();
        auto legacyRules = legacy.value("rules").toArray();
        auto oldGames = legacyRules.first().toObject();
        auto oldNames = oldGames.value("process_name").toArray();
        QJsonArray filtered;
        for (const auto &name : oldNames) if (name != "cs2.exe" && name != "csgo.exe") filtered.append(name);
        oldGames["process_name"] = filtered; legacyRules[0] = oldGames;
        legacy["rules"] = legacyRules;
        NekoGui::dataStore->routing->custom = QString::fromUtf8(QJsonDocument(legacy).toJson(QJsonDocument::Compact));
        const auto savedLegacy = NekoGui::dataStore->routing->custom;
        check(routeFor(runtimeRules(buildCurrent()), "cs2.exe") == "bypass"
              && NekoGui::dataStore->routing->custom == savedLegacy, "existing schemes acquire CS2 policy without a migration or route rewrite");
        NekoGui::dataStore->vpn_rule_process = "Discord.exe";
        NekoGui::dataStore->vpn_rule_process_proxy = "cs2.exe";
        const auto explicitRules = runtimeRules(buildCurrent());
        check(routeFor(explicitRules, "Discord.exe") == "bypass" && routeFor(explicitRules, "cs2.exe") == "proxy",
              "explicit per-app user choices beat game and voice defaults");
        const auto previousGameApps = NekoGui::dataStore->game_app_rules;
        {
            const GreenRhythm::ProgramRouting::State original{"RobloxStudioBeta.exe", "RobloxPlayerBeta.exe",
                GreenRhythm::GameAppRules::serialize({{"Discord.exe","proxy"},{"dota2.exe","bypass"}}),false};
            const auto bypass=NekoGui::dataStore->vpn_rule_process, proxy=NekoGui::dataStore->vpn_rule_process_proxy;
            const auto previousSplit=NekoGui::dataStore->roblox_split_processes;
            const auto previousAdaptive=NekoGui::dataStore->roblox_auto_processes;
            GreenRhythm::ProgramRouting::State player,forced,automatic;QString error;
            check(GreenRhythm::ProgramRouting::choose(original,"RobloxPlayerBeta.exe","bypass",&player,&error)
                && GreenRhythm::ProgramRouting::choose(player,"RobloxStudioBeta.exe","proxy",&forced,&error),"Roblox editor creates independent choices without changing a route scheme");
            for(bool white:{false,true}) {
                NekoGui::dataStore->vpn_rule_white=white;
                NekoGui::dataStore->vpn_rule_process=forced.bypass;NekoGui::dataStore->vpn_rule_process_proxy=forced.proxy;NekoGui::dataStore->game_app_rules=forced.applications;
                const auto rules=runtimeRules(buildCurrent());
                check(routeFor(rules,"RobloxPlayerBeta.exe")=="bypass" && routeFor(rules,"RobloxStudioBeta.exe")=="proxy",
                    "actual ordinary/whitelist TUN routes Player DIRECT and Studio VPN ahead of contradictory old lists");
                check(routeFor(rules,"Discord.exe")=="proxy" && routeFor(rules,"dota2.exe")=="bypass","actual Roblox changes retain Discord VPN and Dota DIRECT");
            }
            GreenRhythm::ProgramRouting::State smartPlayer,smart;
            check(GreenRhythm::ProgramRouting::choose(original,"RobloxPlayerBeta.exe","smart",&smartPlayer,&error)
                && GreenRhythm::ProgramRouting::choose(smartPlayer,"RobloxStudioBeta.exe","smart",&smart,&error),"automatic Roblox preferences are valid in the actual builder");
            const auto byNetwork=[](const QJsonArray &rules,const QString &name,const QString &network) {
                for(const auto &v:rules) {const auto r=v.toObject();
                    if(r.contains("outbound") && r.value("process_name").toArray().contains(name)
                        && (!r.contains("network") || r.value("network")==network)) return r.value("outbound").toString();
                } return QString();
            };
            for(bool white:{false,true}) {
                NekoGui::dataStore->vpn_rule_white=white;NekoGui::dataStore->vpn_rule_process=smart.bypass;
                NekoGui::dataStore->vpn_rule_process_proxy=smart.proxy;NekoGui::dataStore->game_app_rules=smart.applications;
                NekoGui::dataStore->roblox_split_processes=smart.robloxSplit;
                const auto rules=runtimeRules(buildCurrent());
                for(const auto &name:GreenRhythm::RobloxRouting::processes())
                    check(byNetwork(rules,name,"tcp")=="proxy" && byNetwork(rules,name,"udp")=="bypass",
                        "actual ordinary/whitelist automatic mode routes Roblox TCP VPN and UDP DIRECT");
                check(routeFor(rules,"Discord.exe")=="proxy" && routeFor(rules,"dota2.exe")=="bypass",
                    "automatic Roblox split leaves unrelated game and voice routes intact");
            }
            NekoGui::dataStore->roblox_split_processes=previousSplit;
            GreenRhythm::ProgramRouting::State adaptivePlayer,adaptive;
            check(GreenRhythm::ProgramRouting::choose(original,"RobloxPlayerBeta.exe","adaptive",&adaptivePlayer,&error)
                && GreenRhythm::ProgramRouting::choose(adaptivePlayer,"RobloxStudioBeta.exe","adaptive",&adaptive,&error),"real auto is accepted by actual config builder");
            for(bool white:{false,true}) {
                NekoGui::dataStore->vpn_rule_white=white;
                NekoGui::dataStore->vpn_rule_process=adaptive.bypass;NekoGui::dataStore->vpn_rule_process_proxy=adaptive.proxy;
                NekoGui::dataStore->game_app_rules=adaptive.applications;NekoGui::dataStore->roblox_split_processes=adaptive.robloxSplit;
                NekoGui::dataStore->roblox_auto_processes=adaptive.robloxAdaptive;
                const auto built=buildCurrent();const auto rules=runtimeRules(built);
                QJsonObject autoOutbound;int count=0;
                for(const auto &value:built->coreConfig.value("outbounds").toArray())
                    if(value.toObject().value("type")=="greenrhythm-roblox-auto"){autoOutbound=value.toObject();++count;}
                check(count==1 && autoOutbound.value("direct")=="bypass" && autoOutbound.value("proxy")=="proxy"
                    && autoOutbound.value("cache_scope").toString().size()==64 && autoOutbound.value("cache").toBool(),"actual runtime includes a scoped adaptive outbound with existing direct and VPN detours");
                for(const auto &name:GreenRhythm::RobloxRouting::processes())
                    check(byNetwork(rules,name,"tcp")=="roblox-auto" && byNetwork(rules,name,"udp")=="roblox-auto","ordinary and whitelist route both protocols to availability auto before compatible full-VPN fallback");
                check(routeFor(rules,"Discord.exe")=="proxy" && routeFor(rules,"dota2.exe")=="bypass"
                    && routeFor(rules,"browser.exe").isEmpty(),"availability auto does not capture browser or unrelated game/voice programs");
                const auto exported=NekoGui::BuildConfig(NekoGui::profileManager->GetProfile(firstId),false,true);
                check(!QJsonDocument(exported->coreConfig).toJson().contains("greenrhythm-roblox-auto")
                    && routeFor(runtimeRules(exported),"RobloxPlayerBeta.exe")=="proxy"
                    && routeFor(runtimeRules(exported),"RobloxStudioBeta.exe")=="proxy","standard sing-box export uses compatible full-VPN fallback rather than an unsupported custom outbound");
            }
            NekoGui::dataStore->roblox_split_processes=previousSplit;
            NekoGui::dataStore->roblox_auto_processes=previousAdaptive;
            NekoGui::dataStore->vpn_rule_white=false;
            check(GreenRhythm::ProgramRouting::restore(forced,"RobloxStudioBeta.exe",&player,&error)
                && GreenRhythm::ProgramRouting::restore(player,"RobloxPlayerBeta.exe",&automatic,&error),"site choice removes every selected Roblox override");
            NekoGui::dataStore->vpn_rule_process=automatic.bypass;NekoGui::dataStore->vpn_rule_process_proxy=automatic.proxy;NekoGui::dataStore->game_app_rules=automatic.applications;
            const auto rules=runtimeRules(buildCurrent());
            check(routeFor(rules,"RobloxStudioBeta.exe").isEmpty() && routeFor(rules,"RobloxPlayerBeta.exe").isEmpty() && ruIndex(rules)>=0,
                "actual automatic Roblox routing falls through to existing site/IP rules without a hidden game-wide bypass");
            NekoGui::dataStore->vpn_rule_process=bypass;NekoGui::dataStore->vpn_rule_process_proxy=proxy;NekoGui::dataStore->game_app_rules=previousGameApps;
        }
        {
            const auto savedBypass = NekoGui::dataStore->vpn_rule_process;
            const auto savedProxy = NekoGui::dataStore->vpn_rule_process_proxy;
            const GreenRhythm::ProgramRouting::State before{"RobloxStudioBeta.exe\nbrowser.exe", "chrome.exe\nbrowser.exe", {}, false};
            NekoGui::dataStore->vpn_rule_process = before.bypass;
            NekoGui::dataStore->vpn_rule_process_proxy = before.proxy;
            check(routeFor(runtimeRules(buildCurrent()), "browser.exe") == "bypass", "actual TUN reproduces browser-wide DIRECT override");
            GreenRhythm::ProgramRouting::State restored; QString error;
            check(GreenRhythm::ProgramRouting::restore(before, "browser.exe", &restored, &error), "browser repair removes both override directions");
            NekoGui::dataStore->vpn_rule_process = restored.bypass;
            NekoGui::dataStore->vpn_rule_process_proxy = restored.proxy;
            const auto built = buildCurrent(); const auto rules = runtimeRules(built);
            check(routeFor(rules, "browser.exe").isEmpty() && ruIndex(rules) >= 0
                && built->coreConfig.value("route").toObject().value("final") == "proxy",
                "actual TUN restores existing site/country rules and VPN fallback for browser");
            check(routeFor(rules, "RobloxStudioBeta.exe") == "bypass" && routeFor(rules, "chrome.exe") == "proxy"
                && routeFor(rules, "Discord.exe") == "proxy" && routeFor(rules, "dota2.exe") == "bypass",
                "browser repair retains unrelated program choices, Discord VPN and direct games");
            NekoGui::dataStore->vpn_rule_process = savedBypass;
            NekoGui::dataStore->vpn_rule_process_proxy = savedProxy;
        }
        NekoGui::dataStore->game_app_rules = "{\"schema\":1,\"programs\":{\"my-owned-game.exe\":\"bypass\",\"dota2.exe\":\"proxy\",\"Discord.exe\":\"proxy\"}}";
        for (bool whitelist : {false, true}) {
            NekoGui::dataStore->vpn_rule_white = whitelist;
            const auto customRules = runtimeRules(buildCurrent());
            check(routeFor(customRules, "my-owned-game.exe") == "bypass" && routeFor(customRules, "dota2.exe") == "proxy"
                  && routeFor(customRules, "Discord.exe") == "proxy", "button choices have the same semantics in normal and whitelist TUN modes");
        }
        NekoGui::dataStore->game_app_rules = previousGameApps;
        NekoGui::dataStore->routing->custom = factoryCustom;
        NekoGui::dataStore->vpn_rule_process = previousBypass;
        NekoGui::dataStore->games_via_tunnel = previousGames;
        NekoGui::dataStore->vpn_rule_white = previousWhite;
        NekoGui::dataStore->custom_route_global = originalGlobals;
        check(GreenRhythm::RouteState::completeSnapshot(*NekoGui::dataStore->routing) == beforeRoute,
              "building all game/voice configurations leaves every route field untouched");
    }
#endif
    NekoGui::dataStore->vpn_rule_process_proxy = previousProxyProcesses;
    NekoGui::dataStore->vpn_internal_tun = previousTun;
    NekoGui::dataStore->spmode_vpn = previousVpn;
    NekoGui::dataStore->routing_defaults_choice = originalChoice;

    {
        const auto previousSites=NekoGui::dataStore->site_routing;
        const auto untouchedRoute=GreenRhythm::RouteState::completeSnapshot(*NekoGui::dataStore->routing);
        const auto disabled=buildCurrent();
        check(!QJsonDocument(disabled->coreConfig).toJson().contains("greenrhythm-site-auto"),"unconfigured website auto emits no outbound or route");
        GreenRhythm::SiteRouting::State sites;QString siteError;
        check(GreenRhythm::SiteRouting::fromLists(true,"domain:owned-site.example", "full:direct.owned-site.example", "full:vpn.owned-site.example",&sites,&siteError),"website catalog parses for actual builder");
        NekoGui::dataStore->site_routing=GreenRhythm::SiteRouting::serialize(sites);
        const auto built=buildCurrent();
        // GUI-only CI runs before the GeoIP/GeoSite package is assembled. Keep
        // that pre-existing asset diagnostic, rather than pretending a route
        // fixture is also a complete installed distribution.
        check(built->error==disabled->error && built->coreConfig.contains("route"),"website config adds no build error and preserves existing asset validation");
        QJsonObject autoOutbound;int outbounds=0;
        for(const auto &value:built->coreConfig.value("outbounds").toArray())if(value.toObject().value("type")=="greenrhythm-site-auto"){autoOutbound=value.toObject();++outbounds;}
        check(outbounds==1 && autoOutbound.value("site_domains").toArray()==QJsonArray{"domain:owned-site.example"}
            && autoOutbound.value("cache_scope").toString().size()==64,"actual builder sends only opted-in auto hosts to a profile-scoped outbound");
        const auto rules=runtimeRules(built);int index=-1;
        for(int i=0;i<rules.size();++i)if(rules.at(i).toObject().value("outbound")=="site-auto")index=i;
        check(index>=0 && rules.at(index).toObject().value("network")=="tcp" && rules.at(index).toObject().value("port").toArray()==QJsonArray{443},"actual browser route uses domains rather than a browser-wide process override");
        const auto exported=NekoGui::BuildConfig(NekoGui::profileManager->GetProfile(firstId),false,true);
        check(!QJsonDocument(exported->coreConfig).toJson().contains("greenrhythm-site-auto") && !QJsonDocument(exported->coreConfig).toJson().contains("\"site-auto\""),"generic export contains no unsupported website outbound");
        const auto latency=NekoGui::BuildConfig(NekoGui::profileManager->GetProfile(firstId),true,false);
        check(!QJsonDocument(latency->coreConfig).toJson().contains("greenrhythm-site-auto"),"latency checks cannot start website probing");
        NekoGui::dataStore->site_routing=previousSites;
        check(GreenRhythm::RouteState::completeSnapshot(*NekoGui::dataStore->routing)==untouchedRoute,"website config generation preserves the complete original route scheme");
    }

    {
        const auto before=NekoGui::dataStore->site_services;
        const auto routeBefore=GreenRhythm::RouteState::completeSnapshot(*NekoGui::dataStore->routing);
        const auto legacyBefore=NekoGui::dataStore->site_routing;
        const auto baseline=buildCurrent();
        QJsonObject library=GreenRhythm::SiteServices::empty();QString id,error;
        check(GreenRhythm::SiteServices::recordScan(&library,QJsonObject{{"url","https://owned.example.org"},{"title","Owned URL"},{"direct_ok",true},{"proxy_ok",true},{"endpoints",QJsonArray{QJsonObject{{"origin","https://203.0.113.9:8443"}}}}},&id,&error),"URL card can be used by the actual builder");
        NekoGui::dataStore->site_services=GreenRhythm::SiteServices::encode(library);
        const auto built=buildCurrent();check(built->error==baseline->error,"URL services preserve existing package validation");
        QJsonObject helper;for(const auto &value:built->coreConfig.value("outbounds").toArray())if(value.toObject().value("type")=="greenrhythm-site-services")helper=value.toObject();
        check(helper.value("library")==GreenRhythm::SiteServices::encode(GreenRhythm::SiteServices::policy(library))&&helper.value("cache_scope").toString().size()==64,"actual runtime receives only the saved endpoint policy with profile scope");
        const auto sets=built->coreConfig.value("route").toObject().value("rule_set").toArray();check(sets.size()==1&&sets.first().toObject().value("tag")=="site-services","dedicated inline matcher enables hot site-only replacement");
        const auto headless=sets.first().toObject().value("rules").toArray();bool ip=false;for(const auto &value:headless){const auto leaf=value.toObject().value("type")=="logical"?value.toObject().value("rules").toArray().first().toObject():value.toObject();ip|=leaf.value("ip_cidr").toArray()==QJsonArray{"203.0.113.9/32"}&&leaf.value("port").toArray()==QJsonArray{8443};}check(ip,"public IP URL is restricted to its exact address and web port");
        const auto exported=NekoGui::BuildConfig(NekoGui::profileManager->GetProfile(firstId),false,true);check(!QJsonDocument(exported->coreConfig).toJson().contains("greenrhythm-site-services"),"export has standard static fallback instead of app-only hot routing");
        const auto latency=NekoGui::BuildConfig(NekoGui::profileManager->GetProfile(firstId),true,false);check(!QJsonDocument(latency->coreConfig).toJson().contains("greenrhythm-site-services"),"latency tests do not launch URL analysis or service managers");
        NekoGui::dataStore->site_services=before;check(GreenRhythm::RouteState::completeSnapshot(*NekoGui::dataStore->routing)==routeBefore&&NekoGui::dataStore->site_routing==legacyBefore,"URL config builder leaves complete route scheme and advanced domain lists unchanged");
    }
    check(NekoGui::dataStore->geodata_auto_update
          && defaultConfig->coreConfig.value("geodata_update").toObject().value("enabled").toBool(),
          "new installations enable managed GeoIP updates in the actual runtime config");
    NekoGui::dataStore->geodata_auto_update = false;
    check(NekoGui::dataStore->ToJson().value("geodata_auto_update") == false
          && buildCurrent()->coreConfig.value("geodata_update").toObject().value("enabled") == false,
          "explicit disabled GeoIP updates survive settings serialization and config generation");
    NekoGui::dataStore->geodata_auto_update = true;
    check(!NekoGui::BuildConfig(NekoGui::profileManager->GetProfile(firstId), false, true)->coreConfig.contains("geodata_update"),
          "exported config contains no app-only GeoIP updater option");
    check(!NekoGui::BuildConfig(NekoGui::profileManager->GetProfile(firstId), true, false)->coreConfig.contains("geodata_update"),
          "latency test config cannot start automatic GeoIP downloads");
    NekoGui::dataStore->routing = std::move(originalRouting);

    {
        auto subscription = NekoGui::ProfileManager::NewGroup();
        subscription->url = QStringLiteral("https://orsana.adshkola.ru:3213/test");
        check(NekoGui::profileManager->AddGroup(subscription), "managed migration fixture group saved");
        auto managed = NekoGui::ProfileManager::NewProxyEntity("vless");
        auto manual = NekoGui::ProfileManager::NewProxyEntity("vless");
        auto other = NekoGui::ProfileManager::NewProxyEntity("vless");
        check(managed->TrojanVLESSBean()->TryParseLink(fixture("managed").replace("203.0.113.1", "orsana.adshkola.ru")) &&
                  manual->TrojanVLESSBean()->TryParseLink(fixture("manual").replace("203.0.113.1", "orsana.adshkola.ru")) &&
                  other->TrojanVLESSBean()->TryParseLink(fixture("other")),
              "managed, manual and unrelated old profiles parse");
        managed->origin = other->origin = NekoGui::ProxyEntity::Subscription;
        manual->origin = NekoGui::ProxyEntity::Manual;
        for (const auto &profile : {managed, manual, other})
            check(NekoGui::profileManager->AddProfile(profile, subscription->id), "old fixture profile saved");
        const auto managedId = managed->id;
        const auto manualFile = read(manual->fn);
        const auto otherFile = read(other->fn);
        NekoGui_sub::MigrateStoredManagedPorts();
        NekoGui_sub::MigrateStoredManagedPorts();
        const auto outbound = managed->bean->BuildCoreObjSingBox().outbound;
        check(managed->id == managedId && outbound.value("server_port").toInt() == 8443,
              "startup migrates the saved profile before generating its first core config");
        check(manual->bean->serverPort == 443 && other->bean->serverPort == 443 &&
                  read(manual->fn) == manualFile && read(other->fn) == otherFile,
              "startup migration preserves manual and unrelated profiles");
    }

    const auto args = app.arguments();
    const auto migrationIndex = args.indexOf("--verify-live-port-migration");
    if (migrationIndex >= 0 && migrationIndex + 1 < args.size()) {
        const auto url = QString::fromUtf8(read(args[migrationIndex + 1])).trimmed();
        const auto proxy = QNetworkProxy::applicationProxy();
        const int isolatedProxyPort = qEnvironmentVariableIntValue("GR_TEST_SUBSCRIPTION_PROXY_PORT");
        if (isolatedProxyPort > 0 && isolatedProxyPort < 65536)
            QNetworkProxy::setApplicationProxy(QNetworkProxy(QNetworkProxy::HttpProxy, "127.0.0.1", isolatedProxyPort));
        auto group = NekoGui::ProfileManager::NewGroup();
        group->url = url;
        check(NekoGui::profileManager->AddGroup(group), "isolated existing subscription created");
        NekoGui::dataStore->sub_clear = false;
        NekoGui::dataStore->sub_use_proxy = false;
        NekoGui::dataStore->sub_insecure = false;
        NekoGui_sub::groupUpdater->Update(url, group->id, true);
        const auto profiles = group->ProfilesWithOrder();
        check(profiles.size() == 2, "actual subscription contains both VLESS profiles");
        if (profiles.size() == 2) {
            for (const auto &profile : profiles) {
                check(profile->type == "vless" && profile->bean->serverPort == 8443,
                      "production profile advertises 8443");
                profile->bean->serverPort = 443;
                profile->bean->name += " (old label)";
                profile->origin = NekoGui::ProxyEntity::Unclassified;
                check(profile->Save(), "pre-migration profile persisted with legacy origin and port 443");
            }
            const auto active = profiles.first();
            const int activeId = active->id;
            const auto routeBefore = NekoGui::dataStore->routing->ToJsonBytes();
            NekoGui::dataStore->started_id = activeId;
            NekoGui::dataStore->remember_id = activeId;
            group->sub_last_update = 1;
            NekoGui::profileManager->groupsTabOrder = {group->id};
            QEventLoop loop;
            QObject::connect(NekoGui_sub::groupUpdater, &NekoGui_sub::GroupUpdater::asyncUpdateCallback,
                             &loop, [&](int gid) { if (gid == group->id) loop.quit(); });
            QTimer::singleShot(15000, &loop, &QEventLoop::quit);
            UI_update_all_groups(true, QDateTime::currentSecsSinceEpoch() - 120 * 60);
            loop.exec();
            for (const auto &profile : profiles) {
                auto reloaded = NekoGui::ProfileManager::NewProxyEntity(profile->type);
                reloaded->fn = profile->fn;
                check(reloaded->Load() && reloaded->id == profile->id && reloaded->bean->serverPort == 8443,
                      "automatic refresh upgrades the legacy port on disk with the existing ID");
            }
            check(group->ProfilesWithOrder() == profiles && NekoGui::dataStore->started_id == activeId &&
                      NekoGui::dataStore->remember_id == activeId &&
                      NekoGui::dataStore->routing->ToJsonBytes() == routeBefore,
                  "refresh keeps selection, active ID, route settings and profile count");
            NekoGui_sub::groupUpdater->Update(url, group->id, true);
            check(group->ProfilesWithOrder() == profiles, "same subscription refresh remains idempotent");
        }
        QNetworkProxy::setApplicationProxy(proxy);
    }
    const auto storedIndex = args.indexOf("--stored-profile-file");
    const auto liveIndex = storedIndex >= 0 ? storedIndex : args.indexOf("--live-url-file");
    if (liveIndex >= 0 && liveIndex + 2 < args.size()) {
        NekoGui::dataStore->sub_clear = false;
        const auto output = args[liveIndex + 2];
        auto live = NekoGui::ProfileManager::NewGroup();
        live->name = "runtime-test";
        NekoGui::profileManager->AddGroup(live);
        if (storedIndex >= 0) {
            const auto saved = QJsonDocument::fromJson(read(args[liveIndex + 1])).object();
            auto stored = NekoGui::ProfileManager::NewProxyEntity(saved.value("type").toString());
            stored->fn = args[liveIndex + 1];
            const bool loaded = stored->Load();
            check(loaded, "stored runtime profile loads through the actual profile reader");
            if (loaded) {
                stored->id = -1;
                check(NekoGui::profileManager->AddProfile(stored, live->id), "stored profile copied into the isolated test group");
            }
        } else {
            const auto liveUrl = QString::fromUtf8(read(args[liveIndex + 1])).trimmed();
            NekoGui_sub::groupUpdater->Update(liveUrl, live->id, true);
        }
        const auto imported = live->Profiles();
        check(imported.size() == 1, "runtime test has exactly one actual user profile");
        if (!imported.isEmpty()) {
            const auto runtime = QJsonDocument::fromJson(read(output + "/runtime-settings.json")).object();
            NekoGui::dataStore->FromJson(runtime.value("datastore").toObject());
            NekoGui::dataStore->routing->FromJson(runtime.value("routing").toObject());
            const auto cores = runtime.value("external_cores").toObject();
            for (auto it = cores.begin(); it != cores.end(); ++it) NekoGui::dataStore->extraCore->Set(it.key(), it.value().toString());
            NekoGui::dataStore->inbound_socks_port = 23884;
            const auto built = NekoGui::BuildConfig(imported.first(), false, false);
            write(output + "/build-error.txt", built->error.toUtf8());
            check(built->error.isEmpty(), "actual app config builds for user subscription");
#ifdef Q_OS_WIN
            check(built->coreConfig.value("windows_work_vpn").toBool()
                  && built->coreConfig.value("route").toObject().value("auto_detect_interface").toBool(),
                  "Windows proxy config enables automatic work VPN discovery without domain exceptions");
#endif
            check(built->extRs.empty(), "user REALITY subscription connects without an external core");
            write(output + "/built-core.json", QJsonDocument(built->coreConfig).toJson());
            write(output + "/imported-profile.json", imported.first()->ToJsonBytes());
            int i = 0;
            for (const auto &external : built->extRs) {
                write(output + QStringLiteral("/built-external-%1.json").arg(i++), external->config_export.toUtf8());
            }
            NekoGui::dataStore->spmode_vpn = true;
            NekoGui::dataStore->vpn_internal_tun = true;
            NekoGui::dataStore->vpn_implementation = 1;
            const auto system = NekoGui::BuildConfig(imported.first(), false, false);
            bool actualSystem = false;
            for (const auto &value : system->coreConfig.value("inbounds").toArray()) {
                const auto inbound = value.toObject();
                if (inbound.value("type") == "tun") actualSystem = inbound.value("stack") == "system";
            }
            check(system->error.isEmpty() && actualSystem, "app generates a real System TUN configuration");
            write(output + "/built-system.json", QJsonDocument(system->coreConfig).toJson());
            const auto externalTunPath = NekoGui::WriteVPNSingBoxConfig();
            const auto externalTun = QJsonDocument::fromJson(read(externalTunPath)).object();
#ifdef Q_OS_WIN
            check(externalTun.value("windows_work_vpn").toBool()
                  && externalTun.value("route").toObject().value("auto_detect_interface").toBool(),
                  "external Windows TUN enables the same work VPN discovery");
#endif
            check(!externalTunPath.isEmpty()
                  && externalTun.value("inbounds").toArray().first().toObject().value("stack") == "system",
                  "external TUN also preserves the System selection");
            write(output + "/built-external-tun.json", QJsonDocument(externalTun).toJson());
        }
    }
    {
        QTemporaryDir removal;
        const auto previous = QDir::currentPath();
        if (!removal.isValid() || !QDir::setCurrent(removal.path())) return 1;
        QDir().mkdir("groups");
        QDir().mkdir("profiles");
        auto *manager = NekoGui::profileManager;
        manager->LoadManager();
        const auto subscription = manager->GetGroup(manager->groupsTabOrder.first());
        subscription->url = QStringLiteral("https://example.invalid/feed");
        subscription->name = QStringLiteral("old feed");
        subscription->Save();
        NekoGui::dataStore->current_group = subscription->id;
        const auto server = NekoGui::ProfileManager::NewProxyEntity("vless");
        check(server->TrojanVLESSBean()->TryParseLink(fixture("old")) &&
              manager->AddProfile(server, subscription->id), "last subscription fixture");
        subscription->url = url;
        const auto originalInterval = NekoGui::dataStore->sub_auto_update;
        const int beforeAuto = requests;
        NekoGui::dataStore->sub_auto_update = -120;
        UI_update_due_subscriptions();
        NekoGui::dataStore->sub_auto_update = 120;
        subscription->skip_auto_update = true;
        UI_update_due_subscriptions();
        subscription->skip_auto_update = false;
        subscription->sub_last_update = QDateTime::currentSecsSinceEpoch();
        UI_update_due_subscriptions();
        check(requests == beforeAuto, "disabled, excluded and fresh subscriptions skip auto-refresh");
        const auto tick = [&] {
            QEventLoop loop;
            QObject::connect(NekoGui_sub::groupUpdater, &NekoGui_sub::GroupUpdater::asyncUpdateCallback,
                             &loop, [&](int gid) { if (gid == subscription->id) loop.quit(); });
            QTimer::singleShot(6000, &loop, &QEventLoop::quit);
            UI_update_due_subscriptions();
            loop.exec();
            QCoreApplication::processEvents();
        };
        subscription->sub_last_update = QDateTime::currentSecsSinceEpoch() - 7201;
        transientFailures = 2;
        status = 200;
        body = fixture("automatically-recovered").toUtf8().toBase64();
        tick();
        check(requests == beforeAuto + 2 && subscription->auto_retry_minutes == 1 &&
              subscription->auto_retry_after > QDateTime::currentSecsSinceEpoch() &&
              manager->GetProfile(server->id) == server, "temporary outage schedules early retry and keeps server");
        UI_update_due_subscriptions();
        check(requests == beforeAuto + 2, "backoff prevents rapid retries");
        subscription->auto_retry_after = 0;
        tick();
        check(requests == beforeAuto + 3 && subscription->auto_retry_minutes == 0 &&
              subscription->last_update_outcome == 1 && subscription->Profiles().size() == 2,
              "due retry applies new subscription without a manual update");
        NekoGui::dataStore->sub_auto_update = originalInterval;
        NekoGui::dataStore->started_id = server->id;
        check(!manager->DeleteGroup(subscription->id) && manager->groups.size() == 1 &&
              QFileInfo::exists(server->fn), "connected last subscription protected");
        NekoGui::dataStore->started_id = -1;
        check(manager->DeleteGroup(subscription->id) && manager->groups.size() == 1 &&
              manager->CurrentGroup() && manager->CurrentGroup()->url.isEmpty() &&
              manager->profiles.empty(), "last subscription replaced immediately by empty local tab");
        check(!subscription->Save() && !server->Save() && !QFileInfo::exists(subscription->fn) &&
              !QFileInfo::exists(server->fn), "stale callbacks cannot restore deleted files");
        const auto empty = NekoGui::ProfileManager::NewGroup();
        empty->url = QStringLiteral("https://example.invalid/empty");
        check(manager->AddGroup(empty) && manager->DeleteGroup(empty->id), "empty subscription removed");
        manager->LoadManager();
        check(manager->groups.size() == 1 && manager->groupsTabOrder.size() == 1 &&
              manager->CurrentGroup() && manager->CurrentGroup()->url.isEmpty() && manager->profiles.empty(),
              "removed subscriptions stay gone after reload");
        QDir::setCurrent(previous);
    }
    std::cout << checks << " checks, " << failures << " failures\n";
    return failures ? 1 : 0;
}
