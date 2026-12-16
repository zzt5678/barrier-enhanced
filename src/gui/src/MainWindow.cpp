/*
 * barrier -- mouse and keyboard sharing utility
 * Copyright (C) 2012-2016 Symless Ltd.
 * Copyright (C) 2008 Volker Lanz (vl@fidra.de)
 *
 * This package is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * found in the file LICENSE that should have accompanied this file.
 *
 * This package is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#include <iostream>
#include <algorithm>

#include "MainWindow.h"
#include "WorkspaceDashboard.h"
#include "ExternalScreenLayout.h"
#include <QFileInfo>

#include "AboutDialog.h"
#include "ServerConfigDialog.h"
#include "SettingsDialog.h"
#include "ZeroconfService.h"
#include "CommandLine.h"
#include "FingerprintAcceptDialog.h"
#include "ActionBus.h"
#include "CommandPaletteDialog.h"
#include "QUtility.h"
#include "SslCertificate.h"
#include "ShutdownCh.h"
#include "ServerLaunchProfile.h"
#include "WorkflowHubDialog.h"
#include "WindowLifecyclePolicy.h"
#include "WorkflowStore.h"
#include "WorkflowDisplayText.h"
#include "base/String.h"
#include "common/DataDirectories.h"
#include "common/common.h"
#include "net/FingerprintDatabase.h"
#include "net/SecureUtils.h"

#include <QtCore>
#include <QtGui>
#include <QtNetwork>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QFileDialog>
#include <QDesktopServices>
#include <QDesktopWidget>
#include <QClipboard>
#include <QRegularExpression>
#include <QBoxLayout>
#include <QScrollArea>
#include <QStyle>

#if defined(Q_OS_MAC)
#include <ApplicationServices/ApplicationServices.h>
#endif

#if defined(Q_OS_WIN)
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <TlHelp32.h>
#endif

static const QString allFilesFilter(QObject::tr("All files (*.*)"));
#if defined(Q_OS_WIN)
static const char barrierConfigName[] = "weave.sgc";
static const QString barrierConfigFilter(QObject::tr("Weave Configurations (*.sgc)"));
static const char bonjourInstallGuideUrl[] = "https://support.apple.com/106380";
#else
static const char barrierConfigName[] = "weave.conf";
static const QString barrierConfigFilter(QObject::tr("Weave Configurations (*.conf)"));
#endif

static const QString barrierConfigOpenFilter(barrierConfigFilter + ";;" + allFilesFilter);
static const QString barrierConfigSaveFilter(barrierConfigFilter);

static const char* barrierIconFiles[] =
{
#if defined(Q_OS_MAC)
    ":/res/icons/32x32/weave-disconnected-mask.png",
    ":/res/icons/32x32/weave-disconnected-mask.png",
    ":/res/icons/32x32/weave-connected-mask.png",
    ":/res/icons/32x32/weave-transfering-mask.png"
#else
    ":/res/icons/16x16/weave-disconnected.png",
    ":/res/icons/16x16/weave-disconnected.png",
    ":/res/icons/16x16/weave-connected.png",
    ":/res/icons/16x16/weave-transfering.png"
#endif
};

static const char* barrierLargeIcon = ":/res/icons/256x256/weave.png";

namespace {
constexpr int kRestartBaseDelayMs = 500;
constexpr int kRestartMaxDelayMs = 3000;
constexpr int kRestartStabilityWindowMs = 10000;
constexpr int kAddressCheckMs = 2000;
constexpr int kServiceStopAckTimeoutMs = 25000;
#if defined(Q_OS_WIN)
// ServerApp's USR_CONFIG_NAME is not exposed without also importing the core
// IPC types, which conflict with the GUI IPC types.
constexpr char kWindowsUserConfigName[] = "barrier.sgc";
#endif

void refreshDashboardScrollArea(QWidget* root)
{
    if (root == nullptr) {
        return;
    }

    auto* scrollArea = root->findChild<QScrollArea*>(QStringLiteral("m_pMainScrollArea"));
    if (scrollArea == nullptr || scrollArea->widget() == nullptr) {
        return;
    }

    QWidget* dashboard = scrollArea->widget();
    dashboard->resize(dashboard->width(), dashboard->sizeHint().height());
}

void repolishWidget(QWidget* widget)
{
    if (widget == nullptr || widget->style() == nullptr) {
        return;
    }

    widget->style()->unpolish(widget);
    widget->style()->polish(widget);
    widget->update();
}
}

MainWindow::MainWindow(QSettings& settings, AppConfig& appConfig) :
    m_Settings(settings),
    m_AppConfig(&appConfig),
    m_pBarrier(NULL),
    m_BarrierState(barrierDisconnected),
    m_ServerConfig(&m_Settings, 5, 3, m_AppConfig->screenName(), this),
    m_pTempConfigFile(NULL),
    m_pTrayIcon(NULL),
    m_pTrayIconMenu(NULL),
    m_AlreadyHidden(false),
    m_pMenuBar(NULL),
    m_pMenuBarrier(NULL),
    m_pMenuHelp(NULL),
    m_pZeroconfService(NULL),
    m_SuppressAutoConfigWarning(false),
    m_SuppressEmptyServerWarning(false),
    m_ExpectedRunningState(kStopped),
    m_pSslCertificate(NULL),
    m_pLogWindow(new LogWindow(nullptr)),
    m_pWorkflowStore(NULL),
    m_pActionBus(NULL),
    m_pWorkflowHubDialog(NULL),
    m_pCommandPaletteDialog(NULL),
    m_pActionWorkflowHub(NULL),
    m_pActionCommandPalette(NULL),
    m_RestartTimer(this),
    m_ServiceStopAckTimer(this),
    m_UnexpectedExitCount(0),
    m_AllowApplicationQuit(false),
    m_ExplicitServiceQuitPending(false),
    m_PendingServiceStopRequestId(0),
    m_WindowGeometryInitialized(false),
    m_DashboardSingleColumn(false)
{
    // explicitly unset DeleteOnClose so the window can be show and hidden
    // repeatedly until Barrier is finished
    setAttribute(Qt::WA_DeleteOnClose, false);
    // mark the windows as sort of "dialog" window so that tiling window
    // managers will float it by default (X11)
    setAttribute(Qt::WA_X11NetWmWindowTypeDialog, true);

    setupUi(this);
    setWindowIcon(QIcon(barrierLargeIcon));

    gridLayout_dashboard->setColumnStretch(0, 1);
    gridLayout_dashboard->setColumnStretch(1, 1);
    gridLayout_dashboard->setContentsMargins(8, 12, 8, 12);
    // Long fingerprint captions must wrap instead of forcing the settings canvas wider.
    for (auto* label : footerCard->findChildren<QLabel*>()) {
        label->setWordWrap(true);
        label->setMinimumWidth(0);
        label->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    }
    formLayout_3->setRowWrapPolicy(QFormLayout::WrapLongRows);
    gridLayout_overview->setHorizontalSpacing(18);
    gridLayout_overview->setColumnStretch(0, 1);
    gridLayout_overview->setColumnStretch(1, 1);
    gridLayout_overview->setColumnStretch(2, 1);
    m_pLabelPeerValue->setWordWrap(true);
    m_pLabelWorkflowRuntimeValue->setWordWrap(true);
    horizontalLayout_overviewActions->setSpacing(8);
    m_pStatusLabel->setProperty("state", QStringLiteral("disconnected"));
    m_pButtonToggleStart->setProperty("state", QStringLiteral("start"));

    QWidget* dashboard = takeCentralWidget();
    QScrollArea* scrollArea = new QScrollArea(this);
    scrollArea->setObjectName(QStringLiteral("m_pMainScrollArea"));
    scrollArea->setWidgetResizable(true);
    scrollArea->setSizeAdjustPolicy(QAbstractScrollArea::AdjustIgnored);
    scrollArea->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    scrollArea->setMinimumSize(QSize(0, 0));
    scrollArea->setFrameShape(QFrame::NoFrame);
    scrollArea->setAlignment(Qt::AlignHCenter | Qt::AlignTop);
    scrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scrollArea->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    dashboard->setObjectName(QStringLiteral("dashboardContent"));
    dashboard->setMinimumSize(QSize(0, 0));
    dashboard->setMaximumWidth(1040);
    dashboard->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    dashboard->adjustSize();
    scrollArea->setWidget(dashboard);
    scrollArea->viewport()->installEventFilter(this);

    verticalLayout_footerCard->removeItem(horizontalLayout);
    QFrame* controlBar = new QFrame(this);
    controlBar->setObjectName(QStringLiteral("fixedControlBar"));
    controlBar->installEventFilter(this);
    QVBoxLayout* controlBarLayout = new QVBoxLayout(controlBar);
    controlBarLayout->setContentsMargins(18, 10, 18, 10);
    spacer->changeSize(0, 0, QSizePolicy::Minimum, QSizePolicy::Minimum);
    m_pStatusLabel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    controlBarLayout->addLayout(horizontalLayout);

    QWidget* controlCenter = new QWidget(this);
    controlCenter->setObjectName(QStringLiteral("controlCenterShell"));
    QVBoxLayout* controlCenterLayout = new QVBoxLayout(controlCenter);
    controlCenterLayout->setContentsMargins(0, 0, 0, 0);
    controlCenterLayout->setSpacing(0);
    controlCenterLayout->addWidget(scrollArea, 1);
    controlCenterLayout->addWidget(controlBar);
    m_workspaceDashboard = new WorkspaceDashboard(controlCenter, this);
    // This is explicitly verified display metadata, never authentication or
    // discovery. Test harnesses must not read the user's production profile.
    if (qEnvironmentVariable("WEAVE_ISOLATED_UI_TEST") != "1") {
        const auto catalog = barrier::DataDirectories::profile() / "device-platforms.json";
        m_devicePlatforms.load(QString::fromStdString(catalog.u8string()));
    }
    setCentralWidget(m_workspaceDashboard);
    heroCard->hide();
    overviewCard->hide();
    workflowCard->hide();
    connect(m_workspaceDashboard, &WorkspaceDashboard::arrangeRequested, this,
            [this]{ showConfigureServer(); updateWorkspaceDashboard(); });
    connect(m_workspaceDashboard, &WorkspaceDashboard::sharingRequested,
            m_pButtonToggleStart, &QPushButton::click);
    connect(m_workspaceDashboard, &WorkspaceDashboard::transfersRequested,
            this, &MainWindow::showWorkflowHub);
    connect(m_workspaceDashboard, &WorkspaceDashboard::preferencesRequested,
            this, &MainWindow::on_m_pActionSettings_triggered);
    // Keep the settings header entry; the footer opens the same preferences dialog.
    m_pButtonSettings->hide();
    connect(m_pLineEditHostname, &QLineEdit::textChanged, this, &MainWindow::updateWorkspaceDashboard);
    connect(m_pLineEditConfigFile, &QLineEdit::textChanged, this, &MainWindow::updateWorkspaceDashboard);
    connect(m_pRadioExternalConfig, &QRadioButton::toggled, this, &MainWindow::updateWorkspaceDashboard);
    setMinimumSize(QSize(560, 420));

    // Apply modern dark theme from QSS resource file
    QFile styleFile(":/res/styles/dark.qss");
    if (styleFile.open(QFile::ReadOnly)) {
        qApp->setStyleSheet(QString::fromUtf8(styleFile.readAll()));
    } else {
        qWarning() << "Failed to load stylesheet:" << styleFile.fileName();
    }

    m_pWorkflowStore = new WorkflowStore(appConfig, this);
    m_pWorkflowStore->attachClipboard(QApplication::clipboard());
    m_pActionBus = new ActionBus(*m_pWorkflowStore, this);
    connect(m_workspaceDashboard, &WorkspaceDashboard::inboxRequested, this, [this] {
        const QString dir = m_pWorkflowStore->inboxDir();
        if (!QDir().mkpath(dir) || !QDesktopServices::openUrl(QUrl::fromLocalFile(dir))) {
            QMessageBox::warning(this, tr("Open inbox"), tr("Cannot open this folder.\n%1").arg(dir));
        }
    });

    m_pActionWorkflowHub = new QAction(this);
    m_pActionWorkflowHub->setShortcut(QKeySequence(Qt::CTRL + Qt::Key_H));
    m_pActionCommandPalette = new QAction(this);
    m_pActionCommandPalette->setShortcut(QKeySequence(Qt::CTRL + Qt::SHIFT + Qt::Key_P));
    addAction(m_pActionCommandPalette);
    retranslateDashboard();

    connect(m_pWorkflowStore, &WorkflowStore::notificationRequested,
            this, &MainWindow::handleWorkflowNotification);
    connect(m_pWorkflowStore, &WorkflowStore::runtimeModeChanged,
            this, &MainWindow::updateWorkflowIndicators);
    connect(m_pWorkflowStore, &WorkflowStore::historyChanged,
            this, &MainWindow::updateWorkflowIndicators);
    connect(m_pWorkflowStore, &WorkflowStore::suggestionsChanged,
            this, &MainWindow::updateWorkflowIndicators);
    connect(m_pWorkflowStore, &WorkflowStore::receiptsChanged,
            this, &MainWindow::updateWorkflowIndicators);
    connect(m_pActionBus, &ActionBus::notificationRequested,
            this, &MainWindow::handleWorkflowNotification);

    createMenuBar();
    loadSettings();
    initConnections();

    m_pLabelScreenName->setText(getScreenName());
    m_pLabelIpAddresses->setText(getIPAddresses());
    m_pCheckBoxEnableDragDrop->setChecked(appConfig.getEnableDragDrop());
    m_pCheckBoxGameMode->setChecked(appConfig.getGameMode());

#if defined(Q_OS_WIN)
    // ipc must always be enabled, so that we can disable command when switching to desktop mode.
    connect(&m_IpcClient, SIGNAL(readLogLine(const QString&)), this, SLOT(appendLogRaw(const QString&)));
    connect(&m_IpcClient, SIGNAL(errorMessage(const QString&)), this, SLOT(appendLogError(const QString&)));
    connect(&m_IpcClient, SIGNAL(infoMessage(const QString&)), this, SLOT(appendLogInfo(const QString&)));
    connect(&m_IpcClient, &IpcClient::serviceStopAcknowledged,
            this, &MainWindow::handleServiceStopAcknowledged);
    m_IpcClient.connectToHost();
#endif

    m_ServiceStopAckTimer.setSingleShot(true);
    connect(&m_ServiceStopAckTimer, &QTimer::timeout,
            this, &MainWindow::handleServiceStopTimeout);

    // Preserve restored geometry; only apply the compact default on first launch.
    if (!m_WindowGeometryInitialized) {
        resize(640, 560);
    }

    m_SuppressAutoConfigWarning = true;
    m_pCheckBoxAutoConfig->setChecked(appConfig.autoConfig());
    m_SuppressAutoConfigWarning = false;

    m_pComboServerList->hide();
    m_pLabelPadlock->hide();
    frame_fingerprint_details->hide();
    refreshControlState();

    updateSSLFingerprint();

    connect(toolbutton_show_fingerprint, &QToolButton::clicked, [this](bool checked)
    {
        m_fingerprint_expanded = !m_fingerprint_expanded;
        if (m_fingerprint_expanded) {
            frame_fingerprint_details->show();
            toolbutton_show_fingerprint->setArrowType(Qt::ArrowType::UpArrow);
        } else {
            frame_fingerprint_details->hide();
            toolbutton_show_fingerprint->setArrowType(Qt::ArrowType::DownArrow);
        }
    });
    m_RestartTimer.setSingleShot(true);
    connect(&m_RestartTimer, &QTimer::timeout, this, &MainWindow::startBarrier);
    m_TopologyTimer.setInterval(5000);
    connect(&m_TopologyTimer, &QTimer::timeout, this, &MainWindow::pollRuntimeTopology);
    m_TopologyTimer.start();

    const QRect availableGeometry = QApplication::desktop()->availableGeometry(this);
    resize(size().boundedTo(QSize(
        qMax(availableGeometry.width() - 80, minimumWidth()),
        qMax(availableGeometry.height() - 80, minimumHeight()))));
    updateWorkflowPeerHint();
    updateWorkflowIndicators();
    updateDashboardLayout(scrollArea->viewport()->width());
    updateControlBarMargins();
    refreshDashboardScrollArea(this);
}

MainWindow::~MainWindow()
{
    if (appConfig().processMode() == Desktop) {
        m_ExpectedRunningState = kStopped;
        stopDesktop();
    }

    saveSettings();

    delete m_pZeroconfService;
    delete m_pSslCertificate;
    delete m_pTempConfigFile;

    // LogWindow is created as a sibling of the MainWindow rather than a child
    // so that the main window can be hidden without hiding the log. because of
    // this it does not get properly cleaned up by the QObject system. also by
    // the time this destructor is called the event loop will no longer be able
    // to clean up the LogWindow so ->deleteLater() will not work
    delete m_pLogWindow;
}

void MainWindow::open()
{
    createTrayIcon();

    if (appConfig().getAutoHide() && QSystemTrayIcon::isSystemTrayAvailable()) {
        hide();
    } else {
        showControlCenter();
    }

    if (!appConfig().autoConfigPrompted()) {
        promptAutoConfig();
    }

    // A login shortcut starts the UI shell only. If this device is already
    // configured as a client, keep the actual desktop client alive as well.
    const bool configuredClient =
        barrier_type() == BarrierType::Client && !hostname().trimmed().isEmpty();
    if ((appConfig().startedBefore() && appConfig().getAutoStart()) || configuredClient) {
        m_SuppressEmptyServerWarning = true;
        startBarrier();
        m_SuppressEmptyServerWarning = false;
    }
}

void MainWindow::activateFromSecondaryInstance()
{
    showControlCenter();
}

void MainWindow::setStatus(const QString &status)
{
    m_pStatusLabel->setText(status);
    updateWorkspaceDashboard();
}

void MainWindow::createTrayIcon()
{
    m_pTrayIconMenu = new QMenu(this);

    m_pTrayIconMenu->addAction(m_pActionStartBarrier);
    m_pTrayIconMenu->addAction(m_pActionStopBarrier);
    m_pTrayIconMenu->addAction(m_pActionSettings);
    m_pTrayIconMenu->addAction(m_pActionShowLog);
    m_pTrayIconMenu->addSeparator();
    m_pTrayIconMenu->addAction(m_pActionWorkflowHub);
    m_pTrayIconMenu->addAction(m_pActionCommandPalette);
    m_pTrayIconMenu->addSeparator();

    m_pTrayIconMenu->addAction(m_pActionMinimize);
    m_pTrayIconMenu->addAction(m_pActionRestore);
    m_pTrayIconMenu->addSeparator();
    m_pTrayIconMenu->addAction(m_pActionQuit);

    m_pTrayIcon = new QSystemTrayIcon(this);
    m_pTrayIcon->setContextMenu(m_pTrayIconMenu);
    m_pTrayIcon->setToolTip("Weave");

    connect(m_pTrayIcon, SIGNAL(activated(QSystemTrayIcon::ActivationReason)),
            this, SLOT(trayActivated(QSystemTrayIcon::ActivationReason)));

    setIcon(barrierDisconnected);

    m_pTrayIcon->show();
}

void MainWindow::retranslateMenuBar()
{
    m_pMenuBarrier->setTitle(tr("&Weave"));
    m_pMenuHelp->setTitle(tr("&Help"));
}

void MainWindow::retranslateDashboard()
{
    if (m_workspaceDashboard) { m_workspaceDashboard->retranslate(); updateWorkspaceDashboard(); }
    m_pLabelHeroTitle->setText(tr("Weave"));
    m_pLabelHeroSubtitle->setText(tr("Share one keyboard, mouse, clipboard, and files across your desk."));
    m_pGroupClient->setTitle(tr("Join another computer"));
    m_pGroupServer->setTitle(tr("Share this computer"));
    m_pGroupExperience->setTitle(tr("Transfer and input"));
    m_pLabelWorkflowSectionTitle->setText(tr("Recent activity"));
    m_pLineEditHostname->setPlaceholderText(tr("Server name or IP address"));
    m_pLineEditConfigFile->setPlaceholderText(tr("Choose a .conf file"));
    m_pButtonWorkflowHub->setText(tr("Local history"));
    m_pButtonShowLog->setText(tr("Logs"));
    m_pButtonWorkflowHub->setToolTip(tr("Open clipboard history, suggestions, and local action records."));
    m_pButtonShowLog->setToolTip(tr("Open the live service log."));
    toolbutton_show_fingerprint->setToolTip(tr("Show fingerprint details"));
    toolbutton_show_fingerprint->setAccessibleName(tr("Show fingerprint details"));

    if (m_pActionWorkflowHub != NULL) {
        m_pActionWorkflowHub->setText(tr("Local &history"));
        m_pActionWorkflowHub->setToolTip(
            tr("Open clipboard history, suggestions, and local action records."));
    }
    if (m_pActionCommandPalette != NULL) {
        m_pActionCommandPalette->setText(tr("Command &Palette"));
        m_pActionCommandPalette->setToolTip(tr("Run lightweight workflow commands."));
    }
}

void MainWindow::updateDashboardLayout(int viewportWidth)
{
    // The sidebar and vertical scroll bar already consume part of the window.
    // Keep the inner settings cards inside the remaining viewport on Linux.
    const int inset = viewportWidth < 450 ? 6 : 18;
    gridLayout_dashboard->setContentsMargins(inset, 18, inset, 18);
    const bool singleColumn = viewportWidth < 760;
    if (singleColumn == m_DashboardSingleColumn) {
        return;
    }

    m_DashboardSingleColumn = singleColumn;
    QWidget* const cards[] = {
        heroCard,
        overviewCard,
        m_pGroupServer,
        m_pGroupClient,
        m_pGroupExperience,
        workflowCard,
        footerCard
    };
    for (QWidget* card : cards) {
        gridLayout_dashboard->removeWidget(card);
    }
    for (int row = 0; row < 7; ++row) {
        gridLayout_dashboard->setRowStretch(row, 0);
    }

    if (singleColumn) {
        gridLayout_dashboard->addWidget(heroCard, 0, 0, 1, 2);
        gridLayout_dashboard->addWidget(overviewCard, 1, 0, 1, 2);
        gridLayout_dashboard->addWidget(m_pGroupServer, 2, 0, 1, 2);
        gridLayout_dashboard->addWidget(m_pGroupClient, 3, 0, 1, 2);
        gridLayout_dashboard->addWidget(m_pGroupExperience, 4, 0, 1, 2);
        gridLayout_dashboard->addWidget(workflowCard, 5, 0, 1, 2);
        gridLayout_dashboard->addWidget(footerCard, 6, 0, 1, 2);
        gridLayout_dashboard->setColumnStretch(0, 1);
        gridLayout_dashboard->setColumnStretch(1, 0);
    }
    else {
        gridLayout_dashboard->addWidget(heroCard, 0, 0);
        gridLayout_dashboard->addWidget(overviewCard, 0, 1);
        gridLayout_dashboard->addWidget(m_pGroupServer, 1, 0);
        gridLayout_dashboard->addWidget(m_pGroupClient, 1, 1);
        gridLayout_dashboard->addWidget(m_pGroupExperience, 2, 0);
        gridLayout_dashboard->addWidget(workflowCard, 2, 1);
        gridLayout_dashboard->addWidget(footerCard, 3, 0, 1, 2);
        gridLayout_dashboard->setColumnStretch(0, 1);
        gridLayout_dashboard->setColumnStretch(1, 1);
    }

    refreshDashboardScrollArea(this);
}

void MainWindow::updateControlBarMargins()
{
    auto* controlBar = findChild<QFrame*>(QStringLiteral("fixedControlBar"));
    if (controlBar == nullptr || controlBar->layout() == nullptr) {
        return;
    }

    const int centeredInset = qMax(0, (controlBar->width() - 1040) / 2);
    auto* layout = qobject_cast<QVBoxLayout*>(controlBar->layout());
    if (controlBar->width() < 450 && horizontalLayout->indexOf(m_pStatusLabel) >= 0) {
        horizontalLayout->removeWidget(m_pStatusLabel);
        layout->insertWidget(0, m_pStatusLabel);
    } else if (controlBar->width() >= 450 && layout->indexOf(m_pStatusLabel) >= 0) {
        layout->removeWidget(m_pStatusLabel);
        horizontalLayout->insertWidget(1, m_pStatusLabel);
    }
    controlBar->layout()->setContentsMargins(
        centeredInset + 18, 10, centeredInset + 18, 10);
}

void MainWindow::createMenuBar()
{
    m_pMenuBar = new QMenuBar(this);
    m_pMenuBarrier = new QMenu("", m_pMenuBar);
    m_pMenuHelp = new QMenu("", m_pMenuBar);
    retranslateMenuBar();

    m_pMenuBar->addAction(m_pMenuBarrier->menuAction());
    m_pMenuBar->addAction(m_pMenuHelp->menuAction());

    m_pMenuBarrier->addAction(m_pActionShowLog);
    m_pMenuBarrier->addAction(m_pActionWorkflowHub);
    m_pMenuBarrier->addAction(m_pActionCommandPalette);
    m_pMenuBarrier->addSeparator();
    m_pMenuBarrier->addAction(m_pActionSettings);
    m_pMenuBarrier->addAction(m_pActionMinimize);
    m_pMenuBarrier->addSeparator();
    m_pMenuBarrier->addAction(m_pActionSave);
    m_pMenuBarrier->addSeparator();
    m_pMenuBarrier->addAction(m_pActionQuit);
    m_pMenuHelp->addAction(m_pActionAbout);

    setMenuBar(m_pMenuBar);
}

void MainWindow::loadSettings()
{
    // the next two must come BEFORE loading groupServerChecked and groupClientChecked or
    // disabling and/or enabling the right widgets won't automatically work
    m_pRadioExternalConfig->setChecked(settings().value("useExternalConfig", false).toBool());
    m_pRadioInternalConfig->setChecked(settings().value("useInternalConfig", true).toBool());

    m_pGroupServer->setChecked(settings().value("groupServerChecked", false).toBool());
    m_pLineEditConfigFile->setText(settings().value("configFile", QDir::homePath() + "/" + barrierConfigName).toString());
    m_pGroupClient->setChecked(settings().value("groupClientChecked", true).toBool());
    m_pLineEditHostname->setText(settings().value("serverHostname").toString());
    const QByteArray geometry = settings().value("mainWindowGeometry").toByteArray();
    if (!geometry.isEmpty()) {
        m_WindowGeometryInitialized = restoreGeometry(geometry);
    }
}

void MainWindow::initConnections()
{
    connect(m_pActionMinimize, SIGNAL(triggered()), this, SLOT(hide()));
    connect(m_pActionRestore, &QAction::triggered, this, &MainWindow::showControlCenter);
    connect(m_pButtonSettings, SIGNAL(clicked()), this, SLOT(on_m_pActionSettings_triggered()));
    connect(m_pActionStartBarrier, SIGNAL(triggered()), this, SLOT(startBarrier()));
    connect(m_pActionStopBarrier, SIGNAL(triggered()), this, SLOT(stopBarrier()));
    connect(m_pActionShowLog, SIGNAL(triggered()), this, SLOT(showLogWindow()));
    connect(m_pActionWorkflowHub, SIGNAL(triggered()), this, SLOT(showWorkflowHub()));
    connect(m_pActionCommandPalette, SIGNAL(triggered()), this, SLOT(showCommandPalette()));
    connect(m_pActionQuit, &QAction::triggered, this, &MainWindow::quitApplication);
    connect(m_pButtonWorkflowHub, &QPushButton::clicked, this, &MainWindow::showWorkflowHub);
    connect(m_pButtonShowLog, &QPushButton::clicked, this, &MainWindow::showLogWindow);
    connect(m_pListRecentReceipts, &QListWidget::itemActivated, this, &MainWindow::showWorkflowHub);
}

void MainWindow::saveSettings()
{
    // program settings
    settings().setValue("groupServerChecked", m_pGroupServer->isChecked());
    settings().setValue("useExternalConfig", m_pRadioExternalConfig->isChecked());
    settings().setValue("configFile", m_pLineEditConfigFile->text());
    settings().setValue("useInternalConfig", m_pRadioInternalConfig->isChecked());
    settings().setValue("groupClientChecked", m_pGroupClient->isChecked());
    settings().setValue("serverHostname", m_pLineEditHostname->text());
    settings().setValue("mainWindowGeometry", saveGeometry());
    appConfig().setEnableDragDrop(m_pCheckBoxEnableDragDrop->isChecked());
    appConfig().setGameMode(m_pCheckBoxGameMode->isChecked());
    appConfig().saveSettings();

    settings().sync();
}

void MainWindow::setIcon(qBarrierState state)
{
    if (m_pTrayIcon) {
        // Use bundled Weave assets directly so the tray never falls back
        // to a stale system-installed Barrier icon from the theme cache.
        QIcon icon(QString::fromUtf8(barrierIconFiles[state]));
#if defined(Q_OS_MAC)
        icon.setIsMask(true);
#endif
        m_pTrayIcon->setIcon(icon);
    }
}

void MainWindow::trayActivated(QSystemTrayIcon::ActivationReason reason)
{
    if (reason == QSystemTrayIcon::DoubleClick)
    {
        if (isVisible())
        {
            hide();
        }
        else
        {
            showControlCenter();
        }
    }
}

void MainWindow::showControlCenter()
{
    setWindowState(windowState() & ~Qt::WindowMinimized);
    showNormal();
    refreshDashboardScrollArea(this);

    if (!m_WindowGeometryInitialized) {
        const QRect availableGeometry = QApplication::desktop()->availableGeometry(this);
        const QSize preferredSize(760, 680);
        const QSize maxSize(
            qMax(availableGeometry.width() - 80, minimumWidth()),
            qMax(availableGeometry.height() - 80, minimumHeight()));
        const QSize targetSize = preferredSize.boundedTo(maxSize).expandedTo(minimumSize());
        resize(targetSize);
        move(availableGeometry.center() - rect().center());
        m_WindowGeometryInitialized = true;
    }

    raise();
    activateWindow();
}

void MainWindow::logOutput()
{
    if (m_pBarrier)
    {
        consumeLogChunk(QString::fromLocal8Bit(m_pBarrier->readAllStandardOutput()),
                        &m_PendingStdOutLog, false);
    }
}

void MainWindow::logError()
{
    if (m_pBarrier)
    {
        consumeLogChunk(QString::fromLocal8Bit(m_pBarrier->readAllStandardError()),
                        &m_PendingStdErrLog, false);
    }
}

void MainWindow::appendLogInfo(const QString& text)
{
    if (appConfig().logLevel() >= 3) {
        m_pLogWindow->appendInfo(text);
    }
}

void MainWindow::appendLogDebug(const QString& text) {
    if (appConfig().logLevel() >= 4) {
        m_pLogWindow->appendDebug(text);
    }
}

void MainWindow::appendLogError(const QString& text)
{
    m_pLogWindow->appendError(text);
}

void MainWindow::appendLogRaw(const QString& text)
{
    QString buffer;
    consumeLogChunk(text, &buffer, true);
}

void MainWindow::updateFromLogLine(const QString &line)
{
    if (barrierProcess() && m_ExpectedRunningState == kStarted) {
        if (line == QLatin1String("weave clipboard focus 1") ||
            line == QLatin1String("weave clipboard focus 0")) {
            m_clipboardFollowFocus = line.endsWith(QLatin1Char('1'));
            updateWorkspaceDashboard();
            return;
        }
        if (line == QLatin1String("weave clipboard read stalled") ||
            line == QLatin1String("weave clipboard read resumed")) {
            m_clipboardReadStalled = line.endsWith(QLatin1String("stalled")) &&
                m_effectiveClipboard != 0 && !m_clientRetrying;
            updateWorkspaceDashboard();
            return;
        }
        static const QRegularExpression policy(
            QStringLiteral("^weave clipboard (client|server) ([01])(?: ([0-9]{1,5}))?$"));
        const auto match = policy.match(line);
        if (match.hasMatch()) {
            const bool client = match.captured(1) == "client";
            if (client == (barrierProcess()->program() == appPath(appConfig().barriercName()))) {
                m_effectiveClipboard = match.captured(2).toInt();
                if (!m_effectiveClipboard) m_clipboardReadStalled = false;
                m_excludedDevices = client ? 0 : match.captured(3).toInt();
                updateWorkspaceDashboard();
            }
            return;
        }
    }
    // TODO: this code makes Andrew cry
    checkConnected(line);
    checkFingerprint(line);
    if (m_pWorkflowStore) {
        m_pWorkflowStore->recordLogLine(line);
    }
}

void MainWindow::processLogLine(const QString& line)
{
    if (line.isEmpty()) {
        return;
    }

    m_pLogWindow->appendRaw(line);
    updateFromLogLine(line);
}

void MainWindow::consumeLogChunk(const QString& text, QString* pendingBuffer, bool flushPartialLine)
{
    if (pendingBuffer == nullptr || text.isEmpty()) {
        if (flushPartialLine && pendingBuffer != nullptr && !pendingBuffer->isEmpty()) {
            processLogLine(*pendingBuffer);
            pendingBuffer->clear();
        }
        return;
    }

    pendingBuffer->append(text);
    pendingBuffer->replace("\r\n", "\n");
    pendingBuffer->replace('\r', '\n');

    int newlineIndex = pendingBuffer->indexOf('\n');
    while (newlineIndex != -1) {
        const QString line = pendingBuffer->left(newlineIndex);
        pendingBuffer->remove(0, newlineIndex + 1);
        processLogLine(line);
        newlineIndex = pendingBuffer->indexOf('\n');
    }

    if (flushPartialLine && !pendingBuffer->isEmpty()) {
        processLogLine(*pendingBuffer);
        pendingBuffer->clear();
    }
}

void MainWindow::flushPendingProcessLogs()
{
    consumeLogChunk(QString(), &m_PendingStdOutLog, true);
    consumeLogChunk(QString(), &m_PendingStdErrLog, true);
}

void MainWindow::checkConnected(const QString& line)
{
    // TODO: implement ipc connection state messages to replace this hack.
    if (appConfig().processMode() == Desktop &&
        (m_ExpectedRunningState != kStarted || !m_waitingAddress.isEmpty())) {
        return;
    }
    // A desktop client retries inside the existing process. Its presence alone
    // is not evidence of an active session. Do not spawn a second client.
    if ((line.endsWith("NOTE: disconnected from server") ||
         line.contains("WARNING: failed to connect to server: ")) &&
        appConfig().processMode() == Desktop && barrierProcess() &&
        barrierProcess()->program() == appPath(appConfig().barriercName())) {
        if (!m_clientRetrying) {
            m_clientRetrying = true;
            m_clipboardReadStalled = false;
            m_clipboardFollowFocus = false;
            m_effectiveClipboard = -1;
            setBarrierState(barrierConnecting);
            setStatus(tr("Server unavailable. Retrying automatically."));
        }
        return;
    }
    if (line.contains("started server") ||
        line.trimmed() == QStringLiteral("connected to server") ||
        line.endsWith(": connected to server") ||
        line.contains("server status: active"))
    {
        m_clientRetrying = false;
        setBarrierState(barrierConnected);
        updateWorkflowPeerHint();
        resetRestartBackoff();

        if (!appConfig().startedBefore()) {
            if (m_pTrayIcon && m_pTrayIcon->isVisible()) {
                if (appConfig().getShowTrayNotifications()) {
                    m_pTrayIcon->showMessage(
                        tr("Weave"),
                        tr("Weave is connected and will keep running in the background."),
                        QSystemTrayIcon::Information,
                        2500);
                }
            }
            appConfig().setStartedBefore(true);
            appConfig().saveSettings();
        }
    }
}

void MainWindow::checkFingerprint(const QString& line)
{
    static const QRegularExpression kFingerprintRegex(
        QStringLiteral(".*peer fingerprint \\(SHA1\\): ([A-F0-9:]+) \\(SHA256\\): ([A-F0-9:]+)"));

    if (!line.contains(QStringLiteral("peer fingerprint"))) {
        return;
    }

    const QRegularExpressionMatch match = kFingerprintRegex.match(line);
    if (!match.hasMatch()) {
        return;
    }

    barrier::FingerprintData fingerprint_sha1 = {
        barrier::fingerprint_type_to_string(barrier::FingerprintType::SHA1),
        barrier::string::from_hex(match.captured(1).toStdString())
    };

    barrier::FingerprintData fingerprint_sha256 = {
        barrier::fingerprint_type_to_string(barrier::FingerprintType::SHA256),
        barrier::string::from_hex(match.captured(2).toStdString())
    };

    bool is_client = barrier_type() == BarrierType::Client;

    auto db_path = is_client
            ? barrier::DataDirectories::trusted_servers_ssl_fingerprints_path()
            : barrier::DataDirectories::trusted_clients_ssl_fingerprints_path();

    auto db_dir = db_path.parent_path();
    if (!barrier::fs::exists(db_dir)) {
        barrier::fs::create_directories(db_dir);
    }

    // We compare only SHA256 fingerprints, but show both SHA1 and SHA256 so that the users can
    // still verify fingerprints on old Barrier servers. This way the only time when we are exposed
    // to SHA1 vulnerabilities is when the user is reconnecting again.
    barrier::FingerprintDatabase db;
    db.read(db_path);
    if (db.is_trusted(fingerprint_sha256)) {
        return;
    }

    static bool messageBoxAlreadyShown = false;

    if (!messageBoxAlreadyShown) {
        if (is_client) {
            stopBarrier();
        }

        messageBoxAlreadyShown = true;
        FingerprintAcceptDialog dialog{this, barrier_type(), fingerprint_sha1, fingerprint_sha256};
        if (dialog.exec() == QDialog::Accepted) {
            // restart core process after trusting fingerprint.
            db.add_trusted(fingerprint_sha256);
            db.write(db_path);
            if (is_client) {
                startBarrier();
            }
        }

        messageBoxAlreadyShown = false;
    }
}

void MainWindow::restartBarrier()
{
    stopBarrier();
    startBarrier();
}

void MainWindow::proofreadInfo()
{
    int oldState = m_BarrierState;
    m_BarrierState = barrierDisconnected;
    setBarrierState((qBarrierState)oldState);
}

void MainWindow::startBarrier()
{
    if (m_ExplicitServiceQuitPending) {
        appendLogInfo(
            "start ignored while the background service is stopping");
        return;
    }

    bool desktopMode = appConfig().processMode() == Desktop;
    bool serviceMode = appConfig().processMode() == Service;

    m_RestartTimer.stop();

    const QString expectedApp = appPath(barrier_type() == BarrierType::Client
        ? appConfig().barriercName()
        : appConfig().barriersName());
    if (desktopMode && barrierProcess() != nullptr) {
        if (barrierProcess()->state() == QProcess::Starting ||
            barrierProcess()->state() == QProcess::Running) {
            appendLogDebug("start requested while process is already active");
            return;
        }

        delete barrierProcess();
        setBarrierProcess(NULL);
    }

    // A VPN or other interface can come up well after desktop login. Keep the
    // user's exact bind restriction and poll without launching an input helper.
    // Reuse the single-shot restart timer so Pause cancels both kinds of retry.
    const QString bindAddress = appConfig().networkInterface();
    if (desktopMode && barrier_type() == BarrierType::Server && !bindAddress.isEmpty() &&
        WindowLifecyclePolicy::waitForLocalAddress(bindAddress, QNetworkInterface::allAddresses())) {
        if (m_waitingAddress != bindAddress) {
            m_waitingAddress = bindAddress;
            m_ExpectedRunningState = kStarted;
            clearRuntimeTopology();
            setBarrierState(barrierConnecting);
            const auto status = tr("Waiting for local address %1. Sharing will start automatically.").arg(bindAddress);
            appendLogInfo(status);
            setStatus(status);
        }
        m_RestartTimer.start(kAddressCheckMs);
        return;
    }
    if (!m_waitingAddress.isEmpty()) {
        resetRestartBackoff();
        setStatus(tr("Weave is starting."));
    }
    if (desktopMode) {
        terminateDuplicateDesktopProcesses(expectedApp);
    }

    appendLogDebug("starting process");
    clearRuntimeTopology();
    m_topologyReadsAllowed = true;
    m_ExpectedRunningState = kStarted;
    setBarrierState(barrierConnecting);
    m_PendingStdOutLog.clear();
    m_PendingStdErrLog.clear();

    QString app;
    QStringList args;
    QString configForLog;

    args << "-f" << "--no-tray" << "--debug" << appConfig().logLevelText();


    args << "--name" << getScreenName();

    if (desktopMode)
    {
        setBarrierProcess(new QProcess(this));
    }
    else
    {
        // tell client/server to talk to daemon through ipc.
        args << "--ipc";

#if defined(Q_OS_WIN)
        // As-needed elevation must relaunch on a secure desktop. An always-
        // elevated client can switch its input thread without dropping TCP.
        if (appConfig().elevateMode() == ElevateAsNeeded) {
            args << "--stop-on-desk-switch";
        }
#endif
    }

    if (appConfig().getEnableDragDrop()) {
        args << "--enable-drag-drop";
        const QString dropDir = QDir::toNativeSeparators(appConfig().workflowInboxDir());
        if (!dropDir.isEmpty()) {
            QDir().mkpath(dropDir);
            args << "--drop-dir" << dropDir;
        }
    }

    if (!m_AppConfig->getCryptoEnabled()) {
        args << "--disable-crypto";
    }

#if defined(Q_OS_WIN)
    // QProcess passes arguments without shell parsing, so do not embed quotes.
    const QString profileDirectory =
        QString::fromStdString(barrier::DataDirectories::profile().u8string());
    if (!ServerLaunchProfile::appendProfileDirectoryArgument(
            args, serviceMode, profileDirectory)) {
        appendLogError("The Weave profile directory is unavailable.");
        if (desktopMode) {
            stopBarrier();
        }
        else {
            m_ExpectedRunningState = kStopped;
            resetRestartBackoff();
            setBarrierState(barrierDisconnected);
        }
        return;
    }
#endif

    if ((barrier_type() == BarrierType::Client && !clientArgs(args, app))
        || (barrier_type() == BarrierType::Server &&
            !serverArgs(args, app, configForLog)))
    {
        if (desktopMode) {
            stopBarrier();
        }
        else {
            // Do not alter a running service when launch preparation failed.
            m_ExpectedRunningState = kStopped;
            resetRestartBackoff();
            setBarrierState(barrierDisconnected);
        }
        return;
    }

    if (desktopMode)
    {
        connect(barrierProcess(), SIGNAL(finished(int, QProcess::ExitStatus)), this, SLOT(barrierFinished(int, QProcess::ExitStatus)));
        connect(barrierProcess(), SIGNAL(readyReadStandardOutput()), this, SLOT(logOutput()));
        connect(barrierProcess(), SIGNAL(readyReadStandardError()), this, SLOT(logError()));
    }

    m_pLogWindow->startNewInstance();

    appendLogInfo("starting " + QString(barrier_type() == BarrierType::Server ? "server" : "client"));

    appendLogDebug(QString("command: %1 %2").arg(app, args.join(" ")));

    if (!configForLog.isEmpty()) {
        appendLogInfo("config file: " + configForLog);
    }
    appendLogInfo("log level: " + appConfig().logLevelText());

    if (appConfig().logToFile())
        appendLogInfo("log file: " + appConfig().logFilename());

    if (desktopMode)
    {
        const auto launchFallback = configuredTopologyFallback();
        const int launchClipboard = barrier_type() == BarrierType::Server && !m_pRadioExternalConfig->isChecked()
            ? (serverConfig().clipboardSharing() ? 1 : 0) : -1;
        barrierProcess()->start(app, args);
        if (!barrierProcess()->waitForStarted())
        {
            show();
            QMessageBox::warning(this, tr("Program can not be started"), QString(tr("The executable<br><br>%1<br><br>could not be successfully started, although it does exist. Please check if you have sufficient permissions to run this program.").arg(app)));
            m_ExpectedRunningState = kStopped;
            clearRuntimeTopology();
            resetRestartBackoff();
            delete barrierProcess();
            setBarrierProcess(NULL);
            setBarrierState(barrierDisconnected);
            return;
        }

        // The expected process comes only from this QProcess launch. Query its
        // kernel birth/owner/session now, before any later snapshot lookup.
        weave::topology::processIdentity(static_cast<std::uint64_t>(barrierProcess()->processId()),
                                         m_expectedTopologyProcess);
        m_launchTopologyFallback = launchFallback;
        m_hasLaunchTopologyFallback = true;
        m_launchClipboardSharing = launchClipboard;
        pollRuntimeTopology();

        m_ProcessLifetime.restart();
        QTimer::singleShot(2000, this, [this, expectedApp]() {
            terminateDuplicateDesktopProcesses(expectedApp);
        });
    }

    if (serviceMode)
    {
        QString command = CommandLine::assembleCommand(app, args);
        m_IpcClient.sendCommand(command, appConfig().elevateMode());
    }
}

bool MainWindow::clientArgs(QStringList& args, QString& app)
{
    app = appPath(appConfig().barriercName());

    if (!QFile::exists(app))
    {
        show();
        QMessageBox::warning(this, tr("Weave client not found"),
                             tr("The executable for the Weave client does not exist."));
        return false;
    }

    if (appConfig().logToFile())
    {
        appConfig().persistLogDir();
        args << "--log" << appConfig().logFilenameCmd();
    }

    // check auto config first, if it is disabled or no server detected,
    // use line edit host name if it is not empty
    if (m_pCheckBoxAutoConfig->isChecked()) {
        if (m_pComboServerList->count() != 0) {
            QString serverIp = m_pComboServerList->currentText();
            args << QString("%1:%2").arg(serverIp, QString::number(appConfig().port()));
            return true;
        }
    } else if (m_pLineEditHostname->text().isEmpty()) {
        if (!m_SuppressEmptyServerWarning) {
            showControlCenter();
            QMessageBox::warning(this, tr("Hostname is empty"),
                             tr("Please fill in a hostname for the Weave client to connect to."));
        }
        return false;
    }

    args << QString("%1:%2").arg(m_pLineEditHostname->text(), QString::number(appConfig().port()));

    return true;
}

QString MainWindow::configFilename()
{
    QString filename;
    if (m_pRadioInternalConfig->isChecked())
    {
        delete m_pTempConfigFile;
        m_pTempConfigFile = new QTemporaryFile();
        if (!m_pTempConfigFile->open())
        {
            QMessageBox::critical(this, tr("Cannot write configuration file"), tr("The temporary configuration file required to start Weave can not be written."));
            delete m_pTempConfigFile;
            m_pTempConfigFile = NULL;
            return "";
        }

        serverConfig().save(*m_pTempConfigFile);
        filename = m_pTempConfigFile->fileName();

        if (!m_pTempConfigFile->flush()) {
            QMessageBox::critical(this, tr("Cannot write configuration file"),
                                  tr("The temporary configuration file required to start Weave can not be written."));
            delete m_pTempConfigFile;
            m_pTempConfigFile = NULL;
            return "";
        }
        m_pTempConfigFile->close();
    }
    else
    {
        if (!QFile::exists(m_pLineEditConfigFile->text()))
        {
            if (QMessageBox::warning(this, tr("Configuration filename invalid"),
                tr("You have not filled in a valid configuration file for the Weave server. "
                        "Do you want to browse for the configuration file now?"), QMessageBox::Yes | QMessageBox::No) != QMessageBox::Yes
                    || !on_m_pButtonBrowseConfigFile_clicked())
                return "";
        }

        filename = m_pLineEditConfigFile->text();
    }
    return filename;
}

BarrierType MainWindow::barrier_type() const
{
    return m_pGroupClient->isChecked() ? BarrierType::Client : BarrierType::Server;
}

QString MainWindow::address()
{
    QString address = appConfig().networkInterface();
    if (!address.isEmpty())
        address = "[" + address + "]";
    return address + ":" + QString::number(appConfig().port());
}

QString MainWindow::appPath(const QString& name)
{
    return appConfig().barrierProgramDir() + name;
}

bool MainWindow::serverArgs(QStringList& args, QString& app, QString& configForLog)
{
    app = appPath(appConfig().barriersName());

    if (!QFile::exists(app))
    {
        QMessageBox::warning(this, tr("Weave server not found"),
                             tr("The executable for the Weave server does not exist."));
        return false;
    }

    if (appConfig().logToFile())
    {
        appConfig().persistLogDir();

        args << "--log" << appConfig().logFilenameCmd();
    }

    if (!appConfig().getRequireClientCertificate()) {
        args << "--disable-client-cert-checking";
    }
    if (appConfig().getGameMode()) {
        args << "--game-mode";
    }
    if (appConfig().getLowLatencyMode()) {
        args << "--low-latency-mode";
    }
    if (appConfig().getNestedRemoteMode()) {
        args << "--nested-remote-mode";
    }

    bool usesCanonicalServiceConfig = false;
#if defined(Q_OS_WIN)
    usesCanonicalServiceConfig = appConfig().processMode() == Service;
    if (usesCanonicalServiceConfig && !persistServiceServerConfig(configForLog)) {
        return false;
    }
#endif

    if (!usesCanonicalServiceConfig) {
        configForLog = configFilename();
    }
    if (!ServerLaunchProfile::appendServerConfigArgument(
            args, usesCanonicalServiceConfig, configForLog)) {
        return false;
    }

    args << "--address" << address();

    return true;
}

#if defined(Q_OS_WIN)
bool MainWindow::persistServiceServerConfig(QString& configForLog)
{
    const QString profileDirectory =
        QString::fromStdString(barrier::DataDirectories::profile().u8string());
    if (profileDirectory.isEmpty()) {
        QMessageBox::critical(this, tr("Cannot write configuration file"),
                              tr("The user profile directory required by the Weave service is unavailable."));
        return false;
    }

    const QString destination = ServerLaunchProfile::canonicalConfigPath(
        profileDirectory, QString::fromLatin1(kWindowsUserConfigName));
    ServerLaunchProfile::PersistResult result;

    if (m_pRadioInternalConfig->isChecked()) {
        QByteArray contents;
        QBuffer buffer(&contents);
        if (!buffer.open(QIODevice::WriteOnly | QIODevice::Text)) {
            QMessageBox::critical(this, tr("Cannot write configuration file"),
                                  tr("The internal Weave configuration could not be serialized."));
            return false;
        }

        QTextStream output(&buffer);
        output << serverConfig();
        output.flush();
        if (output.status() != QTextStream::Ok) {
            QMessageBox::critical(this, tr("Cannot write configuration file"),
                                  tr("The internal Weave configuration could not be serialized."));
            return false;
        }
        result = ServerLaunchProfile::persistContents(contents, destination);
    }
    else {
        const QString source = configFilename();
        if (source.isEmpty()) {
            return false;
        }
        result = ServerLaunchProfile::persistExternal(source, destination);
    }

    if (!result.ok) {
        QMessageBox::critical(this, tr("Cannot write configuration file"), result.error);
        return false;
    }

    configForLog = destination;
    return true;
}
#endif

void MainWindow::stopBarrier()
{
    appendLogDebug("stopping process");
    m_topologyReadsAllowed = false;
    clearRuntimeTopology();

    m_ExpectedRunningState = kStopped;
    resetRestartBackoff();
    setBarrierState(barrierDisconnected);
    qApp->processEvents(QEventLoop::ExcludeUserInputEvents);

    if (appConfig().processMode() == Service)
    {
        stopService();
    }
    else if (appConfig().processMode() == Desktop)
    {
        stopDesktop();
    }

    delete m_pTempConfigFile;
    m_pTempConfigFile = NULL;

    // reset so that new connects cause auto-hide.
    m_AlreadyHidden = false;
}

void MainWindow::stopService()
{
    if (m_ExplicitServiceQuitPending) {
        return;
    }
    // send empty command to stop service from launching anything.
    m_IpcClient.sendCommand("", appConfig().elevateMode());
}

void MainWindow::stopDesktop()
{
    QMutexLocker locker(&m_StopDesktopMutex);
    clearRuntimeTopology();
    QProcess* process = barrierProcess();
    if (process == nullptr) {
        return;
    }

    appendLogInfo("stopping Weave desktop process");

    if (process->isOpen()) {
        // try to shutdown child gracefully
        process->write(&ShutdownCh, 1);
        process->waitForFinished(1500);
        if (process->state() != QProcess::NotRunning) {
            appendLogInfo("desktop process did not stop gracefully; terminating it");
            process->terminate();
            process->waitForFinished(2000);
        }
        if (process->state() != QProcess::NotRunning) {
            appendLogInfo("desktop process did not terminate; killing it");
            process->kill();
            process->waitForFinished(2000);
        }
    }

    flushPendingProcessLogs();
    process->close();
    delete process;
    if (process == barrierProcess()) {
        setBarrierProcess(NULL);
    }
}

void MainWindow::barrierFinished(int exitCode, QProcess::ExitStatus)
{
    if (sender() == barrierProcess()) clearRuntimeTopology();
    flushPendingProcessLogs();
    m_clientRetrying = false;

    if (exitCode == 0) {
        appendLogInfo(QString("process exited normally"));
    }
    else {
        appendLogError(QString("process exited with error code: %1").arg(exitCode));
    }

    QProcess* finishedProcess = qobject_cast<QProcess*>(sender());
    if (finishedProcess != nullptr) {
        finishedProcess->deleteLater();
        if (finishedProcess == barrierProcess()) {
            setBarrierProcess(NULL);
        }
    }

    if (m_ProcessLifetime.isValid() && m_ProcessLifetime.elapsed() >= kRestartStabilityWindowMs) {
        resetRestartBackoff();
    }

    if (WindowLifecyclePolicy::shouldRestartCore(m_ExpectedRunningState == kStarted, exitCode)) {
        setBarrierState(barrierConnecting);
        scheduleAutoRestart();
    }
    else {
        resetRestartBackoff();
        const bool permanentFailure = m_ExpectedRunningState == kStarted;
        m_ExpectedRunningState = kStopped;
        setBarrierState(barrierDisconnected);
        if (permanentFailure && exitCode == kExitInputUnavailable) {
            appendLogError("Native input became unavailable. Automatic restart stopped to preserve local control; check input permissions, then press Start.");
            setStatus(tr("Input unavailable. Sharing stopped to protect local control. Check input permissions, then press Start."));
        }
        else if (permanentFailure) {
            appendLogError("Peer protocol versions are incompatible. Automatic restart stopped; install compatible Weave versions, then press Start.");
            setStatus(tr("Incompatible peer version. Update Weave on both computers, then press Start."));
        }
    }
}

void MainWindow::setBarrierState(qBarrierState state)
{
    if (barrierState() == state)
        return;

    QString visualState = QStringLiteral("disconnected");

    if (state == barrierConnected || state == barrierConnecting)
    {
        disconnect (m_pButtonToggleStart, SIGNAL(clicked()), m_pActionStartBarrier, SLOT(trigger()));
        connect (m_pButtonToggleStart, SIGNAL(clicked()), m_pActionStopBarrier, SLOT(trigger()), Qt::UniqueConnection);
        m_pButtonToggleStart->setText(tr("&Stop"));
        m_pButtonToggleStart->setProperty("state", QStringLiteral("stop"));
        m_pButtonReload->setEnabled(true);
    }
    else if (state == barrierDisconnected)
    {
        disconnect (m_pButtonToggleStart, SIGNAL(clicked()), m_pActionStopBarrier, SLOT(trigger()));
        connect (m_pButtonToggleStart, SIGNAL(clicked()), m_pActionStartBarrier, SLOT(trigger()), Qt::UniqueConnection);
        m_pButtonToggleStart->setText(tr("&Start"));
        m_pButtonToggleStart->setProperty("state", QStringLiteral("start"));
        m_pButtonReload->setEnabled(false);
    }

    const bool activeOrStarting =
        state == barrierConnected || state == barrierConnecting || state == barrierTransfering;

    m_pActionStartBarrier->setEnabled(
        !m_ExplicitServiceQuitPending && !activeOrStarting);
    m_pActionStopBarrier->setEnabled(
        !m_ExplicitServiceQuitPending && activeOrStarting);

    switch (state)
    {
    case barrierConnected: {
        visualState = QStringLiteral("connected");
        if (m_AppConfig->getCryptoEnabled()) {
            m_pLabelPadlock->show();
        }
        else {
            m_pLabelPadlock->hide();
        }

        setStatus(tr("Weave is running."));

        break;
    }
    case barrierConnecting:
        visualState = QStringLiteral("connecting");
        m_pLabelPadlock->hide();
        setStatus(tr("Weave is starting."));
        break;
    case barrierDisconnected:
        visualState = QStringLiteral("disconnected");
        m_pLabelPadlock->hide();
        setStatus(tr("Weave is not running."));
        break;
    case barrierTransfering:
        visualState = QStringLiteral("transfering");
        setStatus(tr("Transferring data..."));
        break;
    }

    m_pStatusLabel->setProperty("state", visualState);
    repolishWidget(m_pStatusLabel);
    repolishWidget(m_pButtonToggleStart);

    setIcon(state);

    m_BarrierState = state;
    updateWorkflowPeerHint();
    updateWorkflowIndicators();
}

void MainWindow::resetRestartBackoff()
{
    m_RestartTimer.stop();
    m_waitingAddress.clear();
    m_clientRetrying = false;
    m_UnexpectedExitCount = 0;
}

void MainWindow::scheduleAutoRestart()
{
    ++m_UnexpectedExitCount;
    const int exponent = std::min(m_UnexpectedExitCount - 1, 4);
    const int delayMs = std::min(kRestartBaseDelayMs << exponent, kRestartMaxDelayMs);
    const int delaySeconds = (delayMs + 999) / 1000;

    appendLogInfo(QString("detected process not running, auto restarting in %1 second(s)")
                  .arg(delaySeconds));
    setStatus(tr("Weave stopped unexpectedly. Retrying in %1 second(s).")
              .arg(delaySeconds));
    m_RestartTimer.start(delayMs);
}

void MainWindow::quitApplication()
{
    const bool serviceMode = appConfig().processMode() == Service;
    if (m_ExplicitServiceQuitPending) {
        showControlCenter();
        return;
    }

    if (!serviceMode) {
        m_AllowApplicationQuit = true;
        stopBarrier();
        qApp->quit();
        return;
    }

    m_ExplicitServiceQuitPending = true;
    m_AllowApplicationQuit = false;
    // Explicit Quit owns the data-plane lifecycle. Ordinary window close and
    // minimize continue through closeEvent() and deliberately keep it alive.
    stopBarrier();
    m_PendingServiceStopRequestId = m_IpcClient.requestServiceStop();
    if (m_PendingServiceStopRequestId == 0) {
        m_ExplicitServiceQuitPending = false;
        appendLogError(
            "service stop request was not delivered; keeping the GUI open");
        QMessageBox::warning(
            this,
            tr("Unable to stop Weave"),
            tr("The Weave background service could not be reached. "
               "The interface will remain open so the stop command can be retried."));
        return;
    }

    m_pActionQuit->setEnabled(false);
    m_pActionStartBarrier->setEnabled(false);
    m_pActionStopBarrier->setEnabled(false);
    setStatus(tr("Stopping the Weave background service..."));
    m_ServiceStopAckTimer.start(kServiceStopAckTimeoutMs);
}

void MainWindow::handleServiceStopAcknowledged(
    quint64 requestId, quint64 commandGeneration)
{
    const bool matchesPendingRequest = m_ExplicitServiceQuitPending &&
        requestId != 0 && requestId == m_PendingServiceStopRequestId;
    if (!WindowLifecyclePolicy::canCompleteExplicitQuit(
            true, matchesPendingRequest)) {
        return;
    }

    appendLogInfo(QString(
        "service confirmed stopped request=%1 generation=%2")
        .arg(requestId).arg(commandGeneration));
    m_ServiceStopAckTimer.stop();
    m_ExplicitServiceQuitPending = false;
    m_PendingServiceStopRequestId = 0;
    m_AllowApplicationQuit = true;
    qApp->quit();
}

void MainWindow::handleServiceStopTimeout()
{
    if (!m_ExplicitServiceQuitPending) {
        return;
    }

    const quint64 requestId = m_PendingServiceStopRequestId;
    m_IpcClient.abandonServiceStopRequest(requestId);
    m_ExplicitServiceQuitPending = false;
    m_PendingServiceStopRequestId = 0;
    m_AllowApplicationQuit = false;
    m_pActionQuit->setEnabled(true);
    const bool activeOrStarting =
        barrierState() == barrierConnected ||
        barrierState() == barrierConnecting ||
        barrierState() == barrierTransfering;
    m_pActionStartBarrier->setEnabled(!activeOrStarting);
    m_pActionStopBarrier->setEnabled(activeOrStarting);
    appendLogError(QString(
        "service did not confirm stopped request=%1 before timeout")
        .arg(requestId));
    showControlCenter();
    QMessageBox::warning(
        this,
        tr("Unable to stop Weave"),
        tr("The Weave background process did not confirm that it stopped. "
           "The interface will remain open so the stop can be retried."));
}

void MainWindow::setVisible(bool visible)
{
    QMainWindow::setVisible(visible);
    updateTopologyPolling();
    m_pActionMinimize->setEnabled(visible);
    m_pActionRestore->setEnabled(!visible);

#if __MAC_OS_X_VERSION_MIN_REQUIRED >= 1070 // lion
    // dock hide only supported on lion :(
    ProcessSerialNumber psn = { 0, kCurrentProcess };
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
    GetCurrentProcess(&psn);
#pragma GCC diagnostic pop
    if (visible)
        TransformProcessType(&psn, kProcessTransformToForegroundApplication);
    else
        TransformProcessType(&psn, kProcessTransformToBackgroundApplication);
#endif
}

QString MainWindow::getIPAddresses()
{
    QList<QHostAddress> addresses = QNetworkInterface::allAddresses();

    bool hinted = false;
    QString result;
    for (int i = 0; i < addresses.size(); i++) {
        if (addresses[i].protocol() == QAbstractSocket::IPv4Protocol &&
            addresses[i] != QHostAddress(QHostAddress::LocalHost)) {

            QString address = addresses[i].toString();
            QString format = "%1, ";

            // usually 192.168.x.x is a useful ip for the user, so indicate
            // this by making it bold.
            if (!hinted && address.startsWith("192.168")) {
                hinted = true;
                format = "<b>%1</b>, ";
            }

            result += format.arg(address);
        }
    }

    if (result == "") {
        return tr("Unknown");
    }

    // remove trailing comma.
    result.chop(2);

    return result;
}

QString MainWindow::getScreenName()
{
    if (appConfig().screenName() == "") {
        return QHostInfo::localHostName();
    }
    else {
        return appConfig().screenName();
    }
}

void MainWindow::terminateDuplicateDesktopProcesses(const QString& app)
{
#if defined(Q_OS_WIN)
    const QString targetPath = QDir::toNativeSeparators(QFileInfo(app).absoluteFilePath()).toLower();
    const QString targetName = QFileInfo(app).fileName();
    const DWORD currentProcessId = GetCurrentProcessId();
    const qint64 managedProcessId = barrierProcess() != nullptr ? barrierProcess()->processId() : 0;

    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
        return;
    }

    PROCESSENTRY32W entry;
    ZeroMemory(&entry, sizeof(entry));
    entry.dwSize = sizeof(entry);
    if (!Process32FirstW(snapshot, &entry)) {
        CloseHandle(snapshot);
        return;
    }

    do {
        const DWORD processId = entry.th32ProcessID;
        if (processId == currentProcessId || static_cast<qint64>(processId) == managedProcessId) {
            continue;
        }

        const QString processName = QString::fromWCharArray(entry.szExeFile);
        if (processName.compare(targetName, Qt::CaseInsensitive) != 0) {
            continue;
        }

        HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE, FALSE, processId);
        if (process == NULL) {
            continue;
        }

        wchar_t imagePath[MAX_PATH * 4];
        DWORD imagePathSize = sizeof(imagePath) / sizeof(imagePath[0]);
        const bool pathMatches = QueryFullProcessImageNameW(process, 0, imagePath, &imagePathSize) &&
            QDir::toNativeSeparators(QString::fromWCharArray(imagePath)).toLower() == targetPath;
        if (pathMatches) {
            appendLogInfo(QString("stopping duplicate desktop process %1 (%2)").arg(targetName).arg(processId));
            TerminateProcess(process, 0);
        }

        CloseHandle(process);
    } while (Process32NextW(snapshot, &entry));

    CloseHandle(snapshot);
#else
    Q_UNUSED(app);
#endif
}

void MainWindow::changeEvent(QEvent* event)
{
    if (event != 0)
    {
        switch (event->type())
        {
        case QEvent::LanguageChange:
        {
            retranslateUi(this);
            retranslateMenuBar();
            retranslateDashboard();
            updateWorkflowIndicators();

            proofreadInfo();

            break;
        }
        case QEvent::WindowStateChange:
        {
            windowStateChanged();
            updateTopologyPolling();
            break;
        }
        default:
        {
            break;
        }
        }
    }
    // all that do not return are allowing the event to propagate
    QMainWindow::changeEvent(event);
}

void MainWindow::closeEvent(QCloseEvent* event)
{
    const bool canRestoreFromTray =
        QSystemTrayIcon::isSystemTrayAvailable() &&
        m_pTrayIcon != NULL && m_pTrayIcon->isVisible();

    const WindowLifecyclePolicy::CloseAction action =
        WindowLifecyclePolicy::closeAction(m_AllowApplicationQuit, canRestoreFromTray);
    if (action == WindowLifecyclePolicy::CloseAction::Hide) {
        event->ignore();
        hide();
        return;
    }

    if (action == WindowLifecyclePolicy::CloseAction::Minimize) {
        event->ignore();
        showMinimized();
        return;
    }

    QMainWindow::closeEvent(event);
}

void MainWindow::resizeEvent(QResizeEvent* event)
{
    QMainWindow::resizeEvent(event);
    updateControlBarMargins();
}

bool MainWindow::eventFilter(QObject* watched, QEvent* event)
{
    if (event->type() == QEvent::Resize) {
        auto* scroll = findChild<QScrollArea*>(QStringLiteral("m_pMainScrollArea"));
        if (scroll && watched == scroll->viewport())
            updateDashboardLayout(scroll->viewport()->width());
        if (watched->objectName() == QStringLiteral("fixedControlBar"))
            updateControlBarMargins();
    }
    return QMainWindow::eventFilter(watched, event);
}

bool MainWindow::event(QEvent* event)
{
    return QMainWindow::event(event);
}

void MainWindow::updateZeroconfService()
{
    QMutexLocker locker(&m_UpdateZeroconfMutex);

    if (isBonjourRunning()) {
        if (!m_AppConfig->wizardShouldRun()) {
            if (m_pZeroconfService) {
                delete m_pZeroconfService;
                m_pZeroconfService = NULL;
            }

            if (m_AppConfig->autoConfig()) {
                m_pZeroconfService = new ZeroconfService(this);
            }
        }
    }
}

void MainWindow::serverDetected(const QString name)
{
    if (m_pComboServerList->findText(name) == -1) {
        // Note: the first added item triggers startBarrier
        m_pComboServerList->addItem(name);
    }

    if (m_pComboServerList->count() > 1) {
        m_pComboServerList->show();
    }
}

void MainWindow::updateSSLFingerprint()
{
    if (m_AppConfig->getCryptoEnabled() && m_pSslCertificate == nullptr) {
        m_pSslCertificate = new SslCertificate(this);
        connect(m_pSslCertificate, &SslCertificate::info, [&](QString info)
        {
            appendLogInfo(info);
        });
        m_pSslCertificate->generateCertificate();
    }

    toolbutton_show_fingerprint->setEnabled(false);
    m_pLabelLocalFingerprint->setText("Disabled");

    if (!m_AppConfig->getCryptoEnabled()) {
        return;
    }

    auto local_path = barrier::DataDirectories::local_ssl_fingerprints_path();
    if (!barrier::fs::exists(local_path)) {
        return;
    }

    barrier::FingerprintDatabase db;
    db.read(local_path);
    if (db.fingerprints().size() != 2) {
        return;
    }

    for (const auto& fingerprint : db.fingerprints()) {
        if (fingerprint.algorithm == "sha1") {
            auto fingerprint_str = barrier::format_ssl_fingerprint(fingerprint.data);
            label_sha1_fingerprint_full->setText(QString::fromStdString(fingerprint_str));
            continue;
        }

        if (fingerprint.algorithm == "sha256") {
            auto fingerprint_str = barrier::format_ssl_fingerprint(fingerprint.data);
            fingerprint_str.resize(40);
            fingerprint_str += " ...";

            auto fingerprint_str_cols = barrier::format_ssl_fingerprint_columns(fingerprint.data);
            auto fingerprint_randomart = barrier::create_fingerprint_randomart(fingerprint.data);

            m_pLabelLocalFingerprint->setText(QString::fromStdString(fingerprint_str));
            label_sha256_fingerprint_full->setText(QString::fromStdString(fingerprint_str_cols));
            label_sha256_randomart->setText(QString::fromStdString(fingerprint_randomart));
        }
    }

    toolbutton_show_fingerprint->setEnabled(true);
}

void MainWindow::on_m_pGroupClient_toggled(bool on)
{
    m_pGroupServer->setChecked(!on);
    if (on) {
        updateZeroconfService();
    }
    refreshControlState();
}

void MainWindow::on_m_pGroupServer_toggled(bool on)
{
    m_pGroupClient->setChecked(!on);
    if (on) {
        updateZeroconfService();
    }
    refreshControlState();
}

bool MainWindow::on_m_pButtonBrowseConfigFile_clicked()
{
    QString fileName = QFileDialog::getOpenFileName(this, tr("Browse for a Weave config file"), QString(), barrierConfigOpenFilter);

    if (!fileName.isEmpty())
    {
        m_pLineEditConfigFile->setText(fileName);
        return true;
    }

    return false;
}

bool MainWindow::on_m_pActionSave_triggered()
{
    QString fileName = QFileDialog::getSaveFileName(this, tr("Save configuration as..."), QString(), barrierConfigSaveFilter);

    if (!fileName.isEmpty() && !serverConfig().save(fileName))
    {
        QMessageBox::warning(this, tr("Save failed"), tr("Could not save configuration to file."));
        return true;
    }

    return false;
}

void MainWindow::on_m_pActionAbout_triggered()
{
    AboutDialog(this, appPath(appConfig().barriercName())).exec();
}

void MainWindow::on_m_pActionSettings_triggered()
{
    showControlCenter();

    SettingsDialog dialog(this, appConfig());
    dialog.setWindowModality(Qt::ApplicationModal);
    dialog.raise();
    dialog.activateWindow();

    if (dialog.exec() == QDialog::Accepted)
    {
        m_pCheckBoxEnableDragDrop->setChecked(appConfig().getEnableDragDrop());
        m_pCheckBoxGameMode->setChecked(appConfig().getGameMode());
        refreshControlState();
        updateSSLFingerprint();
    }
}

void MainWindow::autoAddScreen(const QString name)
{
    if (!m_ServerConfig.ignoreAutoConfigClient()) {
        int r = m_ServerConfig.autoAddScreen(name);
        if (r != kAutoAddScreenOk) {
            switch (r) {
            case kAutoAddScreenManualServer:
                showConfigureServer(
                    tr("Please add the server (%1) to the grid.")
                        .arg(appConfig().screenName()));
                break;

            case kAutoAddScreenManualClient:
                showConfigureServer(
                    tr("Please drag the new client screen (%1) "
                        "to the desired position on the grid.")
                        .arg(name));
                break;
            }
        }
        else {
            restartBarrier();
        }
    }
}

void MainWindow::showConfigureServer(const QString& message)
{
    ServerConfigDialog dlg(this, serverConfig(), appConfig().screenName());
    dlg.message(message);
    dlg.exec();
    m_pCheckBoxEnableDragDrop->setChecked(serverConfig().enableDragAndDrop());
    appConfig().setEnableDragDrop(serverConfig().enableDragAndDrop());
    appConfig().saveSettings();
    updateWorkspaceDashboard();
}

void MainWindow::on_m_pButtonConfigureServer_clicked()
{
    showConfigureServer();
}

void MainWindow::on_m_pButtonReload_clicked()
{
    restartBarrier();
}

#if defined(Q_OS_WIN)
bool MainWindow::isServiceRunning(QString name)
{
    SC_HANDLE hSCManager = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    if (hSCManager == NULL) {
        appendLogError("failed to open a service controller manager, error: " +
            GetLastError());
        return false;
    }

    const std::wstring serviceName = name.toStdWString();
    SC_HANDLE hService = OpenServiceW(
        hSCManager, serviceName.c_str(), SERVICE_QUERY_STATUS);

    if (hService == NULL) {
        appendLogDebug("failed to open service: " + name);
        CloseServiceHandle(hSCManager);
        return false;
    }

    SERVICE_STATUS status;
    const bool running = QueryServiceStatus(hService, &status) &&
        status.dwCurrentState == SERVICE_RUNNING;

    CloseServiceHandle(hService);
    CloseServiceHandle(hSCManager);
    return running;
}
#else
bool MainWindow::isServiceRunning()
{
    return false;
}
#endif

bool MainWindow::isBonjourRunning()
{
    bool result = false;

#if defined(Q_OS_WIN)
    result = isServiceRunning("Bonjour Service");
#else
    result = true;
#endif

    return result;
}

void MainWindow::openBonjourInstallationGuide()
{
#if defined(Q_OS_WIN)
    const QUrl supportUrl(QString::fromLatin1(bonjourInstallGuideUrl));
    if (QDesktopServices::openUrl(supportUrl)) {
        appendLogInfo("opened Apple's official Bonjour installation page");
        return;
    }

    QMessageBox::warning(
        this, tr("Weave"),
        tr("Unable to open Apple's official Bonjour installation page."));
#endif
}

void MainWindow::promptAutoConfig()
{
    if (!isBonjourRunning()) {
        int r = QMessageBox::question(
            this, tr("Weave"),
            tr("Auto config requires Bonjour on Windows.\n\n"
               "Weave does not download or install Bonjour automatically. "
               "Open Apple's official installation page?"),
            QMessageBox::Open | QMessageBox::Cancel);

        if (r == QMessageBox::Open) {
            openBonjourInstallationGuide();
        }

        m_AppConfig->setAutoConfig(false);
        m_pCheckBoxAutoConfig->setChecked(false);
    }

    m_AppConfig->setAutoConfigPrompted(true);
}

void MainWindow::on_m_pComboServerList_currentIndexChanged(QString )
{
    if (barrier_type() == BarrierType::Client && m_pComboServerList->count() != 0) {
        restartBarrier();
    }
}

void MainWindow::on_m_pCheckBoxAutoConfig_toggled(bool checked)
{
    if (!isBonjourRunning() && checked) {
        if (!m_SuppressAutoConfigWarning) {
            int r = QMessageBox::information(
                this, tr("Weave"),
                tr("Auto config feature requires Bonjour.\n\n"
                   "Weave does not install it automatically. "
                   "Open Apple's official installation page?"),
                QMessageBox::Open | QMessageBox::Cancel);

            if (r == QMessageBox::Open) {
                openBonjourInstallationGuide();
            }
        }

        m_pCheckBoxAutoConfig->setChecked(false);
        return;
    }

    m_pLineEditHostname->setDisabled(checked);
    appConfig().setAutoConfig(checked);
    updateZeroconfService();

    if (!checked) {
        m_pComboServerList->clear();
        m_pComboServerList->hide();
    }
}

void MainWindow::windowStateChanged()
{
    const bool canRestoreFromTray =
        QSystemTrayIcon::isSystemTrayAvailable() &&
        m_pTrayIcon != NULL && m_pTrayIcon->isVisible();
    if (WindowLifecyclePolicy::shouldHideOnMinimize(
            windowState(), appConfig().getMinimizeToTray(), canRestoreFromTray)) {
        hide();
    }
}

void MainWindow::refreshControlState()
{
    const bool serverMode = barrier_type() == BarrierType::Server;
    m_pCheckBoxGameMode->setEnabled(serverMode);
    m_pLabelFeatureHint->setText(serverMode
        ? tr("Game mode is available because this machine is acting as the server. Drag & drop stays available for supported desktop targets.")
        : tr("Client mode keeps quick connect and tray control active. Switch this machine to server mode to enable game mode."));
    updateWorkflowPeerHint();
    updateOverviewCards();
}

void MainWindow::on_m_pCheckBoxEnableDragDrop_clicked(bool checked)
{
    appConfig().setEnableDragDrop(checked);
    appConfig().saveSettings();
}

void MainWindow::on_m_pCheckBoxGameMode_clicked(bool checked)
{
    appConfig().setGameMode(checked);
    appConfig().saveSettings();
}

void MainWindow::showLogWindow()
{
    m_pLogWindow->show();
}

void MainWindow::showWorkflowHub()
{
    if (m_pWorkflowHubDialog == NULL) {
        m_pWorkflowHubDialog = new WorkflowHubDialog(*m_pWorkflowStore, *m_pActionBus, this);
    }

    m_pWorkflowHubDialog->show();
    m_pWorkflowHubDialog->raise();
    m_pWorkflowHubDialog->activateWindow();
}

void MainWindow::showCommandPalette()
{
    if (m_pCommandPaletteDialog == NULL) {
        m_pCommandPaletteDialog = new CommandPaletteDialog(*m_pWorkflowStore, *m_pActionBus, this);
        connect(m_pCommandPaletteDialog, &CommandPaletteDialog::workflowHubRequested,
                this, &MainWindow::showWorkflowHub);
    }

    m_pCommandPaletteDialog->show();
    m_pCommandPaletteDialog->raise();
    m_pCommandPaletteDialog->activateWindow();
}

void MainWindow::handleWorkflowNotification(const QString& title, const QString& body)
{
    if (appConfig().getShowTrayNotifications() && m_pTrayIcon && m_pTrayIcon->isVisible()) {
        m_pTrayIcon->showMessage(title, body, QSystemTrayIcon::Information, 3500);
    }
}

void MainWindow::updateWorkflowIndicators()
{
    if (!m_pWorkflowStore) {
        return;
    }

    if (m_pTrayIcon) {
        m_pTrayIcon->setToolTip(tr("Weave\nLocal history: %1\n%2 item(s), %3 suggestion(s)")
            .arg(workflowDisplayText(m_pWorkflowStore->runtimeModeText()))
            .arg(m_pWorkflowStore->history().size())
            .arg(m_pWorkflowStore->suggestions().size()));
    }

    m_pLabelWorkflowRuntimeValue->setText(workflowDisplayText(m_pWorkflowStore->runtimeModeText()));

    m_pListRecentReceipts->clear();
    const QList<TransferReceipt>& receipts = m_pWorkflowStore->receipts();
    if (receipts.isEmpty()) {
        m_pLabelReceiptSummary->setText(tr("No local action records yet."));
    }
    else {
        const TransferReceipt& latest = receipts.first();
        m_pLabelReceiptSummary->setText(tr("%1 local action record(s). Latest: %2")
            .arg(receipts.size())
            .arg(workflowReceiptStatus(latest)));
        const int count = qMin(5, receipts.size());
        for (int i = 0; i < count; ++i) {
            const TransferReceipt& receipt = receipts.at(i);
            const QString line = QStringLiteral("%1  %2")
                .arg(workflowReceiptStatus(receipt), receipt.detail.isEmpty() ? receipt.actionId : workflowReceiptDetail(receipt));
            auto* item = new QListWidgetItem(line, m_pListRecentReceipts);
            item->setToolTip(Qt::convertFromPlainText(line + "\n" + receipt.createdAt.toLocalTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"))));
        }
    }

    updateOverviewCards();
    refreshDashboardScrollArea(this);
}

void MainWindow::updateWorkflowPeerHint()
{
    if (!m_pWorkflowStore) {
        return;
    }

    if (barrierState() == barrierDisconnected) {
        m_pWorkflowStore->setPeerDeviceHint(QString());
        return;
    }

    if (barrier_type() == BarrierType::Client && !hostname().isEmpty()) {
        m_pWorkflowStore->setPeerDeviceHint(hostname());
        return;
    }

    if (barrier_type() == BarrierType::Server) {
        m_pWorkflowStore->setPeerDeviceHint(tr("remote client"));
        return;
    }

    m_pWorkflowStore->setPeerDeviceHint(QString());
}

void MainWindow::updateOverviewCards()
{
    updateWorkspaceDashboard();
    const bool serverMode = barrier_type() == BarrierType::Server;
    m_pLabelModeValue->setText(serverMode ? tr("Server") : tr("Client"));

    QString peerText;
    if (barrierState() == barrierDisconnected) {
        peerText = serverMode
            ? tr("Ready to accept a client")
            : (hostname().isEmpty() ? tr("No server selected") : hostname());
    }
    else {
        peerText = serverMode
            ? tr("Ready for a remote client")
            : (hostname().isEmpty() ? tr("Connected server") : hostname());
    }
    m_pLabelPeerValue->setText(peerText);

    if (!m_pWorkflowStore) {
        m_pLabelWorkflowRuntimeValue->setText(tr("Unavailable"));
    }
}

RuntimeTopologyFallback MainWindow::configuredTopologyFallback(const RuntimeTopologyFallback* launched)
{
    const bool serverMode = barrier_type() == BarrierType::Server;
    const bool editable = serverMode && !m_pRadioExternalConfig->isChecked();
    if (launched) {
        // Pending edits cannot rename a running core. Only edit availability is
        // current; do not open an external configuration that will be discarded.
        auto fallback = *launched;
        fallback.editable = editable;
        return fallback;
    }
    RuntimeTopologyFallback fallback;
    auto& devices = fallback.devices;
    const QString localName = getScreenName();
    fallback.localName = localName;
    fallback.serverAddress = hostname();
    fallback.server = serverMode;
    fallback.editable = editable;
    fallback.spatial = fallback.editable;
    if (serverMode && !m_pRadioExternalConfig->isChecked()) {
        const ServerConfig& config = m_ServerConfig;
        const auto& screens = config.screens();
        for (size_t i = 0; i < screens.size(); ++i) {
            const auto& screen = screens[i];
            if (!screen.isNull()) {
                const bool local = screen.name() == localName || screen.aliases().contains(localName);
                devices.append({screen.name(), QPoint(int(i) % config.numColumns(), int(i) / config.numColumns()),
                    local, local ? WorkspaceDeviceRole::Server : WorkspaceDeviceRole::Client});
            }
        }
    } else {
        devices.append({localName, QPoint(0,0), true,
            serverMode ? WorkspaceDeviceRole::Server : WorkspaceDeviceRole::Client});
    }
    if (serverMode && m_pRadioExternalConfig->isChecked()) {
        QFile external(m_pLineEditConfigFile->text());
        if (QFileInfo(external).isFile() && external.open(QIODevice::ReadOnly) && external.size() <= ExternalScreenLayout::maximumCharacters) {
            const auto parsed = ExternalScreenLayout::parse(QString::fromUtf8(external.readAll()));
            if (parsed.trustworthy) {
                fallback.spatial = true;
                devices.clear();
                for (const auto& device : parsed.devices)
                    devices.append({device.name, QPoint(device.x, device.y), device.name == localName,
                        device.name == localName ? WorkspaceDeviceRole::Server : WorkspaceDeviceRole::Client});
            }
        }
    }
    return fallback;
}

void MainWindow::clearRuntimeTopology()
{
    m_expectedTopologyProcess = {};
    m_runtimeSnapshot = {};
    m_topologyReadStatus = weave::topology::ReadStatus::Missing;
    m_runtimeTopology.reset();
    m_hasLaunchTopologyFallback = false;
    m_launchClipboardSharing = -1;
    m_effectiveClipboard = -1;
    m_clipboardFollowFocus = false;
    m_clipboardReadStalled = false;
    m_excludedDevices = 0;
}

void MainWindow::updateTopologyPolling()
{
    if (!m_TopologyTimer.isActive()) return;
    const int interval = isVisible() && !isMinimized() ? 1000 : 5000;
    if (m_TopologyTimer.interval() == interval) return;
    // Hidden windows still reselect the current publisher periodically. Restore
    // reads current evidence before displaying it, never reusing a stale status.
    if (interval == 1000) pollRuntimeTopology();
    m_TopologyTimer.setInterval(interval);
}

void MainWindow::pollRuntimeTopology()
{
    using namespace weave::topology;
    m_topologyReadStatus = ReadStatus::Missing;
    // Actual MainWindow test fixtures must never discover a production core or
    // daemon proof, even if the test account has an existing live installation.
    if (m_topologyReadsAllowed && qEnvironmentVariable("WEAVE_ISOLATED_UI_TEST") != "1") {
        const auto now = monotonicMillis();
        if (appConfig().processMode() == Desktop && m_expectedTopologyProcess.pid &&
            barrierProcess() && barrierProcess()->state() == QProcess::Running) {
            m_topologyReadStatus = readSnapshot(privateSnapshotDirectory(), m_expectedTopologyProcess, now, m_runtimeSnapshot);
        }
#if defined(Q_OS_WIN)
        else if (appConfig().processMode() == Service) {
            const auto viewer = currentProcessIdentity();
            if (!viewer.owner.empty())
                m_topologyReadStatus = readPublishedSnapshot(viewer.owner, viewer.session, now, m_runtimeSnapshot);
        }
#endif
    }
    const auto& s = m_runtimeSnapshot;
    const char* const statusNames[] = {"Fresh", "Stale", "NotReady", "Missing", "Invalid", "WrongOwner"};
    const QString diagnostic = QStringLiteral("topology read=%1 pid=%2 birth=%3 generation=%4 run=%5 role=%6 nodes=%7 epoch=%8")
        .arg(statusNames[static_cast<int>(m_topologyReadStatus)]).arg(s.identity.pid).arg(s.identity.birth)
        .arg(s.ownerGeneration).arg(s.run).arg(!s.identity.pid ? "Unknown" : s.localRole == Role::Server ? "Server" : "Client")
        .arg(s.topology.nodes.size()).arg(s.topology.epoch);
    if (diagnostic != m_topologyDiagnostic) {
        m_topologyDiagnostic = diagnostic;
        appendLogInfo(diagnostic + QStringLiteral(" revision=%1").arg(s.topology.revision));
    }
    updateWorkspaceDashboard();
}

void MainWindow::updateWorkspaceDashboard()
{
    if (!m_workspaceDashboard) return;
    using namespace weave::topology;
    auto fallback = configuredTopologyFallback(m_hasLaunchTopologyFallback ? &m_launchTopologyFallback : nullptr);
    const bool readable = m_topologyReadStatus == ReadStatus::Fresh ||
        m_topologyReadStatus == ReadStatus::Stale || m_topologyReadStatus == ReadStatus::NotReady;
    // The previous snapshot can still be fresh for a short time after a loss.
    // Retain its layout, but do not mark the old connection as live.
    const bool waiting = !m_waitingAddress.isEmpty() || m_clientRetrying ||
        (appConfig().processMode() == Desktop && barrierState() == barrierConnecting);
    auto view = m_runtimeTopology.apply(waiting && readable ? ReadStatus::Stale : m_topologyReadStatus,
        readable ? &m_runtimeSnapshot : nullptr, monotonicMillis(), fallback);
    for (auto& device : view.devices)
        device.platform = m_devicePlatforms.resolve(device.name, device.local);
    m_workspaceDashboard->setDevices(view.devices, view.spatial, view.layoutReason);
    if (!m_waitingAddress.isEmpty())
        view.status = tr("Waiting for local address %1. Sharing will start automatically.").arg(m_waitingAddress);
    else if (m_clientRetrying)
        view.status = tr("Server unavailable. Retrying automatically.") +
            (fallback.serverAddress.isEmpty() ? QString() : "\n" + tr("Server: %1").arg(fallback.serverAddress));
    m_workspaceDashboard->setConnectionState(view.status, m_ExpectedRunningState == kStarted, view.canArrange, waiting);
    const bool fresh = m_topologyReadStatus == ReadStatus::Fresh &&
        classifySnapshot(m_runtimeSnapshot, m_runtimeSnapshot.identity, monotonicMillis()) == ReadStatus::Fresh;
    auto clipboardState = runtimeClipboardSharingState(m_ExpectedRunningState == kStarted,
        fresh && !waiting, fresh && m_runtimeSnapshot.localRole == Role::Server, m_launchClipboardSharing);
    if (m_ExpectedRunningState == kStarted && fresh && !waiting && m_effectiveClipboard >= 0) {
        if (!m_effectiveClipboard) {
            clipboardState = tr("Off for this device");
        } else if (m_clipboardFollowFocus) {
            clipboardState = m_excludedDevices ?
                tr("Follows keyboard and mouse · %1 excluded").arg(m_excludedDevices) :
                tr("Follows keyboard and mouse");
        } else {
            clipboardState = m_excludedDevices ? tr("On for this device · %1 excluded").arg(m_excludedDevices) :
                tr("On for this device");
        }
    }
    m_workspaceDashboard->setClipboardSharingState(clipboardState);
    if (m_pWorkflowStore) {
        if (m_clipboardReadStalled && !waiting && barrierState() == barrierConnected &&
            m_ExpectedRunningState == kStarted) {
            m_workspaceDashboard->setActivity(tr("Couldn't read the clipboard. Retrying automatically. Copy again to retry now."), {}, true);
            return;
        }
        QString status, time;
        for (const auto& receipt : m_pWorkflowStore->receipts()) {
            if (receipt.actionId != "remote_clipboard" && receipt.actionId != "save_to_inbox" &&
                receipt.actionId != "clipboard_files") continue;
            time = receipt.createdAt.toLocalTime().toString("HH:mm");
            // Keep user content, paths and raw diagnostics out of the home view.
            if (receipt.actionId == "remote_clipboard") status = tr("File clipboard · %1").arg(workflowReceiptStatus(receipt));
            else if (receipt.actionId == "clipboard_files") status = tr("Incomplete selection · copy the files again");
            else status = tr("Inbox · %1").arg(workflowReceiptStatus(receipt));
            break;
        }
        m_workspaceDashboard->setActivity(status, time);
    }
}
