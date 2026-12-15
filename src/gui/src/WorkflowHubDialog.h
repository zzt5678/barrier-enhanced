#pragma once

#include <QDialog>

class ActionBus;
class QLabel;
class QLineEdit;
class QComboBox;
class QListWidget;
class QPushButton;
class QShowEvent;
class QHideEvent;
class QTabWidget;
class QTextBrowser;
class WorkflowStore;
class ElidingLabel;
class QAction;

class WorkflowHubDialog : public QDialog
{
    Q_OBJECT

public:
    WorkflowHubDialog(WorkflowStore& store, ActionBus& actionBus, QWidget* parent = nullptr);

protected:
    void changeEvent(QEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private slots:
    void refreshAll();
    void updateDetails();
    void updateFilters();
    void copySelected();
    void translateFilters();
    void executeSuggestion();
    void openSelected();
    void saveSelected();
    void revealSelected();
    void captureScreenshot();
    void openInbox();

private:
    QString selectedContextId() const;
    QString selectedSuggestionActionId() const;
    void setDetailHtml(const QString& html, const QString& previewPath);
    bool executeAction(const QString& actionId, const QString& contextId);

private:
    WorkflowStore* m_store;
    ActionBus* m_actionBus;
    ElidingLabel* m_runtimeLabel;
    QLabel* m_capabilityLabel;
    QLabel* m_previewLabel;
    QLineEdit* m_search = nullptr;
    QComboBox* m_kind = nullptr;
    QPushButton* m_copy = nullptr;
    QPushButton* m_save = nullptr;
    QLabel* m_feedback = nullptr;
    QWidget* m_filters = nullptr;
    QTabWidget* m_tabs;
    QListWidget* m_historyList;
    QListWidget* m_suggestionList;
    QListWidget* m_receiptList;
    QTextBrowser* m_detail;
    QAction* m_executeSuggestionButton;
    QAction* m_openButton;
    QAction* m_saveButton;
    QAction* m_revealButton;
};
