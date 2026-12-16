#include "WorkflowHubDialog.h"
#include "WorkflowStore.h"
#include "ActionBus.h"
#include "AppConfig.h"
#include "ElidingLabel.h"
#include <gtest/gtest.h>
#include <QApplication>
#include <QFile>
#include <QPushButton>
#include <QTemporaryDir>
#include <QSettings>
#include <QSet>
#include <QScrollArea>
#include <QTabWidget>
#include <QListWidget>
#include <QMenu>
#include <QElapsedTimer>
#include <QThread>

TEST(WorkflowHubDialogTests, EmptyHistoryLeavesMostHeightForContentAndOnlyApplicableActions)
{
    QTemporaryDir temporary;
    QSettings settings(temporary.filePath("config.ini"), QSettings::IniFormat);
    AppConfig config(&settings);
    WorkflowStore store(config);
    ActionBus bus(store);
    WorkflowHubDialog dialog(store,bus);
    QFile style(":/res/styles/dark.qss"); ASSERT_TRUE(style.open(QIODevice::ReadOnly));
    dialog.setStyleSheet(QString::fromUtf8(style.readAll()));
    dialog.resize(620,500); dialog.show(); QApplication::processEvents();
    QSet<int> rows;
    for (auto* button : dialog.findChildren<QPushButton*>()) {
        if (!button->isVisible()) continue;
        rows.insert(button->mapTo(&dialog,QPoint()).y());
        EXPECT_GE(button->width(),button->sizeHint().width()) << button->text().toStdString();
    }
    EXPECT_EQ(rows.size(),1);
    auto* body = dialog.findChild<QScrollArea*>("historyBodyScroll");
    ASSERT_NE(nullptr, body);
    EXPECT_GE(body->height(), dialog.height() * 0.75);
    EXPECT_FALSE(dialog.findChild<QPushButton*>("cancelInboxSaveButton") && dialog.findChild<QPushButton*>("cancelInboxSaveButton")->isVisible());
    EXPECT_LE(dialog.width(),760);
    const QString preview=qEnvironmentVariable("WEAVE_WORKFLOW_PREVIEW");
    if(!preview.isEmpty()) EXPECT_TRUE(dialog.grab().save(preview));
}

TEST(WorkflowHubDialogTests, LongRuntimePathDoesNotForceWideDialog)
{
    QTemporaryDir temporary;
    QSettings settings(temporary.filePath("config.ini"), QSettings::IniFormat);
    AppConfig config(&settings); WorkflowStore store(config); ActionBus bus(store);
    WorkflowHubDialog dialog(store,bus);
    auto* label=dialog.findChild<QLabel*>("workflowRuntime");
    ASSERT_NE(nullptr,label);
    const QString path=QString("/inbox/")+QString(600,'x');
    auto* eliding=dynamic_cast<ElidingLabel*>(label); ASSERT_NE(nullptr,eliding);
    eliding->setText(path); dialog.resize(760,640); dialog.show(); QApplication::processEvents();
    // show refreshes live data; test the same public label boundary after that refresh.
    eliding->setText(path); QApplication::processEvents();
    EXPECT_EQ(path,eliding->toolTip());
    EXPECT_LE(dialog.minimumSizeHint().width(),760);
    EXPECT_NE(path,eliding->text());
}

TEST(WorkflowHubDialogTests, ContextMenuAndCancelFollowRealLocalSaveLifecycle)
{
    QTemporaryDir temporary;
    QSettings settings(temporary.filePath("config.ini"), QSettings::IniFormat);
    AppConfig config(&settings); WorkflowStore store(config); ActionBus bus(store);
    const QString id = store.testAddTextContext("Isolated local save test");
    WorkflowHubDialog dialog(store, bus);
    dialog.show(); QApplication::processEvents();
    auto* list = qobject_cast<QListWidget*>(dialog.findChild<QTabWidget*>()->widget(0));
    ASSERT_GT(list->count(), 0);
    list->setCurrentRow(0);
    auto* menu = dialog.findChild<QPushButton*>("historyActionsButton")->menu();
    ASSERT_NE(nullptr, menu);
    bool saveAvailable = false;
    for (auto* action : menu->actions())
        if (action->text() == "Save to Inbox") saveAvailable = action->isVisible() && action->isEnabled();
    EXPECT_TRUE(saveAvailable);
    auto* cancel = dialog.findChild<QPushButton*>("cancelInboxSaveButton");
    EXPECT_FALSE(cancel->isVisible());
    QString error;
    ASSERT_TRUE(bus.execute("save_to_inbox", id, &dialog, &error)) << error.toStdString();
    EXPECT_TRUE(bus.inboxSaveRunning()); EXPECT_TRUE(cancel->isVisible());
    QElapsedTimer deadline; deadline.start();
    while (bus.inboxSaveRunning() && deadline.elapsed() < 3000) {
        QApplication::processEvents(); QThread::msleep(1);
    }
    ASSERT_FALSE(bus.inboxSaveRunning());
    QApplication::processEvents(); EXPECT_FALSE(cancel->isVisible());
    EXPECT_EQ(QString("save_to_inbox"), store.receipts().front().actionId);
}

#include "BarrierLocale.h"
#include <QClipboard>
#include <QMimeData>
#include <QLineEdit>
#include <QComboBox>
#include <QTextBrowser>

TEST(WorkflowHubDialogTests, SearchCopySaveAndFileRecoveryOnIsolatedClipboard)
{
    // Never write to an actual system pasteboard, even during an ad hoc test run.
    if (QGuiApplication::platformName() != "offscreen") GTEST_SKIP();
    QTemporaryDir temp; ASSERT_TRUE(temp.isValid());
    QSettings settings(temp.filePath("settings.ini"), QSettings::IniFormat);
    settings.setValue("workflowEnabled",true);
    AppConfig config(&settings); WorkflowStore store(config); ActionBus bus(store);
    auto* board=QApplication::clipboard();
    store.attachClipboard(board);
    const QString sample=QString::fromUtf8("  def greet(name):\n      print(\"你好 👋\", name)\n\n  ");
    const QString id=store.testAddTextContext(sample);
    store.testAddTextContext("https://example.invalid/work");
    store.testAddTextContext("Weekly notes · 09:15");
    const auto f1=temp.filePath(QString::fromUtf8("报告 #1.txt"));
    const auto f2=temp.filePath(QString::fromUtf8("照片 100%.png"));
    QFile a(f1),b(f2);
    ASSERT_TRUE(a.open(QIODevice::WriteOnly)); ASSERT_TRUE(b.open(QIODevice::WriteOnly));
    a.write("hello"); b.write("world"); a.close();b.close();
    QMimeData files;
    const QList<QUrl> urls{QUrl::fromLocalFile(f1),QUrl::fromLocalFile(f2)};
    files.setUrls(urls);store.testConsumeClipboardMime(&files);
    const auto fileId=store.history().first().id;
    QImage im(128,72,QImage::Format_RGB32); im.fill(QColor("#19786c"));
    QString imageId; ASSERT_TRUE(store.addCapturedImageContext(im,&imageId));
    WorkflowHubDialog dialog(store,bus);
    QFile style(":/res/styles/dark.qss"); ASSERT_TRUE(style.open(QIODevice::ReadOnly));
    dialog.setStyleSheet(QString::fromUtf8(style.readAll()));
    dialog.resize(920,660);dialog.show(); QApplication::processEvents();
    auto* search=dialog.findChild<QLineEdit*>("historySearch");
    auto* type=dialog.findChild<QComboBox*>("historyKind");
    auto* copy=dialog.findChild<QPushButton*>("historyCopy");
    auto* save=dialog.findChild<QPushButton*>("historySave");
    auto* list=dialog.findChild<QListWidget*>("historyItems");
    ASSERT_TRUE(search&&type&&copy&&save&&list);
    search->setText("GREET");
    ASSERT_TRUE(list->currentItem());
    EXPECT_EQ(id,list->currentItem()->data(Qt::UserRole).toString());
    copy->click();
    EXPECT_EQ(sample,board->text());
    EXPECT_EQ(5,store.history().size());
    search->clear();
    const auto out=qEnvironmentVariable("WEAVE_HISTORY_PREVIEW");
    if (!out.isEmpty()) {
        BarrierLocale::switchLanguage("zh-CN");
        QApplication::processEvents();QApplication::processEvents();
        EXPECT_TRUE(dialog.grab().save(out+"/populated.png"));
        BarrierLocale::switchLanguage("en");QApplication::processEvents();
    }
    type->setCurrentIndex(2);copy->click();
    EXPECT_EQ(im.pixelColor(0,0),board->image().pixelColor(0,0));
    type->setCurrentIndex(3);copy->click();
    EXPECT_EQ(urls,board->mimeData()->urls());
    ASSERT_EQ(fileId,list->currentItem()->data(Qt::UserRole).toString());
    board->setText("unchanged");
    ASSERT_TRUE(QFile::remove(f2));
    QString error;
    EXPECT_FALSE(bus.execute("copy_again",fileId,&dialog,&error));
    EXPECT_EQ(QString("unchanged"),board->text());
    EXPECT_FALSE(error.isEmpty());
    search->setText("not available anywhere");
    EXPECT_EQ(nullptr,list->currentItem()); EXPECT_FALSE(copy->isVisible());
    EXPECT_TRUE(dialog.findChild<QTextBrowser*>()->toPlainText().contains("No matches"));
    search->clear();type->setCurrentIndex(1);search->setText("greet");
    ASSERT_TRUE(save->isVisible());save->click();
    QElapsedTimer t; t.start();
    while (bus.inboxSaveRunning() && t.elapsed()<5000) { QApplication::processEvents();QThread::msleep(2); }
    ASSERT_FALSE(bus.inboxSaveRunning());
    ASSERT_EQ(QString("Completed"),store.receipts().front().status);
    QFile saved(store.receipts().front().detail); ASSERT_TRUE(saved.open(QIODevice::ReadOnly));
    EXPECT_EQ(sample.toUtf8(),saved.readAll());
    store.testExpireContext(id);
    EXPECT_FALSE(bus.execute("copy_again",id,&dialog,&error));
    EXPECT_EQ(QString("unchanged"),board->text());
    board->clear();
}

#include <QCheckBox>
TEST(WorkflowHubDialogTests, RecordingIsOptInAndNeverReadsTheCurrentClipboardWhenEnabled)
{
    if (QGuiApplication::platformName() != "offscreen") GTEST_SKIP();
    QTemporaryDir temp;
    QSettings settings(temp.filePath("settings.ini"), QSettings::IniFormat);
    settings.setValue("workflowEnabled",false);
    AppConfig config(&settings); WorkflowStore store(config); ActionBus bus(store);
    auto* board=QApplication::clipboard();
    store.attachClipboard(board);
    const bool transfers=config.getEnableDragDrop();
    WorkflowHubDialog dialog(store,bus);
    auto* toggle=dialog.findChild<QCheckBox*>("recordHistory");
    ASSERT_TRUE(toggle);
    EXPECT_FALSE(toggle->isChecked());
    board->setText("Do not capture this");
    toggle->click();
    EXPECT_TRUE(store.historyEnabled());
    EXPECT_TRUE(store.history().isEmpty());
    auto* hidden=new QMimeData;
    hidden->setText("Private clipboard fixture");
    hidden->setData("application/x-kde-passwordManagerHint","secret");
    board->setMimeData(hidden);
    EXPECT_TRUE(store.history().isEmpty());
    board->setText("normal copy");
    EXPECT_EQ(1,store.history().size());
    QImage pending(512,512,QImage::Format_ARGB32);
    pending.fill(Qt::blue);
    board->setImage(pending);
    toggle->click();
    QElapsedTimer timer;timer.start();
    while(store.imageTaskRunning() && timer.elapsed()<3000){QApplication::processEvents();QThread::msleep(1);}
    EXPECT_FALSE(store.historyEnabled());
    EXPECT_EQ(1,store.history().size());
    board->setText("Another ignored copy");
    EXPECT_EQ(1,store.history().size());
    EXPECT_EQ(transfers,config.getEnableDragDrop());
    board->clear();
}
