#pragma once

#include <QWidget>
#include <QJsonObject>

class QLineEdit;
class QLabel;
class QPushButton;
class QStackedWidget;
class QTimer;
class QVBoxLayout;

namespace GreenRhythm {
    class SitesPage;

    class PowerGlow;
    class MaintenancePanel;

    /**
     * Новая оболочка главного окна: боковая колонка и страницы.
     *
     * ЗАЧЕМ. Окно было устроено как приборная панель инженера: восемь кнопок в
     * ряд, таблица из шести колонок, где «Тип» у всех строк одинаковый, и пустой
     * журнал на пол-экрана. Человек открывал его и первым делом видел чёрное
     * поле журнала, а своё имя сервера — обрезанным между протоколом и адресом.
     *
     * ГЛАВНОЕ РЕШЕНИЕ — НИЧЕГО НЕ ПЕРЕПИСЫВАТЬ, А ПЕРЕСТАВИТЬ. Оболочка не
     * создаёт ни таблицы серверов, ни вкладок журнала: она забирает уже
     * существующие виджеты из mainwindow.ui и раскладывает их по страницам.
     * Поэтому сортировка по колонкам, перетаскивание строк, контекстное меню,
     * поиск, проверка задержки и запуск двойным щелчком продолжают работать: это
     * те же самые объекты, к которым привязан весь прежний код. Перепиши мы их
     * заново — пришлось бы переносить и всю проводку, а это верный способ
     * потерять что-нибудь молча.
     *
     * Оболочка не знает ни о настройках, ни о ядре: принимает значения, отдаёт
     * сигналы. Как и панель, она собирается отдельной целью предпросмотра, и на
     * вёрстку можно смотреть, не запуская клиент.
     */
    class MainShell : public QWidget {
        Q_OBJECT

    public:
        explicit MainShell(QWidget *parent = nullptr);

        /**
         * Отдать оболочке существующие виджеты окна.
         *
         * @param servers таблица серверов вместе с её вкладкой
         * @param logs    нижние вкладки «Журнал» и «Подключение»
         */
        void adopt(QWidget *servers, QWidget *logs);

        /**
         * Состояние: подключено ли, к чему, и задержка (пусто — не измерена).
         *
         * Это ОПРОС: окно зовёт его раз в две секунды. Подписи он обновляет
         * всегда, а кнопку — только из того, что есть на деле: идущую попытку
         * («Подключаюсь…») не перебивает и отказ не стирает. Прежде перебивал,
         * и оба состояния жили не дольше двух секунд.
         */
        void setConnectionState(bool connected, const QString &server, const QString &latency,
                                bool probeFailed = false);

        /** Показать страницу по номеру: 0 подключение, 1 серверы, 2 журнал. */
        void showPage(int index);
        SitesPage *sitesWidget() const { return sitesPage; }
        void setSavedSites(const QJsonObject &library);
        void focusServerSearch();
        void focusSearch();
        void setSearchResultCount(int visible, int total);
        void setServerImportStatus(const QString &message, bool warning);
        void clearServerSearch();
        bool isServersPageVisible() const;
        void setServerRemovalEnabled(bool enabled);
        void setSubscriptionRemovalVisible(bool visible);

        /**
         * Живые числа: сколько соединений идёт через VPN и сколько мимо.
         *
         * Это честный ответ на вопрос «работает ли защита». Раньше он был только
         * на вкладке соединений, куда человек не заглядывает.
         */
        void setLive(int viaVpn, int direct, const QString &down, const QString &up);

        /** Сколько программ выведено из-под защиты поимённо. */
        void setBypassCount(int programs);

        /**
         * Остаток подписки для боковой колонки.
         *
         * @param summary «27 дн. · 84 ГБ»; пусто — блок прячется
         * @param low     остаток на исходе: подпись и кнопка становятся заметнее
         */
        void setSubscription(const QString &summary, bool low);

        /** Состояние подключения, четыре положения вместо двух. */
        enum class State {
            Idle,       ///< не подключено
            Connecting, ///< идёт попытка
            Connected,  ///< работает
            Failed,     ///< не вышло, причина в reason
        };

        /**
         * Показать состояние.
         *
         * ЧЕТЫРЕ, А НЕ ДВА. «Подключаюсь» и «не вышло» человек видел одинаково —
         * как «не подключено», — и не понимал, ждать ему или нажимать снова.
         * Причина отказа выводится строкой: сегодня их было три разных, и каждая
         * требовала своего действия.
         *
         * Connecting начинает попытку: она держится до finishConnecting, отказа
         * или сторожа. Failed держится, пока человек не нажмёт кнопку, не выберет
         * сервер, не начнётся новая попытка или клиент не окажется подключённым.
         * Опрос (setConnectionState) сам по себе не снимает ни то, ни другое.
         */
        void setState(State state, const QString &reason = QString());

        /** Метки под именем сервера: протокол, транспорт и прочее. */
        void setServerTags(const QStringList &tags);

        /** Показать приглашение вместо пустого списка. */
        void setEmpty(bool empty);

        /** Идёт подключение. Оставлено ради прежних вызовов: это State::Connecting. */
        void setBusy(bool busy);

        /**
         * Попытка подключения закончилась — чем бы ни кончилась.
         *
         * Кнопка показывает то, что есть: «Подключено», покой или отказ, если он
         * был. Звать можно и после отказа, и повторно: лишний вызов ничего не
         * меняет. Окно зовёт его из каждого выхода из neko_start.
         */
        void finishConnecting();

        /** Идёт ли попытка: между setState(Connecting) и её концом. */
        bool isConnecting() const;

        /**
         * Сторож попытки: столько миллисекунд «Подключаюсь…» держится без конца,
         * потом кнопка включается с отказом «нет ответа». По умолчанию минута.
         *
         * Он для конца, который потерялся. Каждый известный выход заканчивает
         * попытку сам, но выключенная навсегда кнопка — цена ошибки, которую
         * платить нельзя: перезапуск клиента тогда единственный выход.
         */
        void setConnectingTimeout(int ms);

        /** Одна строка выбора сервера под кнопкой. */
        struct ServerItem {
            int id = -1;
            QString name;
            QString latency; ///< «32 мс»; пусто — не измерена
            int groupId = -1;
            QString group;
            QString address;
        };

        /**
         * Список серверов для выбора прямо под кнопкой подключения.
         *
         * Раньше сервер выбирался только на своей вкладке, а страница
         * подключения стояла пустой, пока туда не сходишь. Место под кнопкой
         * есть, и вопрос «к чему подключаюсь» решается там же, где нажимают.
         * Перестраивается только при смене состава — иначе раскрытый список
         * захлопывался бы каждые две секунды.
         *
         * @param currentId выбранный сейчас; -1 — автовыбор самого быстрого
         */
        void setServers(const QList<ServerItem> &servers, int currentId);
        void setServerSelection(int preferredId, int activeId);

        /**
         * Режимы: туннель, системный прокси, игры через туннель.
         *
         * Переключатели живут в колонке, потому что раньше жили в ряду кнопок
         * сверху, а ряд ушёл вместе с прежней вёрсткой. Человек искал их и не
         * находил — ровно тот вопрос, с которого и начался этот блок.
         */
        void setModes(bool tun, bool systemProxy, bool gamesViaTunnel, bool dpiFragment);

        /**
         * Усиленный обход (модуль winws) — ВКЛЮЧЁН и РАБОТАЕТ это разные вещи.
         *
         * Между ними лежит всё, из-за чего модуль честно отказывается: идёт
         * игра с античитом, нет прав администратора, на машине чужой
         * перехватчик, файлы не скачаны. Покажи мы одну галку — человек нажал
         * бы её, ничего не изменилось, и спросить было бы не о чем. Поэтому
         * рядом с фишкой стоит строка состояния, и она говорит правду.
         *
         * @param enabled  человек включил
         * @param running  winws действительно работает
         * @param text     состояние одной строкой; пусто — строка прячется
         */
        void setDpiModule(bool enabled, bool running, const QString &text);

        /** Кого подключит кнопка, пока не подключено. Пусто — «Сервер не выбран». */
        void setIdleServer(const QString &name);

        /**
         * Раздел «Приложение»: автозапуск, запуск свёрнутым, автообновление подписки.
         *
         * Жили не там, где их ищут: автозапуск — в меню «Ещё → Все команды», два
         * других — в «Дополнительных настройках», между адресом прокси и
         * User-Agent. Значения ставятся молча, как у setModes: опрос не должен
         * включать автозапуск сам.
         *
         * @param subscriptionMinutes как dataStore->sub_auto_update: знак —
         *        включено ли, модуль — интервал (ui/SubscriptionSchedule.hpp)
         */
        void setAppOptions(bool autostart, bool startHidden, int subscriptionMinutes);

        /** Версия в строке «Обновления программы»: что стоит сейчас. */
        void setAppVersion(const QString &version);
        void setMaintenanceRoute(const QString &name, bool canRestore);
        void setMaintenanceGeo(bool automatic, bool online, const QString &text, bool checking, bool unused);
        void markGeoRefreshRequested();
        void refreshRollbackStatus(const QString &directory);
        QString rollbackVersion() const;
        bool maintenanceVisible() const;

        /**
         * Строки, которые жили только в «Ещё → Все команды»: подключаться при
         * запуске, автопилот соединения, раздача VPN другим устройствам.
         *
         * Значения ставятся молча, как у setModes. Пункты меню остаются второй
         * дверью к тем же настройкам — правда у них одна.
         *
         * @param lanAddress адрес этого компьютера в сети — его вводят на другом
         *                   устройстве (ui/LanAddress.hpp); пусто — не нашёлся
         * @param port       порт локального прокси: HTTP и SOCKS5 на одном
         */
        void setConnectionOptions(bool connectOnStart, bool autopilot, bool shareToLan,
                                  const QString &lanAddress, int port);

        /**
         * Вышла новая версия — строка в колонке и в «Обновлениях программы».
         * Окна нет: посреди работы оно раздражает, а строка ждёт, пока человек
         * решит сам. Нажатие — прежняя проверка с кнопками «Обновить» и «Открыть
         * в браузере» (checkUpdateRequested).
         *
         * @param version номер; пусто при available — «новая версия» без номера
         */
        void setUpdateAvailable(bool available, const QString &version = QString(), const QString &notes = QString());
        void setUpdateBusy(bool busy);
        void setUpdateCheckFailed();

    signals:
        void connectToggled();

        /** Переключатели режима — человек нажал сам. */
        void tunToggled(bool on);
        void systemProxyToggled(bool on);
        void gamesViaTunnelToggled(bool on);
        void dpiFragmentToggled(bool on);
        void dpiModuleToggled(bool on);

        /** Раздел «Приложение» — человек нажал сам. */
        void autostartToggled(bool on);
        void startHiddenToggled(bool on);
        void subscriptionAutoUpdateToggled(bool on);

        /** Вынесенное из «Все команды» — человек нажал сам. */
        void connectOnStartToggled(bool on);
        void autopilotToggled(bool on);
        void shareToLanToggled(bool on);
        void relayRequested();
        void supportRequested();
        void diagnosticsRequested();
        void aboutRequested();

        /** Инструменты, переехавшие из верхнего ряда. */
        void routesRequested();
        void tunBypassRequested();
        void gameProgramsRequested();
        void siteRoutingRequested();
        void siteModeRequested(const QString &id,const QString &mode);
        void routeDefaultsRequested();
        void restoreRoutesRequested();
        void geoDataRefreshRequested();
        void geoDataAutomaticToggled(bool on);
        void rollbackRequested();
        void maintenanceShown();
        /** Окно параметров туннеля: стек, MTU, IPv6, исключения. */
        void tunnelSettingsRequested();
        /** «Что мешает подключению» — только под Windows. */
        void interferenceRequested();
        void updateSubscriptionRequested();
        void checkUpdateRequested();
        void downloadAppRequested();

        /** Выбор сервера под кнопкой. -1 — автовыбор. */
        void serverChosen(int id);
        void addServerRequested();
        void manageServerGroupsRequested();
        void removeSelectedServersRequested();
        void removeSubscriptionRequested();
        void pasteRequested();
        void importSearchLinkRequested(const QString &link);
        void chooseSelectedRequested();
        void scanRequested();
        void testServersRequested();
        void serverSearchChanged(const QString &text);
        void panelRequested();
        void settingsRequested();

        /** Открыть страницу продления. */
        void renewRequested();
        void buyRequested();

        /** Открыть разбор «что-то не работает». */
        void troubleRequested();
        /** Сравнить пути сайта и настройки DNS браузеров без входа в аккаунт. */
        void browserHelpRequested();

        /** Показать список программ, идущих мимо VPN. */
        void bypassListRequested();

        /** Открыть меню «Ещё» — туда переехало содержимое полосы меню. */
        void moreRequested(const QPoint &globalPos);
        void subscriptionRequested();

    private:
        QWidget *buildSidebar();
        QWidget *buildConnectPage();
        QWidget *buildSettingsPage();
        void chooseServer();
        /** Страница с полями и заголовком вокруг чужого виджета. */
        QWidget *framed(QWidget *content, const QString &title, bool serverPage = false);
        void selectPage(int index);
        /** Нарисовать кнопку в состоянии; учёт попытки и отказа не трогает. */
        void paint(State state, const QString &reason);
        /** Что показывать по учёту: попытка, подключено, отказ или покой. */
        State shown() const;
        /** Действие человека: прежний отказ больше не новость. */
        void dismissFailure();
        /** Строка в колонке и «Обновления программы» — по установленной и найденной версии. */
        void paintUpdates();

        QStackedWidget *pages = nullptr;
        SitesPage *sitesPage = nullptr;
        QWidget *savedSiteBox = nullptr;
        QList<QPushButton *> navButtons;

        QPushButton *power = nullptr;
        PowerGlow *glow = nullptr;
        QLabel *powerHint = nullptr;
        QLabel *modeCoverage = nullptr;
        QLabel *stateDot = nullptr;
        QLabel *currentTitle = nullptr;
        QLabel *currentMeta = nullptr;
        QWidget *currentCard = nullptr;
        QWidget *subBlock = nullptr;
        QLabel *subSummary = nullptr;
        QPushButton *subButton = nullptr;
        QLabel *liveVpn = nullptr;
        QLabel *liveDirect = nullptr;
        QLabel *liveTraffic = nullptr;
        QPushButton *bypassLine = nullptr;
        QPushButton *troubleLink = nullptr;
        QPushButton *moreButton = nullptr;

        State state = State::Idle;
        QWidget *tagRow = nullptr;
        QWidget *emptyHint = nullptr;

        QPushButton *modeTun = nullptr;
        MaintenancePanel *maintenance = nullptr;
        QPushButton *modeProxy = nullptr;
        QPushButton *gamesToggle = nullptr;
        QPushButton *dpiToggle = nullptr;
        QPushButton *dpiModuleToggle = nullptr;
        QLabel *dpiModuleState = nullptr;
        QPushButton *autostartToggle = nullptr;
        QPushButton *startHiddenToggle = nullptr;
        QPushButton *subscriptionToggle = nullptr;
        QLabel *subscriptionDetail = nullptr;
        QLabel *updatesDetail = nullptr;
        QPushButton *connectOnStartToggle = nullptr;
        QPushButton *autopilotToggle = nullptr;
        QPushButton *shareToLanToggle = nullptr;
        QLabel *shareToLanDetail = nullptr;
        QWidget *updateNotice = nullptr;
        QLabel *updateNoticeText = nullptr;
        QWidget *updateBanner = nullptr;
        QLabel *updateBannerTitle = nullptr;
        QLabel *updateBannerDetail = nullptr;
        QPushButton *bannerUpdateButton = nullptr;
        QString releaseNotes, dismissedUpdateVersion, lastUpdateCheck;
        bool updateBusy = false, updateCheckFailed = false;
        QPushButton *checkUpdatesButton = nullptr;
        QString installedVersion;
        QString availableVersion;
        bool updateAvailable = false;
        QLineEdit *serverSearch = nullptr;
        QPushButton *removeServers = nullptr;
        QPushButton *removeSubscription = nullptr;
        QLabel *searchResult = nullptr;
        QLabel *serverImportStatus = nullptr;
        QLabel *modeSummary = nullptr;
        QLabel *statusTitle = nullptr;
        QLabel *sidebarStatus = nullptr;
        QList<ServerItem> availableServers;
        int selectedServerId = -1;
        int activeServerId = -1;
        bool trafficProbeFailed = false;
        QString idleServerName;
        bool connected = false;

        // Учёт кнопки. Меняют его setState, finishConnecting, сторож и действия
        // человека; опрос (setConnectionState) — только при подключении.
        bool attempt = false;          ///< идёт попытка подключения
        bool failed = false;           ///< последняя попытка не удалась
        QString failureReason;         ///< почему; пусто — причина не названа
        QTimer *connectWatchdog = nullptr;
    };

} // namespace GreenRhythm
