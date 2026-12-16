#include "WorkspaceDashboard.h"
#include "ElidingLabel.h"
#include <QApplication>
#include <QButtonGroup>
#include <QFrame>
#include <QGridLayout>
#include <QLabel>
#include <QPainter>
#include <QLinearGradient>
#include <QPushButton>
#include <QScrollArea>
#include <QStackedWidget>
#include <QStyle>
#include <QResizeEvent>
#include <QTextDocument>
#include <QVBoxLayout>
#include <algorithm>

WorkspaceDashboard::WorkspaceDashboard(QWidget* settings, QWidget* parent): QWidget(parent)
{
    setObjectName("workspaceDashboard");
    auto* shell = new QHBoxLayout(this); shell->setContentsMargins(0,0,0,0); shell->setSpacing(0);
    auto* sidebar = new QFrame; sidebar->setObjectName("workspaceSidebar"); sidebar->setFixedWidth(180);
    auto* nav = new QVBoxLayout(sidebar); nav->setContentsMargins(8,28,8,20); nav->setSpacing(8);
    auto* brandRow = new QHBoxLayout;
    auto* brand = new QLabel;
    QPixmap brandImage = QPixmap(":/res/icons/256x256/weave.png").scaled(qRound(32 * devicePixelRatioF()),qRound(32 * devicePixelRatioF()),Qt::KeepAspectRatio,Qt::SmoothTransformation);
    brandImage.setDevicePixelRatio(devicePixelRatioF()); brand->setPixmap(brandImage); brandRow->addWidget(brand);
    auto* name = new QLabel("Weave"); name->setObjectName("workspaceBrand"); brandRow->addWidget(name); brandRow->addStretch(); nav->addLayout(brandRow); nav->addSpacing(28);
    m_devices = new QPushButton; m_transfers = new QPushButton; m_settings = new QPushButton;
    auto* group = new QButtonGroup(this); group->setExclusive(true);
    const QList<QPushButton*> buttons{m_devices,m_transfers,m_settings};
    const QStringList icons{"devices", "transfers", "settings"};
    for(int i=0;i<buttons.size();++i) { auto* button=buttons[i]; button->setProperty("navigation",true); button->setCheckable(true); button->setIcon(QIcon(":/res/icons/workspace/"+icons[i]+".svg")); button->setIconSize({18,18}); button->setMinimumHeight(48); group->addButton(button); nav->addWidget(button); }
    m_devices->setChecked(true);
    nav->addStretch();
    auto* rescue = new QLabel(sidebar);
    rescue->setObjectName("returnShortcut");
    rescue->setWordWrap(true);
    nav->addWidget(rescue);
    shell->addWidget(sidebar);
    m_pages = new QStackedWidget; shell->addWidget(m_pages,1);
    auto* home = new QWidget; home->setObjectName("workspaceHome"); auto* content = new QVBoxLayout(home); content->setContentsMargins(34,30,34,24); content->setSpacing(12);
    auto* titleRow = new QHBoxLayout;
    m_title = new QLabel; m_title->setObjectName("workspaceTitle"); titleRow->addWidget(m_title); titleRow->addStretch();
    m_online = new QLabel;
    m_online->setObjectName("onlineCount");
    titleRow->addWidget(m_online);
    m_arrange = new QPushButton; m_arrange->setObjectName("arrangeButton"); m_arrange->setProperty("quiet",true);
    content->addLayout(titleRow);
    auto* connectionRow = new QHBoxLayout;
    m_status = new QLabel; m_status->setTextFormat(Qt::PlainText); m_status->setObjectName("workspaceStatus"); m_status->setWordWrap(true); connectionRow->addWidget(m_status,1);
    connectionRow->addWidget(m_arrange);
    content->addLayout(connectionRow);
    m_layoutDescription = new QLabel; m_layoutDescription->setObjectName("deviceLayoutDescription");
    m_layoutDescription->setWordWrap(true); content->addWidget(m_layoutDescription); m_layoutDescription->hide();
    m_canvas = new QWidget; m_canvas->setObjectName("deviceCanvas"); auto* grid = new QGridLayout(m_canvas); grid->setContentsMargins(0,4,0,4); grid->setSpacing(10); content->addWidget(m_canvas);
    m_layoutNotice = new QLabel; m_layoutNotice->setObjectName("layoutReadOnlyNotice");
    m_layoutNotice->setWordWrap(true); m_layoutNotice->setAlignment(Qt::AlignLeft);
    content->addWidget(m_layoutNotice); m_layoutNotice->hide();

    auto* controls = new QFrame; controls->setObjectName("sharingControl");
    auto* sharingLayout = new QVBoxLayout(controls); sharingLayout->setContentsMargins(18,14,18,16); sharingLayout->setSpacing(6);
    m_sharingTitle = new QLabel; m_sharingTitle->setObjectName("workspaceSection"); sharingLayout->addWidget(m_sharingTitle);
    m_keyboardState = new QLabel; m_keyboardState->setObjectName("keyboardSharingState"); m_keyboardState->setWordWrap(true); sharingLayout->addWidget(m_keyboardState);
    m_clipboardStateLabel = new QLabel; m_clipboardStateLabel->setObjectName("clipboardSharingState"); m_clipboardStateLabel->setTextFormat(Qt::PlainText); m_clipboardStateLabel->setWordWrap(true); sharingLayout->addWidget(m_clipboardStateLabel);
    auto* sharingActions = new QHBoxLayout;
    m_sharing = new QPushButton; m_sharing->setObjectName("sharingButton"); m_sharing->setProperty("primary",true);
    m_sharingSettings = new QPushButton; m_sharingSettings->setObjectName("sharingSettingsButton");
    sharingActions->setContentsMargins(0,6,0,0); sharingActions->addWidget(m_sharing); sharingActions->addWidget(m_sharingSettings); sharingActions->addStretch();
    sharingLayout->addLayout(sharingActions); content->addWidget(controls);
    auto* files = new QFrame;
    files->setObjectName("transferOverview");
    auto* fileLayout = new QVBoxLayout(files);
    fileLayout->setContentsMargins(18, 14, 18, 16);
    fileLayout->setSpacing(8);
    auto* section = new QHBoxLayout();
    m_activityTitle = new QLabel;
    m_activityTitle->setObjectName("workspaceSection");
    m_activityTime = new QLabel;
    m_activityTime->setObjectName("workspaceMuted");
    section->addWidget(m_activityTitle); section->addStretch(); section->addWidget(m_activityTime);
    fileLayout->addLayout(section);
    m_activity = new QLabel;
    m_activity->setWordWrap(true);
    m_activity->setTextFormat(Qt::PlainText);
    m_activity->setObjectName("latestLocalAction");
    fileLayout->addWidget(m_activity);
    auto* shortcuts = new QHBoxLayout;
    m_inbox = new QPushButton;
    m_inbox->setObjectName("openInboxButton");
    m_inbox->setIcon(QIcon(":/res/icons/workspace/folder.svg"));
    m_inbox->setIconSize({18,18});
    m_historyShortcut = new QPushButton;
    m_historyShortcut->setObjectName("historyShortcut");
    m_historyShortcut->setProperty("quiet", true);
    shortcuts->addWidget(m_inbox);
    shortcuts->addWidget(m_historyShortcut);
    shortcuts->addStretch();
    fileLayout->addLayout(shortcuts);
    connect(m_inbox, &QPushButton::clicked, this, &WorkspaceDashboard::inboxRequested);
    connect(m_historyShortcut, &QPushButton::clicked, this, &WorkspaceDashboard::transfersRequested);
    content->addWidget(files);
    content->addStretch();
    auto* scroll = new QScrollArea; scroll->setWidgetResizable(true); scroll->setFrameShape(QFrame::NoFrame); scroll->setWidget(home); m_pages->addWidget(scroll);
    auto* configuration = new QWidget; auto* configLayout = new QVBoxLayout(configuration); configLayout->setContentsMargins(12,12,12,12);
    m_preferences = new QPushButton; m_preferences->setProperty("primary",true); configLayout->addWidget(m_preferences,0,Qt::AlignRight); configLayout->addWidget(settings); m_pages->addWidget(configuration);
    connect(m_devices,&QPushButton::clicked,this,[this]{m_pages->setCurrentIndex(0);});
    connect(m_settings,&QPushButton::clicked,this,[this]{m_pages->setCurrentIndex(1);});
    connect(m_transfers,&QPushButton::clicked,this,[this]{emit transfersRequested(); (m_pages->currentIndex()==0 ? m_devices : m_settings)->setChecked(true);});
    connect(m_arrange,&QPushButton::clicked,this,&WorkspaceDashboard::arrangeRequested);
    connect(m_sharing,&QPushButton::clicked,this,&WorkspaceDashboard::sharingRequested);
    connect(m_sharingSettings,&QPushButton::clicked,this,&WorkspaceDashboard::preferencesRequested);
    connect(m_preferences,&QPushButton::clicked,this,&WorkspaceDashboard::preferencesRequested);
    retranslate(); setDevices({});
}
void WorkspaceDashboard::setDevices(const QVector<WorkspaceDevice>& devices, bool spatial, const QString& layoutReason)
{
    m_deviceData = devices;
    m_spatial = spatial; m_layoutReason = layoutReason;
    m_layoutDescription->setText(spatial ? QString() : tr("Device list · %1").arg(layoutReason));
    m_layoutDescription->setVisible(!spatial);
    QStringList signature{tr("This computer"), tr("Configured"), tr("Connected"), tr("Awaiting sync"), QString::number(spatial), layoutReason};
    for (const auto& device : devices) signature.append(QStringLiteral("%1\n%2,%3,%4,%5,%6,%7").arg(device.name).arg(device.position.x()).arg(device.position.y()).arg(device.local).arg(static_cast<int>(device.role)).arg(static_cast<int>(device.state)).arg(device.platform));
    if (signature == m_deviceSignature) return;
    m_deviceSignature = signature;
    int connected = 0;
    bool live = false;
    for (const auto& d : devices) {
        if (d.state == WorkspaceDeviceState::Connected) ++connected;
        live |= d.state == WorkspaceDeviceState::Connected || d.state == WorkspaceDeviceState::Disconnected;
    }
    m_online->setText(live ? tr("%1 of %2 online").arg(connected).arg(devices.size())
                           : tr("%1 configured").arg(devices.size()));
    m_online->setProperty("live", live && connected > 0);
    m_online->style()->unpolish(m_online); m_online->style()->polish(m_online);
    auto* grid = qobject_cast<QGridLayout*>(m_canvas->layout());
    while(auto* item=grid->takeAt(0)) { delete item->widget(); delete item; }
    for (int column = 0; column < grid->columnCount(); ++column) grid->setColumnStretch(column, 0);
    QStringList accessible; QList<int> columns,rows;
    for(const auto& device:devices) { if(!columns.contains(device.position.x())) columns.append(device.position.x()); if(!rows.contains(device.position.y())) rows.append(device.position.y()); }
    std::sort(columns.begin(),columns.end()); std::sort(rows.begin(),rows.end());
    m_columns = spatial ? qMax(1, columns.size()) : 1;
    for (int column = 0; column < m_columns; ++column) grid->setColumnStretch(column, 1);
    int listRow = 0;
    for(const auto& device:devices) {
        auto* card = new QFrame; card->setObjectName("deviceCard"); card->setProperty("local",device.local); card->setMinimumWidth(48);
        const bool online = device.state == WorkspaceDeviceState::Connected;
        card->setProperty("online", online);
        auto* layout = new QBoxLayout(spatial ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight, card);
        layout->setContentsMargins(6,10,6,12); layout->setSpacing(5); layout->setAlignment(Qt::AlignCenter);
        const QString platform = QStringList{"ubuntu","windows","macos"}.contains(device.platform) ? device.platform : QStringLiteral("unknown");
        auto* monitor = new QLabel; monitor->setObjectName("deviceIllustration"); monitor->setProperty("platform",platform); const int side=illustrationSide();
        monitor->setPixmap(illustration(platform, side));
        monitor->setFixedSize(side, qRound(side * .78)); monitor->setAlignment(Qt::AlignCenter); layout->addWidget(monitor,0,Qt::AlignHCenter);
        monitor->setVisible(spatial);
        if (device.local) {
            auto* badge = new QLabel(tr("This device"));
            badge->setObjectName("thisDevice");
            badge->setAlignment(Qt::AlignCenter);
            badge->setFixedHeight(20);
            layout->insertWidget(0, badge, 0, Qt::AlignHCenter);
        } else if (spatial) layout->insertSpacing(0, 25);
        auto* name = new ElidingLabel; name->setObjectName("deviceName"); name->setAlignment(Qt::AlignCenter); name->setTextFormat(Qt::PlainText); name->setText(device.name);
        name->setToolTip(Qt::convertFromPlainText(device.name));
        layout->addWidget(name);
        const QString role = device.role == WorkspaceDeviceRole::Server ? tr("Server")
            : device.role == WorkspaceDeviceRole::Client ? tr("Client") : tr("Role unknown");
        QString status;
        switch (device.state) {
        case WorkspaceDeviceState::Connected: status = tr("Connected"); break;
        case WorkspaceDeviceState::Disconnected: status = tr("Disconnected"); break;
        case WorkspaceDeviceState::Stale: status = tr("Out of date"); break;
        case WorkspaceDeviceState::AwaitingSync: status = tr("Awaiting sync"); break;
        default: status = tr("Configured"); break;
        }
        auto* detailRow = new QWidget; detailRow->setObjectName("deviceDetailRow");
        auto* detailLayout = new QHBoxLayout(detailRow); detailLayout->setContentsMargins(0,0,0,0); detailLayout->setSpacing(3); detailLayout->addStretch();
        auto* roleLabel = new QLabel(role); roleLabel->setObjectName("deviceRole");
        roleLabel->setAlignment(Qt::AlignCenter); detailLayout->addWidget(roleLabel);
        auto* dot = new QLabel(QString::fromUtf8("·")); dot->setObjectName("deviceStatusSeparator"); detailLayout->addWidget(dot);
        auto* detail = new QLabel(status); detail->setObjectName("deviceState");
        detail->setProperty("online", online);
        detail->setAlignment(Qt::AlignCenter); detail->setWordWrap(true); detailLayout->addWidget(detail); detailLayout->addStretch(); layout->addWidget(detailRow);
        const bool stacked = spatial && (illustrationSide() < 97);
        detailLayout->setDirection(stacked ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight);
        dot->setVisible(!stacked);
        const QString description = role + (device.local ? " · " + tr("This computer") : QString()) + " · " + status;
        name->setAccessibleDescription(description); card->setAccessibleName(device.name); card->setAccessibleDescription(description);
        const QString system = platform == "ubuntu" ? QStringLiteral("Ubuntu")
            : platform == "windows" ? QStringLiteral("Windows")
            : platform == "macos" ? QStringLiteral("macOS") : tr("Operating system unknown");
        card->setToolTip(Qt::convertFromPlainText(device.name + "\n" + system + "\n" + description));
        grid->addWidget(card,spatial ? rows.indexOf(device.position.y()) : listRow++,spatial ? columns.indexOf(device.position.x()) : 0); accessible.append(device.name+": "+description);
    }
    if(devices.isEmpty()) { auto* empty=new QLabel(tr("Your configured computers will appear here.")); empty->setWordWrap(true); grid->addWidget(empty,0,0); }
    m_canvas->setAccessibleDescription(accessible.join("\n"));
}
int WorkspaceDashboard::illustrationSide() const
{
    const int sidebarWidth = width() < 760 ? 160 : 180;
    const int margin = width() < 760 ? 16 : 28;
    return qBound(42, (width()-sidebarWidth-2*margin-12*(m_columns-1)-16)/m_columns-22, height() < 720 ? 100 : 126);
}
QPixmap WorkspaceDashboard::illustration(const QString& platform, int side) const
{
    const auto scale = devicePixelRatioF();
    const int height = qRound(side * .78);
    QPixmap picture(qRound(side * scale), qRound(height * scale));
    picture.setDevicePixelRatio(scale);
    picture.fill(Qt::transparent);
    QPainter painter(&picture);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.scale(side / 128., height / 100.);
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(24,65,66,24));
    painter.drawEllipse(QRectF(33,88,62,7));
    QLinearGradient metal(0,70,0,93);
    metal.setColorAt(0,QColor("#82969d"));
    metal.setColorAt(1,QColor("#c5d1d5"));
    painter.setBrush(metal);
    painter.drawRoundedRect(QRectF(55,69,18,20),2,2);
    painter.drawRoundedRect(QRectF(42,86,44,5),2.5,2.5);
    painter.setBrush(QColor("#22383f"));
    painter.drawRoundedRect(QRectF(7,6,114,71),6,6);
    QLinearGradient panel(12,8,116,74);
    panel.setColorAt(0,QColor("#f5fafb"));
    panel.setColorAt(1,QColor("#c9e3e2"));
    painter.setBrush(panel);
    painter.drawRoundedRect(QRectF(11,10,106,62),3,3);
    if (QStringList{"ubuntu","windows","macos"}.contains(platform))
        QIcon(":/res/icons/platform/" + platform + ".svg").paint(&painter, QRect(50,27,28,28));
    else QIcon(":/res/icons/256x256/weave.png").paint(&painter, QRect(49,26,30,30));
    return picture;
}
void WorkspaceDashboard::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    const int width = event->size().width();
    auto* sidebar = findChild<QFrame*>("workspaceSidebar");
    const int sidebarWidth = width < 760 ? 160 : 180;
    sidebar->setFixedWidth(sidebarWidth);
    for (auto* row : m_canvas->findChildren<QWidget*>("deviceDetailRow")) {
        const bool stacked = m_spatial && illustrationSide() < 97;
        if (auto* box=qobject_cast<QBoxLayout*>(row->layout()))
            box->setDirection(stacked ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight);
        if (auto* dot=row->findChild<QLabel*>("deviceStatusSeparator")) dot->setVisible(!stacked);
    }
    // Keep the settings viewport wide enough after reserving the readable sidebar.
    const int settingsMargin = width < 760 ? 6 : 12;
    m_pages->widget(1)->layout()->setContentsMargins(settingsMargin, 12, settingsMargin, 12);
    auto* home = findChild<QWidget*>("workspaceHome");
    const int margin = width < 760 ? 16 : 28;
    const bool compact = event->size().height() < 720;
    home->layout()->setContentsMargins(margin, compact ? 14 : 28, margin, compact ? 10 : 24);
    home->layout()->setSpacing(compact ? 7 : 12);
    for (const auto* panel : {"sharingControl","transferOverview"}) {
        auto* stack = home->findChild<QWidget*>(panel)->layout();
        stack->setContentsMargins(18,compact ? 10 : 14,18,compact ? 10 : 16);
        stack->setSpacing(compact ? 4 : (QLatin1String(panel) == "sharingControl" ? 6 : 8));
    }
    m_arrange->setMinimumWidth(0);
    m_sharing->setMinimumWidth(width < 760 ? 0 : 150);
    // Reserve the scroll bar and cell gaps before choosing an illustration size.
    const int side=illustrationSide();
    for(auto* label:m_canvas->findChildren<QLabel*>("deviceIllustration")) {
        label->setPixmap(illustration(label->property("platform").toString(), side)); label->setFixedSize(side,qRound(side * .78));
    }
}
void WorkspaceDashboard::setConnectionState(const QString& status, bool running, bool canArrange, bool waiting)
{
    m_status->setText(status);
    m_running = running;
    m_waiting = running && waiting;
    m_canArrange = canArrange;
    m_arrange->setEnabled(canArrange);
    m_arrange->setVisible(canArrange);
    m_layoutNotice->setVisible(!canArrange);
    m_arrange->setToolTip(tr("Arrange your configured computers."));
    updateSharingLabels();
}
void WorkspaceDashboard::setClipboardSharingState(const QString& state)
{
    m_clipboardState = state;
    updateSharingLabels();
}
void WorkspaceDashboard::updateSharingLabels()
{
    m_sharing->setText(m_running ? tr("Pause sharing") : tr("Start sharing"));
    m_keyboardState->setText(m_waiting ? tr("Keyboard and mouse: waiting for connection")
        : m_running ? tr("Keyboard and mouse: sharing enabled") : tr("Keyboard and mouse: sharing paused"));
    m_clipboardStateLabel->setText(tr("Clipboard: %1").arg(m_clipboardState.isEmpty() ? tr("State unknown") : m_clipboardState));
}
void WorkspaceDashboard::setActivity(const QString& status, const QString& time, bool warning)
{
    if (m_activity->property("warning").toBool() != warning) {
        m_activity->setProperty("warning", warning);
        m_activity->style()->unpolish(m_activity);
        m_activity->style()->polish(m_activity);
    }
    m_activityTime->setText(time);
    m_activity->setText(status.isEmpty() ? tr("Copy on one device, then move to the other to paste.") : status);
}

void WorkspaceDashboard::retranslate()
{
    auto* rescue = findChild<QLabel*>("returnShortcut");
    rescue->setText(tr("Return control") + "\nCtrl+Alt+Shift+F12");
    rescue->setToolTip(tr("Use this shortcut on the server keyboard to return the pointer to the server."));
    m_title->setText(tr("My devices")); m_devices->setText(tr("Devices")); m_transfers->setText(tr("Local history")); m_settings->setText(tr("Settings")); m_arrange->setText(tr("Arrange layout")); m_preferences->setText(tr("Application preferences"));
    m_sharingTitle->setText(tr("Sharing control")); m_sharingSettings->setText(tr("Sharing settings")); updateSharingLabels();
    m_layoutNotice->setText(tr("Layout is controlled by the server configuration."));
    m_activityTitle->setText(tr("Clipboard and files"));
    m_inbox->setText(tr("Open inbox"));
    m_historyShortcut->setText(tr("View history"));
    if (m_activityTime->text().isEmpty()) setActivity({});
    m_deviceSignature.clear();
    setDevices(m_deviceData, m_spatial, m_layoutReason);
}
