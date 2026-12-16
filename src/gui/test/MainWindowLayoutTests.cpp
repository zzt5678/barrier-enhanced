#include "../src/MainWindow.h"
#include "../src/AppConfig.h"
#include <gtest/gtest.h>
#include <QApplication>
#include <QFile>
#include <QSettings>
#include <QTemporaryDir>
#include <QScrollArea>
#include <QScrollBar>
#include <QPushButton>
#include <QFrame>
#include <QLabel>
#include "../src/SettingsDialog.h"
#include "../src/ServerConfigDialog.h"
#include "../src/ScreenSettingsDialog.h"
#include <QTranslator>
#include <QLineEdit>
#include <QDialogButtonBox>
#include "../src/BarrierLocale.h"
#include "../src/CommandPaletteDialog.h"
#include "../src/WorkflowHubDialog.h"
#include "../src/WorkflowStore.h"
#include "../src/ActionBus.h"
#include "../src/HotkeyDialog.h"
#include "../src/ActionDialog.h"
#include "../src/WorkspaceDashboard.h"
#include "../src/RuntimeTopologyAdapter.h"
#include "../src/WorkflowDisplayText.h"
#include <QListWidget>
#include <QScreen>
#include <QTimer>
#include <QTextBrowser>
#include <QTabWidget>
#include <QMouseEvent>
#include <QDrag>
#include <QMessageBox>
#include <QTextDocument>
#include <QEventLoop>
#if defined(Q_OS_LINUX)
#include <sys/inotify.h>
#include <unistd.h>
#endif

namespace {
class EnglishLocaleScope {
public:
    EnglishLocaleScope() { BarrierLocale::switchLanguage("en"); QApplication::processEvents(); }
    ~EnglishLocaleScope() { BarrierLocale::switchLanguage("en"); QApplication::processEvents(); }
};
class NetworkTestConfig : public AppConfig {
public:
    using AppConfig::AppConfig;
    using AppConfig::setNetworkInterface;
};
class IdleTopologyWindow : public MainWindow {
public:
    using MainWindow::MainWindow;
    using MainWindow::pollRuntimeTopology;
    using MainWindow::configuredTopologyFallback;
    using MainWindow::barrierProcess;
    using MainWindow::stopBarrier;
};
void prepareIdleTopologySettings(QSettings& settings) {
    settings.setValue("autoStart", false); settings.setValue("autoConfig", false);
    settings.setValue("autoConfigPrompted", true); settings.setValue("workflowEnabled", false);
    settings.setValue("wizardLastRun", 999); settings.setValue("screenName", "local");
    settings.setValue("groupServerChecked", true); settings.setValue("groupClientChecked", false);
}
void waitForGui(int milliseconds) {
    QEventLoop loop;
    QTimer::singleShot(milliseconds, &loop, &QEventLoop::quit);
    loop.exec();
}
bool writeIdleLayout(const QString& path, const QString& peer) {
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    const QByteArray data = QString("section: screens\n local:\n %1:\nend\nsection: links\n local:\n right = %1\nend\n").arg(peer).toUtf8();
    return file.write(data) == data.size();
}
bool dashboardContainsDevice(const MainWindow& window, const QString& name) {
    for (auto* label : window.findChildren<QLabel*>("deviceName"))
        if (label->accessibleName() == name) return true;
    return false;
}
}

TEST(NetworkRecoveryTests, WaitsWithoutLaunchingThenStartsOnceAndHonorsPause) {
    ASSERT_EQ(QString("1"), qEnvironmentVariable("WEAVE_ISOLATED_UI_TEST"));
    ASSERT_EQ(QCoreApplication::applicationDirPath(), qEnvironmentVariable("WEAVE_TEST_STUB_DIR"));
    QTemporaryDir dir; QSettings settings(dir.filePath("wait.ini"), QSettings::IniFormat);
    prepareIdleTopologySettings(settings);
    settings.setValue("interface", "192.0.2.91");
    settings.setValue("startedBefore", true);
    settings.setValue("autoStart", true);
    NetworkTestConfig config(&settings); IdleTopologyWindow window(settings, config);
    window.m_pRadioInternalConfig->setChecked(true);
    window.open();
    auto* status = window.findChild<QLabel*>("workspaceStatus");
    auto* keyboard = window.findChild<QLabel*>("keyboardSharingState");
    auto* sharing = window.findChild<QPushButton*>("sharingButton");
    ASSERT_TRUE(status && keyboard && sharing);
    QFile launches(QDir::temp().filePath("weaves.launches"));
    const auto originalSize = launches.size();
    EXPECT_EQ(nullptr, window.barrierProcess());
    EXPECT_TRUE(status->text().contains("192.0.2.91"));
    EXPECT_FALSE(keyboard->text().contains("sharing enabled"));
    EXPECT_EQ(QString("Pause sharing"), sharing->text());
    const auto out = qEnvironmentVariable("WEAVE_LAYOUT_PREVIEW");
    if (!out.isEmpty()) {
        BarrierLocale::switchLanguage("zh-CN");
        waitForGui(120);
        window.pollRuntimeTopology();
        EXPECT_TRUE(window.grab().save(out + "/waiting-address.png"));
        BarrierLocale::switchLanguage("en");
        QApplication::processEvents();
    }
    waitForGui(2300);
    EXPECT_EQ(nullptr, window.barrierProcess());
    EXPECT_TRUE(status->text().contains("192.0.2.91"));
    sharing->click();
    config.setNetworkInterface("127.0.0.1");
    waitForGui(2300);
    EXPECT_EQ(nullptr, window.barrierProcess());
    EXPECT_EQ(MainWindow::barrierDisconnected, window.barrierState());
    EXPECT_EQ(originalSize, launches.size());
    EXPECT_FALSE(status->text().contains("192.0.2.91"));
    config.setNetworkInterface("192.0.2.91");
    sharing->click();
    EXPECT_EQ(nullptr, window.barrierProcess());
    config.setNetworkInterface("127.0.0.1");
    waitForGui(2400);
    ASSERT_NE(nullptr, window.barrierProcess());
    EXPECT_EQ(MainWindow::barrierConnected, window.barrierState());
    EXPECT_FALSE(status->text().contains("192.0.2.91"));
    EXPECT_TRUE(keyboard->text().contains("sharing enabled"));
    EXPECT_TRUE(window.barrierProcess()->arguments().contains("[127.0.0.1]:24800"));
    const auto pid = window.barrierProcess()->processId();
    waitForGui(2200);
    ASSERT_NE(nullptr, window.barrierProcess());
    EXPECT_EQ(pid, window.barrierProcess()->processId());
    ASSERT_TRUE(launches.open(QIODevice::ReadOnly));
    ASSERT_TRUE(launches.seek(originalSize));
    EXPECT_EQ(1, launches.readAll().count('\n'));
    window.stopBarrier();
}

TEST(NetworkRecoveryTests, ClientRetainsProcessButShowsReconnectUntilHandshake) {
    ASSERT_EQ(QString("1"), qEnvironmentVariable("WEAVE_ISOLATED_UI_TEST"));
    ASSERT_EQ(QCoreApplication::applicationDirPath(), qEnvironmentVariable("WEAVE_TEST_STUB_DIR"));
    QTemporaryDir dir; QSettings settings(dir.filePath("client.ini"), QSettings::IniFormat);
    prepareIdleTopologySettings(settings);
    settings.setValue("groupServerChecked", false);
    settings.setValue("groupClientChecked", true);
    settings.setValue("serverHostname", "192.0.2.91");
    settings.setValue("interface", "192.0.2.92");
    AppConfig config(&settings); IdleTopologyWindow window(settings, config);
    window.open();
    waitForGui(300);
    ASSERT_NE(nullptr, window.barrierProcess());
    const auto pid = window.barrierProcess()->processId();
    ASSERT_EQ(MainWindow::barrierConnected, window.barrierState());
    auto* status = window.findChild<QLabel*>("workspaceStatus");
    ASSERT_TRUE(status);
    for (int i = 0; i < 20; ++i) {
        window.appendLogRaw("NOTE: disconnected from server\n");
        EXPECT_EQ(MainWindow::barrierConnecting, window.barrierState());
        window.appendLogRaw("connected to server\n");
        EXPECT_EQ(MainWindow::barrierConnected, window.barrierState());
    }
    window.appendLogRaw("[2026-12-15T12:00:00] NOTE: disconnected from server\n");
    EXPECT_EQ(MainWindow::barrierConnecting, window.barrierState());
    window.appendLogRaw("[2026-12-15T12:00:18] WARNING: failed to connect to server: Timed out\n");
    window.pollRuntimeTopology();
    EXPECT_TRUE(status->text().contains("192.0.2.91"));
    EXPECT_TRUE(status->text().contains("Retrying"));
    EXPECT_TRUE(BarrierLocale::switchLanguage("zh-CN"));
    window.pollRuntimeTopology();
    EXPECT_TRUE(status->text().contains(QString::fromUtf8("正在自动重连")));
    EXPECT_TRUE(window.findChild<QLabel*>("keyboardSharingState")->text().contains(QString::fromUtf8("等待连接")));
    const auto out = qEnvironmentVariable("WEAVE_LAYOUT_PREVIEW");
    if (!out.isEmpty()) {
        waitForGui(120);
        EXPECT_TRUE(window.grab().save(out + "/reconnecting.png"));
    }
    EXPECT_TRUE(BarrierLocale::switchLanguage("en"));
    window.appendLogRaw("connected to server\n");
    EXPECT_EQ(MainWindow::barrierConnected, window.barrierState());
    EXPECT_FALSE(status->text().contains("Retrying"));
    ASSERT_NE(nullptr, window.barrierProcess());
    EXPECT_EQ(pid, window.barrierProcess()->processId());
    int pauseActions = 0;
    QObject::connect(window.m_pActionStopBarrier, &QAction::triggered, [&]{ ++pauseActions; });
    window.findChild<QPushButton*>("sharingButton")->click();
    EXPECT_EQ(1, pauseActions);
    window.appendLogRaw("NOTE: disconnected from server\n");
    EXPECT_EQ(MainWindow::barrierDisconnected, window.barrierState());
}

TEST(NetworkRecoveryTests, ClipboardStallHasActionableStatusUntilRecoveryOrPause) {
    ASSERT_EQ(QString("1"), qEnvironmentVariable("WEAVE_ISOLATED_UI_TEST"));
    ASSERT_EQ(QCoreApplication::applicationDirPath(), qEnvironmentVariable("WEAVE_TEST_STUB_DIR"));
    EnglishLocaleScope locale;
    QTemporaryDir dir; QSettings settings(dir.filePath("clipboard-delay.ini"), QSettings::IniFormat);
    prepareIdleTopologySettings(settings);
    settings.setValue("groupServerChecked", false);
    settings.setValue("groupClientChecked", true);
    settings.setValue("serverHostname", "192.0.2.91");
    AppConfig config(&settings); IdleTopologyWindow window(settings, config);
    window.open(); waitForGui(300);
    ASSERT_NE(nullptr, window.barrierProcess());
    ASSERT_EQ(MainWindow::barrierConnected, window.barrierState());
    auto* status = window.findChild<QLabel*>("latestLocalAction");
    ASSERT_TRUE(status);
    const auto normal = status->text();
    window.appendLogRaw("weave clipboard client 1\n");
    window.appendLogRaw("INFO: weave clipboard read stalled\n");
    EXPECT_EQ(normal, status->text());
    window.appendLogRaw("weave clipboard read stalled\n");
    EXPECT_TRUE(status->property("warning").toBool());
    EXPECT_TRUE(status->text().contains("Copy again"));
    EXPECT_EQ(MainWindow::barrierConnected, window.barrierState());
    ASSERT_TRUE(BarrierLocale::switchLanguage("zh-CN"));
    window.pollRuntimeTopology();
    EXPECT_TRUE(status->text().contains(QString::fromUtf8("重新复制")));
    const auto out = qEnvironmentVariable("WEAVE_LAYOUT_PREVIEW");
    if (!out.isEmpty()) {
        waitForGui(120);
        EXPECT_TRUE(window.grab().save(out + "/clipboard-stalled.png"));
    }
    ASSERT_TRUE(BarrierLocale::switchLanguage("en"));
    window.appendLogRaw("weave clipboard read resumed\n");
    EXPECT_EQ(normal, status->text());
    EXPECT_FALSE(status->property("warning").toBool());
    window.appendLogRaw("weave clipboard read stalled\nweave clipboard client 0\n");
    EXPECT_EQ(normal, status->text());
    window.appendLogRaw("weave clipboard client 1\nweave clipboard read stalled\n");
    window.appendLogRaw("NOTE: disconnected from server\nconnected to server\n");
    EXPECT_EQ(normal, status->text());
    window.appendLogRaw("weave clipboard read stalled\n");
    window.findChild<QPushButton*>("sharingButton")->click();
    EXPECT_FALSE(status->property("warning").toBool());
}

TEST(IdleTopologyTests, HiddenPollingIsReducedButContinuesAndShowingRefreshesImmediately) {
    ASSERT_EQ(QString("1"), qEnvironmentVariable("WEAVE_ISOLATED_UI_TEST"));
    QTemporaryDir dir; QSettings settings(dir.filePath("idle.ini"), QSettings::IniFormat);
    prepareIdleTopologySettings(settings);
    AppConfig config(&settings); IdleTopologyWindow window(settings, config);
    const QString layoutPath = dir.filePath("layout.conf");
    ASSERT_TRUE(writeIdleLayout(layoutPath, "initial"));
    window.m_pRadioExternalConfig->setChecked(true);
    window.m_pLineEditConfigFile->setText(layoutPath);
    window.show(); window.pollRuntimeTopology();
    ASSERT_TRUE(dashboardContainsDevice(window, "initial"));
    ASSERT_TRUE(writeIdleLayout(layoutPath, "visible-update"));
    waitForGui(1400);
    EXPECT_TRUE(dashboardContainsDevice(window, "visible-update")); // Visible polling must remain responsive.
    window.hide();
    ASSERT_TRUE(writeIdleLayout(layoutPath, "hidden-update"));
    waitForGui(1400);
    EXPECT_FALSE(dashboardContainsDevice(window, "hidden-update")); // Catches retaining the visible poll cadence.
    waitForGui(4300);
    EXPECT_TRUE(dashboardContainsDevice(window, "hidden-update")); // Catches stopping hidden polling entirely.
    ASSERT_TRUE(writeIdleLayout(layoutPath, "shown-update"));
    window.show(); QApplication::processEvents();
    EXPECT_TRUE(dashboardContainsDevice(window, "shown-update")); // Catches waiting for the next timer after showing.
    for (auto* label : window.findChildren<QLabel*>("deviceState"))
        EXPECT_EQ(QString("Configured"), label->text()); // Missing runtime evidence must not become connected.
}

TEST(IdleTopologyTests, RestoringMinimizedWindowRefreshesImmediately) {
    ASSERT_EQ(QString("1"), qEnvironmentVariable("WEAVE_ISOLATED_UI_TEST"));
    QTemporaryDir dir; QSettings settings(dir.filePath("idle.ini"), QSettings::IniFormat);
    prepareIdleTopologySettings(settings);
    AppConfig config(&settings); IdleTopologyWindow window(settings, config);
    const QString layoutPath = dir.filePath("layout.conf");
    ASSERT_TRUE(writeIdleLayout(layoutPath, "initial"));
    window.m_pRadioExternalConfig->setChecked(true); window.m_pLineEditConfigFile->setText(layoutPath);
    window.show(); window.pollRuntimeTopology(); window.showMinimized(); QApplication::processEvents();
    ASSERT_TRUE(writeIdleLayout(layoutPath, "restored-update"));
    waitForGui(1400);
    EXPECT_FALSE(dashboardContainsDevice(window, "restored-update"));
    ASSERT_TRUE(writeIdleLayout(layoutPath, "restore-immediate"));
    window.showNormal(); QApplication::processEvents();
    EXPECT_TRUE(dashboardContainsDevice(window, "restore-immediate"));
}

#if defined(Q_OS_LINUX)
TEST(IdleTopologyTests, LaunchedFallbackAvoidsOpeningPendingExternalConfiguration) {
    ASSERT_EQ(QString("1"), qEnvironmentVariable("WEAVE_ISOLATED_UI_TEST"));
    QTemporaryDir dir; QSettings settings(dir.filePath("idle.ini"), QSettings::IniFormat);
    prepareIdleTopologySettings(settings);
    AppConfig config(&settings); IdleTopologyWindow window(settings, config);
    const QString layoutPath = dir.filePath("layout.conf");
    ASSERT_TRUE(writeIdleLayout(layoutPath, "pending-peer"));
    window.m_pRadioExternalConfig->setChecked(true); window.m_pLineEditConfigFile->setText(layoutPath);
    const int fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    ASSERT_GE(fd, 0);
    QFile watcher; ASSERT_TRUE(watcher.open(fd, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle));
    ASSERT_GE(inotify_add_watch(fd, layoutPath.toLocal8Bit().constData(), IN_OPEN), 0);
    char events[4096];
    const auto configured = window.configuredTopologyFallback();
    ASSERT_EQ(2, configured.devices.size());
    EXPECT_EQ(QString("pending-peer"), configured.devices[1].name);
    EXPECT_GT(::read(fd, events, sizeof(events)), 0); // The observer sees a real uncached file open.
    RuntimeTopologyFallback launched;
    launched.localName = "launched-local"; launched.server = true; launched.spatial = true;
    launched.editable = true;
    launched.devices = {{"launched-local", {}, true, WorkspaceDeviceRole::Server}};
    const auto selected = window.configuredTopologyFallback(&launched);
    EXPECT_EQ(-1, ::read(fd, events, sizeof(events))); // Cached rendering must do no pending-config I/O.
    EXPECT_EQ(QString("launched-local"), selected.localName);
    ASSERT_EQ(1, selected.devices.size());
    EXPECT_EQ(QString("launched-local"), selected.devices[0].name);
    EXPECT_FALSE(selected.editable); // Current external-config controls remain read-only.
    window.m_pRadioInternalConfig->setChecked(true);
    EXPECT_TRUE(window.configuredTopologyFallback(&launched).editable);
}
#endif

TEST(ReceiptPresentationTests, MainAndHistoryTranslateOnlyInternalMessagesAndKeepFullLiteralDetails) {
    ASSERT_EQ(QString("1"), qEnvironmentVariable("WEAVE_ISOLATED_UI_TEST"));
    QTemporaryDir directory; QSettings settings(directory.filePath("receipts.ini"), QSettings::IniFormat);
    settings.setValue("autoStart", false); settings.setValue("autoConfig", false);
    settings.setValue("autoConfigPrompted", true); settings.setValue("workflowEnabled", false);
    settings.setValue("wizardLastRun", 999);
    class ReceiptWindow : public MainWindow {
    public:
        using MainWindow::MainWindow;
        using MainWindow::createTrayIcon;
    };
    AppConfig config(&settings); ReceiptWindow window(settings, config);
    window.createTrayIcon(); // Do not call open(): it may start a configured core.
    auto* store = window.findChild<WorkflowStore*>(); ASSERT_NE(nullptr, store);
    ActionBus bus(*store); WorkflowHubDialog history(*store, bus);
    const QString target = "travel-mac-" + QString(150, 'x') + " <b>user & label</b>";
    const QString rawDetail = "Remote clipboard prefetch started for 1 item(s). Target: " + target;
    store->recordReceipt("", "remote_clipboard", "Prefetching", rawDetail, false);
    auto* tabs = history.findChild<QTabWidget*>(); tabs->setCurrentIndex(2);
    auto* receipts = qobject_cast<QListWidget*>(tabs->widget(2));
    QFile style(":/res/styles/dark.qss"); ASSERT_TRUE(style.open(QIODevice::ReadOnly));
    const QString theme = QString::fromUtf8(style.readAll());
    window.setStyleSheet(theme); history.setStyleSheet(theme);
    const QString out = qEnvironmentVariable("WEAVE_LAYOUT_PREVIEW");
    for (const QString& language : {QString("en"), QString("zh-CN")}) {
        BarrierLocale::switchLanguage(language); QApplication::processEvents(); QApplication::processEvents();
        window.resize(620,760); window.show(); history.resize(620,540); history.show();
        QApplication::processEvents(); QApplication::processEvents();
        const auto* recent = window.findChild<QListWidget*>("recentTransfers");
        EXPECT_EQ(nullptr, recent);
        EXPECT_TRUE(receipts->wordWrap());
        EXPECT_EQ(Qt::ElideNone, receipts->textElideMode());
        EXPECT_TRUE(receipts->item(0)->text().contains(target));
        QTextDocument tip; tip.setHtml(receipts->item(0)->toolTip());
        EXPECT_TRUE(tip.toPlainText().contains(target));
        EXPECT_TRUE(history.findChild<QTextBrowser*>()->toPlainText().contains(target));
        if (language == "zh-CN") {
            EXPECT_TRUE(receipts->item(0)->text().contains(QString::fromUtf8("正在预取")));
            EXPECT_FALSE(receipts->item(0)->text().contains("Remote clipboard"));
            EXPECT_FALSE(history.findChild<QTextBrowser*>()->toPlainText().contains("Remote clipboard"));
        }
        bool localHistoryAction = false;
        for (const auto* action : window.findChildren<QAction*>())
            if (action->text() == (language == "en" ? QString("Local &history") : QString::fromUtf8("本地历史(&H)"))) {
                localHistoryAction = true;
                EXPECT_FALSE(action->toolTip().contains("transfer"));
            }
        EXPECT_TRUE(localHistoryAction);
        auto* tray = window.findChild<QSystemTrayIcon*>();
        ASSERT_NE(nullptr, tray);
        EXPECT_TRUE(tray->toolTip().contains(language == "en" ? QString("Local history") : QString::fromUtf8("本地历史")));
        if (!out.isEmpty()) {
            EXPECT_TRUE(history.grab().save(out + "/" + language + "-local-action-details.png"));
        }
        EXPECT_EQ(QString("Prefetching"), store->receipts().front().status);
        EXPECT_EQ(rawDetail, store->receipts().front().detail);
    }
    store->recordReceipt("", "show_notification", "Completed", rawDetail, false);
    QApplication::processEvents();
    EXPECT_TRUE(receipts->item(0)->text().contains(rawDetail)); // User content resembling an internal template remains literal.
    TransferReceipt stage;
    stage.actionId = "remote_clipboard"; stage.status = "Ready";
    stage.detail = "Remote clipboard published locally with 1 item(s).";
    EXPECT_EQ(QString::fromUtf8("已发布到本机剪贴板"), workflowReceiptStatus(stage));
    EXPECT_TRUE(workflowReceiptDetail(stage).contains(QString::fromUtf8("本机剪贴板")));
    stage.status = "Materialized";
    stage.detail = "Remote files materialized (1 item(s)); clipboard publication is pending.";
    EXPECT_TRUE(workflowReceiptDetail(stage).contains(QString::fromUtf8("尚待")));
    stage.status = "Failed"; stage.detail = rawDetail;
    EXPECT_EQ(rawDetail, workflowReceiptDetail(stage)); // An arbitrary failure detail is not a prefetch event.
    BarrierLocale::switchLanguage("en"); QApplication::processEvents();
}

TEST(DeviceSharingLayoutTests, LocalHighlightPlatformsAndControlsFitBothLanguagesAndWidths) {
    QFile style(":/res/styles/dark.qss"); ASSERT_TRUE(style.open(QIODevice::ReadOnly));
    WorkspaceDashboard dashboard(new QWidget);
    dashboard.setStyleSheet(QString::fromUtf8(style.readAll()));
    const QString out = qEnvironmentVariable("WEAVE_LAYOUT_PREVIEW");
    for (const QString& language : {QString("en"), QString("zh-CN")}) {
        BarrierLocale::switchLanguage(language); QApplication::processEvents(); dashboard.retranslate();
        dashboard.setDevices({{"studio-pc", {-1,0}, false, WorkspaceDeviceRole::Client, WorkspaceDeviceState::Connected, "windows"},
            {"studio-linux-workstation", {0,0}, true, WorkspaceDeviceRole::Server, WorkspaceDeviceState::Connected, "ubuntu"},
            {"travel-mac", {1,0}, false, WorkspaceDeviceRole::Client, WorkspaceDeviceState::Connected, "macos"}});
        dashboard.setConnectionState(QApplication::translate("RuntimeTopologyAdapter", "Live device state"), true, true);
        dashboard.setClipboardSharingState(QString()); // Unknown is explicit; no synthetic backend success.
        for (int width : {620,1100}) {
            dashboard.resize(width,760); dashboard.show(); QApplication::processEvents(); QApplication::processEvents();
            auto* home = dashboard.findChild<QWidget*>("workspaceHome");
            EXPECT_LE(home->width(), home->parentWidget()->width());
            for (auto* button : dashboard.findChildren<QPushButton*>()) {
                if (button->property("navigation").toBool()) EXPECT_GE(button->width(), button->sizeHint().width()) << button->text().toStdString();
            }
            const auto cards = dashboard.findChildren<QWidget*>("deviceCard");
            ASSERT_EQ(3, cards.size());
            for (auto* card : cards) {
                auto* detail = card->findChild<QWidget*>("deviceDetailRow");
                EXPECT_LE(detail->width(), card->width());
                EXPECT_TRUE(card->rect().contains(QRect(detail->mapTo(card,{}),detail->size())));
            }
            auto* controls = dashboard.findChild<QWidget*>("sharingControl");
            EXPECT_LT(controls->height(), 200);
            EXPECT_EQ(nullptr, dashboard.findChild<QListWidget*>("recentTransfers"));
            if (!out.isEmpty()) EXPECT_TRUE(dashboard.grab().save(out + "/" + language + QString("-device-sharing-%1.png").arg(width)));
        }
    }
    BarrierLocale::switchLanguage("en"); QApplication::processEvents();
}

TEST(RuntimeTopologyLayoutTests, SnapshotAdapterRendersThreeViewersAndHistoricalListInBothLanguages) {
    using namespace weave::topology;
    QFile style(":/res/styles/dark.qss"); ASSERT_TRUE(style.open(QIODevice::ReadOnly));
    WorkspaceDashboard dashboard(new QWidget);
    dashboard.setStyleSheet(QString::fromUtf8(style.readAll()));
    RuntimeTopologyFallback fallback; fallback.localName = "pending-name";
    fallback.server = true; fallback.editable = true; fallback.serverAddress = "192.0.2.1";
    const QString out = qEnvironmentVariable("WEAVE_LAYOUT_PREVIEW");
    for (const QString& language : {QString("en"), QString("zh-CN")}) {
        BarrierLocale::switchLanguage(language); QApplication::processEvents(); dashboard.retranslate();
        for (int viewer = 0; viewer < 3; ++viewer) {
            RuntimeTopologyAdapter adapter; Snapshot snapshot;
            snapshot.identity = {42,43,"fixture",1}; snapshot.run = 44; snapshot.sequence = 45;
            snapshot.updatedMillis = 1000; snapshot.localName = "alias";
            snapshot.localRole = viewer == 1 ? Role::Server : Role::Client; snapshot.ready = true;
            snapshot.topology.viewerName = viewer == 0 ? "studio-pc" : viewer == 1 ? "studio-linux-workstation" : "travel-mac";
            snapshot.topology.layout = Layout::Available;
            snapshot.topology.nodes = {{"studio-pc",Role::Client,true,-1,0}, {"studio-linux-workstation",Role::Server,true,0,0}, {"travel-mac",Role::Client,false,1,0}};
            for (int state = 0; state < 3; ++state) {
                if (state == 2) {
                    snapshot.topology.layout = Layout::Contradictory;
                    for (auto& node : snapshot.topology.nodes) node.x = node.y = 0;
                }
                const auto view = adapter.apply(state == 1 ? ReadStatus::Missing : ReadStatus::Fresh,
                    state == 1 ? nullptr : &snapshot, 2000, fallback);
                dashboard.setDevices(view.devices, view.spatial, view.layoutReason);
                dashboard.setConnectionState(QStringLiteral("[Fixture] ") + view.status, false, view.canArrange);
                dashboard.resize(760,640); dashboard.show(); QApplication::processEvents();
                ASSERT_EQ(3, dashboard.findChildren<QLabel*>("deviceName").size());
                EXPECT_EQ(viewer != 1, dashboard.findChild<QPushButton*>("arrangeButton")->isHidden());
                if (!out.isEmpty()) EXPECT_TRUE(dashboard.grab().save(out + "/" + language + QString("-runtime-viewer-%1-state-%2.png").arg(viewer).arg(state)));
            }
        }
    }
    BarrierLocale::switchLanguage("en"); QApplication::processEvents();
}

TEST(RuntimeTopologyLayoutTests, LegacyMainWindowStatusCannotInventDeviceConnectivity) {
    ASSERT_EQ(QString("1"), qEnvironmentVariable("WEAVE_ISOLATED_UI_TEST"));
    class WindowFixture : public MainWindow {
    public:
        using MainWindow::MainWindow;
        using MainWindow::setBarrierState;
        using MainWindow::pollRuntimeTopology;
    };
    QTemporaryDir directory; QSettings settings(directory.filePath("runtime.ini"), QSettings::IniFormat);
    settings.setValue("autoStart", false); settings.setValue("autoConfig", false);
    settings.setValue("autoConfigPrompted", true); settings.setValue("workflowEnabled", false);
    settings.setValue("wizardLastRun", 999); settings.setValue("screenName", "configured-client");
    settings.setValue("groupServerChecked", false); settings.setValue("groupClientChecked", true);
    AppConfig config(&settings); WindowFixture window(settings, config);
    window.m_pLineEditHostname->setText("configured.example");
    window.setBarrierState(MainWindow::barrierConnected);
    window.pollRuntimeTopology();
    const auto names = window.findChildren<QLabel*>("deviceName");
    ASSERT_EQ(1, names.size());
    EXPECT_EQ(QString("configured-client"), names[0]->accessibleName());
    EXPECT_EQ(QString("Client"), window.findChild<QLabel*>("deviceRole")->text());
    EXPECT_EQ(QString("Configured"), window.findChild<QLabel*>("deviceState")->text());
    EXPECT_TRUE(window.findChild<QLabel*>("workspaceStatus")->text().contains("configured.example"));
    EXPECT_TRUE(window.findChild<QPushButton*>("arrangeButton")->isHidden());
}

TEST(DialogPolishTests, HotkeyEditorLoadsExistingSequenceAndCancelPreservesIt) {
    Hotkey hotkey; KeySequence sequence;
    sequence.appendKey(Qt::Key_Control, Qt::ControlModifier);
    ASSERT_TRUE(sequence.appendKey(Qt::Key_K, Qt::ControlModifier));
    hotkey.setKeySequence(sequence);
    HotkeyDialog editor(nullptr, hotkey);
    const auto* capture = static_cast<const KeySequenceWidget*>(editor.m_pKeySequenceWidgetHotkey);
    EXPECT_EQ(sequence.toString(), capture->keySequence().toString());
    EXPECT_FALSE(capture->text().contains("keystroke("));
    EXPECT_NE(Qt::NoFocus, capture->focusPolicy());
    editor.reject();
    EXPECT_EQ(sequence.toString(), hotkey.keySequence().toString());
    HotkeyDialog accepted(nullptr, hotkey);
    accepted.buttonBox->button(QDialogButtonBox::Ok)->click();
    EXPECT_EQ(QDialog::Accepted, accepted.result());
    EXPECT_EQ(sequence.toString(), hotkey.keySequence().toString());
}

TEST(DialogPolishTests, KeyboardCaptureEscapeRestoresTheLastAcceptedSequence) {
    Hotkey hotkey; KeySequence sequence;
    ASSERT_TRUE(sequence.appendKey(Qt::Key_K, Qt::NoModifier));
    hotkey.setKeySequence(sequence);
    HotkeyDialog editor(nullptr, hotkey); editor.show(); QApplication::processEvents();
    auto* capture = editor.m_pKeySequenceWidgetHotkey;
    QKeyEvent start(QEvent::KeyPress, Qt::Key_Space, Qt::NoModifier);
    QApplication::sendEvent(capture, &start);
    EXPECT_TRUE(capture->isDown());
    QKeyEvent finish(QEvent::KeyPress, Qt::Key_J, Qt::NoModifier);
    QApplication::sendEvent(capture, &finish);
    EXPECT_EQ(QString("j"), static_cast<const KeySequenceWidget*>(capture)->keySequence().toString());
    QApplication::sendEvent(capture, &start);
    QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    QApplication::sendEvent(capture, &escape);
    EXPECT_FALSE(capture->isDown());
    EXPECT_EQ(QString("j"), static_cast<const KeySequenceWidget*>(capture)->keySequence().toString());
    editor.reject();
    EXPECT_EQ(QString("k"), hotkey.keySequence().toString());
}

TEST(DialogPolishTests, ThreeViewerRoleLocalAndStaleFixturesKeepPhysicalOrder) {
    QFile style(":/res/styles/dark.qss"); ASSERT_TRUE(style.open(QIODevice::ReadOnly));
    WorkspaceDashboard view(new QWidget); view.setStyleSheet(QString::fromUtf8(style.readAll()));
    const QString output = qEnvironmentVariable("WEAVE_LAYOUT_PREVIEW");
    const QStringList names{"studio-pc", "studio-linux-workstation", "travel-mac"};
    for (const QString& language : {QString("en"), QString("zh-CN")}) {
        BarrierLocale::switchLanguage(language); QApplication::processEvents(); view.retranslate();
        for (int local = 0; local < 3; ++local) {
            QVector<WorkspaceDevice> devices;
            for (int i = 0; i < 3; ++i) devices.append({names[i], {i,0}, i == local,
                i == 1 ? WorkspaceDeviceRole::Server : WorkspaceDeviceRole::Client,
                i == 2 ? WorkspaceDeviceState::Stale : WorkspaceDeviceState::Configured});
            view.setDevices(devices);
            view.setConnectionState(language == "en" ? "Presentation fixture · configured layout" : QString::fromUtf8("界面测试样本 · 已配置布局"), false, local == 1);
            view.resize(760,640); view.show(); QApplication::processEvents();
            const auto labels = view.findChildren<QLabel*>("deviceName");
            ASSERT_EQ(3, labels.size());
            for (int i = 0; i < 3; ++i) EXPECT_EQ(names[i], labels[i]->accessibleName());
            EXPECT_EQ(language == "en" ? QString("Server") : QString::fromUtf8("服务端"),
                      view.findChildren<QLabel*>("deviceRole")[1]->text());
            EXPECT_EQ(local != 1, view.findChild<QPushButton*>("arrangeButton")->isHidden());
            if (!output.isEmpty()) EXPECT_TRUE(view.grab().save(output + "/" + language + "-viewer-" + QString::number(local) + ".png"));
        }
    }
    BarrierLocale::switchLanguage("en"); QApplication::processEvents();
}

TEST(DialogPolishTests, SmallAliasListsAndConditionalActionsDoNotWasteViewport) {
    Screen screen("device"); ScreenSettingsDialog editor(nullptr, &screen);
    QFile style(":/res/styles/dark.qss"); ASSERT_TRUE(style.open(QIODevice::ReadOnly));
    editor.setStyleSheet(QString::fromUtf8(style.readAll())); editor.resize(420,540);
    editor.show(); QApplication::processEvents();
    EXPECT_LE(editor.m_pListAliases->height(), 100);
    EXPECT_LE(editor.m_pGroupAliases->height(), 180);
    QTemporaryDir dir; QSettings settings(dir.filePath("actions.ini"), QSettings::IniFormat);
    ServerConfig server(&settings, 5, 3, "device", nullptr);
    Hotkey hotkey; Action action; ActionDialog actions(nullptr, server, hotkey, action);
    EXPECT_TRUE(actions.m_pComboSwitchToScreen->isHidden());
    EXPECT_TRUE(actions.m_pComboSwitchInDirection->isHidden());
    actions.m_pRadioSwitchInDirection->setChecked(true);
    EXPECT_FALSE(actions.m_pComboSwitchInDirection->isHidden());
    EXPECT_TRUE(actions.m_pKeySequenceWidgetHotkey->isHidden());
    actions.reject();
    EXPECT_EQ(Action::keystroke, action.type());
}

TEST(DialogPolishTests, EmptyHistoryExplainsNextStepAndUnavailableCommandsExplainWhy) {
    QTemporaryDir dir; QSettings settings(dir.filePath("empty.ini"), QSettings::IniFormat);
    settings.setValue("workflowEnabled", false);
    AppConfig config(&settings); WorkflowStore store(config); ActionBus bus(store);
    WorkflowHubDialog history(store, bus); history.resize(620,500); history.show();
    CommandPaletteDialog palette(store, bus); palette.show(); QApplication::processEvents();
    auto* preview = history.findChild<QLabel*>("m_pWorkflowPreview");
    EXPECT_TRUE(preview->isHidden());
    EXPECT_TRUE(history.findChild<QTextBrowser*>()->toPlainText().contains("No clipboard history"));
    auto* tabs = history.findChild<QTabWidget*>();
    EXPECT_LE(tabs->height(), 150);
    auto* list = palette.findChild<QListWidget*>();
    for (int i : {1,2,3,4}) {
        EXPECT_FALSE(list->item(i)->flags().testFlag(Qt::ItemIsEnabled));
        EXPECT_FALSE(list->item(i)->toolTip().isEmpty());
    }
    palette.findChild<QLineEdit*>()->setText("no matching command 123");
    auto* empty = palette.findChild<QLabel*>("paletteEmptyState");
    ASSERT_NE(nullptr, empty); EXPECT_TRUE(empty->isVisible());
}

TEST(DialogLanguageTests, AppConfirmationButtonsFollowSelectedLanguage) {
    QMessageBox box(QMessageBox::Question, "Test", "Test", QMessageBox::Yes | QMessageBox::No | QMessageBox::Retry | QMessageBox::Cancel);
    BarrierLocale::switchLanguage("zh-CN"); QApplication::processEvents();
    EXPECT_TRUE(box.button(QMessageBox::Yes)->text().contains(QString::fromUtf8("是")));
    EXPECT_TRUE(box.button(QMessageBox::No)->text().contains(QString::fromUtf8("否")));
    EXPECT_TRUE(box.button(QMessageBox::Retry)->text().contains(QString::fromUtf8("重试")));
    EXPECT_TRUE(box.button(QMessageBox::Cancel)->text().contains(QString::fromUtf8("取消")));
    BarrierLocale::switchLanguage("en"); QApplication::processEvents();
    EXPECT_TRUE(box.button(QMessageBox::Yes)->text().contains("Yes"));
}

TEST(DialogLanguageTests, KeepsDeviceDragIconsAndEditedKeySequenceAcrossSwitches) {
    ASSERT_EQ(QString("1"), qEnvironmentVariable("WEAVE_ISOLATED_UI_TEST"));
    QTemporaryDir dir; QSettings settings(dir.filePath("retranslate.ini"), QSettings::IniFormat);
    ServerConfig server(&settings, 5, 3, "device", nullptr);
    ServerConfigDialog layout(nullptr, server, "device");
    Hotkey hotkey; Action action; ActionDialog editor(nullptr, server, hotkey, action);
    KeySequence edited; ASSERT_TRUE(edited.appendKey(Qt::Key_K, Qt::ControlModifier));
    editor.m_pKeySequenceWidgetHotkey->setKeySequence(edited);
    const QString text = editor.m_pKeySequenceWidgetHotkey->text();
    ASSERT_FALSE(text.isEmpty());
    for (const QString& language : {QString("zh-CN"), QString("en"), QString("zh-CN"), QString("en")}) {
        BarrierLocale::switchLanguage(language); QApplication::processEvents(); QApplication::processEvents();
        EXPECT_FALSE(layout.m_pLabelNewScreenWidget->pixmap(Qt::ReturnByValue).isNull());
        EXPECT_FALSE(layout.m_pTrashScreenWidget->pixmap(Qt::ReturnByValue).isNull());
        EXPECT_EQ(text, editor.m_pKeySequenceWidgetHotkey->text());
        EXPECT_EQ(edited.toString(), static_cast<const KeySequenceWidget*>(editor.m_pKeySequenceWidgetHotkey)->keySequence().toString());
    }
    layout.show(); QApplication::processEvents();
    QTimer::singleShot(50, [] { QDrag::cancel(); });
    QMouseEvent dragPress(QEvent::MouseButtonPress, QPointF(4, 4), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(layout.m_pLabelNewScreenWidget, &dragPress);
    EXPECT_FALSE(layout.m_pLabelNewScreenWidget->pixmap(Qt::ReturnByValue).isNull());
    layout.m_pLabelNewScreenWidget->clear();
    QMouseEvent missingImagePress(QEvent::MouseButtonPress, QPointF(4, 4), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(layout.m_pLabelNewScreenWidget, &missingImagePress);
    EXPECT_FALSE(missingImagePress.isAccepted());

    editor.show(); QApplication::processEvents();
    auto* recording = editor.m_pKeySequenceWidgetHotkey;
    QMouseEvent recordPress(QEvent::MouseButtonPress, QPointF(4, 4), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(recording, &recordPress);
    QKeyEvent control(QEvent::KeyPress, Qt::Key_Control, Qt::ControlModifier);
    QApplication::sendEvent(recording, &control);
    const QString inProgress = recording->text();
    ASSERT_TRUE(recording->isDown());
    BarrierLocale::switchLanguage("zh-CN"); QApplication::processEvents();
    EXPECT_EQ(inProgress, recording->text()); EXPECT_TRUE(recording->isDown());
    QKeyEvent finish(QEvent::KeyPress, Qt::Key_J, Qt::ControlModifier);
    QApplication::sendEvent(recording, &finish);
    EXPECT_FALSE(recording->isDown());
    EXPECT_TRUE(recording->text().contains("j", Qt::CaseInsensitive));
    BarrierLocale::switchLanguage("en"); QApplication::processEvents();
}

TEST(DialogLanguageTests, PreviewCancelRestoresLanguageWithoutSavingEdits) {
    ASSERT_EQ(QString("1"), qEnvironmentVariable("WEAVE_ISOLATED_UI_TEST"));
    EXPECT_EQ(QString("en"), BarrierLocale::normalize("unavailable"));
    EXPECT_EQ(QString("en"), BarrierLocale::normalize("en_US.UTF-8"));
    EXPECT_EQ(QString("zh-CN"), BarrierLocale::normalize("zh-Hans-CN"));
    EXPECT_EQ(QString("zh-TW"), BarrierLocale::normalize("zh_tw"));
    QTemporaryDir dir;
    QSettings settings(dir.filePath("preview.ini"), QSettings::IniFormat);
    settings.setValue("language", "en");
    AppConfig config(&settings);
    SettingsDialog dialog(nullptr, config);
    const QString title = dialog.windowTitle();
    dialog.m_pLineEditScreenName->setText("unsaved");
    dialog.m_pComboLanguage->setCurrentIndex(dialog.m_pComboLanguage->findData("zh-CN"));
    QApplication::processEvents();
    EXPECT_NE(title, dialog.windowTitle());
    dialog.buttonBox->button(QDialogButtonBox::Cancel)->click();
    QApplication::processEvents();
    EXPECT_EQ(title, dialog.windowTitle());
    EXPECT_NE(QString("unsaved"), config.screenName());
    EXPECT_TRUE(BarrierLocale::switchLanguage("unavailable"));
}

TEST(DialogLanguageTests, PaletteAndHistoryRetainSelectionAndTranslateWhileOpen) {
    ASSERT_EQ(QString("1"), qEnvironmentVariable("WEAVE_ISOLATED_UI_TEST"));
    QTemporaryDir dir;
    QSettings settings(dir.filePath("history.ini"), QSettings::IniFormat);
    settings.setValue("workflowEnabled", false);
    AppConfig config(&settings);
    WorkflowStore store(config);
    ActionBus bus(store);
    CommandPaletteDialog palette(store, bus);
    WorkflowHubDialog history(store, bus);
    store.recordReceipt("", "open_latest", "success", "Test receipt", false);
    auto* tabs = history.findChild<QTabWidget*>();
    tabs->setCurrentIndex(2);
    auto* receipts = qobject_cast<QListWidget*>(tabs->widget(2));
    receipts->setCurrentRow(0);
    const QVariant receiptId = receipts->currentItem()->data(Qt::UserRole);
    const QString paletteTitle = palette.windowTitle(), historyTitle = history.windowTitle();
    auto* list = palette.findChild<QListWidget*>();
    list->setCurrentRow(6);
    const QVariant id = list->currentItem()->data(Qt::UserRole);
    BarrierLocale::switchLanguage("zh_CN");
    QApplication::processEvents();
    EXPECT_NE(paletteTitle, palette.windowTitle());
    EXPECT_NE(historyTitle, history.windowTitle());
    EXPECT_FALSE(history.findChild<QLabel*>("workflowRuntime")->toolTip().contains("Dormant"));
    EXPECT_EQ(QString("Text"), contextKindText(ContextKind::Text));
    EXPECT_EQ(QString("Sensitive"), sensitivityText(SensitivityLevel::Sensitive));
    EXPECT_EQ(receiptId, receipts->currentItem()->data(Qt::UserRole));
    EXPECT_EQ(QString("success"), store.receipts().front().status);
    EXPECT_TRUE(history.findChild<QTextBrowser*>()->toPlainText().contains(QString::fromUtf8("成功")));
    EXPECT_TRUE(history.findChild<QTextBrowser*>()->toPlainText().contains(QString::fromUtf8("操作")));
    EXPECT_EQ(id, list->currentItem()->data(Qt::UserRole));
    BarrierLocale::switchLanguage("en");
    QApplication::processEvents();
    EXPECT_EQ(paletteTitle, palette.windowTitle());
}

TEST(DialogLanguageTests, PaletteNeverExecutesACommandHiddenByLiveTranslation) {
    ASSERT_EQ(QString("1"), qEnvironmentVariable("WEAVE_ISOLATED_UI_TEST"));
    BarrierLocale::switchLanguage("en"); QApplication::processEvents();
    QTemporaryDir dir; QSettings settings(dir.filePath("palette-filter.ini"), QSettings::IniFormat);
    settings.setValue("workflowEnabled", false);
    AppConfig config(&settings); WorkflowStore store(config); ActionBus bus(store);
    CommandPaletteDialog palette(store, bus);
    int opened = 0;
    QObject::connect(&palette, &CommandPaletteDialog::workflowHubRequested, [&] { ++opened; });
    palette.show(); QApplication::processEvents();
    auto* filter = palette.findChild<QLineEdit*>();
    auto* list = palette.findChild<QListWidget*>();
    filter->setText("Open local history"); list->setCurrentRow(0);
    ASSERT_FALSE(list->currentItem()->isHidden());
    BarrierLocale::switchLanguage("zh-CN"); QApplication::processEvents();
    EXPECT_EQ(QString("Open local history"), filter->text());
    EXPECT_EQ(nullptr, list->currentItem());
    QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
    QApplication::sendEvent(filter, &enter);
    EXPECT_EQ(0, opened);
    // Defend the execution boundary even if a stale selection is injected.
    list->setCurrentRow(0);
    ASSERT_TRUE(list->currentItem()->isHidden());
    QApplication::sendEvent(filter, &enter);
    EXPECT_EQ(0, opened);
    filter->setText(QString::fromUtf8("打开本地历史"));
    ASSERT_NE(nullptr, list->currentItem());
    EXPECT_FALSE(list->currentItem()->isHidden());
    QApplication::sendEvent(filter, &enter);
    EXPECT_EQ(1, opened);
    BarrierLocale::switchLanguage("en"); QApplication::processEvents();
}

TEST(DialogLanguageTests, ClipboardFocusIsOptInTranslatedAndPreservedWhenSharingIsPaused) {
    ASSERT_EQ(QString("1"), qEnvironmentVariable("WEAVE_ISOLATED_UI_TEST"));
    EnglishLocaleScope locale;
    QTemporaryDir dir;
    QSettings settings(dir.filePath("focus.ini"), QSettings::IniFormat);
    ServerConfig config(&settings, 5, 3, "desk", nullptr);
    EXPECT_FALSE(config.clipboardFollowFocus());
    ServerConfigDialog dialog(nullptr, config, "desk");
    dialog.show();
    auto* focus = dialog.m_pCheckBoxClipboardFollowFocus;
    ASSERT_TRUE(focus->isEnabled());
    focus->setChecked(true);
    dialog.m_pCheckBoxEnableClipboard->setChecked(false);
    EXPECT_FALSE(focus->isEnabled());
    EXPECT_TRUE(BarrierLocale::switchLanguage("zh-CN"));
    QApplication::processEvents();
    EXPECT_TRUE(focus->text().contains(QString::fromUtf8("当前操作设备")));
    EXPECT_TRUE(focus->toolTip().contains("Linux"));
    dialog.m_pCheckBoxEnableClipboard->setChecked(true);
    EXPECT_TRUE(focus->isEnabled());
    EXPECT_TRUE(focus->isChecked());
    dialog.accept();
    config.saveSettings();
    ServerConfig restored(&settings, 5, 3, "desk", nullptr);
    EXPECT_TRUE(restored.clipboardFollowFocus());
    QString generated;
    QTextStream out(&generated);
    out << restored;
    EXPECT_EQ(1, generated.count("\tclipboardFollowFocus = true\n"));
}

TEST(DialogLanguageTests, NormalizesSavedLocaleAndRetainsEditsAcrossLiveSwitches) {
    ASSERT_EQ(QString("1"), qEnvironmentVariable("WEAVE_ISOLATED_UI_TEST"));
    QTemporaryDir dir;
    QSettings settings(dir.filePath("locale.ini"), QSettings::IniFormat);
    settings.setValue("language", "zh_CN.UTF-8");
    AppConfig config(&settings);
    SettingsDialog dialog(nullptr, config);
    EXPECT_EQ(QString("zh-CN"), dialog.m_pComboLanguage->currentData().toString());
    ServerConfig server(&settings, 5, 3, "my-device", nullptr);
    ServerConfigDialog layout(nullptr, server, "my-device");
    EXPECT_GT(layout.m_pScreenSetupView->maximumHeight(), 273);
    auto* view = layout.m_pScreenSetupView;
    layout.show(); QApplication::processEvents();
    view->setCurrentIndex(view->model()->index(0, 0));
    QTimer::singleShot(0, [&] {
        for (QWidget* widget : QApplication::topLevelWidgets())
            if (auto* popup = qobject_cast<ScreenSettingsDialog*>(widget)) popup->reject();
    });
    layout.findChild<QPushButton*>("editScreenButton")->click();
    EXPECT_TRUE(view->model()->index(0, 0).data().toString().isEmpty());
    Screen screen("original");
    ScreenSettingsDialog editor(nullptr, &screen);
    editor.m_pLineEditName->setText("edited-device");
    const QString englishTitle = editor.windowTitle();
    QTranslator translator;
    ASSERT_TRUE(translator.load(":/res/lang/gui_zh-CN.qm"));
    for (int repeat = 0; repeat < 2; ++repeat) {
        qApp->installTranslator(&translator);
        QApplication::processEvents();
        EXPECT_NE(englishTitle, editor.windowTitle());
        EXPECT_EQ(QString("edited-device"), editor.m_pLineEditName->text());
        qApp->removeTranslator(&translator);
        QApplication::processEvents();
        EXPECT_EQ(englishTitle, editor.windowTitle());
    }
}

TEST(DialogLayoutTests, EditorsStayInsideScreenWithReachableActionsInBothLanguages) {
    ASSERT_EQ(QString("1"), qEnvironmentVariable("WEAVE_ISOLATED_UI_TEST"));
    EnglishLocaleScope locale; // Fatal assertions must not leave the next fixture in Chinese.
    QTemporaryDir dir;
    QSettings settings(dir.filePath("dialogs.ini"), QSettings::IniFormat);
    settings.setValue("language", "en"); settings.setValue("workflowEnabled", false);
    AppConfig config(&settings);
    ServerConfig server(&settings, 5, 3, "my-device", nullptr);
    WorkflowStore store(config); ActionBus bus(store);
    SettingsDialog preferences(nullptr, config);
    ServerConfigDialog layout(nullptr, server, "my-device");
    Screen screen("Studio desktop"); ScreenSettingsDialog editor(nullptr, &screen);
    Hotkey hotkey; HotkeyDialog keys(nullptr, hotkey); Action action;
    ActionDialog actions(nullptr, server, hotkey, action);
    CommandPaletteDialog palette(store, bus); WorkflowHubDialog history(store, bus);
    const QList<QPair<QString, QDialog*>> dialogs{{"preferences", &preferences}, {"layout", &layout},
        {"screen", &editor}, {"hotkey", &keys}, {"action", &actions}, {"palette", &palette}, {"history", &history}};
    QFile file(":/res/styles/dark.qss"); ASSERT_TRUE(file.open(QIODevice::ReadOnly));
    const QString style = QString::fromUtf8(file.readAll());
    for (const QString& language : {QString("en"), QString("zh-CN")}) {
        preferences.m_pComboLanguage->setCurrentIndex(preferences.m_pComboLanguage->findData(language));
        BarrierLocale::switchLanguage(language); QApplication::processEvents();
        for (const auto& item : dialogs) {
            auto* dialog = item.second;
            SCOPED_TRACE((language + "/" + item.first).toStdString());
            dialog->setStyleSheet(style);
            if (language == "en") dialog->move(-100, -100);
            dialog->show();
            QApplication::processEvents(); QApplication::processEvents();
            EXPECT_LE(dialog->height(), dialog->screen()->availableGeometry().height());
            EXPECT_LE(dialog->width(), dialog->screen()->availableGeometry().width());
            EXPECT_TRUE(dialog->screen()->availableGeometry().contains(dialog->frameGeometry()));
            if (auto* box = dialog->findChild<QDialogButtonBox*>()) {
                for (auto* button : box->buttons())
                    EXPECT_TRUE(dialog->rect().contains(QRect(button->mapTo(dialog, QPoint()), button->size())));
                if (box->button(QDialogButtonBox::Cancel)) {
                    EXPECT_EQ(language == "en" ? QString("Cancel") : QString::fromUtf8("取消"), box->button(QDialogButtonBox::Cancel)->text());
                    EXPECT_TRUE(box->button(QDialogButtonBox::Cancel)->icon().isNull());
                }
            }
            const QString out = qEnvironmentVariable("WEAVE_LAYOUT_PREVIEW");
            if (item.first == "preferences") {
                dialog->activateWindow(); dialog->raise();
                QGuiApplication::sync();
                // This fixture verifies native widget focus rendering, not a
                // window manager. Bare Xvfb can focus the X window on remap yet
                // leave Qt's activeWindow null; establish toolkit activation.
                QApplication::setActiveWindow(dialog);
                preferences.m_pLineEditScreenName->setFocus(Qt::TabFocusReason);
                QApplication::processEvents(); QApplication::processEvents();
                ASSERT_TRUE(dialog->isActiveWindow());
                ASSERT_TRUE(preferences.m_pLineEditScreenName->hasFocus());
            }
            if (!out.isEmpty()) EXPECT_TRUE(dialog->grab().save(out + "/" + language + "-" + item.first + ".png"));
            if (item.first == "preferences") {
                auto* check = preferences.m_pCheckBoxEnableCrypto;
                ASSERT_FALSE(check->hasFocus());
                const QImage unfocused = check->grab().toImage();
                check->setFocus(Qt::TabFocusReason); QApplication::processEvents();
                ASSERT_TRUE(check->hasFocus());
                EXPECT_FALSE(unfocused == check->grab().toImage())
                    << "Keyboard focus must visibly change the checkbox, not just its internal state";
                if (!out.isEmpty()) EXPECT_TRUE(dialog->grab().save(out + "/" + language + "-preferences-focus.png"));
            }
            if (item.first == "history") {
                for (auto* button : dialog->findChildren<QPushButton*>())
                    if (button->isVisible()) EXPECT_TRUE(dialog->rect().contains(QRect(button->mapTo(dialog, QPoint()), button->size())));
                dialog->resize(620, 500); QApplication::processEvents(); QApplication::processEvents();
                for (auto* button : dialog->findChildren<QPushButton*>())
                    if (button->isVisible()) EXPECT_TRUE(dialog->rect().contains(QRect(button->mapTo(dialog, QPoint()), button->size())));
                EXPECT_GE(dialog->findChild<QScrollArea*>("historyBodyScroll")->height(), dialog->height() * 0.75);
                if (!out.isEmpty()) EXPECT_TRUE(dialog->grab().save(out + "/" + language + "-history-narrow.png"));
            }
            if (item.first == "layout") {
                for (int tab = 1; tab < layout.m_pTabWidget->count(); ++tab) {
                    layout.m_pTabWidget->setCurrentIndex(tab); QApplication::processEvents();
                    auto* scroll = layout.findChild<QScrollArea*>("dialogEditorScroll");
                    scroll->verticalScrollBar()->setValue(scroll->verticalScrollBar()->maximum());
                    QApplication::processEvents();
                    EXPECT_TRUE(layout.rect().contains(QRect(layout.m_pButtonBox->mapTo(&layout, QPoint()), layout.m_pButtonBox->size())));
                    if (!out.isEmpty()) EXPECT_TRUE(layout.grab().save(out + "/" + language + QString("-layout-tab-%1.png").arg(tab)));
                }
                layout.m_pTabWidget->setCurrentIndex(0);
            }
            if (item.first == "screen") {
                dialog->resize(420, 540); QApplication::processEvents(); QApplication::processEvents();
                auto* scroll = dialog->findChild<QScrollArea*>("dialogEditorScroll");
                EXPECT_LE(scroll->widget()->width(), scroll->viewport()->width());
                if (!out.isEmpty()) EXPECT_TRUE(dialog->grab().save(out + "/" + language + "-screen-narrow.png"));
            }
            dialog->hide();
        }
    }
    BarrierLocale::switchLanguage("en"); QApplication::processEvents();
}

TEST(MainWindowLayoutTests, SettingsReflowInsideViewportAndKeepActionsReachable) {
    ASSERT_EQ(QString("1"), qEnvironmentVariable("WEAVE_ISOLATED_UI_TEST"))
        << "Run using test/run-layout-tests.sh to isolate desktop, clipboard and configuration.";
    QTemporaryDir dir;
    QSettings settings(dir.filePath("test.ini"), QSettings::IniFormat);
    settings.setValue("autoStart", false);
    settings.setValue("autoConfig", false);
    settings.setValue("autoConfigPrompted", true);
    settings.setValue("groupServerChecked", true);
    settings.setValue("groupClientChecked", false);
    settings.setValue("workflowEnabled", false);
    settings.setValue("wizardLastRun", 999);
    settings.setValue("screenName", "My workstation");
    settings.setValue("internalConfig/screens/size", 15);
    settings.setValue("internalConfig/screens/7/name", "Studio desktop");
    settings.setValue("internalConfig/screens/8/name", "My workstation");
    settings.setValue("internalConfig/screens/9/name", "Travel laptop");
    AppConfig config(&settings);
    MainWindow window(settings, config);
    QFile style(":/res/styles/dark.qss"); ASSERT_TRUE(style.open(QIODevice::ReadOnly));
    window.setStyleSheet(QString::fromUtf8(style.readAll()));
    window.show();
    for (auto* button : window.findChildren<QPushButton*>())
        if (button->text() == "Settings") button->click();
    auto* scroll = window.findChild<QScrollArea*>("m_pMainScrollArea");
    ASSERT_NE(nullptr, scroll);
    auto* server = window.findChild<QWidget*>("m_pGroupServer");
    auto* client = window.findChild<QWidget*>("m_pGroupClient");
    auto* sidebar = window.findChild<QFrame*>("workspaceSidebar");
    for (int width : {560, 760, 810, 1100}) {
        window.resize(width, 760);
        QApplication::processEvents(); QApplication::processEvents();
        SCOPED_TRACE(width);
        EXPECT_EQ(width, window.width());
        if (width < 1100) EXPECT_GT(client->y(), server->y());
        else EXPECT_EQ(client->y(), server->y());
        EXPECT_LE(scroll->widget()->width(), scroll->viewport()->width());
        auto* bar = window.findChild<QWidget*>("fixedControlBar");
        EXPECT_TRUE(window.rect().contains(QRect(bar->mapTo(&window, QPoint()), bar->size())));
        for (auto* action : bar->findChildren<QPushButton*>())
            if (action->isVisible()) EXPECT_TRUE(window.rect().contains(QRect(action->mapTo(&window, QPoint()), action->size())));
        auto* status = window.findChild<QLabel*>("m_pStatusLabel");
        EXPECT_EQ(QString("Ready"), status->text());
        const QString out = qEnvironmentVariable("WEAVE_LAYOUT_PREVIEW");
        if (!out.isEmpty()) EXPECT_TRUE(window.grab().save(out + QString("/settings-%1.png").arg(width)));
        scroll->verticalScrollBar()->setValue(scroll->verticalScrollBar()->maximum());
        QApplication::processEvents();
        auto* footer = window.findChild<QWidget*>("footerCard");
        EXPECT_LE(footer->mapTo(scroll->viewport(), footer->rect().bottomRight()).y(), scroll->viewport()->height());
        if (!out.isEmpty()) EXPECT_TRUE(window.grab().save(out + QString("/settings-bottom-%1.png").arg(width)));
        scroll->verticalScrollBar()->setValue(0);
    }
    // Changing the sidebar alone changes usable settings width without a window resize.
    sidebar->setFixedWidth(420);
    QApplication::processEvents(); QApplication::processEvents();
    EXPECT_GT(client->y(), server->y());
    EXPECT_LE(scroll->widget()->width(), scroll->viewport()->width());
    for (auto* button : window.findChildren<QPushButton*>())
        if (button->text() == "Devices") button->click();
    sidebar->setFixedWidth(180);
    for (int width : {560, 760, 810, 1100}) {
        window.resize(width, 760);
        QApplication::processEvents(); QApplication::processEvents();
        const QString out = qEnvironmentVariable("WEAVE_LAYOUT_PREVIEW");
        if (!out.isEmpty()) EXPECT_TRUE(window.grab().save(out + QString("/home-%1.png").arg(width)));
        for (auto* illustration : window.findChildren<QLabel*>("deviceIllustration"))
            EXPECT_EQ(illustration->devicePixelRatioF(), illustration->pixmap(Qt::ReturnByValue).devicePixelRatioF());
    }
    BarrierLocale::switchLanguage("zh-CN");
    QApplication::processEvents(); QApplication::processEvents();
    EXPECT_NE(QString("Ready"), window.findChild<QLabel*>("m_pStatusLabel")->text());
    const QString out = qEnvironmentVariable("WEAVE_LAYOUT_PREVIEW");
    if (!out.isEmpty()) EXPECT_TRUE(window.grab().save(out + "/zh-CN-home.png"));
    for (auto* button : window.findChildren<QPushButton*>())
        if (button->text() == QString::fromUtf8("设置")) button->click();
    QApplication::processEvents(); QApplication::processEvents();
    if (!out.isEmpty()) EXPECT_TRUE(window.grab().save(out + "/zh-CN-settings.png"));
    BarrierLocale::switchLanguage("en"); QApplication::processEvents();
    EXPECT_EQ(QString("Ready"), window.findChild<QLabel*>("m_pStatusLabel")->text());
}

TEST(DeviceSharingLayoutTests, FourConfiguredDevicesReflectOnlyFreshOnlinePeers)
{
    ASSERT_EQ(QString("1"),qEnvironmentVariable("WEAVE_ISOLATED_UI_TEST"));
    EnglishLocaleScope locale;
    QFile style(":/res/styles/dark.qss"); ASSERT_TRUE(style.open(QIODevice::ReadOnly));
    WorkspaceDashboard view(new QWidget);
    view.setStyleSheet(QString::fromUtf8(style.readAll()));
    const auto out=qEnvironmentVariable("WEAVE_LAYOUT_PREVIEW");
    BarrierLocale::switchLanguage("zh-CN");view.retranslate();
    for (int local: {2,3}) {
        view.setDevices({{"studio-pc",{-2,0},false,WorkspaceDeviceRole::Client,WorkspaceDeviceState::Disconnected,"windows"},
            {"travel-mac",{-1,0},false,WorkspaceDeviceRole::Client,WorkspaceDeviceState::Disconnected,"macos"},
            {"desk-mac",{0,0},local==2,WorkspaceDeviceRole::Server,WorkspaceDeviceState::Connected,"macos"},
            {"studio-linux-workstation",{1,0},local==3,WorkspaceDeviceRole::Client,WorkspaceDeviceState::Connected,"ubuntu"}});
        view.setConnectionState(QString::fromUtf8("实时设备状态"),true,false);
        view.setClipboardSharingState(local==2?QString::fromUtf8("跟随键鼠焦点 · 1 台设备不共享"):QString::fromUtf8("跟随键鼠焦点"));
        ASSERT_EQ(QString::fromUtf8("2 / 4 台在线"),view.findChild<QLabel*>("onlineCount")->text());
        ASSERT_EQ(1,view.findChildren<QLabel*>("thisDevice").size());
        int clicked=0;
        const auto connection=QObject::connect(&view,&WorkspaceDashboard::inboxRequested,[&]{++clicked;});
        view.findChild<QPushButton*>("openInboxButton")->click();EXPECT_EQ(1,clicked);QObject::disconnect(connection);
        for(int w : {560,760,1040}) {
            view.resize(w,w==760?646:760);view.show();waitForGui(120);
            auto* home=view.findChild<QWidget*>("workspaceHome");
            EXPECT_LE(home->width(),home->parentWidget()->width()) << w;
            auto* inbox=view.findChild<QPushButton*>("openInboxButton");
            EXPECT_LT(inbox->mapTo(&view,inbox->rect().bottomRight()).y(),view.height()) << w;
            for (auto* card : view.findChildren<QWidget*>("deviceCard")) {
                for (auto* part : card->findChildren<QLabel*>()) {
                    if (part->isVisible()) EXPECT_TRUE(card->rect().contains(QRect(part->mapTo(card,{}),part->size()))) << w << " " << part->objectName().toStdString();
                }
            }
            if (!out.isEmpty()) EXPECT_TRUE(view.grab().save(out+QString("/desk-%1-%2.png").arg(local).arg(w)));
        }
    }
}

#include <QClipboard>
TEST(HistoryDesktopTests, CaptureCopyAndPreviewStayOnIsolatedDisplay)
{
    ASSERT_EQ(QString("1"), qEnvironmentVariable("WEAVE_ISOLATED_UI_TEST"));
    ASSERT_EQ(QCoreApplication::applicationDirPath(), qEnvironmentVariable("WEAVE_TEST_STUB_DIR"));
    ASSERT_TRUE(qEnvironmentVariable("HOME").startsWith("/tmp/weave-layout-test."));
    ASSERT_EQ(QString("xcb"), QGuiApplication::platformName());
    QTemporaryDir dir; QSettings settings(dir.filePath("history.ini"),QSettings::IniFormat);
    settings.setValue("workflowEnabled",true);
    AppConfig config(&settings);
    WorkflowStore store(config);
    ActionBus bus(store);
    EnglishLocaleScope language;
    BarrierLocale::switchLanguage("zh-CN");
    store.attachClipboard(QApplication::clipboard());
    WorkflowHubDialog dialog(store,bus);
    QFile style(":/res/styles/dark.qss"); ASSERT_TRUE(style.open(QIODevice::ReadOnly));
    dialog.setStyleSheet(QString::fromUtf8(style.readAll()));
    dialog.resize(900,620);
    dialog.show();
    auto* board=QApplication::clipboard();
    const auto code=QString::fromUtf8("  def greet(name):\n      print(\"你好 👋\", name)\n  ");
    board->setText(code); waitForGui(140);
    board->setText(QString::fromUtf8("会议记录 · 自动保存测试"));waitForGui(140);
    ASSERT_GE(store.history().size(),2);
    auto* list=dialog.findChild<QListWidget*>("historyItems");
    list->setCurrentRow(1);waitForGui(140);
    auto* detail=dialog.findChild<QTextBrowser*>();
    ASSERT_TRUE(detail->toPlainText().contains(QString::fromUtf8("你好 👋")));
    const auto out=qEnvironmentVariable("WEAVE_LAYOUT_PREVIEW");
    if(!out.isEmpty()) EXPECT_TRUE(dialog.grab().save(out+"/desktop-history.png"));
    dialog.findChild<QPushButton*>("historyCopy")->click();
    waitForGui(80);
    EXPECT_EQ(code,board->text());
    const auto historyId = store.history().first().id;
    QFile damaged(store.payloadPath(historyId));
    ASSERT_TRUE(damaged.open(QIODevice::ReadWrite));
    ASSERT_EQ(1, damaged.write("!", 1));
    damaged.close();
    QString error;
    EXPECT_FALSE(bus.execute("copy_again", historyId, &dialog, &error));
    EXPECT_FALSE(error.isEmpty());
    EXPECT_EQ(code, board->text());
    board->clear();
}
