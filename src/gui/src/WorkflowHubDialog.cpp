#include "WorkflowHubDialog.h"

#include "ActionBus.h"
#include "WorkflowStore.h"
#include "ElidingLabel.h"
#include "DialogPresentation.h"
#include "WorkflowDisplayText.h"
#include <QEvent>
#include <QMenu>
#include <QSignalBlocker>
#include <QLineEdit>
#include <QComboBox>
#include <QShortcut>
#include <QJsonDocument>
#include <QJsonArray>
#include <QJsonObject>
#include <QTimer>
#include <QLocale>
#include <QFile>
#include <QAction>
#include <QCheckBox>

#include <QDateTime>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QGridLayout>
#include <QHeaderView>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QPixmap>
#include <QPushButton>
#include <QTabWidget>
#include <QTextBrowser>
#include <QUrl>
#include <QVBoxLayout>

namespace {

QString htmlEscape(const QString& text)
{
    QString escaped = text;
    escaped.replace('&', QStringLiteral("&amp;"));
    escaped.replace('<', QStringLiteral("&lt;"));
    escaped.replace('>', QStringLiteral("&gt;"));
    escaped.replace('"', QStringLiteral("&quot;"));
    return escaped;
}

QString itemTitle(const ContextItem& item)
{
    if (item.sensitivity == SensitivityLevel::Sensitive)
        return WorkflowHubDialog::tr("Sensitive content");
    if (item.pathCount > 1)
        return WorkflowHubDialog::tr("%1 and %2 more").arg(item.firstFileName, QString::number(item.pathCount - 1));
    if (item.kind == ContextKind::Image) {
        const int sep = item.summary.indexOf(' ');
        const auto title = item.summary.startsWith("Screenshot ") ?
            WorkflowHubDialog::tr("Screenshot") : WorkflowHubDialog::tr("Image");
        if (sep >= 0) return title + item.summary.mid(sep);
    }
    return item.summary.simplified();
}

QString formatDateTime(const QDateTime& value)
{
    return value.toLocalTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
}

} // namespace

WorkflowHubDialog::WorkflowHubDialog(WorkflowStore& store, ActionBus& actionBus, QWidget* parent) :
    QDialog(parent),
    m_store(&store),
    m_actionBus(&actionBus),
    m_runtimeLabel(new ElidingLabel(this)),
    m_capabilityLabel(new QLabel(this)),
    m_previewLabel(new QLabel(this)),
    m_tabs(new QTabWidget(this)),
    m_historyList(new QListWidget(this)),
    m_suggestionList(new QListWidget(this)),
    m_receiptList(new QListWidget(this)),
    m_detail(new QTextBrowser(this)),
    m_executeSuggestionButton(new QAction(tr("Execute Suggestion"), this)),
    m_openButton(new QAction(tr("Open"), this)),
    m_saveButton(new QAction(tr("Save to Inbox"), this)),
    m_revealButton(new QAction(tr("Reveal"), this))
{
    setWindowTitle(tr("Weave Local History"));
    resize(860, 620);
    setObjectName(QStringLiteral("WorkflowHubDialog"));
    m_runtimeLabel->setObjectName(QStringLiteral("workflowRuntime"));
    m_capabilityLabel->setWordWrap(true);
    m_runtimeLabel->setTextFormat(Qt::PlainText);
    m_capabilityLabel->setTextFormat(Qt::PlainText);

    m_previewLabel->setAlignment(Qt::AlignCenter);
    m_previewLabel->setMinimumHeight(140);
    m_previewLabel->setText(tr("No preview"));
    m_previewLabel->setObjectName(QStringLiteral("m_pWorkflowPreview"));

    m_tabs->addTab(m_historyList, tr("History"));
    m_tabs->addTab(m_suggestionList, tr("Suggestions"));
    m_tabs->addTab(m_receiptList, tr("Local actions"));
    m_tabs->setObjectName(QStringLiteral("m_pWorkflowTabs"));
    m_receiptList->setWordWrap(true); m_receiptList->setTextElideMode(Qt::ElideNone);
    m_receiptList->setItemDelegate(new WorkflowReceiptDelegate(m_receiptList));
    m_receiptList->setResizeMode(QListView::Adjust); m_receiptList->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_receiptList->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    m_detail->setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);

    auto* titleLabel = new QLabel(tr("Local history"), this);
    titleLabel->setObjectName(QStringLiteral("m_pLabelWorkflowSectionTitle"));
    auto* subtitleLabel = new QLabel(
        tr("Clipboard items and local action records. Records do not confirm delivery to another device."),
        this);
    subtitleLabel->setObjectName(QStringLiteral("m_pLabelReceiptSummary"));
    subtitleLabel->setWordWrap(true);

    auto* headerLayout = new QVBoxLayout;
    auto* titleRow = new QHBoxLayout;
    auto* record = new QCheckBox(tr("Record new copies"), this);
    record->setObjectName("recordHistory");
    record->setChecked(m_store->historyEnabled());
    titleRow->addWidget(titleLabel);
    titleRow->addStretch();
    titleRow->addWidget(record);
    headerLayout->addLayout(titleRow);
    connect(record, &QCheckBox::clicked, m_store, &WorkflowStore::setHistoryEnabled);
    connect(m_store, &WorkflowStore::historyEnabledChanged, this, [this,record](bool enabled){
        record->setChecked(enabled);
        refreshAll();
    });
    headerLayout->addWidget(subtitleLabel);
    headerLayout->addWidget(m_runtimeLabel);
    headerLayout->addWidget(m_capabilityLabel);
    // Technical diagnostics remain available through the header tooltip.
    m_runtimeLabel->hide(); m_capabilityLabel->hide();

    auto* contentLayout = new QHBoxLayout;
    contentLayout->setObjectName("historyContentLayout");
    contentLayout->setSpacing(18);
    auto* leftCard = new QFrame(this);
    leftCard->setObjectName(QStringLiteral("workflowCard"));
    leftCard->setFrameShape(QFrame::StyledPanel);
    leftCard->setFrameShadow(QFrame::Raised);
    auto* leftLayout = new QVBoxLayout(leftCard);
    auto* leftTitle = new QLabel(tr("Collected Context"), leftCard);
    leftTitle->setObjectName(QStringLiteral("m_pLabelWorkflowSectionTitle"));
    auto* leftSubtitle = new QLabel(tr("Switch between history, suggestions, and receipts without leaving the desktop."), leftCard);
    leftSubtitle->setObjectName(QStringLiteral("m_pLabelReceiptSummary"));
    leftSubtitle->setWordWrap(true);
    leftLayout->addWidget(leftTitle);
    leftLayout->addWidget(leftSubtitle);
    leftTitle->hide(); leftSubtitle->hide();
    m_filters = new QWidget;
    auto* filters = new QHBoxLayout(m_filters);
    filters->setContentsMargins(0,0,0,0);
    m_search = new QLineEdit;
    m_search->setObjectName("historySearch");
    m_search->setClearButtonEnabled(true);
    m_search->setMaxLength(256);
    m_search->setMinimumWidth(60);
    m_kind = new QComboBox;
    m_kind->setObjectName("historyKind");
    m_kind->addItems({"", "", "", ""});
    filters->addWidget(m_search,1);
    filters->addWidget(m_kind);
    leftLayout->addWidget(m_filters);
    leftLayout->addWidget(m_tabs, 1);
    m_historyList->setObjectName("historyItems");
    m_historyList->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_historyList->setTextElideMode(Qt::ElideRight);
    m_historyList->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    m_historyList->setUniformItemSizes(true);
    contentLayout->addWidget(leftCard, 2);

    auto* rightCard = new QFrame(this);
    rightCard->setObjectName(QStringLiteral("workflowCard"));
    rightCard->setFrameShape(QFrame::StyledPanel);
    rightCard->setFrameShadow(QFrame::Raised);
    auto* detailLayout = new QVBoxLayout;
    auto* detailTitle = new QLabel(tr("Inspector"), rightCard);
    detailTitle->setObjectName(QStringLiteral("m_pLabelWorkflowSectionTitle"));
    auto* detailSubtitle = new QLabel(tr("Preview payloads, inspect transfer metadata, and execute the next step from one place."), rightCard);
    detailSubtitle->setObjectName(QStringLiteral("m_pLabelReceiptSummary"));
    detailSubtitle->setWordWrap(true);
    detailLayout->addWidget(detailTitle);
    detailLayout->addWidget(detailSubtitle);
    detailSubtitle->hide();
    detailLayout->addWidget(m_previewLabel);
    detailLayout->addWidget(m_detail, 1);
    rightCard->setLayout(detailLayout);
    contentLayout->addWidget(rightCard, 3);

    m_feedback = new QLabel;
    m_feedback->setObjectName("historyFeedback");
    m_feedback->setTextFormat(Qt::PlainText);
    m_feedback->setWordWrap(true);
    m_feedback->hide();
    detailLayout->addWidget(m_feedback);
    auto* actionLayout = new QHBoxLayout;
    actionLayout->setObjectName("historyActionsLayout");
    auto* screenshotButton = new QAction(tr("Capture Screenshot"), this);
    auto* inboxButton = new QAction(tr("Open Inbox"), this);
    auto* moreButton = new QPushButton(tr("Actions"), this);
    moreButton->setObjectName("historyActionsButton");
    auto* menu = new QMenu(moreButton);
    menu->addActions({m_executeSuggestionButton, m_openButton, m_saveButton, m_revealButton});
    menu->addSeparator();
    menu->addActions({screenshotButton, inboxButton});
    moreButton->setMenu(menu);
    auto* cancelSaveButton = new QPushButton(tr("Cancel Save"), this);
    cancelSaveButton->setObjectName("cancelInboxSaveButton");
    cancelSaveButton->setVisible(m_actionBus->inboxSaveRunning());
    cancelSaveButton->setToolTip(tr("Cancel the active inbox save; completed files are kept."));
    connect(cancelSaveButton, &QPushButton::clicked, m_actionBus, &ActionBus::cancelInboxSave);
    auto* closeButton = new QPushButton(tr("Close"), this);
    const QList<QPair<QObject*, const char*>> translatedWidgets {
        {titleLabel, "Local history"},
        {subtitleLabel, "Clipboard items and local action records. Records do not confirm delivery to another device."},
        {leftTitle, "Collected Context"},
        {leftSubtitle, "Switch between history, suggestions, and receipts without leaving the desktop."},
        {detailTitle, "Inspector"},
        {detailSubtitle, "Preview payloads, inspect transfer metadata, and execute the next step from one place."},
        {m_executeSuggestionButton, "Execute Suggestion"}, {m_openButton, "Open"},
        {m_saveButton, "Save to Inbox"}, {m_revealButton, "Reveal"},
        {screenshotButton, "Capture Screenshot"}, {inboxButton, "Open Inbox"},
        {cancelSaveButton, "Cancel Save"}, {closeButton, "Close"}, {moreButton, "Actions"}
    };
    for (const auto& entry : translatedWidgets) entry.first->setProperty("translationSource", entry.second);
    m_copy = new QPushButton(tr("Copy again"));
    m_copy->setObjectName("historyCopy");
    m_copy->setProperty("primary",true);
    m_save = new QPushButton(tr("Save to Inbox"));
    m_save->setObjectName("historySave");
    actionLayout->addWidget(m_copy);
    actionLayout->addWidget(m_save);
    actionLayout->addWidget(moreButton);
    actionLayout->addWidget(cancelSaveButton);
    actionLayout->addStretch();
    actionLayout->addWidget(closeButton);
    actionLayout->setSpacing(10);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(20, 20, 20, 20);
    root->setSpacing(18);
    auto* body = new QWidget(this);
    body->setObjectName("historyBody");
    auto* bodyLayout = new QVBoxLayout(body);
    bodyLayout->setContentsMargins(0, 0, 0, 0);
    bodyLayout->addLayout(headerLayout);
    bodyLayout->addLayout(contentLayout, 1);
    auto* scroll = new QScrollArea(this);
    scroll->setObjectName("historyBodyScroll");
    scroll->setStyleSheet("QScrollArea#historyBodyScroll, QWidget#historyBody { background: #f5f8f8; }");
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setMinimumHeight(120);
    scroll->setWidget(body);
    root->addWidget(scroll, 1);
    root->addLayout(actionLayout);

    translateFilters();
    connect(m_tabs, &QTabWidget::currentChanged, this, &WorkflowHubDialog::updateFilters);
    connect(m_search, &QLineEdit::textChanged, this, &WorkflowHubDialog::updateFilters);
    connect(m_kind, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &WorkflowHubDialog::updateFilters);
    connect(m_copy, &QPushButton::clicked, this, &WorkflowHubDialog::copySelected);
    connect(m_save, &QPushButton::clicked, this, &WorkflowHubDialog::saveSelected);
    auto* find = new QShortcut(QKeySequence::Find, this);
    connect(find, &QShortcut::activated, this, [this] {
        m_tabs->setCurrentIndex(0); m_search->setFocus(); m_search->selectAll();
    });
    auto* copy = new QShortcut(QKeySequence::Copy, m_historyList);
    copy->setContext(Qt::WidgetShortcut);
    connect(copy, &QShortcut::activated, this, &WorkflowHubDialog::copySelected);
    connect(m_search, &QLineEdit::returnPressed, this, [this] {
        if (m_historyList->currentItem()) m_historyList->setFocus();
    });
    for (auto* button : findChildren<QPushButton*>()) button->setAutoDefault(false);
    connect(m_actionBus, &ActionBus::inboxProgress, this, [this](qint64 bytes, int count) {
        if (!m_actionBus->inboxSaveRunning()) return;
        m_feedback->setText(tr("Saving · %1 entries · %2 written").arg(count).arg(QLocale().formattedDataSize(bytes)));
        m_feedback->show();
    });
    connect(m_actionBus, &ActionBus::inboxSaveFinished, this, [this](const QString&, bool ok, const QString& detail) {
        m_feedback->setText(ok ? tr("Saved in the inbox") : tr("Save stopped. See local actions for details."));
        m_feedback->setToolTip(Qt::convertFromPlainText(detail));
        m_feedback->show();
    });
    connect(m_historyList, &QListWidget::currentItemChanged, this, &WorkflowHubDialog::updateDetails);
    connect(m_suggestionList, &QListWidget::currentItemChanged, this, &WorkflowHubDialog::updateDetails);
    connect(m_receiptList, &QListWidget::currentItemChanged, this, &WorkflowHubDialog::updateDetails);
    connect(m_suggestionList, &QListWidget::itemDoubleClicked, this, &WorkflowHubDialog::executeSuggestion);
    connect(m_historyList, &QListWidget::itemDoubleClicked, this, &WorkflowHubDialog::copySelected);
    connect(m_executeSuggestionButton, &QAction::triggered, this, &WorkflowHubDialog::executeSuggestion);
    connect(m_openButton, &QAction::triggered, this, &WorkflowHubDialog::openSelected);
    connect(m_saveButton, &QAction::triggered, this, &WorkflowHubDialog::saveSelected);
    connect(m_revealButton, &QAction::triggered, this, &WorkflowHubDialog::revealSelected);
    connect(screenshotButton, &QAction::triggered, this, &WorkflowHubDialog::captureScreenshot);
    connect(inboxButton, &QAction::triggered, this, &WorkflowHubDialog::openInbox);
    connect(closeButton, &QPushButton::clicked, this, &QDialog::accept);

    connect(m_store, &WorkflowStore::historyChanged, this, &WorkflowHubDialog::refreshAll);
    connect(m_store, &WorkflowStore::suggestionsChanged, this, &WorkflowHubDialog::refreshAll);
    connect(m_store, &WorkflowStore::receiptsChanged, this, &WorkflowHubDialog::refreshAll);
    connect(m_store, &WorkflowStore::runtimeModeChanged, this, &WorkflowHubDialog::refreshAll);
    // The store publishes its completion receipt before inboxSaveFinished.
    // Refreshing again here would hide the final feedback immediately.

    refreshAll();
    DialogPresentation::fit(this, QSize(920, 700));
}

void WorkflowHubDialog::changeEvent(QEvent* event)
{
    if (event->type() == QEvent::LanguageChange) {
        setWindowTitle(tr("Weave Local History"));
        translateFilters();
        m_tabs->setTabText(0, tr("History"));
        m_tabs->setTabText(1, tr("Suggestions"));
        m_tabs->setTabText(2, tr("Local actions"));
        for (auto* widget : findChildren<QObject*>()) {
            const QByteArray source = widget->property("translationSource").toByteArray();
            if (source.isEmpty()) continue;
            if (auto* label = qobject_cast<QLabel*>(widget)) label->setText(tr(source.constData()));
            if (auto* button = qobject_cast<QPushButton*>(widget)) button->setText(tr(source.constData()));
            if (auto* action = qobject_cast<QAction*>(widget)) action->setText(tr(source.constData()));
        }
        refreshAll();
    }
    QDialog::changeEvent(event);
}

void WorkflowHubDialog::resizeEvent(QResizeEvent* event)
{
    auto* content = findChild<QHBoxLayout*>("historyContentLayout");
    if (content) content->setDirection(width() < 720 ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight);
    m_tabs->setMaximumHeight(width() < 720 ? 140 : QWIDGETSIZE_MAX);
    QDialog::resizeEvent(event);
}

void WorkflowHubDialog::showEvent(QShowEvent* event)
{
    m_store->setInteractiveSessionOpen(true);
    QDialog::showEvent(event);
    refreshAll();
}

void WorkflowHubDialog::hideEvent(QHideEvent* event)
{
    m_store->setInteractiveSessionOpen(false);
    QDialog::hideEvent(event);
}

void WorkflowHubDialog::refreshAll()
{
    const QString selectedHistoryId = m_historyList->currentItem()
        ? m_historyList->currentItem()->data(Qt::UserRole).toString()
        : QString();
    const QString selectedSuggestionId = m_suggestionList->currentItem()
        ? m_suggestionList->currentItem()->data(Qt::UserRole).toString()
        : QString();
    const QString selectedReceiptId = m_receiptList->currentItem()
        ? m_receiptList->currentItem()->data(Qt::UserRole).toString() : QString();

    m_runtimeLabel->setText(tr("Runtime: %1 | Inbox: %2")
        .arg(workflowDisplayText(m_store->runtimeModeText()), m_store->inboxDir()));
    QStringList capabilities;
    for (const auto& capability : m_store->capabilities()) capabilities << workflowDisplayText(capability);
    m_capabilityLabel->setText(tr("Capabilities: %1").arg(capabilities.join(QStringLiteral(", "))));
    m_capabilityLabel->setToolTip(m_store->capabilities().join(QStringLiteral(", ")));
    findChild<QLabel*>("m_pLabelReceiptSummary")->setToolTip(m_runtimeLabel->text() + "\n" + m_capabilityLabel->text());

    findChild<QLabel*>("m_pLabelReceiptSummary")->setText(m_store->historyEnabled()
        ? tr("Double-click an item to copy it again. Local history is separate from sharing.")
        : tr("New copies are not recorded. Sharing between devices is unchanged."));
    const QSignalBlocker historySignals(m_historyList);
    const QSignalBlocker suggestionSignals(m_suggestionList);
    const QSignalBlocker receiptSignals(m_receiptList);
    m_historyList->clear();
    for (const ContextItem& item : m_store->history()) {
        auto* listItem = new QListWidgetItem(
            QStringLiteral("%1   ·   %2\n%3").arg(workflowDisplayText(contextKindText(item.kind)),
                item.createdAt.toLocalTime().toString("HH:mm"),
                itemTitle(item)),
            m_historyList);
        listItem->setData(Qt::UserRole, item.id);
        listItem->setData(Qt::UserRole + 1, static_cast<int>(item.kind));
        listItem->setData(Qt::AccessibleTextRole, listItem->text());
        if (item.sensitivity == SensitivityLevel::Sensitive) {
            listItem->setToolTip(tr("Sensitive content. Confirmation is required for risky actions."));
        }
        if (item.id == selectedHistoryId) {
            m_historyList->setCurrentItem(listItem);
        }
    }

    m_suggestionList->clear();
    for (const SuggestionCard& card : m_store->suggestions()) {
        const auto* origin = m_store->contextById(card.contextId);
        auto* listItem = new QListWidgetItem(
            QStringLiteral("%1 · %2").arg(workflowDisplayText(m_actionBus->labelForAction(card.actionId)),
                                         origin ? itemTitle(*origin) : card.previewText),
            m_suggestionList);
        listItem->setData(Qt::UserRole, card.id);
        if (card.requiresConfirmation) {
            listItem->setToolTip(tr("Requires confirmation."));
        }
        if (card.id == selectedSuggestionId) {
            m_suggestionList->setCurrentItem(listItem);
        }
    }

    m_receiptList->clear();
    for (const TransferReceipt& receipt : m_store->receipts()) {
        auto* listItem = new QListWidgetItem(
            QStringLiteral("[%1] %2").arg(workflowReceiptStatus(receipt), workflowReceiptDetail(receipt)),
            m_receiptList);
        listItem->setToolTip(Qt::convertFromPlainText(listItem->text()));
        listItem->setData(Qt::AccessibleDescriptionRole, listItem->text());
        listItem->setData(Qt::UserRole, receipt.id);
        if (receipt.id == selectedReceiptId) m_receiptList->setCurrentItem(listItem);
    }

    for (auto* list : {m_historyList, m_suggestionList, m_receiptList})
        if (list->currentRow() < 0 && list->count() > 0) list->setCurrentRow(0);
    updateFilters();
}

void WorkflowHubDialog::translateFilters()
{
    findChild<QCheckBox*>("recordHistory")->setText(tr("Record new copies"));
    m_search->setPlaceholderText(tr("Search history"));
    m_search->setAccessibleName(tr("Search history"));
    m_kind->setAccessibleName(tr("Item type"));
    const QSignalBlocker blocker(m_kind);
    m_kind->setItemText(0,tr("All types"));
    m_kind->setItemText(1,tr("Text and links"));
    m_kind->setItemText(2,tr("Images"));
    m_kind->setItemText(3,tr("Files and folders"));
    m_copy->setText(tr("Copy again"));
    m_copy->setToolTip(tr("Copy the selected item to this device’s clipboard"));
    m_save->setText(tr("Save to Inbox"));
}

void WorkflowHubDialog::updateFilters()
{
    m_filters->setVisible(m_tabs->currentIndex() == 0);
    const int filter = m_kind->currentIndex();
    const auto search = m_search->text().trimmed();
    const QSignalBlocker blocker(m_historyList);
    int first = -1;
    for (int row=0; row<m_historyList->count(); ++row) {
        auto* entry=m_historyList->item(row);
        const auto kind=static_cast<ContextKind>(entry->data(Qt::UserRole + 1).toInt());
        const bool match = filter == 0 || (filter == 1 && (kind == ContextKind::Text || kind == ContextKind::Link)) ||
            (filter == 2 && kind == ContextKind::Image) ||
            (filter == 3 && (kind == ContextKind::File || kind == ContextKind::Folder));
        const bool visible = match && entry->text().contains(search,Qt::CaseInsensitive);
        entry->setHidden(!visible);
        if (visible && first < 0) first=row;
    }
    if (!m_historyList->currentItem() || m_historyList->currentItem()->isHidden())
        m_historyList->setCurrentRow(first);
    updateDetails();
}

void WorkflowHubDialog::copySelected()
{
    const auto id = selectedContextId();
    if (id.isEmpty() || !m_copy->isEnabled()) return;
    QString error;
    const bool ok=m_actionBus->execute("copy_again",id,this,&error);
    m_feedback->setToolTip({});
    m_feedback->setText(ok ? tr("Copied to this clipboard") : error);
    m_feedback->show();
}

void WorkflowHubDialog::updateDetails()
{
    QString contextId = selectedContextId();
    QString previewPath;
    QString html;

    const auto* current = m_store->contextById(contextId);
    if (current && m_tabs->currentWidget() != m_receiptList) {
        const auto& item = *current;
        previewPath = item.previewRef;
        const bool secret=item.sensitivity==SensitivityLevel::Sensitive;
        html = QStringLiteral("<h3>%1</h3><p>%2 &nbsp; · &nbsp; %3</p>")
            .arg(workflowDisplayText(contextKindText(item.kind)).toHtmlEscaped(),
                (item.byteSize < 1024 ? tr("%1 bytes").arg(item.byteSize) :
                    QLocale().formattedDataSize(item.byteSize)).toHtmlEscaped(),formatDateTime(item.createdAt));
        if (secret) {
            html += "<p>"+tr("Sensitive content is hidden. Copying requires confirmation.").toHtmlEscaped()+"</p>";
        } else if (!item.payloadAvailable || !QFileInfo::exists(item.payloadRef)) {
            html += "<p>"+tr("This item is no longer available.").toHtmlEscaped()+"</p>";
        } else if (item.kind==ContextKind::Text || item.kind==ContextKind::Link) {
            QFile f(item.payloadRef);
            if (!QFileInfo(f).isSymLink() && f.open(QIODevice::ReadOnly)) {
                const auto sample=f.read(8192);
                html += "<pre style='white-space:pre-wrap;font-family: Menlo, Consolas, DejaVu Sans Mono, Apple Color Emoji, Segoe UI Emoji, Noto Color Emoji, Noto Sans CJK SC'>"+QString::fromUtf8(sample).toHtmlEscaped()+"</pre>";
                if (!f.atEnd()) html += "<p>"+tr("Preview shortened. Copy again keeps the full text.").toHtmlEscaped()+"</p>";
            }
        } else if (item.kind==ContextKind::File || item.kind==ContextKind::Folder) {
            const auto paths=QJsonDocument::fromJson(m_store->fetchContextPayload(item.id)).object().value("paths").toArray();
            html += "<p>"+tr("%1 selected").arg(paths.size()).toHtmlEscaped()+"</p>";
            for(int i=0;i<qMin(32,paths.size());++i)
                html += "<p>"+paths[i].toString().toHtmlEscaped()+"</p>";
            if(paths.size()>32) html += "<p>"+tr("And %1 more").arg(paths.size()-32)+"</p>";
        } else html += "<p>"+itemTitle(item).toHtmlEscaped()+"</p>";
    }

    if (html.isEmpty() && m_tabs->currentWidget() == m_receiptList && m_receiptList->currentItem()) {
        const QString receiptId = m_receiptList->currentItem()->data(Qt::UserRole).toString();
        for (const TransferReceipt& receipt : m_store->receipts()) {
            if (receipt.id == receiptId) {
                html = tr(
                    "<h3>%1</h3><p><b>Action:</b> %2<br><b>Detail:</b> %3<br><b>Time:</b> %4</p>")
                    .arg(htmlEscape(workflowReceiptStatus(receipt)),
                         htmlEscape(workflowDisplayText(m_actionBus->labelForAction(receipt.actionId))),
                         htmlEscape(workflowReceiptDetail(receipt)),
                         formatDateTime(receipt.createdAt));
                break;
            }
        }
    }

    if (html.isEmpty()) {
        if (m_tabs->currentWidget() == m_historyList && m_historyList->count() == 0)
            html = tr("<p>No clipboard history yet. When history is enabled, copied items appear here. You can also capture a screenshot from Actions.</p>");
        else if (m_tabs->currentWidget() == m_historyList && !m_historyList->currentItem())
            html = "<p>"+tr("No matches. Try another search or file type.")+"</p>";
        else if (m_tabs->currentWidget() == m_suggestionList && m_suggestionList->count() == 0)
            html = tr("<p>No suggestions yet. Suggestions appear for supported items in local history.</p>");
        else if (m_tabs->currentWidget() == m_receiptList && m_receiptList->count() == 0)
            html = tr("<p>No local action records yet. These records describe actions on this computer, not delivery confirmation.</p>");
        else html = tr("<p>Select a history item, suggestion, or receipt.</p>");
    }

    setDetailHtml(html, previewPath);

    const bool hasContext = current && current->payloadAvailable;
    const bool saving = m_actionBus->inboxSaveRunning();
    if (!saving) m_feedback->hide();
    m_copy->setVisible(hasContext && m_tabs->currentWidget() == m_historyList);
    m_copy->setEnabled(hasContext);
    m_save->setVisible(hasContext && !saving && current->sensitivity != SensitivityLevel::Sensitive &&
                       m_tabs->currentWidget() == m_historyList);
    if (saving && !m_feedback->isVisible()) {
        m_feedback->setText(tr("Saving to the inbox…"));
        m_feedback->show();
    }
    m_openButton->setEnabled(hasContext && current->sensitivity != SensitivityLevel::Sensitive);
    m_saveButton->setEnabled(hasContext && !saving && current->sensitivity != SensitivityLevel::Sensitive);
    m_revealButton->setEnabled(hasContext && current->sensitivity != SensitivityLevel::Sensitive);
    m_executeSuggestionButton->setEnabled(m_tabs->currentWidget() == m_suggestionList &&
                                          m_suggestionList->currentItem() != nullptr);
    for (auto* action : {m_openButton, m_saveButton, m_revealButton}) action->setVisible(hasContext);
    m_executeSuggestionButton->setVisible(m_tabs->currentWidget() == m_suggestionList &&
                                         m_suggestionList->currentItem() != nullptr);
    findChild<QPushButton*>("cancelInboxSaveButton")->setVisible(m_actionBus->inboxSaveRunning());
}

void WorkflowHubDialog::executeSuggestion()
{
    const QString actionId = selectedSuggestionActionId();
    const QString contextId = selectedContextId();
    if (!actionId.isEmpty() && !contextId.isEmpty()) {
        executeAction(actionId, contextId);
    }
}

void WorkflowHubDialog::openSelected()
{
    const QString contextId = selectedContextId();
    if (contextId.isEmpty()) {
        return;
    }

    const ContextItem* item = m_store->contextById(contextId);
    const QString actionId = item && item->kind == ContextKind::Link
        ? QStringLiteral("open_link")
        : QStringLiteral("open_file");
    executeAction(actionId, contextId);
}

void WorkflowHubDialog::saveSelected()
{
    const QString contextId = selectedContextId();
    if (!contextId.isEmpty()) {
        executeAction(QStringLiteral("save_to_inbox"), contextId);
    }
}

void WorkflowHubDialog::revealSelected()
{
    const QString contextId = selectedContextId();
    if (!contextId.isEmpty()) {
        executeAction(QStringLiteral("reveal_in_folder"), contextId);
    }
}

void WorkflowHubDialog::captureScreenshot()
{
    executeAction(QStringLiteral("capture_screenshot"), QString());
}

void WorkflowHubDialog::openInbox()
{
    QDesktopServices::openUrl(QUrl::fromLocalFile(m_store->inboxDir()));
}

QString WorkflowHubDialog::selectedContextId() const
{
    if (m_tabs->currentWidget() == m_historyList && m_historyList->currentItem()) {
        return m_historyList->currentItem()->data(Qt::UserRole).toString();
    }

    if (m_tabs->currentWidget() == m_suggestionList && m_suggestionList->currentItem()) {
        const QString suggestionId = m_suggestionList->currentItem()->data(Qt::UserRole).toString();
        const SuggestionCard* card = m_store->suggestionById(suggestionId);
        return card ? card->contextId : QString();
    }

    if (m_tabs->currentWidget() == m_receiptList && m_receiptList->currentItem()) {
        const QString receiptId = m_receiptList->currentItem()->data(Qt::UserRole).toString();
        for (const TransferReceipt& receipt : m_store->receipts()) {
            if (receipt.id == receiptId) {
                return receipt.contextId;
            }
        }
    }

    return QString();
}

QString WorkflowHubDialog::selectedSuggestionActionId() const
{
    if (m_tabs->currentWidget() != m_suggestionList || m_suggestionList->currentItem() == nullptr) {
        return QString();
    }

    const QString suggestionId = m_suggestionList->currentItem()->data(Qt::UserRole).toString();
    const SuggestionCard* card = m_store->suggestionById(suggestionId);
    return card ? card->actionId : QString();
}

void WorkflowHubDialog::setDetailHtml(const QString& html, const QString& previewPath)
{
    m_detail->setHtml(html);
    m_previewLabel->setVisible(!previewPath.isEmpty() && QFileInfo::exists(previewPath));
    if (!previewPath.isEmpty() && QFileInfo::exists(previewPath)) {
        QPixmap preview(previewPath);
        m_previewLabel->setPixmap(preview.scaled(
            m_previewLabel->width(),
            qMax(96, m_previewLabel->height()),
            Qt::KeepAspectRatio,
            Qt::SmoothTransformation));
    }
    else {
        m_previewLabel->setPixmap(QPixmap());
        m_previewLabel->setText(tr("No preview"));
    }
}

bool WorkflowHubDialog::executeAction(const QString& actionId, const QString& contextId)
{
    QString errorMessage;
    const bool ok = m_actionBus->execute(actionId, contextId, this, &errorMessage);
    if (!ok && !errorMessage.isEmpty()) {
        QMessageBox::warning(this, tr("Workflow Action Failed"), errorMessage);
    }
    refreshAll();
    return ok;
}
