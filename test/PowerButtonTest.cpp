/**
 * НАЖИМАЕТСЯ ЛИ КНОПКА ПИТАНИЯ МЫШЬЮ.
 *
 * ЖИВОЙ СЛУЧАЙ. 17.09.2026 владелец: «в подключении кнопка не работает
 * включения или выключения». Круглая кнопка на странице «Подключение» с 1.8.0
 * не отзывалась на мышь вовсе: ни подключить, ни отключить, и даже курсор над
 * ней оставался стрелкой. Подключение при этом поднималось — само при запуске
 * или из списка серверов, — поэтому поломка прожила три выпуска.
 *
 * ПОЧЕМУ. С 1.8.0 кнопка лежит внутри ореола (PowerGlow в ui/MainShell.cpp), и
 * ореолу поставили Qt::WA_TransparentForMouseEvents — «чтобы нажималась сама
 * кнопка». Но Qt снимает доставку мыши с виджета ВМЕСТЕ С ЕГО ДЕТЬМИ: поиск
 * виджета под курсором (QWidget::childAt) пропускает такой виджет целиком и в
 * детей не заходит. Нажатие получала страница под кнопкой и молча глотала.
 *
 * ПОЧЕМУ НАЖАТИЕ ОТДАЁТСЯ ОКНУ, А НЕ КНОПКЕ. power->click() и
 * QTest::mouseClick(кнопка) вручают событие прямо кнопке, мимо поиска под
 * курсором, — и были бы зелёными на сломанной кнопке. Здесь событие получает
 * окно в своих координатах, а получателя Qt ищет сам, как для настоящей мыши.
 *
 * Запуск: ninja power_button_test && ./power_button_test
 */

#include "ui/MainShell.hpp"

#include <QApplication>
#include <QMouseEvent>
#include <QPushButton>
#include <QDialog>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QTimer>
#include <QTabBar>
#include <QTabWidget>
#include <QWindow>

#include <cstdio>

static int checks = 0;
static int fails = 0;

static void is(const QString &what, bool ok) {
    checks++;
    if (!ok) fails++;
    std::fputs((QString(ok ? QStringLiteral("  ok    ") : QStringLiteral("  ПРОВАЛ "))
                + what + QStringLiteral("\n"))
                   .toUtf8()
                   .constData(),
               stdout);
}

static int finish() {
    std::fputs(QStringLiteral("\nпроверок %1, провалов %2\n").arg(checks).arg(fails).toUtf8().constData(),
               stdout);
    return fails == 0 ? 0 : 1;
}

// Нажать и отпустить левую кнопку в точке окна — тем путём, каким приходит мышь.
static void clickWindowAt(QWidget *top, const QPoint &at) {
    QWindow *window = top->windowHandle();
    const QPointF local(at);
    const QPointF global(top->mapToGlobal(at));
    QMouseEvent press(QEvent::MouseButtonPress, local, global, Qt::LeftButton, Qt::LeftButton,
                      Qt::NoModifier);
    QCoreApplication::sendEvent(window, &press);
    QMouseEvent release(QEvent::MouseButtonRelease, local, global, Qt::LeftButton, Qt::NoButton,
                        Qt::NoModifier);
    QCoreApplication::sendEvent(window, &release);
    QCoreApplication::processEvents();
}

int main(int argc, char **argv) {
    // Окно обязано быть показанным: скрытых детей поиск под курсором не видит.
    // Рисовать его на экране незачем, а на сборочной машине экрана может не быть.
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);

    GreenRhythm::MainShell shell;
    shell.resize(1100, 720);
    shell.show();
    QCoreApplication::processEvents();

    auto *power = shell.findChild<QPushButton *>(QStringLiteral("grPower"));
    is(QStringLiteral("кнопка питания найдена"), power != nullptr);
    is(QStringLiteral("у окна есть QWindow"), shell.windowHandle() != nullptr);
    if (power == nullptr || shell.windowHandle() == nullptr) return finish();

    int toggled = 0;
    QObject::connect(&shell, &GreenRhythm::MainShell::connectToggled, [&toggled] { toggled++; });

    // Центр считается заново после каждой смены состояния: подписи меняют
    // вёрстку, и кнопка могла бы сдвинуться.
    auto centerOfPower = [&] {
        QCoreApplication::processEvents();
        return power->mapTo(&shell, power->rect().center());
    };

    // НЕ ПОДКЛЮЧЕНО: нажатие подключает.
    shell.setConnectionState(false, QString(), QString());
    QPoint at = centerOfPower();
    is(QStringLiteral("не подключено: кнопка доступна"), power->isEnabled());
    is(QStringLiteral("не подключено: под центром кнопки мышь находит саму кнопку"),
       shell.childAt(at) == power);
    clickWindowAt(&shell, at);
    is(QStringLiteral("не подключено: нажатие мышью доходит до connectToggled"), toggled == 1);

    // ПОДКЛЮЧЕНО: то же нажатие отключает. Ореол в этом состоянии горит, а в
    // покое нет, — поэтому проверяются оба.
    shell.setConnectionState(true, QStringLiteral("Германия"), QStringLiteral("32 мс"));
    at = centerOfPower();
    is(QStringLiteral("подключено: кнопка доступна"), power->isEnabled());
    is(QStringLiteral("подключено: под центром кнопки мышь находит саму кнопку"),
       shell.childAt(at) == power);
    clickWindowAt(&shell, at);
    is(QStringLiteral("подключено: нажатие мышью доходит до connectToggled"), toggled == 2);

    // Navigation and mode controls are UI-only here: no core or network exists.
    auto *groups = new QTabWidget;
    groups->addTab(new QWidget, QStringLiteral("Orsana"));
    shell.adopt(groups, new QWidget);
    auto *tun = shell.findChild<QPushButton *>(QStringLiteral("grModeTun"));
    auto *options = shell.findChild<QPushButton *>(QStringLiteral("grConnectionOptions"));
    is(QStringLiteral("режимы отсутствуют на главном экране"), tun && !tun->isVisible());
    options->click(); QCoreApplication::processEvents();
    is(QStringLiteral("параметры открывают страницу режимов"), tun && tun->isVisible());
    int modeSignals = 0;
    QObject::connect(&shell, &GreenRhythm::MainShell::tunToggled, [&modeSignals](bool) { ++modeSignals; });
    shell.setModes(true, false, false, false);
    is(QStringLiteral("обновление состояния не переключает VPN"), modeSignals == 0 && tun->isChecked());
    tun->click();
    is(QStringLiteral("переключение пользователем сохраняет сигнал"), modeSignals == 1);
    shell.focusServerSearch();
    QCoreApplication::processEvents();
    is(QStringLiteral("одна группа скрывает полосу вкладок"), !groups->tabBar()->isVisible());
    groups->addTab(new QWidget, QStringLiteral("Резерв"));
    QCoreApplication::processEvents();
    is(QStringLiteral("вторая группа сразу показывает полосу вкладок"), groups->tabBar()->isVisible());
    groups->setCurrentIndex(1);
    is(QStringLiteral("новую группу можно открыть сразу"), groups->currentIndex() == 1);
    auto *manageGroups = shell.findChild<QPushButton *>("grManageServerGroups");
    auto *removeServers = shell.findChild<QPushButton *>("grRemoveServers");
    auto *removeFeed = shell.findChild<QPushButton *>("grRemoveSubscription");
    int feedClicks = 0;
    QObject::connect(&shell, &GreenRhythm::MainShell::removeSubscriptionRequested, [&] { ++feedClicks; });
    is(QStringLiteral("локальную группу нельзя принять за подписку"), removeFeed && !removeFeed->isVisible());
    shell.setSubscriptionRemovalVisible(true);
    removeFeed->click();
    is(QStringLiteral("подписку можно удалить даже без выделенных серверов"), removeFeed->isVisible() && feedClicks == 1);
    shell.setSubscriptionRemovalVisible(false);
    int managementClicks = 0, removalClicks = 0;
    QObject::connect(&shell, &GreenRhythm::MainShell::manageServerGroupsRequested, [&] { ++managementClicks; });
    QObject::connect(&shell, &GreenRhythm::MainShell::removeSelectedServersRequested, [&] { ++removalClicks; });
    is(QStringLiteral("управление группами и удаление видны на странице"), manageGroups->isVisible() && removeServers->isVisible());
    manageGroups->click();
    removeServers->click();
    is(QStringLiteral("удаление без выделения недоступно"), managementClicks == 1 && removalClicks == 0);
    shell.setServerRemovalEnabled(true);
    removeServers->click();
    is(QStringLiteral("удаление выделенного сервера передаётся окну"), removalClicks == 1);
    shell.setServerImportStatus(QStringLiteral("HTTP 404"), true);
    auto *importStatus = shell.findChild<QLabel *>("grServerImportStatus");
    is(QStringLiteral("ошибка импорта видна рядом со списком серверов"),
       importStatus && importStatus->isVisible() && importStatus->text() == QStringLiteral("HTTP 404"));
    auto *search = shell.findChild<QLineEdit *>(QStringLiteral("grServerSearch"));
    QString query;
    QObject::connect(&shell, &GreenRhythm::MainShell::serverSearchChanged, [&query](const QString &text) { query = text; });
    search->setText(QStringLiteral("Berlin"));
    is(QStringLiteral("видимый поиск передаёт запрос"), search->isVisible() && query == QStringLiteral("Berlin"));
    QString importLink;
    QObject::connect(&shell, &GreenRhythm::MainShell::importSearchLinkRequested,
                     [&importLink](const QString &link) { importLink = link; });
    const QString url = QStringLiteral("https://example.org:3213/sub/test");
    search->setText(url);
    is(QStringLiteral("ссылка не скрывает серверы и не загружается при вводе"), query.isEmpty() && importLink.isEmpty());
    search->returnPressed();
    is(QStringLiteral("Enter передаёт ссылку в импорт и очищает поиск"), importLink == url && search->text().isEmpty());
    int pasteRequests = 0;
    QObject::connect(&shell, &GreenRhythm::MainShell::pasteRequested, [&] { ++pasteRequests; });
    if (auto *button = shell.findChild<QPushButton *>("grPasteServers")) button->click();
    is(QStringLiteral("кнопка Вставить запрашивает один импорт"), pasteRequests == 1);
    shell.showPage(0);
    shell.setServers({{42, QStringLiteral("Berlin"), QStringLiteral("32 ms"), 1, QStringLiteral("Orsana"), QStringLiteral("berlin.example:443")},
                      {43, QStringLiteral("Paris"), QString(), 2, QStringLiteral("Резерв"), QStringLiteral("paris.example:443")}}, -1);
    shell.setServerSelection(-1, 42);
    int chosen = -99;
    QObject::connect(&shell, &GreenRhythm::MainShell::serverChosen, [&chosen](int id) { chosen = id; });
    QTimer::singleShot(0, [&] {
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!dialog) return;
        auto *filter = dialog->findChild<QLineEdit *>();
        auto *list = dialog->findChild<QListWidget *>();
        auto *buttons = dialog->findChild<QDialogButtonBox *>();
        auto *groupFilter = dialog->findChild<QComboBox *>("grServerPickerGroup");
        is(QStringLiteral("быстрый выбор показывает обе группы"), groupFilter->count() == 3 && !list->item(2)->isHidden());
        is(QStringLiteral("при открытии выбран подключённый сервер"),
           list->currentRow() == 1 && list->item(1)->data(Qt::AccessibleTextRole).toString().contains(QStringLiteral("Подключён")));
        groupFilter->setCurrentIndex(groupFilter->findData(2));
        is(QStringLiteral("фильтр оставляет только серверы выбранной группы"),
           list->item(0)->isHidden() && list->item(1)->isHidden() && !list->item(2)->isHidden());
        filter->setText(QStringLiteral("paris.example"));
        is(QStringLiteral("поиск по адресу находит сервер другой группы"), !list->item(2)->isHidden());
        is(QStringLiteral("нельзя выбрать скрытый результат поиска"), !buttons->button(QDialogButtonBox::Ok)->isEnabled());
        list->setCurrentRow(2);
        buttons->button(QDialogButtonBox::Ok)->click();
    });
    shell.findChild<QPushButton *>(QStringLiteral("grServerChoice"))->click();
    is(QStringLiteral("поиск и выбор сохраняют ID сервера"), chosen == 43);
    is(QStringLiteral("выбор сам не нажимает подключение"), toggled == 2);
    shell.setConnectionState(true, QStringLiteral("Berlin"), {}, true);
    is(QStringLiteral("проблема связи оставляет кнопку отключения доступной"),
       power->isEnabled() && power->accessibleName() == QStringLiteral("Отключить VPN"));
    shell.setConnectionState(true, QStringLiteral("Berlin"), {}, false);
    is(QStringLiteral("после успешной проверки возвращается обычный статус"),
       power->accessibleName() != QStringLiteral("Отключить VPN"));

    return finish();
}
