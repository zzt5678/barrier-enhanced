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

#if !defined(MAINWINDOW__H)

#define MAINWINDOW__H

#include "barrier/BarrierType.h"

#include <QMainWindow>
#include <QSystemTrayIcon>
#include <QSettings>
#include <QProcess>
#include <QElapsedTimer>
#include <QTimer>

#include "ui_MainWindowBase.h"

#include "ServerConfig.h"
#include "AppConfig.h"
#include "VersionChecker.h"
#include "IpcClient.h"
#include "Ipc.h"
#include "LogWindow.h"
#include "RuntimeTopologyAdapter.h"
#include "DevicePlatformCatalog.h"

#include <QMutex>

class QAction;
class QMenu;
class QLineEdit;
class QGroupBox;
class QPushButton;
class QComboBox;
class QTabWidget;
class QCheckBox;
class QRadioButton;
class QTemporaryFile;
class QMessageBox;
class QResizeEvent;

class LogDialog;
class QBarrierApplication;
class SetupWizard;
class ZeroconfService;
class SslCertificate;
class ActionBus;
class WorkflowStore;
class WorkflowHubDialog;
class CommandPaletteDialog;
class WorkspaceDashboard;

class MainWindow : public QMainWindow, public Ui::MainWindowBase
{
    Q_OBJECT

    friend class QBarrierApplication;
    friend class SetupWizard;
    friend class SettingsDialog;

    public:
        enum qBarrierState
        {
            barrierDisconnected,
            barrierConnecting,
            barrierConnected,
            barrierTransfering
        };

        enum qLevel {
            Error,
            Info
        };

        enum qRuningState {
            kStarted,
            kStopped
        };

    public:
        MainWindow(QSettings& settings, AppConfig& appConfig);
        ~MainWindow();

    public:
        void setVisible(bool visible);
        BarrierType barrier_type() const;
        int barrierState() const { return m_BarrierState; }
        QString hostname() const { return m_pLineEditHostname->text(); }
        QString configFilename();
        QString address();
        QString appPath(const QString& name);
        void open();
        void activateFromSecondaryInstance();
        VersionChecker& versionChecker() { return m_VersionChecker; }
        QString getScreenName();
        ServerConfig& serverConfig() { return m_ServerConfig; }
        void showConfigureServer(const QString& message);
        void showConfigureServer() { showConfigureServer(""); }
        void autoAddScreen(const QString name);
        void updateZeroconfService();
        void serverDetected(const QString name);

public slots:
        void appendLogRaw(const QString& text);
        void appendLogInfo(const QString& text);
        void appendLogDebug(const QString& text);
        void appendLogError(const QString& text);
        void startBarrier();

    protected slots:
        void on_m_pGroupClient_toggled(bool on);
        void on_m_pGroupServer_toggled(bool on);
        bool on_m_pButtonBrowseConfigFile_clicked();
        void on_m_pButtonConfigureServer_clicked();
        bool on_m_pActionSave_triggered();
        void on_m_pActionAbout_triggered();
        void on_m_pActionSettings_triggered();
        void barrierFinished(int exitCode, QProcess::ExitStatus);
        void trayActivated(QSystemTrayIcon::ActivationReason reason);
        void stopBarrier();
        void logOutput();
        void logError();
        void showLogWindow();
        void showWorkflowHub();
        void showCommandPalette();
        void handleWorkflowNotification(const QString& title, const QString& body);
        void updateWorkflowIndicators();

    protected:
        bool eventFilter(QObject* watched, QEvent* event) override;
        QSettings& settings() { return m_Settings; }
        AppConfig& appConfig() { return *m_AppConfig; }
        QProcess* barrierProcess() { return m_pBarrier; }
        void setBarrierProcess(QProcess* p) { m_pBarrier = p; }
        void initConnections();
        void createMenuBar();
        void createTrayIcon();
        void loadSettings();
        void saveSettings();
        void setIcon(qBarrierState state);
        void setBarrierState(qBarrierState state);
        bool clientArgs(QStringList& args, QString& app);
        bool serverArgs(QStringList& args, QString& app, QString& configForLog);
#if defined(Q_OS_WIN)
        bool persistServiceServerConfig(QString& configForLog);
#endif
        void setStatus(const QString& status);
        void updateFromLogLine(const QString& line);
        void processLogLine(const QString& line);
        void consumeLogChunk(const QString& text, QString* pendingBuffer, bool flushPartialLine);
        void flushPendingProcessLogs();
        QString getIPAddresses();
        void stopService();
        void stopDesktop();
        void terminateDuplicateDesktopProcesses(const QString& app);
        void closeEvent(QCloseEvent* event);
        void resizeEvent(QResizeEvent* event);
        void changeEvent(QEvent* event);
        bool event(QEvent* event);
        void retranslateMenuBar();
        void retranslateDashboard();
        void updateDashboardLayout(int viewportWidth);
        void updateControlBarMargins();
#if defined(Q_OS_WIN)
        bool isServiceRunning(QString name);
#else
        bool isServiceRunning();
#endif
        bool isBonjourRunning();
        void openBonjourInstallationGuide();
        void promptAutoConfig();
        void checkConnected(const QString& line);
        void checkFingerprint(const QString& line);
        void restartBarrier();
        void resetRestartBackoff();
        void scheduleAutoRestart();
        void quitApplication();
        void proofreadInfo();
        void windowStateChanged();
        void updateSSLFingerprint();
        void refreshControlState();
        void showControlCenter();
        void updateWorkflowPeerHint();
        void updateOverviewCards();
        void updateWorkspaceDashboard();
        RuntimeTopologyFallback configuredTopologyFallback(const RuntimeTopologyFallback* launched = nullptr);
        void pollRuntimeTopology();
        void updateTopologyPolling();
        void clearRuntimeTopology();

    private:
        QSettings& m_Settings;
        AppConfig* m_AppConfig;
        QProcess* m_pBarrier;
        int m_BarrierState;
        ServerConfig m_ServerConfig;
        QTemporaryFile* m_pTempConfigFile;
        QSystemTrayIcon* m_pTrayIcon;
        QMenu* m_pTrayIconMenu;
        bool m_AlreadyHidden;
        VersionChecker m_VersionChecker;
        IpcClient m_IpcClient;
        QMenuBar* m_pMenuBar;
        QMenu* m_pMenuBarrier;
        QMenu* m_pMenuHelp;
        ZeroconfService* m_pZeroconfService;
        QMutex m_UpdateZeroconfMutex;
        bool m_SuppressAutoConfigWarning;
        bool m_SuppressEmptyServerWarning;
        qRuningState m_ExpectedRunningState;
        QMutex m_StopDesktopMutex;
        SslCertificate* m_pSslCertificate;
        QStringList m_PendingClientNames;
        LogWindow *m_pLogWindow;
        WorkflowStore* m_pWorkflowStore;
        ActionBus* m_pActionBus;
        WorkflowHubDialog* m_pWorkflowHubDialog;
        CommandPaletteDialog* m_pCommandPaletteDialog;
        QAction* m_pActionWorkflowHub;
        QAction* m_pActionCommandPalette;
        QString m_PendingStdOutLog;
        QString m_PendingStdErrLog;
        QTimer m_RestartTimer;
        QString m_waitingAddress;
        bool m_clientRetrying = false;
        QTimer m_ServiceStopAckTimer;
        QElapsedTimer m_ProcessLifetime;
        int m_UnexpectedExitCount;
        bool m_AllowApplicationQuit;
        bool m_ExplicitServiceQuitPending;
        quint64 m_PendingServiceStopRequestId;
        bool m_WindowGeometryInitialized;
        bool m_DashboardSingleColumn;
        WorkspaceDashboard* m_workspaceDashboard = nullptr;
        QTimer m_TopologyTimer;
        RuntimeTopologyAdapter m_runtimeTopology;
        DevicePlatformCatalog m_devicePlatforms;
        weave::topology::ProcessIdentity m_expectedTopologyProcess;
        weave::topology::Snapshot m_runtimeSnapshot;
        weave::topology::ReadStatus m_topologyReadStatus = weave::topology::ReadStatus::Missing;
        RuntimeTopologyFallback m_launchTopologyFallback;
        bool m_hasLaunchTopologyFallback = false;
        int m_launchClipboardSharing = -1;
        int m_effectiveClipboard = -1;
        bool m_clipboardFollowFocus = false;
        bool m_clipboardReadStalled = false;
        int m_excludedDevices = 0;
        bool m_topologyReadsAllowed = true;
        QString m_topologyDiagnostic;

        bool m_fingerprint_expanded = false;

private slots:
    void on_m_pCheckBoxAutoConfig_toggled(bool checked);
    void on_m_pComboServerList_currentIndexChanged(QString );
    void on_m_pButtonReload_clicked();
    void on_m_pCheckBoxEnableDragDrop_clicked(bool checked);
    void on_m_pCheckBoxGameMode_clicked(bool checked);
    void handleServiceStopAcknowledged(quint64 requestId,
                                       quint64 commandGeneration);
    void handleServiceStopTimeout();

};

#endif
