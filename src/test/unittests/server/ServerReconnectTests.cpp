#define BARRIER_TEST_ENV

#include "server/ClientProxy.h"
#include "server/ClientProxy1_6.h"
#include "server/ClientProxy1_12.h"
#include "server/Config.h"
#include "barrier/Clipboard.h"
#include "barrier/BulkChannel.h"
#include "barrier/FileChunk.h"
#include "barrier/FileTransferProtocol.h"
#include "barrier/FileTransferReceiver.h"
#include "barrier/FileTransferSendState.h"
#include "barrier/IPlatformScreen.h"
#include "barrier/XScreen.h"
#include "barrier/RemoteFileClipboard.h"
#include "barrier/StreamChunker.h"
#include "arch/Arch.h"
#include "base/IEventJob.h"
#include "base/ILogOutputter.h"
#include "base/Stopwatch.h"
#include "io/filesystem.h"
#include "mt/Thread.h"
#include "mt/XThread.h"
#include "test/global/TestEventQueue.h"
#include "test/mock/barrier/MockEventQueue.h"
#include "test/mock/barrier/MockScreen.h"
#include "test/mock/io/MockStream.h"
#include "test/mock/server/MockConfig.h"
#include "test/mock/server/MockInputFilter.h"
#include "test/mock/server/MockPrimaryClient.h"
#include "test/global/gmock.h"
#include "test/global/gtest.h"

#include <atomic>
#include <algorithm>
#include <fstream>
#include <system_error>
#include <vector>

bool testServerPrepareTransferSource(const char* filename,
                                     barrier::fs::path& sourcePath,
                                     barrier::fs::path& tempPackagePath,
                                     std::string& error);

#include "server/Server.h"

using ::testing::_;
using ::testing::AnyNumber;
using ::testing::DoubleEq;
using ::testing::Invoke;
using ::testing::NiceMock;
using ::testing::Return;
using ::testing::ReturnRef;

namespace {

class ScopedWarningCapture : public ILogOutputter
{
public:
    ScopedWarningCapture()
    {
        CLOG->insert(this);
    }

    ~ScopedWarningCapture() override
    {
        CLOG->remove(this);
    }

    void open(const char*) override { }
    void close() override { }
    void show(bool) override { }

    bool write(ELevel level, const char* message) override
    {
        if (level == kWARNING) {
            warnings.push_back(message != NULL ? message : "");
        }
        return true;
    }

    size_t countContaining(const std::string& text) const
    {
        return static_cast<size_t>(std::count_if(
            warnings.begin(), warnings.end(),
            [&text](const std::string& warning) {
                return warning.find(text) != std::string::npos;
            }));
    }

private:
    std::vector<std::string> warnings;
};

constexpr const char* kLocalFileSessionId =
    "00000000000000000000000000000051";
constexpr const char* kMaterializedFileSessionId =
    "00000000000000000000000000000052";
constexpr const char* kImageFileSessionId =
    "00000000000000000000000000000053";

std::string invalidTransferPackageData()
{
    return std::string("BDIRPKG1F", 9);
}

class RecordingClient : public ClientProxy
{
public:
    explicit RecordingClient(const std::string& name, UInt32* deletedCount = NULL) :
        ClientProxy(name, new NiceMock<MockStream>()),
        deletedCount(deletedCount),
        shapeX(0),
        shapeY(0),
        shapeW(1024),
        shapeH(768),
        enterCount(0),
        enterX(0),
        enterY(0),
        enterSeqNum(0),
        enterMask(0),
        enterForScreensaver(true),
        leaveCount(0),
        mouseMoveCount(0),
        mouseMoveX(0),
        mouseMoveY(0),
        fileChunkCount(0),
        lastFileChunkMark(0),
        lastFileChunkSize(0),
        dragInfoCount(0),
        lastDragFileCount(0),
        lastDragInfoSize(0),
        clipboardAvailable(false),
        grabClipboardCount(0),
        lastGrabClipboardId(kClipboardEnd),
        clipboardDirtyCount(0),
        lastClipboardDirty(false),
        setClipboardCount(0)
    {
    }

    ~RecordingClient()
    {
        if (deletedCount != NULL) {
            ++(*deletedCount);
        }
    }

    void* getEventTarget() const override { return const_cast<RecordingClient*>(this); }
    bool getClipboard(ClipboardID, IClipboard* clipboard) const override
    {
        if (!clipboardAvailable) {
            return false;
        }
        static_cast<Clipboard*>(clipboard)->unmarshall(sourceClipboard.marshall(), 0);
        return true;
    }
    void getShape(SInt32& x, SInt32& y, SInt32& width, SInt32& height) const override
    {
        x = shapeX;
        y = shapeY;
        width = shapeW;
        height = shapeH;
    }
    void getCursorPos(SInt32& x, SInt32& y) const override
    {
        x = 100;
        y = 200;
    }

    void enter(SInt32 xAbs, SInt32 yAbs, UInt32 seqNum, KeyModifierMask mask,
               bool forScreensaver) override
    {
        ++enterCount;
        enterX = xAbs;
        enterY = yAbs;
        enterSeqNum = seqNum;
        enterMask = mask;
        enterForScreensaver = forScreensaver;
    }
    bool leave() override
    {
        ++leaveCount;
        return true;
    }
    void setClipboard(ClipboardID id, const IClipboard* clipboard) override
    {
        ++setClipboardCount;
        setClipboardIds.push_back(id);
        lastSetClipboard.unmarshall(IClipboard::marshall(clipboard), 0);
    }
    void grabClipboard(ClipboardID id) override
    {
        ++grabClipboardCount;
        lastGrabClipboardId = id;
    }
    void setClipboardDirty(ClipboardID, bool dirty) override
    {
        ++clipboardDirtyCount;
        lastClipboardDirty = dirty;
    }
    void keyDown(KeyID, KeyModifierMask, KeyButton) override { }
    void keyRepeat(KeyID, KeyModifierMask, SInt32, KeyButton) override { }
    void keyUp(KeyID, KeyModifierMask, KeyButton) override { }
    void mouseDown(ButtonID) override { }
    void mouseUp(ButtonID) override { }
    void mouseMove(SInt32 xAbs, SInt32 yAbs) override
    {
        ++mouseMoveCount;
        mouseMoveX = xAbs;
        mouseMoveY = yAbs;
    }
    void mouseRelativeMove(SInt32, SInt32) override { }
    void mouseWheel(SInt32, SInt32) override { }
    void screensaver(bool) override { }
    void resetOptions() override { }
    void setOptions(const OptionsList& value) override { receivedOptions = value; }
    OptionsList receivedOptions;
    void sendDragInfo(UInt32 fileCount, const char* info, size_t size) override
    {
        ++dragInfoCount;
        lastDragFileCount = fileCount;
        lastDragInfo.assign(info, size);
        lastDragInfoSize = size;
    }
    void fileChunkSending(UInt8 mark, char*, size_t dataSize) override
    {
        ++fileChunkCount;
        lastFileChunkMark = mark;
        lastFileChunkSize = dataSize;
    }

    UInt32* deletedCount;
    SInt32 shapeX;
    SInt32 shapeY;
    SInt32 shapeW;
    SInt32 shapeH;
    UInt32 enterCount;
    SInt32 enterX;
    SInt32 enterY;
    UInt32 enterSeqNum;
    KeyModifierMask enterMask;
    bool enterForScreensaver;
    UInt32 leaveCount;
    UInt32 mouseMoveCount;
    SInt32 mouseMoveX;
    SInt32 mouseMoveY;
    UInt32 fileChunkCount;
    UInt8 lastFileChunkMark;
    size_t lastFileChunkSize;
    UInt32 dragInfoCount;
    UInt32 lastDragFileCount;
    std::string lastDragInfo;
    size_t lastDragInfoSize;
    Clipboard sourceClipboard;
    bool clipboardAvailable;
    UInt32 grabClipboardCount;
    ClipboardID lastGrabClipboardId;
    UInt32 clipboardDirtyCount;
    bool lastClipboardDirty;
    UInt32 setClipboardCount;
    std::vector<ClipboardID> setClipboardIds;
    Clipboard lastSetClipboard;
};

class TransactionalRecordingClient : public RecordingClient
{
public:
    explicit TransactionalRecordingClient(const std::string& name,
                                           bool commitAckSupported = false) :
        RecordingClient(name),
        commitAckSupported(commitAckSupported),
        prepareCount(0),
        abortCount(0),
        preparedX(0),
        preparedY(0),
        preparedSeqNum(0),
        preparedMask(0),
        abortedSeqNum(0)
    {
    }

    bool supportsInputHandoff() const override { return true; }
    bool supportsInputHandoffCommitAck() const override
    {
        return commitAckSupported;
    }
    void prepareEnter(SInt32 x, SInt32 y, UInt32 seqNum,
                      KeyModifierMask mask) override
    {
        ++prepareCount;
        preparedX = x;
        preparedY = y;
        preparedSeqNum = seqNum;
        preparedMask = mask;
    }
    void abortEnter(UInt32 seqNum) override
    {
        ++abortCount;
        abortedSeqNum = seqNum;
    }

    bool commitAckSupported;
    UInt32 prepareCount;
    UInt32 abortCount;
    SInt32 preparedX;
    SInt32 preparedY;
    UInt32 preparedSeqNum;
    KeyModifierMask preparedMask;
    UInt32 abortedSeqNum;
};

class RevocableRecordingClient : public TransactionalRecordingClient
{
public:
    explicit RevocableRecordingClient(const std::string& name,
                                       bool commitAckSupported = true) :
        TransactionalRecordingClient(name, commitAckSupported),
        revokeCount(0),
        revokeHandoffSeqNum(0),
        revokeInputEpoch(0),
        inputEpoch(0)
    {
    }

    bool supportsInputLeaseRevokeAck() const override { return true; }
    UInt32 getInputEpoch() const override { return inputEpoch; }
    void enter(SInt32 xAbs, SInt32 yAbs, UInt32 seqNum,
               KeyModifierMask mask, bool forScreensaver) override
    {
        inputEpoch = seqNum;
        TransactionalRecordingClient::enter(
            xAbs, yAbs, seqNum, mask, forScreensaver);
    }
    void requestInputLeaseRevoke(UInt32 handoffSeqNum,
                                 UInt32 inputEpoch) override
    {
        ++revokeCount;
        revokeHandoffSeqNum = handoffSeqNum;
        revokeInputEpoch = inputEpoch;
    }

    UInt32 revokeCount;
    UInt32 revokeHandoffSeqNum;
    UInt32 revokeInputEpoch;
    UInt32 inputEpoch;
};

class HandoffInputClient : public RevocableRecordingClient
{
public:
    explicit HandoffInputClient(const std::string& name) : RevocableRecordingClient(name) { }
    bool revocable = true;
    bool leaveSucceeds = true;
    bool supportsInputLeaseRevokeAck() const override { return revocable; }
    bool leave() override { return leaveSucceeds; }
    std::vector<std::string> input;
    std::vector<std::pair<SInt32, SInt32>> clickPositions;
    void enter(SInt32 x, SInt32 y, UInt32 sequence, KeyModifierMask mask, bool screensaver) override {
        RevocableRecordingClient::enter(x, y, sequence, mask, screensaver);
        mouseMoveX = x; mouseMoveY = y;
    }
    void keyDown(KeyID, KeyModifierMask, KeyButton) override { input.push_back("key-down"); }
    void keyUp(KeyID, KeyModifierMask, KeyButton) override { input.push_back("key-up"); }
    void keyRepeat(KeyID, KeyModifierMask, SInt32, KeyButton) override { input.push_back("repeat"); }
    void mouseDown(ButtonID) override {
        input.push_back("down");
        clickPositions.emplace_back(mouseMoveX, mouseMoveY);
    }
    void mouseUp(ButtonID) override { input.push_back("up"); }
    void mouseWheel(SInt32, SInt32) override { input.push_back("wheel"); }
    void mouseRelativeMove(SInt32 x, SInt32 y) override {
        input.push_back("relative:" + std::to_string(x) + "," + std::to_string(y));
    }
    void mouseMove(SInt32 x, SInt32 y) override {
        input.push_back("move:" + std::to_string(x) + "," + std::to_string(y));
        RecordingClient::mouseMove(x, y);
    }
};

class BulkRecordingClient : public RecordingClient
{
public:
    explicit BulkRecordingClient(const std::string& name) :
        RecordingClient(name),
        attachAllowed(true),
        attachCount(0)
    {
    }

    bool supportsBulkChannel() const override { return true; }
    void offerBulkChannel(const std::string& token) override
    {
        offeredToken = token;
    }
    bool attachBulkChannel(barrier::IStream* stream) override
    {
        ++attachCount;
        if (!attachAllowed) {
            return false;
        }
        delete stream;
        return true;
    }

    bool attachAllowed;
    UInt32 attachCount;
    std::string offeredToken;
};

class BoundBulkRecordingClient : public BulkRecordingClient
{
public:
    explicit BoundBulkRecordingClient(const std::string& name) :
        BulkRecordingClient(name),
        connectionBinding("00112233445566778899aabbccddeeff")
    {
    }

    bool supportsTransactionalFileTransfer() const override { return true; }
    bool queueFileClipboardMetadata(const IClipboard* clipboard) override
    {
        setClipboard(kClipboardClipboard, clipboard);
        return true;
    }
    std::string getConnectionBinding() const override
    {
        return connectionBinding;
    }

    std::string connectionBinding;
};

class RoutedBoundBulkRecordingClient : public BoundBulkRecordingClient
{
public:
    explicit RoutedBoundBulkRecordingClient(const std::string& name) :
        BoundBulkRecordingClient(name),
        bulkRoute()
    {
    }

    std::shared_ptr<barrier::BulkChannel> acquireBulkChannel() const override
    {
        return bulkRoute && bulkRoute->isActive() ? bulkRoute :
            std::shared_ptr<barrier::BulkChannel>();
    }

    std::shared_ptr<barrier::BulkChannel> bulkRoute;
};

class NoopBulkHandler : public barrier::IBulkChannelHandler
{
public:
    bool handleBulkMessage(const UInt8*, barrier::IStream*) override
    {
        return true;
    }
    void handleBulkDisconnected(barrier::BulkChannel*, std::uint64_t) override { }
};

class Protocol112RecordingClient : public ClientProxy1_12
{
public:
    Protocol112RecordingClient(const std::string& name,
                               barrier::IStream* stream,
                               Server* server,
                               IEventQueue* events) :
        ClientProxy1_12(name, stream, server, events),
        setClipboardCount(0)
    {
    }

    void setClipboard(ClipboardID, const IClipboard*) override
    {
        ++setClipboardCount;
    }

    UInt32 setClipboardCount;
};

void attachTestBulkRoute(RoutedBoundBulkRecordingClient& client,
                         MockEventQueue& events,
                         IStreamEvents& streamEvents,
                         NoopBulkHandler& handler)
{
    streamEvents.setEvents(&events);
    ON_CALL(events, forIStream()).WillByDefault(ReturnRef(streamEvents));
    NiceMock<MockStream>* stream = new NiceMock<MockStream>();
    ON_CALL(*stream, getEventTarget()).WillByDefault(Return(stream));
    ON_CALL(*stream, getBufferedOutputSize()).WillByDefault(Return(0u));
    client.bulkRoute = std::make_shared<barrier::BulkChannel>(
        stream, &handler, &events);
}

void attachTestBulkRoute(ClientProxy1_12& client,
                         MockEventQueue& events,
                         IStreamEvents& streamEvents)
{
    streamEvents.setEvents(&events);
    ON_CALL(events, forIStream()).WillByDefault(ReturnRef(streamEvents));
    NiceMock<MockStream>* stream = new NiceMock<MockStream>();
    ON_CALL(*stream, getEventTarget()).WillByDefault(Return(stream));
    ON_CALL(*stream, getBufferedOutputSize()).WillByDefault(Return(0u));
    ASSERT_TRUE(client.attachBulkChannel(stream));
}

class DeferringClientProxy16 : public ClientProxy1_6
{
public:
    DeferringClientProxy16(const std::string& name,
                           barrier::IStream* stream,
                           Server* server,
                           IEventQueue* events,
                           UInt32* deletedCount) :
        ClientProxy1_6(name, stream, server, events),
        cleanupAllowed(false),
        cleanupCalls(0),
        deletedCount(deletedCount)
    {
    }

    ~DeferringClientProxy16()
    {
        if (deletedCount != NULL) {
            ++(*deletedCount);
        }
    }

    bool cleanupClipboardSendThread(bool) override
    {
        ++cleanupCalls;
        return cleanupAllowed;
    }

    bool cleanupAllowed;
    UInt32 cleanupCalls;
    UInt32* deletedCount;
};

class LeavingFailsClient : public RecordingClient
{
public:
    explicit LeavingFailsClient(const std::string& name) :
        RecordingClient(name)
    {
    }

    bool leave() override { return false; }
};

class UnenterablePrimaryClient : public PrimaryClient
{
public:
    explicit UnenterablePrimaryClient(barrier::Screen* screen = NULL) :
        PrimaryClient("primary", screen),
        enterCount(0),
        enterForScreensaver(false)
    {
    }

    bool canEnter() const override { return false; }
    SInt32 getJumpZoneSize() const override { return 1; }
    bool isLockedToScreen() const override { return false; }
    KeyModifierMask getToggleMask() const override { return 0; }
    void enter(SInt32, SInt32, UInt32, KeyModifierMask, bool screensaver) override {
        ++enterCount;
        enterForScreensaver = screensaver;
    }
    void getShape(SInt32& x, SInt32& y, SInt32& width, SInt32& height) const override
    {
        x = 0;
        y = 0;
        width = 1024;
        height = 768;
    }
    void getCursorPos(SInt32& x, SInt32& y) const override
    {
        x = 100;
        y = 100;
    }

    UInt32 enterCount;
    bool enterForScreensaver;
};

class EnterablePrimaryClient : public PrimaryClient
{
public:
	explicit EnterablePrimaryClient(barrier::Screen* screen = NULL) :
		PrimaryClient("primary", screen),
		shapeX(0),
		shapeY(0),
		shapeW(1024),
		shapeH(768),
		enterCount(0),
        enterX(0),
        enterY(0),
        enterSeqNum(0),
        enterMask(0),
        enterForScreensaver(true)
    {
    }

    void* getEventTarget() const override { return const_cast<EnterablePrimaryClient*>(this); }
    bool canEnter() const override { return true; }
    SInt32 getJumpZoneSize() const override { return 1; }
    bool isLockedToScreen() const override { return false; }
    KeyModifierMask getToggleMask() const override { return 0; }
    bool leave() override { return true; }
    void enter(SInt32 xAbs, SInt32 yAbs, UInt32 seqNum, KeyModifierMask mask,
               bool forScreensaver) override
    {
        ++enterCount;
        enterX = xAbs;
        enterY = yAbs;
        enterSeqNum = seqNum;
        enterMask = mask;
        enterForScreensaver = forScreensaver;
    }
	void getShape(SInt32& x, SInt32& y, SInt32& width, SInt32& height) const override
	{
		x = shapeX;
		y = shapeY;
		width = shapeW;
		height = shapeH;
    }
    void getCursorPos(SInt32& x, SInt32& y) const override
    {
        x = 100;
        y = 100;
    }

	SInt32 shapeX;
	SInt32 shapeY;
	SInt32 shapeW;
	SInt32 shapeH;
	UInt32 enterCount;
    SInt32 enterX;
    SInt32 enterY;
    UInt32 enterSeqNum;
    KeyModifierMask enterMask;
    bool enterForScreensaver;
};

class LeavingFailsPrimaryClient : public EnterablePrimaryClient
{
public:
    explicit LeavingFailsPrimaryClient(barrier::Screen* screen) :
        EnterablePrimaryClient(screen),
        mouseMoveCount(0),
        mouseMoveX(0),
        mouseMoveY(0)
    {
    }

    bool leave() override { return false; }
    void mouseMove(SInt32 x, SInt32 y) override
    {
        ++mouseMoveCount;
        mouseMoveX = x;
        mouseMoveY = y;
    }

    UInt32 mouseMoveCount;
    SInt32 mouseMoveX;
    SInt32 mouseMoveY;
};

class LeaveFailsOncePrimaryClient : public LeavingFailsPrimaryClient
{
public:
    explicit LeaveFailsOncePrimaryClient(barrier::Screen* screen) :
        LeavingFailsPrimaryClient(screen),
        leaveCount(0)
    {
    }

    bool leave() override
    {
        ++leaveCount;
        return leaveCount > 1;
    }

    UInt32 leaveCount;
};

class InvalidCursorPrimaryClient : public EnterablePrimaryClient
{
public:
    explicit InvalidCursorPrimaryClient(barrier::Screen* screen) :
        EnterablePrimaryClient(screen)
    {
    }

    void getCursorPos(SInt32& x, SInt32& y) const override
    {
        x = -1;
        y = -1;
    }
};

class ClipboardPrimaryClient : public PrimaryClient
{
public:
    explicit ClipboardPrimaryClient(barrier::Screen* screen = NULL) :
        PrimaryClient("primary", screen),
        clipboardAvailable(false),
        getClipboardCount(0),
        clipboardDirtyCount(0),
        setClipboardCount(0),
        lastSetClipboardId(kClipboardEnd)
    {
    }

    bool getClipboard(ClipboardID, IClipboard* clipboard) const override
    {
        ++getClipboardCount;
        if (!clipboardAvailable) {
            return false;
        }
        static_cast<Clipboard*>(clipboard)->unmarshall(sourceClipboard.marshall(), 0);
        return true;
    }

    void setClipboard(ClipboardID id, const IClipboard*) override
    {
        ++setClipboardCount;
        lastSetClipboardId = id;
        setClipboardIds.push_back(id);
    }
    void setClipboardDirty(ClipboardID, bool) override { ++clipboardDirtyCount; }

    Clipboard sourceClipboard;
    bool clipboardAvailable;
    mutable UInt32 getClipboardCount;
    UInt32 clipboardDirtyCount;
    UInt32 setClipboardCount;
    ClipboardID lastSetClipboardId;
    std::vector<ClipboardID> setClipboardIds;
};

class DragPlatformScreen : public IPlatformScreen
{
public:
    DragPlatformScreen() :
        IPlatformScreen(NULL),
        draggingStarted(false),
        asyncClipboardSnapshots(false),
        acceptClipboardSet(true)
    {
    }

    void enable() override { }
    void disable() override { }
    void enter() override { }
    bool leave() override { return true; }
    bool setClipboard(ClipboardID, const IClipboard*) override
    {
        return acceptClipboardSet;
    }
    void checkClipboards() override { }
    bool hasAsyncClipboardSnapshots() const override
    {
        return asyncClipboardSnapshots;
    }
    void openScreensaver(bool) override { }
    void closeScreensaver() override { }
    void screensaver(bool) override { }
    void resetOptions() override { }
    void setOptions(const OptionsList&) override { }
    void setSequenceNumber(UInt32) override { }
    void setDraggingStarted(bool started) override { draggingStarted = started; }
    bool isPrimary() const override { return true; }
    void* getEventTarget() const override { return const_cast<DragPlatformScreen*>(this); }
    bool getClipboard(ClipboardID, IClipboard*) const override { return false; }
    void getShape(SInt32& x, SInt32& y, SInt32& width, SInt32& height) const override
    {
        x = 0;
        y = 0;
        width = 1024;
        height = 768;
    }
    void getCursorPos(SInt32& x, SInt32& y) const override
    {
        x = 100;
        y = 100;
    }
    void reconfigure(UInt32) override { }
    void warpCursor(SInt32, SInt32) override { }
    UInt32 registerHotKey(KeyID, KeyModifierMask) override { return 0; }
    void unregisterHotKey(UInt32) override { }
    void fakeInputBegin() override { }
    void fakeInputEnd() override { }
    SInt32 getJumpZoneSize() const override { return 0; }
    bool isAnyMouseButtonDown(UInt32&) const override { return false; }
    void getCursorCenter(SInt32& x, SInt32& y) const override
    {
        x = 512;
        y = 384;
    }
    void fakeMouseButton(ButtonID, bool) override { }
    void fakeMouseMove(SInt32, SInt32) override { }
    void fakeMouseRelativeMove(SInt32, SInt32) const override { }
    void fakeMouseWheel(SInt32, SInt32) const override { }
    void updateKeyMap() override { }
    void updateKeyState() override { }
    void setHalfDuplexMask(KeyModifierMask) override { }
    void fakeKeyDown(KeyID, KeyModifierMask, KeyButton) override { }
    bool fakeKeyRepeat(KeyID, KeyModifierMask, SInt32, KeyButton) override { return true; }
    bool fakeKeyUp(KeyButton) override { return true; }
    void fakeAllKeysUp() override { }
    bool fakeCtrlAltDel() override { return false; }
    bool isKeyDown(KeyButton) const override { return false; }
    KeyModifierMask getActiveModifiers() const override { return 0; }
    KeyModifierMask pollActiveModifiers() const override { return 0; }
    SInt32 pollActiveGroup() const override { return 0; }
    void pollPressedKeys(KeyButtonSet&) const override { }
    String& getDraggingFilename() override { return draggingFilename; }
    void clearDraggingFilename() override { draggingFilename.clear(); }
    bool isDraggingStarted() override { return draggingStarted; }
    bool isFakeDraggingStarted() override { return false; }
    void fakeDraggingFiles(DragFileList) override { }
    const String& getDropTarget() const override { return dropTarget; }
    void setDropTarget(const String& target) override { dropTarget = target; }
    void handleSystemEvent(const Event&, void*) override { }

    bool draggingStarted;
    bool asyncClipboardSnapshots;
    bool acceptClipboardSet;
    String draggingFilename;
    String dropTarget;
};

class AsyncClipboardPublicationScreen : public MockScreen
{
public:
    AsyncClipboardPublicationScreen() :
        publicationCount(0),
        publicationId(0),
        acceptPublication(true)
    {
    }

    bool setClipboardSnapshot(
        ClipboardID id, const std::shared_ptr<const String>& data,
        std::uint64_t idForPublication) override
    {
        ++publicationCount;
        clipboardId = id;
        snapshot = data;
        publicationId = idForPublication;
        return acceptPublication && data != NULL;
    }

    bool hasAsyncClipboardPublications() const override
    {
        return true;
    }

    UInt32 publicationCount;
    ClipboardID clipboardId;
    std::shared_ptr<const String> snapshot;
    std::uint64_t publicationId;
    bool acceptPublication;
};

class AnchoringPlatformScreen : public DragPlatformScreen
{
public:
    struct Area {
        Area(SInt32 x, SInt32 y, SInt32 w, SInt32 h) :
            x(x), y(y), w(w), h(h) { }

        SInt32 x;
        SInt32 y;
        SInt32 w;
        SInt32 h;
    };

    bool getVisibleAreaAt(SInt32 x, SInt32 y, SInt32& ox, SInt32& oy,
                          SInt32& width, SInt32& height) const override
    {
        for (const auto& area : areas) {
            if (x >= area.x && x < area.x + area.w && y >= area.y && y < area.y + area.h) {
                ox = area.x;
                oy = area.y;
                width = area.w;
                height = area.h;
                return true;
            }
        }
        return false;
    }

    bool adjustPointToVisibleAreaNearAnchor(SInt32 anchorX, SInt32 anchorY,
                                            SInt32& x, SInt32& y) override
    {
        const Area* target = NULL;
        for (std::vector<Area>::const_iterator i = areas.begin();
             i != areas.end(); ++i) {
            if (anchorX >= i->x && anchorX < i->x + i->w &&
                anchorY >= i->y && anchorY < i->y + i->h) {
                target = &*i;
                break;
            }
        }
        if (target == NULL && !areas.empty()) {
            target = &areas.front();
        }
        if (target == NULL) {
            return false;
        }

        if (x < target->x) {
            x = target->x;
        }
        else if (x >= target->x + target->w) {
            x = target->x + target->w - 1;
        }
        if (y < target->y) {
            y = target->y;
        }
        else if (y >= target->y + target->h) {
            y = target->y + target->h - 1;
        }
        return true;
    }

    std::vector<Area> areas;
};

void setEventTypeDefaults(MockEventQueue& events,
                          ClientProxyEvents& clientProxyEvents,
                          IScreenEvents& screenEvents,
                          ClipboardEvents& clipboardEvents,
                          ServerEvents& serverEvents)
{
    clientProxyEvents.setEvents(&events);
    screenEvents.setEvents(&events);
    clipboardEvents.setEvents(&events);
    serverEvents.setEvents(&events);

    ON_CALL(events, forClientProxy()).WillByDefault(ReturnRef(clientProxyEvents));
    ON_CALL(events, forIScreen()).WillByDefault(ReturnRef(screenEvents));
    ON_CALL(events, forClipboard()).WillByDefault(ReturnRef(clipboardEvents));
    ON_CALL(events, forServer()).WillByDefault(ReturnRef(serverEvents));
    ON_CALL(events, registerTypeOnce(_, _)).WillByDefault(Return(100));
    ON_CALL(events, newOneShotTimer(_, _)).WillByDefault(Return(reinterpret_cast<EventQueueTimer*>(1)));
}

void initializeServer(Server& server, Config& config, PrimaryClient& primary,
                      MockEventQueue& events, BaseClientProxy& active)
{
    server.m_config = &config;
    server.m_primaryClient = &primary;
    server.m_events = &events;
    server.m_active = &active;
    server.m_activeSaver = NULL;
    server.m_switchScreen = NULL;
    server.m_primaryReturnAnchorActive = false;
    server.m_primaryReturnAnchorClientName.clear();
    server.m_primaryReturnAnchorDir = kNoDirection;
    server.m_primaryReturnAnchorX = 0;
    server.m_primaryReturnAnchorY = 0;
    server.m_switchWaitDelay = 0.0;
    server.m_switchWaitTimer = NULL;
    server.m_switchTwoTapDelay = 0.0;
    server.m_switchTwoTapEngaged = false;
    server.m_switchTwoTapArmed = false;
    server.m_switchNeedsShift = false;
    server.m_switchNeedsControl = false;
    server.m_switchNeedsAlt = false;
    server.m_seqNum = 7;
    server.m_x = 321;
    server.m_y = 654;
    server.m_enableClipboard = false;
    server.m_lockedToScreen = false;
    server.m_fileReceiveSession.reset();
    server.m_sendFileThread = NULL;
    server.m_writeToDropDirThread = NULL;
    server.m_args = ServerArgs();
    server.m_clients.insert(std::make_pair(active.getName(), &active));
    server.m_clientSet.insert(&active);
}

class CaptureRecoveryPlatform : public DragPlatformScreen
{
public:
    bool captured = false;
    bool acceptEnter = true;
    unsigned enterAttempts = 0;
    unsigned warps = 0;
    bool leave() override { captured = true; return true; }
    bool tryEnter() override {
        ++enterAttempts;
        if (!acceptEnter) return false;
        captured = false;
        return true;
    }
    void warpCursor(SInt32, SInt32) override { ++warps; }
};

class CaptureRecoveryPrimary : public EnterablePrimaryClient
{
public:
    using EnterablePrimaryClient::EnterablePrimaryClient;
    bool available = true;
    bool canEnter() const override { return available; }
    void enter(SInt32 x, SInt32 y, UInt32 seq, KeyModifierMask mask, bool screensaver) override {
        PrimaryClient::enter(x, y, seq, mask, screensaver);
    }
};

class ServerCaptureRecoveryTests : public testing::Test
{
protected:
    Config config;
    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    CaptureRecoveryPlatform* platform = new CaptureRecoveryPlatform;
    barrier::Screen screen{platform, &events};
    CaptureRecoveryPrimary primary{&screen};
    RecordingClient remote{"remote"};
    Server server;
    void SetUp() override {
        config.addScreen("primary"); config.addScreen("remote");
        setEventTypeDefaults(events, clientEvents, screenEvents, clipboardEvents, serverEvents);
        initializeServer(server, config, primary, events, remote);
        server.m_screen = &screen;
        ASSERT_TRUE(screen.leave());
    }
    void TearDown() override {
        platform->acceptEnter = true;
        if (!screen.isOnScreen()) screen.enter(0);
    }
};

TEST_F(ServerCaptureRecoveryTests, disconnectedRemoteReleasesCaptureWithoutWarpWhenPrimaryShapeUnavailable)
{
    primary.shapeW = primary.shapeH = 0;
    server.forceLeaveClient(&remote);
    EXPECT_EQ(&primary, server.m_active);
    EXPECT_EQ(1u, platform->enterAttempts);
    EXPECT_EQ(0u, platform->warps);
    EXPECT_FALSE(platform->captured);
    EXPECT_TRUE(screen.isOnScreen());
}

TEST_F(ServerCaptureRecoveryTests, disconnectedRemoteRecoveryStillHonorsPlatformEntryRejection)
{
    primary.available = false;
    platform->acceptEnter = false;
    server.forceLeaveClient(&remote);
    EXPECT_EQ(1u, platform->enterAttempts);
    EXPECT_EQ(0u, platform->warps);
    EXPECT_TRUE(platform->captured);
    EXPECT_FALSE(screen.isOnScreen());
}

class HandoffLocalScreen : public DragPlatformScreen
{
public:
    mutable std::vector<std::string> input;
    std::map<KeyButton, std::uint64_t> keyGenerations;
    std::map<ButtonID, std::uint64_t> buttonGenerations;
    std::vector<std::pair<KeyButton, std::uint64_t>> keyReleases;
    std::vector<std::pair<ButtonID, std::uint64_t>> buttonReleases;
    void fakeInputBegin() override { input.push_back("begin"); }
    void fakeInputEnd() override { input.push_back("end"); }
    void fakeMouseButton(ButtonID, bool down) override { input.push_back(down ? "down" : "up"); }
    void fakeMouseWheel(SInt32, SInt32) const override { input.push_back("wheel"); }
    void fakeKeyDown(KeyID, KeyModifierMask, KeyButton) override { input.push_back("key-down"); }
    bool fakeKeyUp(KeyButton) override { input.push_back("key-up"); return true; }
    void fakeKeyDownForHandoff(KeyID id, KeyModifierMask mask, KeyButton button, std::uint64_t generation) override {
        keyGenerations[button] = generation;
        fakeKeyDown(id, mask, button);
    }
    bool fakeKeyUpForHandoff(KeyButton button, std::uint64_t generation) override {
        keyReleases.emplace_back(button, generation);
        return fakeKeyUp(button);
    }
    void fakeMouseButtonForHandoff(ButtonID button, bool down, std::uint64_t generation) override {
        if (down) buttonGenerations[button] = generation;
        else buttonReleases.emplace_back(button, generation);
        fakeMouseButton(button, down);
    }
};

class HandoffContinuityTests : public ::testing::Test
{
protected:
    Config config;
    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    HandoffLocalScreen* local = new HandoffLocalScreen();
    barrier::Screen screen{local, &events};
    EnterablePrimaryClient primary{&screen};
    HandoffInputClient source{"source"}, target{"target"};
    Server server;
    void SetUp() override {
        config.addScreen("primary"); config.addScreen("source"); config.addScreen("target");
        setEventTypeDefaults(events, clientEvents, screenEvents, clipboardEvents, serverEvents);
        initializeServer(server, config, primary, events, source);
        server.m_screen = &screen;
        server.m_clientSet.insert(&primary); server.m_clientSet.insert(&target);
        server.m_clients.emplace("primary", &primary); server.m_clients.emplace("target", &target);
        source.inputEpoch = 7;
    }
    void ack(BaseClientProxy& client, UInt32 seq, bool ready = true) {
        BaseClientProxy::InputHandoffReadyInfo info(seq, ready);
        Event event(Event::kUnknown, &client, &info, Event::kDontFreeData);
        server.handleInputHandoffReady(event, &client);
    }
    void revoke() {
        ASSERT_TRUE(server.switchScreen(&target, 30, 40, false, kRight));
        ack(target, target.preparedSeqNum);
        ASSERT_TRUE(server.m_inputHandoffSourceRevokePending);
    }
    void returnHeldInputs() {
        ASSERT_TRUE(server.switchScreen(&primary, 100, 200, false));
        server.onKeyDown('a', 0, 38, NULL);
        server.onMouseDown(kButtonLeft);
        ack(source, source.revokeHandoffSeqNum);
        ASSERT_EQ(&primary, server.m_active);
    }
};

Clipboard makeSourcePathsClipboard(const barrier::fs::path& path)
{
    RemoteFileClipboard::Data payload;
    payload.mode = RemoteFileClipboard::Mode::SourcePaths;
    payload.sessionId = kLocalFileSessionId;
    payload.paths.push_back(path);

    Clipboard clipboard;
    clipboard.open(0);
    clipboard.empty();
    clipboard.add(IClipboard::kFileList, RemoteFileClipboard::serialize(payload));
    clipboard.close();
    return clipboard;
}

Clipboard makeMaterializedPathsClipboard(const barrier::fs::path& path)
{
    RemoteFileClipboard::Data payload;
    payload.mode = RemoteFileClipboard::Mode::MaterializedPaths;
    payload.sessionId = kMaterializedFileSessionId;
    payload.paths.push_back(path);

    Clipboard clipboard;
    clipboard.open(0);
    clipboard.empty();
    clipboard.add(IClipboard::kFileList, RemoteFileClipboard::serialize(payload));
    clipboard.close();
    return clipboard;
}

Clipboard makeImageClipboardWithSourcePathMetadata(const barrier::fs::path& path)
{
    RemoteFileClipboard::Data payload;
    payload.mode = RemoteFileClipboard::Mode::SourcePaths;
    payload.sessionId = kImageFileSessionId;
    payload.paths.push_back(path);

    Clipboard clipboard;
    clipboard.open(0);
    clipboard.empty();
    clipboard.add(IClipboard::kPNG, "fake-png");
    clipboard.add(IClipboard::kFileList, RemoteFileClipboard::serialize(payload));
    clipboard.add(IClipboard::kText, path.u8string() + "\n");
    clipboard.close();
    return clipboard;
}

Clipboard makeTextClipboard(const std::string& text)
{
    Clipboard clipboard;
    clipboard.open(0);
    clipboard.empty();
    clipboard.add(IClipboard::kText, text);
    clipboard.close();
    return clipboard;
}

}

TEST_F(HandoffContinuityTests, delayedRevokeAndCommitPreserveOrderedInputExactlyOnce)
{
    revoke();
    server.onMouseMoveSecondary(5, 6);
    server.onMouseDown(kButtonLeft);
    server.onKeyDown('a', 0, 38, NULL);
    server.onMouseWheel(0, 120);
    server.onKeyUp('a', 0, 38, NULL);
    server.onMouseUp(kButtonLeft);
    EXPECT_TRUE(source.input.empty());
    ack(source, source.revokeHandoffSeqNum);
    EXPECT_TRUE(target.input.empty());
    server.onMouseMoveSecondary(2, 3);
    ack(target, target.enterSeqNum);
    EXPECT_EQ((std::vector<std::string>{"move:35,46", "down", "key-down", "wheel", "key-up", "up", "move:37,49"}), target.input);
    ack(target, target.enterSeqNum);
    EXPECT_EQ(7u, target.input.size());
}

TEST_F(HandoffContinuityTests, heldKeyReleaseIsPairedInNewLease)
{
    server.onKeyDown('a', 0, 38, NULL);
    revoke();
    server.onKeyUp('a', 0, 38, NULL);
    EXPECT_EQ((std::vector<std::string>{"key-down"}), source.input);
    ack(source, source.revokeHandoffSeqNum);
    ack(target, target.enterSeqNum);
    EXPECT_EQ((std::vector<std::string>{"key-down", "key-up"}), target.input);
}

TEST_F(HandoffContinuityTests, repeatedPendingTargetUsesNewestCoordinates)
{
    ASSERT_TRUE(server.switchScreen(&target, 30, 40, false, kRight));
    ASSERT_TRUE(server.switchScreen(&target, 33, 47, false, kRight));
    ack(target, target.preparedSeqNum);
    ack(source, source.revokeHandoffSeqNum);
    EXPECT_EQ(33, target.enterX);
    EXPECT_EQ(47, target.enterY);
}

TEST_F(HandoffContinuityTests, overflowDiscardsWholeTransactionAndSuppressesUnpairedRelease)
{
    revoke();
    for (int i = 0; i < 1024; ++i) server.onMouseWheel(0, 120);
    server.onMouseDown(kButtonLeft);
    ack(source, source.revokeHandoffSeqNum);
    ack(target, target.enterSeqNum);
    server.onMouseUp(kButtonLeft);
    EXPECT_TRUE(source.input.empty());
    EXPECT_TRUE(target.input.empty());
}

TEST_F(HandoffContinuityTests, rejectedRevokeDiscardsTargetActionsAndReleasesOriginalHeldKeys)
{
    server.onKeyDown('a', 0, 38, NULL);
    revoke();
    server.onMouseDown(kButtonLeft);
    server.onMouseUp(kButtonLeft);
    server.onKeyUp('a', 0, 38, NULL);
    ack(source, source.revokeHandoffSeqNum, false);
    EXPECT_EQ((std::vector<std::string>{"key-down", "key-up", "move:321,654"}), source.input);
    EXPECT_TRUE(target.input.empty());
}

TEST_F(HandoffContinuityTests, forcedLocalRecoveryRetiresPendingInputAndIgnoresLateAck)
{
    revoke();
    server.onMouseDown(kButtonLeft);
    server.forceLeaveClient(&source);
    EXPECT_FALSE(server.m_inputHandoffPending);
    ack(source, source.revokeHandoffSeqNum);
    EXPECT_FALSE(server.m_inputHandoffPending);
    EXPECT_EQ(&primary, server.m_active);
    EXPECT_TRUE(source.input.empty());
    EXPECT_TRUE(target.input.empty());
}

TEST_F(HandoffContinuityTests, primaryReturnAppliesWaitingMotionWithoutASecondEdgeWarp)
{
    server.rememberPrimaryReturnAnchor(&source, 1023, 300, kRight);
    ASSERT_TRUE(server.switchScreen(&primary, 1023, 300, false, kLeft));
    ASSERT_TRUE(server.m_inputHandoffSourceRevokePending);
    ASSERT_EQ(1007, server.m_inputHandoffX);

    // The user's mouse keeps moving during the source revoke round-trip.
    // Enter directly at its updated position instead of first warping back
    // to the edge and then replaying the same movement a second time.
    server.onMouseMoveSecondary(-400, 20);
    ack(source, source.revokeHandoffSeqNum);
    EXPECT_EQ(&primary, server.m_active);
    EXPECT_EQ(607, primary.enterX);
    EXPECT_EQ(320, primary.enterY);
    EXPECT_EQ(607, server.m_x);
    EXPECT_EQ(320, server.m_y);
}

TEST_F(HandoffContinuityTests, primaryReturnReplaysCapturedClickOnceWithoutReinjectingLocalEvents)
{
    ASSERT_TRUE(server.switchScreen(&primary, 100, 200, false));
    server.onMouseDown(kButtonLeft);
    server.onKeyDown('a', 0, 38, NULL);
    server.onMouseWheel(0, 120);
    server.onKeyUp('a', 0, 38, NULL);
    server.onMouseUp(kButtonLeft);
    EXPECT_TRUE(local->input.empty());
    EXPECT_TRUE(source.input.empty());
    ack(source, source.revokeHandoffSeqNum);
    EXPECT_EQ((std::vector<std::string>{"begin", "down", "key-down", "wheel", "key-up", "up", "end"}), local->input);
    // Physical events captured after local enter are already delivered by the
    // OS. The ordinary primary path must remain a no-op, even after replay.
    server.onMouseDown(kButtonLeft);
    server.onMouseUp(kButtonLeft);
    server.onKeyDown('b', 0, 56, NULL);
    server.onKeyUp('b', 0, 56, NULL);
    ack(source, source.revokeHandoffSeqNum);
    EXPECT_EQ(7u, local->input.size());
}

TEST_F(HandoffContinuityTests, primaryReturnReleasesKeyStillHeldAtCommit)
{
    ASSERT_TRUE(server.switchScreen(&primary, 100, 200, false));
    server.onKeyDown('a', 0, 38, NULL);
    ack(source, source.revokeHandoffSeqNum);
    server.onKeyUp('a', 0, 38, NULL);
    EXPECT_EQ((std::vector<std::string>{"begin", "key-down", "end", "begin", "key-up", "end"}), local->input);
}

TEST_F(HandoffContinuityTests, replayedHeldInputsAreReleasedBeforeLeavingPrimaryAgain)
{
    ASSERT_TRUE(server.switchScreen(&primary, 100, 200, false));
    server.onMouseDown(kButtonLeft);
    server.onKeyDown('a', 0, 38, NULL);
    ack(source, source.revokeHandoffSeqNum);
    ASSERT_EQ(&primary, server.m_active);
    local->input.clear();

    ASSERT_TRUE(server.switchScreen(&target, 30, 40, false, kRight));
    ack(target, target.preparedSeqNum);

    EXPECT_EQ(&target, server.m_active);
    EXPECT_EQ((std::vector<std::string>{"begin", "key-up", "up", "end"}), local->input);
    ack(target, target.enterSeqNum);
    server.onKeyUp('a', 0, 38, NULL);
    server.onMouseUp(kButtonLeft);
    EXPECT_EQ(4u, local->input.size());
}

TEST_F(HandoffContinuityTests, disconnectReleasesReplayedHeldInputsExactlyOnce)
{
    ASSERT_TRUE(server.switchScreen(&primary, 100, 200, false));
    server.onMouseDown(kButtonLeft);
    server.onKeyDown('a', 0, 38, NULL);
    ack(source, source.revokeHandoffSeqNum);
    ASSERT_EQ(&primary, server.m_active);
    ASSERT_TRUE(server.removeClient(&source));
    ASSERT_TRUE(server.removeClient(&target));
    local->input.clear();

    server.disconnect();
    server.disconnect();

    EXPECT_EQ((std::vector<std::string>{"begin", "key-up", "up", "end"}), local->input);
    server.onKeyUp('a', 0, 38, NULL);
    server.onMouseUp(kButtonLeft);
    EXPECT_EQ(4u, local->input.size());
}

TEST_F(HandoffContinuityTests, localCleanupCarriesTheCurrentOwnedPressGeneration)
{
    returnHeldInputs();
    const auto keyGeneration = server.m_heldInputKeys.at(38).order;
    const auto buttonGeneration = server.m_heldInputButtons.at(kButtonLeft).order;
    EXPECT_NE(0u, keyGeneration);
    EXPECT_NE(keyGeneration, buttonGeneration);
    EXPECT_EQ(keyGeneration, local->keyGenerations.at(38));
    EXPECT_EQ(buttonGeneration, local->buttonGenerations.at(kButtonLeft));
    server.releaseLocalHandoffInput();
    EXPECT_EQ((std::vector<std::pair<KeyButton, std::uint64_t>>{{38, keyGeneration}}), local->keyReleases);
    EXPECT_EQ((std::vector<std::pair<ButtonID, std::uint64_t>>{{kButtonLeft, buttonGeneration}}), local->buttonReleases);
    server.releaseLocalHandoffInput();
    EXPECT_EQ(1u, local->keyReleases.size());
    EXPECT_EQ(1u, local->buttonReleases.size());
}

TEST_F(HandoffContinuityTests, nativeCompletedLocalPressStillReleasesSameRemoteLeaseBeforeCommitAck)
{
    returnHeldInputs();
    ASSERT_TRUE(server.switchScreen(&target, 30, 40, false, kRight));
    ack(target, target.preparedSeqNum);
    ASSERT_TRUE(server.m_inputHandoffCommitAckPending);
    server.onKeyUp('a', 0, 38, NULL);
    server.onMouseUp(kButtonLeft);
    EXPECT_TRUE(target.input.empty());
    ack(target, target.enterSeqNum);
    EXPECT_EQ((std::vector<std::string>{"key-down", "down", "key-up", "up"}), target.input);
    EXPECT_TRUE(server.m_heldInputKeys.empty());
    EXPECT_TRUE(server.m_heldInputButtons.empty());
}

TEST_F(HandoffContinuityTests, nativeCompletedLocalPressStillReleasesAlreadyActiveRemoteLease)
{
    returnHeldInputs();
    ASSERT_TRUE(server.switchScreen(&target, 30, 40, false, kRight));
    ack(target, target.preparedSeqNum);
    ack(target, target.enterSeqNum);
    ASSERT_EQ((std::vector<std::string>{"key-down", "down"}), target.input);
    server.onKeyUp('a', 0, 38, NULL);
    server.onMouseUp(kButtonLeft);
    EXPECT_EQ((std::vector<std::string>{"key-down", "down", "key-up", "up"}), target.input);
    EXPECT_TRUE(server.m_heldInputKeys.empty());
    EXPECT_TRUE(server.m_heldInputButtons.empty());
}

TEST_F(HandoffContinuityTests, bufferedOldAndNewPressesKeepFifoAndNewHeldIdentity)
{
    returnHeldInputs();
    const auto oldKey = server.m_heldInputKeys.at(38).order;
    const auto oldButton = server.m_heldInputButtons.at(kButtonLeft).order;
    server.startHandoffInputBuffer();
    server.onKeyUp('a', 0, 38, NULL);
    server.onMouseUp(kButtonLeft);
    server.onKeyDown('a', 0, 38, NULL);
    server.onMouseDown(kButtonLeft);
    const auto newKey = server.m_heldInputKeys.at(38).order;
    const auto newButton = server.m_heldInputButtons.at(kButtonLeft).order;
    ASSERT_NE(oldKey, newKey);
    ASSERT_NE(oldButton, newButton);
    local->input.clear();
    server.replayHandoffInputBuffer(&primary);
    EXPECT_EQ((std::vector<std::string>{"begin", "key-down", "down", "key-up", "up", "key-down", "down", "end"}), local->input);
    EXPECT_EQ(newKey, server.m_heldInputKeys.at(38).order);
    EXPECT_EQ(newButton, server.m_heldInputButtons.at(kButtonLeft).order);
    EXPECT_EQ(newKey, server.m_localHandoffKeys.at(38));
    EXPECT_EQ(newButton, server.m_localHandoffButtons.at(kButtonLeft));
    server.onKeyUp('a', 0, 38, NULL);
    server.onMouseUp(kButtonLeft);
    EXPECT_EQ(std::make_pair(KeyButton(38), newKey), local->keyReleases.back());
    EXPECT_EQ(std::make_pair(ButtonID(kButtonLeft), newButton), local->buttonReleases.back());
}

TEST_F(HandoffContinuityTests, relativeDeltasAndKeyRepeatsRemainOrdered)
{
    revoke();
    server.m_relativeMoves = true;
    server.m_lockedToScreen = true;
    server.onKeyDown('a', 0, 38, NULL);
    server.onMouseMoveSecondary(2, -3);
    server.onKeyRepeat('a', 0, 2, 38);
    server.onMouseMoveSecondary(-4, 7);
    server.onKeyUp('a', 0, 38, NULL);
    ack(source, source.revokeHandoffSeqNum);
    ack(target, target.enterSeqNum);
    EXPECT_EQ((std::vector<std::string>{"key-down", "relative:2,-3", "repeat", "relative:-4,7", "key-up"}), target.input);
    EXPECT_TRUE(source.input.empty());
}

TEST_F(HandoffContinuityTests, targetDisconnectDoesNotReplayClickOnLocalFallback)
{
    revoke();
    server.onMouseDown(kButtonLeft);
    server.onMouseUp(kButtonLeft);
    ASSERT_TRUE(server.removeClient(&target));
    ack(source, source.revokeHandoffSeqNum);
    EXPECT_EQ(&primary, server.m_active);
    EXPECT_TRUE(local->input.empty());
    EXPECT_TRUE(source.input.empty());
    EXPECT_TRUE(target.input.empty());
}

TEST_F(HandoffContinuityTests, sourceDisconnectDiscardsTargetActions)
{
    revoke();
    server.onMouseDown(kButtonLeft);
    ASSERT_TRUE(server.removeClient(&source));
    server.forceLeaveClient(&source);
    ack(source, source.revokeHandoffSeqNum);
    server.onMouseUp(kButtonLeft);
    EXPECT_EQ(&primary, server.m_active);
    EXPECT_TRUE(local->input.empty());
    EXPECT_TRUE(target.input.empty());
}

TEST_F(HandoffContinuityTests, commitTimeoutDoesNotReplayOldClickIntoRestoredLease)
{
    revoke();
    server.onMouseDown(kButtonLeft);
    ack(source, source.revokeHandoffSeqNum);
    server.handleInputHandoffTimeout(Event(), NULL);
    // Rollback prepares the source, fences the unacknowledged target, then
    // restores the source under a fresh lease.
    ack(source, source.preparedSeqNum);
    ack(target, target.revokeHandoffSeqNum);
    ack(source, source.enterSeqNum);
    server.onMouseUp(kButtonLeft);
    EXPECT_EQ(&source, server.m_active);
    EXPECT_TRUE(target.input.empty());
    EXPECT_TRUE(source.input.empty());
}

TEST_F(HandoffContinuityTests, wholeBufferAgeLimitDiscardsEvenBeforeCommitTimerRuns)
{
    revoke();
    server.onMouseDown(kButtonLeft);
    server.onMouseUp(kButtonLeft);
    // Simulate a delayed event loop without waiting for or firing phase timers.
    ARCH->sleep(2.01);
    ack(source, source.revokeHandoffSeqNum);
    ack(target, target.enterSeqNum);
    EXPECT_TRUE(source.input.empty());
    EXPECT_TRUE(target.input.empty());
}

TEST_F(HandoffContinuityTests, failedSynchronousLeaveKeepsOriginalHeldKeyRelease)
{
    source.revocable = false;
    source.leaveSucceeds = false;
    server.onKeyDown('a', 0, 38, NULL);
    ASSERT_FALSE(server.switchScreen(&target, 30, 40, false));
    server.onKeyUp('a', 0, 38, NULL);
    EXPECT_EQ((std::vector<std::string>{"key-down", "key-up"}), source.input);
    EXPECT_TRUE(target.input.empty());
}

TEST_F(HandoffContinuityTests, heldButtonsAndKeysRetainOriginalPressOrder)
{
    server.onMouseDown(kButtonLeft);
    server.onKeyDown('a', 0, 38, NULL);
    revoke();
    server.onKeyUp('a', 0, 38, NULL);
    server.onMouseUp(kButtonLeft);
    ack(source, source.revokeHandoffSeqNum);
    ack(target, target.enterSeqNum);
    EXPECT_EQ((std::vector<std::string>{"down", "key-down", "key-up", "up"}), target.input);
}

TEST_F(HandoffContinuityTests, legacyRollbackRecordCannotDiscardNewDirectCommitInput)
{
    source.revocable = false;
    source.commitAckSupported = false;
    server.trackCommittedInputHandoff(&primary, &source, 7, 100, 100, kNoDirection);
    ASSERT_TRUE(server.switchScreen(&target, 30, 40, false));
    server.onMouseDown(kButtonLeft);
    server.onMouseUp(kButtonLeft);
    EXPECT_TRUE(target.input.empty());
    ack(target, target.enterSeqNum);
    EXPECT_EQ((std::vector<std::string>{"down", "up"}), target.input);
}

TEST_F(HandoffContinuityTests, excessiveHeldStateRejectsRevokeWithoutLeavingKeysStuck)
{
    for (KeyButton button = 1; button <= 257; ++button)
        server.onKeyDown('a', 0, button, NULL);
    revoke();
    ack(source, source.revokeHandoffSeqNum, false);
    // No bounded snapshot can safely reconstruct these synthetic held keys.
    // Fence the old connection so its disconnect path releases the epoch.
    EXPECT_EQ(0u, server.m_clientSet.count(&source));
    EXPECT_EQ(&primary, server.m_active);
    EXPECT_TRUE(target.input.empty());
}

TEST_F(HandoffContinuityTests, primaryReplayNestsInsideInputFilterFakeInputBlock)
{
    ASSERT_TRUE(server.switchScreen(&primary, 100, 200, false));
    server.onMouseDown(kButtonLeft);
    server.onMouseUp(kButtonLeft);
    primary.fakeInputBegin();
    ack(source, source.revokeHandoffSeqNum);
    primary.fakeInputEnd();
    EXPECT_EQ((std::vector<std::string>{"begin", "down", "up", "end"}), local->input);
}

TEST_F(HandoffContinuityTests, freshDragPreservesEveryPointAcrossRevokeAndCommitWait)
{
    revoke();
    server.onMouseDown(kButtonLeft);
    server.onMouseMoveSecondary(5, 6);
    server.onMouseMoveSecondary(2, 3);
    ack(source, source.revokeHandoffSeqNum);
    server.onMouseMoveSecondary(4, 5);
    server.onMouseMoveSecondary(1, 2);
    server.onMouseUp(kButtonLeft);
    ack(target, target.enterSeqNum);
    // Enter installs the newest valid destination position, then replay must
    // restore the original drag origin before delivering its first press.
    EXPECT_EQ((std::vector<std::string>{"move:30,40", "down", "move:35,46", "move:37,49", "move:41,54", "move:42,56", "up"}), target.input);
    EXPECT_EQ((std::vector<std::pair<SInt32, SInt32>>{{30, 40}}), target.clickPositions);
    EXPECT_TRUE(source.input.empty());
}

TEST_F(HandoffContinuityTests, ordinaryMotionStillCoalescesToLatestPoint)
{
    revoke();
    server.onMouseMoveSecondary(5, 6);
    server.onMouseMoveSecondary(2, 3);
    ack(source, source.revokeHandoffSeqNum);
    server.onMouseMoveSecondary(4, 5);
    server.onMouseMoveSecondary(1, 2);
    ack(target, target.enterSeqNum);
    EXPECT_EQ((std::vector<std::string>{"move:42,56"}), target.input);
}

TEST_F(HandoffContinuityTests, clickBeforeMotionReplaysAtOriginalPoint)
{
    revoke();
    server.onMouseDown(kButtonLeft);
    server.onMouseUp(kButtonLeft);
    server.onMouseMoveSecondary(5, 6);
    ack(source, source.revokeHandoffSeqNum);
    EXPECT_EQ(35, target.enterX);
    EXPECT_EQ(46, target.enterY);
    ack(target, target.enterSeqNum);
    EXPECT_EQ((std::vector<std::pair<SInt32, SInt32>>{{30, 40}}), target.clickPositions);
    EXPECT_EQ((std::vector<std::string>{"move:30,40", "down", "up", "move:35,46"}), target.input);
    EXPECT_EQ(35, target.mouseMoveX);
    EXPECT_EQ(46, target.mouseMoveY);
}

TEST_F(HandoffContinuityTests, returnToOriginDuringCommitWaitStillRestoresClickPosition)
{
    revoke();
    server.onMouseDown(kButtonLeft);
    server.onMouseUp(kButtonLeft);
    server.onMouseMoveSecondary(5, 6);
    ack(source, source.revokeHandoffSeqNum);
    ASSERT_EQ(35, target.enterX);
    ASSERT_EQ(46, target.enterY);
    server.onMouseMoveSecondary(-5, -6);
    ack(target, target.enterSeqNum);
    EXPECT_EQ((std::vector<std::pair<SInt32, SInt32>>{{30, 40}}), target.clickPositions);
    EXPECT_EQ((std::vector<std::string>{"move:30,40", "down", "up", "move:30,40"}), target.input);
    EXPECT_EQ(30, target.mouseMoveX);
    EXPECT_EQ(40, target.mouseMoveY);
}

TEST(ServerReconnectTests, deviceRosterTracksRealAdmissionRemovalAndReconnect)
{
    Config config;
    config.addScreen("primary"); config.addScreen("client"); config.addScreen("offline");
    config.connect("primary",kRight,0,1,"client",0,1);
    config.connect("primary",kLeft,0,1,"offline",0,1);
    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents; IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents; ServerEvents serverEvents;
    setEventTypeDefaults(events,clientProxyEvents,screenEvents,clipboardEvents,serverEvents);
    barrier::Screen screen(new DragPlatformScreen(),&events);
    ClipboardPrimaryClient primary(&screen);
    RecordingClient client("client");
    Server server;
    initializeServer(server,config,primary,events,client);
    auto t=server.deviceTopology();
    ASSERT_EQ(3u,t.nodes.size()); EXPECT_TRUE(t.nodes[0].online);
    EXPECT_FALSE(t.nodes[1].online); EXPECT_TRUE(t.nodes[2].online);
    ASSERT_TRUE(server.removeClient(&client));
    t=server.deviceTopology(); EXPECT_FALSE(t.nodes[0].online);
    const auto revision=t.revision;
    server.finishAdoptingClient(&client,false,false);
    t=server.deviceTopology(); EXPECT_TRUE(t.nodes[0].online);
    EXPECT_GT(t.revision,revision);
}

TEST(ServerReconnectTests, emergencyReturnAcceptsF12AndLegacyPauseWithAllModifiers)
{
    for (KeyID key : {kKeyF12, kKeyPause}) {
        Config config;
        config.addScreen("primary");
        config.addScreen("client");
        NiceMock<MockEventQueue> events;
        ClientProxyEvents clientProxyEvents;
        IScreenEvents screenEvents;
        ClipboardEvents clipboardEvents;
        ServerEvents serverEvents;
        setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);
        barrier::Screen screen(new DragPlatformScreen(), &events);
        EnterablePrimaryClient primary(&screen);
        RecordingClient client("client");
        Server server;
        initializeServer(server, config, primary, events, client);
        server.onKeyDown(key, KeyModifierControl | KeyModifierAlt | KeyModifierShift, 1, "");
        EXPECT_EQ(&primary, server.m_active);
        EXPECT_EQ(1u, client.leaveCount);
    }
}

TEST(ServerReconnectTests, emergencyReturnStillRecoversWhenRemoteLeaveThrows)
{
    class ThrowingLeaveClient : public RecordingClient {
    public:
        ThrowingLeaveClient() : RecordingClient("client") {}
        bool leave() override {
            ++leaveCount;
            throw std::runtime_error("transport is unavailable");
        }
    };
    Config config;
    config.addScreen("primary");
    config.addScreen("client");
    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);
    barrier::Screen screen(new DragPlatformScreen(), &events);
    EnterablePrimaryClient primary(&screen);
    ThrowingLeaveClient client;
    Server server;
    initializeServer(server, config, primary, events, client);
    EXPECT_NO_THROW(server.onKeyDown(kKeyF12,
        KeyModifierControl | KeyModifierAlt | KeyModifierShift, 1, ""));
    EXPECT_EQ(&primary, server.m_active);
    EXPECT_EQ(1u, client.leaveCount);
}

TEST(ServerReconnectTests, emergencyReturnDoesNotCaptureOrdinaryF12)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");
    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);
    EnterablePrimaryClient primary;
    RecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);
    server.onKeyDown(kKeyF12, KeyModifierControl | KeyModifierAlt, 1, "");
    EXPECT_EQ(&client, server.m_active);
}

TEST(ServerReconnectTests, bulkBindingRejectsWrongNameAndConsumedTokenReplay)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents,
                         serverEvents);

    ClipboardPrimaryClient primary;
    BulkRecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);

    server.renewBulkChannel(&client);
    ASSERT_EQ(64u, client.offeredToken.size());
    ASSERT_EQ(1u, server.m_pendingBulkBindings.size());

    barrier::IStream* wrongName = new NiceMock<MockStream>();
    EXPECT_FALSE(server.attachBulkStream("primary", client.offeredToken, wrongName));
    delete wrongName;
    EXPECT_EQ(0u, client.attachCount);

    EXPECT_TRUE(server.attachBulkStream(
        "client", client.offeredToken, new NiceMock<MockStream>()));
    EXPECT_EQ(1u, client.attachCount);
    EXPECT_TRUE(server.m_pendingBulkBindings.empty());

    barrier::IStream* replay = new NiceMock<MockStream>();
    EXPECT_FALSE(server.attachBulkStream("client", client.offeredToken, replay));
    delete replay;
    EXPECT_EQ(1u, client.attachCount);
}

TEST(ServerReconnectTests, failedExactBulkAttachStillConsumesToken)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents,
                         serverEvents);

    ClipboardPrimaryClient primary;
    BulkRecordingClient client("client");
    client.attachAllowed = false;
    Server server;
    initializeServer(server, config, primary, events, client);

    server.renewBulkChannel(&client);
    const std::string token = client.offeredToken;
    barrier::IStream* rejected = new NiceMock<MockStream>();
    EXPECT_FALSE(server.attachBulkStream("client", token, rejected));
    delete rejected;
    EXPECT_EQ(1u, client.attachCount);
    ASSERT_EQ(1u, server.m_pendingBulkBindings.size());
    EXPECT_NE(token, client.offeredToken);
    EXPECT_EQ(64u, client.offeredToken.size());

    barrier::IStream* replay = new NiceMock<MockStream>();
    EXPECT_FALSE(server.attachBulkStream("client", token, replay));
    delete replay;
    EXPECT_EQ(1u, client.attachCount);
}

TEST(ServerReconnectTests, protocol112BulkTokenIsBoundToControlConnection)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents,
                         serverEvents);

    ClipboardPrimaryClient primary;
    BoundBulkRecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);

    server.renewBulkChannel(&client);
    const std::string token = client.offeredToken;
    ASSERT_EQ(64u, token.size());
    ASSERT_EQ(1u, server.m_pendingBulkBindings.size());
    EXPECT_EQ(token, server.m_pendingBulkBindings.begin()->second.token);
    EXPECT_EQ(client.connectionBinding,
              server.m_pendingBulkBindings.begin()->second.connectionBinding);

    barrier::IStream* missingBinding = new NiceMock<MockStream>();
    EXPECT_FALSE(server.attachBulkStream(
        "client", token, std::string(), missingBinding));
    delete missingBinding;
    EXPECT_EQ(0u, client.attachCount);

    barrier::IStream* wrongBinding = new NiceMock<MockStream>();
    EXPECT_FALSE(server.attachBulkStream(
        "client", token, "ffeeddccbbaa99887766554433221100",
        wrongBinding));
    delete wrongBinding;
    EXPECT_EQ(0u, client.attachCount);

    EXPECT_TRUE(server.attachBulkStream(
        "client", token, client.connectionBinding,
        new NiceMock<MockStream>()));
    EXPECT_EQ(1u, client.attachCount);
    EXPECT_TRUE(server.m_pendingBulkBindings.empty());

    barrier::IStream* replay = new NiceMock<MockStream>();
    EXPECT_FALSE(server.attachBulkStream(
        "client", token, client.connectionBinding, replay));
    delete replay;
    EXPECT_EQ(1u, client.attachCount);
}

TEST(ServerReconnectTests, protocol19FileRequestsAreRejectedWithoutQueuingLegacyTransfer)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents,
                         serverEvents);

    ClipboardPrimaryClient primary;
    BulkRecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);
    ASSERT_EQ(&client, server.m_active);
    ASSERT_FALSE(client.supportsTransactionalFileTransfer());

    server.sendFileToClient(
        "/tmp/weave-legacy-manual-file-must-not-be-opened");
    EXPECT_EQ(nullptr, server.m_sendFileThread);
    EXPECT_EQ(0u, server.m_sendFileTransferId);
    EXPECT_EQ(nullptr, server.m_pendingManualFileSendTarget);
    EXPECT_TRUE(server.m_pendingManualFileSendPath.empty());

    const std::vector<barrier::fs::path> paths(
        1, barrier::fs::u8path("/tmp/clipboard.txt"));
    server.m_clipboardRevision.advance();
    server.sendClipboardSelectionToClient(
        &client, paths, kLocalFileSessionId, server.m_clipboardRevision);
    EXPECT_TRUE(server.m_pendingFileClipboardPrefetchPaths.empty());
    EXPECT_EQ(nullptr, server.m_pendingFileClipboardPrefetchTarget);
    EXPECT_EQ(nullptr, server.m_sendFileThread);
    EXPECT_EQ(0u, server.m_sendFileTransferId);
}

TEST(ServerReconnectTests, consecutiveManualFileRequestDoesNotCancelActiveTransfer)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents,
                         serverEvents);

    NiceMock<MockPrimaryClient> primary;
    RecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);

    std::atomic<bool> releaseSender(false);
    std::shared_ptr<StreamChunker> chunker(new StreamChunker());
    server.m_sendFileTarget = &client;
    server.m_sendFileChunker = chunker;
    server.m_sendFileTransferId = 17;
    server.m_sendFileStarted = true;
    server.m_sendFileThread = new Thread([&releaseSender]() {
        while (!releaseSender.load()) {
            ARCH->sleep(0.001);
        }
    });

    Thread* const activeThread = server.m_sendFileThread;
    server.sendFileToClient("/tmp/second-manual.txt");

    EXPECT_EQ(activeThread, server.m_sendFileThread);
    EXPECT_EQ(&client, server.m_sendFileTarget);
    EXPECT_EQ(17u, server.m_sendFileTransferId);
    EXPECT_FALSE(chunker->testShouldInterrupt());
    EXPECT_EQ(NULL, server.m_pendingManualFileSendTarget);
    EXPECT_TRUE(server.m_pendingManualFileSendPath.empty());

    releaseSender.store(true);
    for (int i = 0; i < 200 && !server.cleanupSendFileThread(false); ++i) {
        ARCH->sleep(0.001);
    }
    EXPECT_TRUE(server.cleanupSendFileThread(false));
}

TEST(ServerReconnectTests, manualFilePreflightFailureDoesNotBlockNextRequest)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    FileEvents fileEvents;
    IStreamEvents streamEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents,
                         serverEvents);
    fileEvents.setEvents(&events);
    ON_CALL(events, forFile()).WillByDefault(ReturnRef(fileEvents));

    NiceMock<MockPrimaryClient> primary;
    NoopBulkHandler bulkHandler;
    RoutedBoundBulkRecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);
    attachTestBulkRoute(client, events, streamEvents, bulkHandler);

    const barrier::fs::path missingPath =
        barrier::fs::temp_directory_path() /
        barrier::fs::u8path("weave-missing-manual-source.txt");
    const barrier::fs::path validPath =
        barrier::fs::temp_directory_path() /
        barrier::fs::u8path("weave-valid-manual-source.txt");
    std::error_code ec;
    barrier::fs::remove(missingPath, ec);
    barrier::fs::remove(validPath, ec);
    {
        std::ofstream validFile(
            validPath.u8string().c_str(),
            std::ios::out | std::ios::binary | std::ios::trunc);
        ASSERT_TRUE(validFile.is_open());
        validFile << "next request";
    }

    server.sendFileToClient(missingPath.u8string());
    const UInt32 failedTransferId = server.m_sendFileTransferId;
    ASSERT_NE(nullptr, server.m_sendFileThread);
    for (int i = 0; i < 200 && !server.m_sendFileThread->wait(0.0); ++i) {
        ARCH->sleep(0.001);
    }
    ASSERT_TRUE(server.m_sendFileThread->wait(0.0));
    EXPECT_TRUE(server.m_sendFilePreflightFailed.load());

    server.sendFileToClient(validPath.u8string());

    EXPECT_GT(server.m_sendFileTransferId, failedTransferId);
    EXPECT_EQ(&client, server.m_sendFileTarget);
    EXPECT_NE(nullptr, server.m_sendFileThread);
    EXPECT_FALSE(server.m_sendFilePreflightFailed.load());

    for (int i = 0; i < 200 && !server.cleanupSendFileThread(true); ++i) {
        ARCH->sleep(0.001);
    }
    EXPECT_TRUE(server.cleanupSendFileThread(true));
    barrier::fs::remove(validPath, ec);
}

TEST(ServerReconnectTests, manualFilePreflightFailureQueuesIdleCompletion)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    FileEvents fileEvents;
    IStreamEvents streamEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents,
                         serverEvents);
    fileEvents.setEvents(&events);
    ON_CALL(events, forFile()).WillByDefault(ReturnRef(fileEvents));
    const Event::Type keepAliveType = fileEvents.keepAlive();

    NiceMock<MockPrimaryClient> primary;
    NoopBulkHandler bulkHandler;
    RoutedBoundBulkRecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);
    attachTestBulkRoute(client, events, streamEvents, bulkHandler);

    const barrier::fs::path missingPath =
        barrier::fs::temp_directory_path() /
        barrier::fs::u8path("weave-missing-idle-manual-source.txt");
    std::error_code ec;
    barrier::fs::remove(missingPath, ec);

    std::atomic<bool> completionQueued(false);
    EXPECT_CALL(events, addEvent(_)).WillOnce(Invoke(
        [&completionQueued, keepAliveType, &server](const Event& event) {
            EXPECT_EQ(keepAliveType, event.getType());
            EXPECT_EQ(&server, event.getTarget());
            completionQueued.store(true);
        }));

    server.sendFileToClient(missingPath.u8string());
    ASSERT_NE(nullptr, server.m_sendFileThread);
    for (int i = 0; i < 200 && !server.m_sendFileThread->wait(0.0); ++i) {
        ARCH->sleep(0.001);
    }
    ASSERT_TRUE(server.m_sendFileThread->wait(0.0));
    EXPECT_TRUE(completionQueued.load());
    EXPECT_TRUE(server.m_sendFilePreflightFailed.load());

    server.serviceSendFileCompletion();
    EXPECT_EQ(nullptr, server.m_sendFileThread);
    EXPECT_EQ(nullptr, server.m_sendFileTarget);
    EXPECT_FALSE(server.m_sendFileTransactionState);
    EXPECT_FALSE(server.m_sendFilePreflightFailed.load());
}

TEST(ServerReconnectTests, transactionalManualFilePreflightFailureQueuesIdleCompletion)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    FileEvents fileEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents,
                         serverEvents);
    fileEvents.setEvents(&events);
    ON_CALL(events, forFile()).WillByDefault(ReturnRef(fileEvents));
    const Event::Type keepAliveType = fileEvents.keepAlive();

    NiceMock<MockPrimaryClient> primary;
    BoundBulkRecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);

    const barrier::fs::path missingPath =
        barrier::fs::temp_directory_path() /
        barrier::fs::u8path("weave-missing-transactional-manual-source.txt");
    std::error_code ec;
    barrier::fs::remove(missingPath, ec);

    std::atomic<bool> completionQueued(false);
    EXPECT_CALL(events, addEvent(_)).WillOnce(Invoke(
        [&completionQueued, keepAliveType, &server](const Event& event) {
            EXPECT_EQ(keepAliveType, event.getType());
            EXPECT_EQ(&server, event.getTarget());
            completionQueued.store(true);
        }));

    server.startManualFileSend(
        &client, missingPath.u8string(), std::shared_ptr<barrier::BulkChannel>());
    ASSERT_NE(nullptr, server.m_sendFileThread);
    ASSERT_TRUE(server.m_sendFileTransactionState);
    for (int i = 0; i < 200 && !server.m_sendFileThread->wait(0.0); ++i) {
        ARCH->sleep(0.001);
    }
    ASSERT_TRUE(server.m_sendFileThread->wait(0.0));
    EXPECT_TRUE(completionQueued.load());
    EXPECT_TRUE(server.m_sendFilePreflightFailed.load());
    EXPECT_EQ(barrier::FileTransferReason::kIoError,
              server.m_sendFileTransactionState->result());

    server.serviceSendFileCompletion();
    EXPECT_EQ(nullptr, server.m_sendFileThread);
    EXPECT_EQ(nullptr, server.m_sendFileTarget);
    EXPECT_FALSE(server.m_sendFileTransactionState);
    EXPECT_FALSE(server.m_sendFilePreflightFailed.load());
}

TEST(ServerReconnectTests, protocol112ManualSendDeclaresManualIdentity)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    FileEvents fileEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents,
                         serverEvents);
    fileEvents.setEvents(&events);
    ON_CALL(events, forFile()).WillByDefault(ReturnRef(fileEvents));

    NiceMock<MockPrimaryClient> primary;
    BoundBulkRecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);

    const barrier::fs::path missingPath =
        barrier::fs::temp_directory_path() /
        barrier::fs::u8path("weave-missing-manual-identity.txt");
    std::error_code ec;
    barrier::fs::remove(missingPath, ec);

    server.startManualFileSend(
        &client, missingPath.u8string(), std::shared_ptr<barrier::BulkChannel>());

    std::shared_ptr<barrier::FileTransferSendState> state =
        server.m_sendFileTransactionState;
    ASSERT_TRUE(state);
    EXPECT_EQ(barrier::FileTransferKind::kManual, state->kind());
    EXPECT_EQ(0u, state->clipboardRevision());
    EXPECT_TRUE(state->clipboardSessionId().empty());

    for (int i = 0; i < 200 && !server.cleanupSendFileThread(true); ++i) {
        ARCH->sleep(0.001);
    }
    EXPECT_TRUE(server.cleanupSendFileThread(true));
}

TEST(ServerReconnectTests, manualPreflightCompletionBeforeWorkerExitArmsReaper)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    FileEvents fileEvents;
    IStreamEvents streamEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents,
                         serverEvents);
    fileEvents.setEvents(&events);
    ON_CALL(events, forFile()).WillByDefault(ReturnRef(fileEvents));
    const Event::Type keepAliveType = fileEvents.keepAlive();
    EventQueueTimer* reapTimer = reinterpret_cast<EventQueueTimer*>(21);
    EXPECT_CALL(events, newOneShotTimer(DoubleEq(0.01), nullptr))
        .WillOnce(Return(reapTimer));
    EXPECT_CALL(events, deleteTimer(reapTimer)).Times(1);

    NiceMock<MockPrimaryClient> primary;
    NoopBulkHandler bulkHandler;
    RoutedBoundBulkRecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);
    attachTestBulkRoute(client, events, streamEvents, bulkHandler);

    const barrier::fs::path missingPath =
        barrier::fs::temp_directory_path() /
        barrier::fs::u8path("weave-missing-early-manual-source.txt");
    std::error_code ec;
    barrier::fs::remove(missingPath, ec);

    std::atomic<bool> completionServiced(false);
    EXPECT_CALL(events, addEvent(_)).WillOnce(Invoke(
        [&completionServiced, keepAliveType, &server](const Event& event) {
            EXPECT_EQ(keepAliveType, event.getType());
            EXPECT_EQ(&server, event.getTarget());
            server.serviceSendFileCompletion();
            EXPECT_NE(nullptr, server.m_sendFileThread);
            completionServiced.store(true);
        }));

    server.sendFileToClient(missingPath.u8string());
    ASSERT_NE(nullptr, server.m_sendFileThread);
    for (int i = 0; i < 200 && !completionServiced.load(); ++i) {
        ARCH->sleep(0.001);
    }
    ASSERT_TRUE(completionServiced.load());
    EXPECT_TRUE(server.testHasSendFileReapTimer());
    for (int i = 0; i < 200 && !server.m_sendFileThread->wait(0.0); ++i) {
        ARCH->sleep(0.001);
    }
    ASSERT_TRUE(server.m_sendFileThread->wait(0.0));

    server.testHandleSendFileReap();

    EXPECT_EQ(nullptr, server.m_sendFileThread);
    EXPECT_EQ(nullptr, server.m_sendFileTarget);
    EXPECT_FALSE(server.testHasSendFileReapTimer());
    EXPECT_FALSE(server.m_sendFilePreflightFailed.load());
}

TEST(ServerReconnectTests, legacyClipboardPreflightCompletionBeforeWorkerExitArmsReaper)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    FileEvents fileEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents,
                         serverEvents);
    fileEvents.setEvents(&events);
    ON_CALL(events, forFile()).WillByDefault(ReturnRef(fileEvents));
    const Event::Type keepAliveType = fileEvents.keepAlive();
    EventQueueTimer* reapTimer = reinterpret_cast<EventQueueTimer*>(22);
    EXPECT_CALL(events, newOneShotTimer(DoubleEq(0.01), nullptr))
        .WillOnce(Return(reapTimer));
    EXPECT_CALL(events, deleteTimer(reapTimer)).Times(1);

    NiceMock<MockPrimaryClient> primary;
    RecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);

    const barrier::fs::path missingPath =
        barrier::fs::temp_directory_path() /
        barrier::fs::u8path("weave-missing-early-clipboard-source.txt");
    std::error_code ec;
    barrier::fs::remove(missingPath, ec);
    const std::vector<barrier::fs::path> sourcePaths(1, missingPath);
    const std::shared_ptr<StreamChunker> chunker(new StreamChunker());
    const UInt32 transferId = 31;
    server.m_sendFileTarget = &client;
    server.m_sendFileTransferId = transferId;
    server.m_sendFileChunker = chunker;
    server.m_sendFileIsClipboardPrefetch = true;

    std::atomic<bool> completionServiced(false);
    EXPECT_CALL(events, addEvent(_)).WillOnce(Invoke(
        [&completionServiced, keepAliveType, &server](const Event& event) {
            EXPECT_EQ(keepAliveType, event.getType());
            EXPECT_EQ(&server, event.getTarget());
            server.serviceSendFileCompletion();
            EXPECT_NE(nullptr, server.m_sendFileThread);
            completionServiced.store(true);
        }));

    server.m_sendFileThread = new Thread(
        [&server, &client, sourcePaths, chunker, transferId]() {
            server.send_clipboard_file_thread(
                client.getStream(), sourcePaths, chunker, transferId,
                std::shared_ptr<barrier::FileTransferSendState>());
        });
    for (int i = 0; i < 200 && !completionServiced.load(); ++i) {
        ARCH->sleep(0.001);
    }
    ASSERT_TRUE(completionServiced.load());
    EXPECT_TRUE(server.testHasSendFileReapTimer());
    for (int i = 0; i < 200 && !server.m_sendFileThread->wait(0.0); ++i) {
        ARCH->sleep(0.001);
    }
    ASSERT_TRUE(server.m_sendFileThread->wait(0.0));

    server.testHandleSendFileReap();

    EXPECT_EQ(nullptr, server.m_sendFileThread);
    EXPECT_EQ(nullptr, server.m_sendFileTarget);
    EXPECT_FALSE(server.testHasSendFileReapTimer());
    EXPECT_FALSE(server.m_sendFilePreflightFailed.load());
}

TEST(ServerReconnectTests, pendingBulkFileRequestIsRejectedIfRouteBecomesOwned)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents,
                         serverEvents);

    NiceMock<MockPrimaryClient> primary;
    RecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);

    server.m_pendingManualFileSendTarget = &client;
    server.m_pendingManualFileSendPath = "/tmp/pending-manual.txt";
    server.m_sendFileTarget = &client;
    server.m_sendFileTransferId = 23;
    server.m_sendFileStarted = true;

    server.startPendingManualFileSend();

    EXPECT_EQ(&client, server.m_sendFileTarget);
    EXPECT_EQ(23u, server.m_sendFileTransferId);
    EXPECT_EQ(NULL, server.m_pendingManualFileSendTarget);
    EXPECT_TRUE(server.m_pendingManualFileSendPath.empty());
}

TEST(ServerReconnectTests, transactionalDataUsesPinnedTargetBulkWhenActiveChanges)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("target");
    config.addScreen("other");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    FileEvents fileEvents;
    IStreamEvents streamEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents,
                         serverEvents);
    fileEvents.setEvents(&events);
    ON_CALL(events, forFile()).WillByDefault(ReturnRef(fileEvents));
    streamEvents.setEvents(&events);
    ON_CALL(events, forIStream()).WillByDefault(ReturnRef(streamEvents));

    Server server;
    NiceMock<MockStream>* controlStream = new NiceMock<MockStream>();
    ON_CALL(*controlStream, getEventTarget()).WillByDefault(Return(controlStream));
    ON_CALL(*controlStream, getBufferedOutputSize()).WillByDefault(Return(0u));
    ClientProxy1_12 target("target", controlStream, &server, &events);
    RecordingClient other("other");
    ClipboardPrimaryClient primary;
    initializeServer(server, config, primary, events, target);
    server.m_clients.insert(std::make_pair(other.getName(), &other));
    server.m_clientSet.insert(&other);
    server.m_active = &other;

    NiceMock<MockStream>* bulkStream = new NiceMock<MockStream>();
    ON_CALL(*bulkStream, getEventTarget()).WillByDefault(Return(bulkStream));
    ON_CALL(*bulkStream, getBufferedOutputSize()).WillByDefault(Return(0u));
    ASSERT_TRUE(target.attachBulkChannel(bulkStream));
    std::shared_ptr<barrier::BulkChannel> bulkRoute =
        target.acquireBulkChannel();
    ASSERT_TRUE(bulkRoute);

    const UInt32 transferId = barrier::FileTransferProtocol::makeTransferId(
        barrier::FileTransferRole::kPrimary, 41);
    std::shared_ptr<barrier::FileTransferSendState> state(
        new barrier::FileTransferSendState(transferId));
    ASSERT_TRUE(state->markStartQueued(3));
    ASSERT_TRUE(state->signalStartAck(
        transferId, barrier::FileTransferReason::kNone));
    ASSERT_TRUE(state->markDataQueued(0, 3));
    server.m_sendFileBulkChannel = bulkRoute;
    server.m_sendFileTarget = &target;
    server.m_sendFileTransferId = transferId;
    server.m_sendFileTransactionState = state;

    EXPECT_CALL(*controlStream, write(_, _)).Times(0);
    EXPECT_CALL(*bulkStream, write(_, _)).Times(1);
    FileChunk* chunk = FileChunk::data(
        reinterpret_cast<const UInt8*>("abc"), 3, 0);
    chunk->m_transferId = transferId;
    server.onFileChunkSending(chunk);

    EXPECT_EQ(0u, other.fileChunkCount);

    delete chunk;
    server.m_sendFileBulkChannel.reset();
    server.m_sendFileTransactionState.reset();
    server.m_sendFileTarget = NULL;
    target.detachBulkChannel();
}

TEST(ServerReconnectTests, bulkDisconnectInterruptsPinnedFileSenderWithoutControlFallback)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    IStreamEvents streamEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents,
                         serverEvents);
    streamEvents.setEvents(&events);
    ON_CALL(events, forIStream()).WillByDefault(ReturnRef(streamEvents));

    ClipboardPrimaryClient primary;
    RecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);

    NiceMock<MockStream>* bulkStream = new NiceMock<MockStream>();
    ON_CALL(*bulkStream, getEventTarget()).WillByDefault(Return(bulkStream));
    ON_CALL(*bulkStream, getBufferedOutputSize()).WillByDefault(Return(0u));
    EXPECT_CALL(*bulkStream, writeLowPriority(_, _)).Times(0);

    NoopBulkHandler handler;
    std::shared_ptr<barrier::BulkChannel> channel =
        std::make_shared<barrier::BulkChannel>(bulkStream, &handler, &events);
    std::shared_ptr<StreamChunker> chunker(new StreamChunker());
    server.m_sendFileBulkChannel = channel;
    server.m_sendFileTarget = &client;
    server.m_sendFileChunker = chunker;
    server.m_sendFileTransferId = 42;

    channel->close();
    server.handleBulkDisconnected(&client, channel.get());

    FileChunk* chunk = FileChunk::data(
        reinterpret_cast<const UInt8*>("payload"), 7);
    chunk->m_transferId = 42;
    server.onFileChunkSending(chunk);

    EXPECT_TRUE(chunker->testShouldInterrupt());
    EXPECT_EQ(0u, client.fileChunkCount);

    delete chunk;
    server.m_sendFileTarget = NULL;
    server.m_sendFileChunker.reset();
    server.m_sendFileBulkChannel.reset();
}

TEST(ServerReconnectTests, transactionalAckMustMatchSourceBindingAndTransfer)
{
    Server server;
    BoundBulkRecordingClient source("source");
    BoundBulkRecordingClient other("other");
    other.connectionBinding = "ffeeddccbbaa99887766554433221100";
    const UInt32 transferId = barrier::FileTransferProtocol::makeTransferId(
        barrier::FileTransferRole::kPrimary, 7);
    std::shared_ptr<barrier::FileTransferSendState> state(
        new barrier::FileTransferSendState(transferId));
    ASSERT_TRUE(state->markStartQueued(3));
    server.m_sendFileTarget = &source;
    server.m_sendFileTransferId = transferId;
    server.m_sendFileTransactionState = state;

    EXPECT_TRUE(server.handleTransactionalFileAck(
        &other, barrier::FileTransferFrame::startAck(
            other.connectionBinding, transferId,
            barrier::FileTransferReason::kNone)));
    EXPECT_TRUE(server.handleTransactionalFileAck(
        &source, barrier::FileTransferFrame::startAck(
            source.connectionBinding, transferId + 1,
            barrier::FileTransferReason::kNone)));
    EXPECT_FALSE(server.handleTransactionalFileAck(
        &source, barrier::FileTransferFrame::startAck(
            other.connectionBinding, transferId,
            barrier::FileTransferReason::kNone)));

    EXPECT_TRUE(server.handleTransactionalFileAck(
        &source, barrier::FileTransferFrame::startAck(
            source.connectionBinding, transferId,
            barrier::FileTransferReason::kNone)));
    EXPECT_EQ(barrier::FileTransferReason::kNone,
              state->waitForStartAck());

    EXPECT_TRUE(server.handleTransactionalFileAck(
        &source, barrier::FileTransferFrame::startAck(
            source.connectionBinding, transferId,
            barrier::FileTransferReason::kNone)));
}

TEST(ServerReconnectTests, queuedTransactionalCancelIsNotRetiredBeforeFrameDispatch)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents,
                         serverEvents);

    NiceMock<MockPrimaryClient> primary;
    BoundBulkRecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);

    const UInt32 transferId = barrier::FileTransferProtocol::makeTransferId(
        barrier::FileTransferRole::kPrimary, 15);
    std::shared_ptr<barrier::FileTransferSendState> state(
        new barrier::FileTransferSendState(transferId));
    ASSERT_TRUE(state->markStartQueued(1));
    ASSERT_TRUE(state->signalStartAck(
        transferId, barrier::FileTransferReason::kNone));
    ASSERT_TRUE(state->markCancelQueued(
        barrier::FileTransferReason::kCancelled));

    server.m_sendFileTarget = &client;
    server.m_sendFileTransferId = transferId;
    server.m_sendFileTransactionState = state;
    server.m_sendFileStarted = true;
    server.m_sendFileCompletionPending = false;
    server.m_sendFileThread = new Thread([]() { });
    for (int i = 0; i < 200 && !server.m_sendFileThread->wait(0.0); ++i) {
        ARCH->sleep(0.001);
    }
    ASSERT_TRUE(server.m_sendFileThread->wait(0.0));

    server.handleFileKeepAliveEvent(Event(), NULL);

    EXPECT_EQ(NULL, server.m_sendFileThread);
    EXPECT_EQ(&client, server.m_sendFileTarget);
    EXPECT_EQ(state, server.m_sendFileTransactionState);

    server.m_sendFileTarget = NULL;
    server.m_sendFileTransactionState.reset();
    server.m_sendFileCompletionPending = false;
    server.m_sendFileStarted = false;
}

TEST(ServerReconnectTests, cancelAckPollsBulkDrainThenStartsNextSend)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    IStreamEvents streamEvents;
    FileEvents fileEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents,
                         serverEvents);
    streamEvents.setEvents(&events);
    fileEvents.setEvents(&events);
    ON_CALL(events, forIStream()).WillByDefault(ReturnRef(streamEvents));
    ON_CALL(events, forFile()).WillByDefault(ReturnRef(fileEvents));
    EventQueueTimer* drainTimer = reinterpret_cast<EventQueueTimer*>(23);
    EXPECT_CALL(events, newOneShotTimer(DoubleEq(0.01), nullptr))
        .WillOnce(Return(drainTimer));
    EXPECT_CALL(events, deleteTimer(drainTimer)).Times(1);

    NiceMock<MockPrimaryClient> primary;
    RoutedBoundBulkRecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);

    UInt32 bufferedOutput = 4096;
    NiceMock<MockStream>* bulkStream = new NiceMock<MockStream>();
    ON_CALL(*bulkStream, getEventTarget()).WillByDefault(Return(bulkStream));
    ON_CALL(*bulkStream, getBufferedOutputSize()).WillByDefault(Invoke(
        [&bufferedOutput]() { return bufferedOutput; }));
    NoopBulkHandler bulkHandler;
    client.bulkRoute = std::make_shared<barrier::BulkChannel>(
        bulkStream, &bulkHandler, &events);

    const UInt32 transferId = barrier::FileTransferProtocol::makeTransferId(
        barrier::FileTransferRole::kPrimary, 32);
    std::shared_ptr<barrier::FileTransferSendState> state(
        new barrier::FileTransferSendState(transferId));
    ASSERT_TRUE(state->markStartQueued(4096));
    ASSERT_TRUE(state->signalStartAck(
        transferId, barrier::FileTransferReason::kNone));
    ASSERT_TRUE(state->markDataQueued(0, 4096));
    ASSERT_TRUE(state->markCancelQueued(
        barrier::FileTransferReason::kCancelled));
    server.m_sendFileTarget = &client;
    server.m_sendFileTransferId = transferId;
    server.m_sendFileTransactionState = state;
    server.m_sendFileBulkChannel = client.bulkRoute;
    server.m_sendFileStarted = true;
    server.m_sendFileCompletionPending = true;
    server.m_sendFileCancelAckPending = true;

    const barrier::fs::path nextPath =
        barrier::fs::temp_directory_path() /
        barrier::fs::u8path("weave-after-cancel-drain.txt");
    std::error_code ec;
    barrier::fs::remove(nextPath, ec);
    {
        std::ofstream nextFile(
            nextPath.u8string().c_str(),
            std::ios::out | std::ios::binary | std::ios::trunc);
        ASSERT_TRUE(nextFile.is_open());
        nextFile << "next transfer";
    }
    server.m_pendingManualFileSendTarget = &client;
    server.m_pendingManualFileSendPath = nextPath.u8string();

    EXPECT_TRUE(server.handleTransactionalFileAck(
        &client, barrier::FileTransferFrame::cancelAck(
            client.connectionBinding, transferId,
            barrier::FileTransferReason::kNone)));

    EXPECT_TRUE(state->cancelAcknowledged());
    EXPECT_EQ(&client, server.m_sendFileTarget);
    EXPECT_EQ(state, server.m_sendFileTransactionState);
    EXPECT_TRUE(server.testHasSendFileReapTimer());
    EXPECT_EQ(&client, server.m_pendingManualFileSendTarget);

    bufferedOutput = 0;
    server.testHandleSendFileReap();

    EXPECT_FALSE(server.testHasSendFileReapTimer());
    EXPECT_EQ(&client, server.m_sendFileTarget);
    EXPECT_GT(server.m_sendFileTransferId, transferId);
    EXPECT_TRUE(server.m_sendFileTransactionState);
    EXPECT_NE(state, server.m_sendFileTransactionState);
    EXPECT_NE(nullptr, server.m_sendFileThread);
    EXPECT_EQ(nullptr, server.m_pendingManualFileSendTarget);

    for (int i = 0; i < 200 && !server.cleanupSendFileThread(true); ++i) {
        ARCH->sleep(0.001);
    }
    EXPECT_TRUE(server.cleanupSendFileThread(true));
    barrier::fs::remove(nextPath, ec);
    client.bulkRoute.reset();
}

TEST(ServerReconnectTests, stalledBulkDrainTimeoutRetiresWithoutWaitingForControlOutput)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    IStreamEvents streamEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents,
                         clipboardEvents, serverEvents);
    streamEvents.setEvents(&events);
    ON_CALL(events, forIStream()).WillByDefault(ReturnRef(streamEvents));

    NiceMock<MockPrimaryClient> primary;
    RoutedBoundBulkRecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);

    NiceMock<MockStream>* controlStream =
        static_cast<NiceMock<MockStream>*>(client.getStream());
    ON_CALL(*controlStream, getBufferedOutputSize())
        .WillByDefault(Return(2048u));
    NiceMock<MockStream>* bulkStream = new NiceMock<MockStream>();
    ON_CALL(*bulkStream, getEventTarget()).WillByDefault(Return(bulkStream));
    ON_CALL(*bulkStream, getBufferedOutputSize())
        .WillByDefault(Return(4096u));
    NoopBulkHandler bulkHandler;
    client.bulkRoute = std::make_shared<barrier::BulkChannel>(
        bulkStream, &bulkHandler, &events);

    const UInt32 transferId = barrier::FileTransferProtocol::makeTransferId(
        barrier::FileTransferRole::kPrimary, 33);
    std::shared_ptr<barrier::FileTransferSendState> state(
        new barrier::FileTransferSendState(transferId));
    ASSERT_TRUE(state->markStartQueued(4096));
    ASSERT_TRUE(state->signalStartAck(
        transferId, barrier::FileTransferReason::kNone));
    ASSERT_TRUE(state->markDataQueued(0, 4096));
    ASSERT_TRUE(state->markCancelQueued(
        barrier::FileTransferReason::kCancelled));
    ASSERT_TRUE(state->signalCancelAck(
        transferId, barrier::FileTransferReason::kNone));
    server.m_sendFileTarget = &client;
    server.m_sendFileTransferId = transferId;
    server.m_sendFileTransactionState = state;
    server.m_sendFileBulkChannel = client.bulkRoute;
    server.m_sendFileStarted = true;
    server.m_sendFileCompletionPending = true;
    server.m_sendFileOutputDrainTransferId = transferId;
    server.m_sendFileOutputDrainDeadline = ARCH->time() - 1.0;

    server.serviceSendFileCompletion();

    EXPECT_EQ(nullptr, server.m_sendFileTarget);
    EXPECT_FALSE(server.m_sendFileTransactionState);
    EXPECT_FALSE(server.m_sendFileBulkChannel);
    EXPECT_FALSE(client.bulkRoute->isActive());
    EXPECT_FALSE(client.offeredToken.empty());
    client.bulkRoute.reset();
}

TEST(ServerReconnectTests, activePackagingDoesNotEnterSenderReapPolling)
{
    Server server;
    const UInt32 transferId = barrier::FileTransferProtocol::makeTransferId(
        barrier::FileTransferRole::kPrimary, 16);
    std::shared_ptr<barrier::FileTransferSendState> state(
        new barrier::FileTransferSendState(transferId));
    server.m_sendFileTransactionState = state;
    server.m_sendFileStarted = false;
    server.m_sendFileCompletionPending = false;

    EXPECT_FALSE(server.testCompletedSendFileMayRetire());
    ASSERT_TRUE(state->fail(barrier::FileTransferReason::kIoError));
    EXPECT_TRUE(server.testCompletedSendFileMayRetire());

    server.m_sendFileTransactionState.reset();
}

TEST(ServerReconnectTests, terminalAckArmsReaperUntilSenderThreadExits)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents,
                         serverEvents);
    EventQueueTimer* reapTimer = reinterpret_cast<EventQueueTimer*>(10);
    EXPECT_CALL(events, newOneShotTimer(DoubleEq(0.01), nullptr))
        .WillOnce(Return(reapTimer));
    EXPECT_CALL(events, deleteTimer(reapTimer)).Times(1);

    NiceMock<MockPrimaryClient> primary;
    BoundBulkRecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);

    const UInt32 transferId = barrier::FileTransferProtocol::makeTransferId(
        barrier::FileTransferRole::kPrimary, 16);
    std::shared_ptr<barrier::FileTransferSendState> state(
        new barrier::FileTransferSendState(transferId));
    ASSERT_TRUE(state->markStartQueued(1));
    ASSERT_TRUE(state->signalStartAck(
        transferId, barrier::FileTransferReason::kNone));
    ASSERT_TRUE(state->markDataQueued(0, 1));
    ASSERT_TRUE(state->markEndQueued(1));
    server.m_sendFileTarget = &client;
    server.m_sendFileTransferId = transferId;
    server.m_sendFileTransactionState = state;
    server.m_sendFileStarted = true;
    server.m_sendFileCompletionPending = true;

    std::atomic<bool> releaseSender(false);
    Thread* sender = new Thread([&releaseSender]() {
        while (!releaseSender.load()) {
            ARCH->sleep(0.001);
        }
    });
    server.m_sendFileThread = sender;

    EXPECT_TRUE(server.handleTransactionalFileAck(
        &client, barrier::FileTransferFrame::commitAck(
            client.connectionBinding, transferId,
            barrier::FileTransferReason::kNone)));

    EXPECT_TRUE(state->committed());
    EXPECT_EQ(sender, server.m_sendFileThread);
    EXPECT_TRUE(server.testHasSendFileReapTimer());
    EXPECT_EQ(state, server.m_sendFileTransactionState);

    releaseSender.store(true);
    for (int i = 0; i < 200 && !sender->wait(0.0); ++i) {
        ARCH->sleep(0.001);
    }
    ASSERT_TRUE(sender->wait(0.0));
    server.testHandleSendFileReap();

    EXPECT_EQ(NULL, server.m_sendFileThread);
    EXPECT_FALSE(server.testHasSendFileReapTimer());
    EXPECT_FALSE(server.m_sendFileTransactionState);
    EXPECT_EQ(NULL, server.m_sendFileTarget);
}

TEST(ServerReconnectTests, transactionalClipboardReceiveJoinsMetadataAtCommit)
{
    Server server;
    BoundBulkRecordingClient source("source");
    const UInt32 transferId = barrier::FileTransferProtocol::makeTransferId(
        barrier::FileTransferRole::kSecondary, 9);
    const barrier::FileTransferFrame start = barrier::FileTransferFrame::start(
        source.connectionBinding, transferId, 7,
        barrier::FileTransferKind::kClipboard, 41, kLocalFileSessionId);

    Server::TransactionalFileReceiveContext context;
    ASSERT_EQ(barrier::FileTransferReason::kNone,
              server.prepareTransactionalFileReceive(&source, start, context));
    EXPECT_EQ(barrier::FileTransferKind::kClipboard, context.kind);
    EXPECT_EQ(41u, context.senderClipboardRevision);
    EXPECT_EQ(kLocalFileSessionId, context.clipboardSessionId);

    server.m_clipboardRevision.advance();
    server.m_remoteFileClipboardSession = kLocalFileSessionId;
    server.m_remoteFileClipboardRevision = server.m_clipboardRevision;
    server.m_remoteFileClipboardOriginBinding = source.connectionBinding;

    std::atomic<bool> releaseWriter(false);
    server.m_writeToDropDirThread = new Thread([&releaseWriter]() {
        while (!releaseWriter.load()) {
            ARCH->sleep(0.001);
            Thread::testCancel();
        }
    });
    barrier::CompletedFilePayload payload;
    payload.data = "payload";
    payload.expectedSize = payload.data.size();
    EXPECT_EQ(barrier::FileTransferReason::kNone,
              server.acceptTransactionalFileReceive(
                  context, std::move(payload)));
    ASSERT_EQ(1u, server.m_pendingDropDirTransfers.size());
    EXPECT_EQ(barrier::FileTransferKind::kClipboard,
              server.m_pendingDropDirTransfers.back()->kind);
    EXPECT_EQ(kLocalFileSessionId,
              server.m_pendingDropDirTransfers.back()->remoteFileClipboardSession);
    EXPECT_EQ("source",
              server.m_pendingDropDirTransfers.back()->remoteFileClipboardOrigin);
    EXPECT_EQ(server.m_clipboardRevision,
              server.m_pendingDropDirTransfers.back()->clipboardRevision);

    server.releasePendingDropDirTransfers();
    releaseWriter.store(true);
    for (int i = 0; i < 500 && server.testHasWriteToDropDirThread(); ++i) {
        ARCH->sleep(0.001);
        server.testCleanupWriteToDropDirThread();
    }
    EXPECT_FALSE(server.testHasWriteToDropDirThread());
}

TEST(ServerReconnectTests, transactionalClipboardReceiveRejectsMissingOrSupersededMetadata)
{
    Server server;
    BoundBulkRecordingClient source("source");
    const UInt32 transferId = barrier::FileTransferProtocol::makeTransferId(
        barrier::FileTransferRole::kSecondary, 10);
    const barrier::FileTransferFrame start = barrier::FileTransferFrame::start(
        source.connectionBinding, transferId, 7,
        barrier::FileTransferKind::kClipboard, 42, kLocalFileSessionId);
    Server::TransactionalFileReceiveContext context;
    ASSERT_EQ(barrier::FileTransferReason::kNone,
              server.prepareTransactionalFileReceive(&source, start, context));

    barrier::CompletedFilePayload missingMetadata;
    missingMetadata.data = "payload";
    missingMetadata.expectedSize = missingMetadata.data.size();
    EXPECT_EQ(barrier::FileTransferReason::kRejected,
              server.acceptTransactionalFileReceive(
                  context, std::move(missingMetadata)));
    EXPECT_TRUE(server.m_pendingDropDirTransfers.empty());

    server.m_clipboardRevision.advance();
    server.m_remoteFileClipboardSession = kLocalFileSessionId;
    server.m_remoteFileClipboardRevision = server.m_clipboardRevision;
    server.m_remoteFileClipboardOriginBinding = source.connectionBinding;
    server.supersedeFileClipboard("newer text clipboard");

    barrier::CompletedFilePayload superseded;
    superseded.data = "payload";
    superseded.expectedSize = superseded.data.size();
    EXPECT_EQ(barrier::FileTransferReason::kRejected,
              server.acceptTransactionalFileReceive(
                  context, std::move(superseded)));
    EXPECT_TRUE(server.m_pendingDropDirTransfers.empty());
}

TEST(ServerReconnectTests, transactionalClipboardReceiveRejectsDifferentOriginBinding)
{
    Server server;
    BoundBulkRecordingClient source("source");
    BoundBulkRecordingClient other("other");
    other.connectionBinding = "ffeeddccbbaa99887766554433221100";
    const UInt32 transferId = barrier::FileTransferProtocol::makeTransferId(
        barrier::FileTransferRole::kSecondary, 11);
    const barrier::FileTransferFrame start = barrier::FileTransferFrame::start(
        source.connectionBinding, transferId, 7,
        barrier::FileTransferKind::kClipboard, 43, kLocalFileSessionId);
    Server::TransactionalFileReceiveContext context;
    ASSERT_EQ(barrier::FileTransferReason::kNone,
              server.prepareTransactionalFileReceive(&source, start, context));

    server.m_clipboardRevision.advance();
    server.m_remoteFileClipboardSession = kLocalFileSessionId;
    server.m_remoteFileClipboardRevision = server.m_clipboardRevision;
    server.m_remoteFileClipboardOriginBinding = other.connectionBinding;

    barrier::CompletedFilePayload payload;
    payload.data = "payload";
    payload.expectedSize = payload.data.size();
    EXPECT_EQ(barrier::FileTransferReason::kRejected,
              server.acceptTransactionalFileReceive(
                  context, std::move(payload)));
    EXPECT_TRUE(server.m_pendingDropDirTransfers.empty());
}

TEST(ServerReconnectTests, transactionalManualAndDragDoNotInheritClipboardIdentity)
{
    Server server;
    BoundBulkRecordingClient source("source");
    server.m_clipboardRevision.advance();
    server.m_remoteFileClipboardSession = kLocalFileSessionId;
    server.m_remoteFileClipboardRevision = server.m_clipboardRevision;
    server.m_remoteFileClipboardOriginBinding = source.connectionBinding;

    DragInformation entry;
    String draggedFilename("dragged.txt");
    entry.setFilename(draggedFilename);
    server.m_transactionalDragFileLists[&source].push_back(entry);

    Server::TransactionalFileReceiveContext manualContext;
    const barrier::FileTransferFrame manualStart =
        barrier::FileTransferFrame::start(
            source.connectionBinding,
            barrier::FileTransferProtocol::makeTransferId(
                barrier::FileTransferRole::kSecondary, 12), 7,
            barrier::FileTransferKind::kManual);
    ASSERT_EQ(barrier::FileTransferReason::kNone,
              server.prepareTransactionalFileReceive(
                  &source, manualStart, manualContext));
    EXPECT_EQ(barrier::FileTransferKind::kManual, manualContext.kind);
    EXPECT_TRUE(manualContext.clipboardSessionId.empty());
    EXPECT_TRUE(manualContext.dragFileList.empty());
    ASSERT_EQ(1u, server.m_transactionalDragFileLists[&source].size());

    Server::TransactionalFileReceiveContext dragContext;
    const barrier::FileTransferFrame dragStart =
        barrier::FileTransferFrame::start(
            source.connectionBinding,
            barrier::FileTransferProtocol::makeTransferId(
                barrier::FileTransferRole::kSecondary, 13), 7,
            barrier::FileTransferKind::kDrag);
    ASSERT_EQ(barrier::FileTransferReason::kNone,
              server.prepareTransactionalFileReceive(
                  &source, dragStart, dragContext));
    EXPECT_EQ(barrier::FileTransferKind::kDrag, dragContext.kind);
    EXPECT_TRUE(dragContext.clipboardSessionId.empty());
    ASSERT_EQ(1u, dragContext.dragFileList.size());
    EXPECT_EQ(0u, server.m_transactionalDragFileLists.count(&source));
}

TEST(ServerReconnectTests, transactionalBulkDisconnectWakesSenderWaiter)
{
    NiceMock<MockEventQueue> events;
    IStreamEvents streamEvents;
    streamEvents.setEvents(&events);
    ON_CALL(events, forIStream()).WillByDefault(ReturnRef(streamEvents));
    EXPECT_CALL(events, adoptHandler(_, _, _)).Times(AnyNumber());
    EXPECT_CALL(events, removeHandler(_, _)).Times(AnyNumber());

    BoundBulkRecordingClient source("source");
    NiceMock<MockStream>* stream = new NiceMock<MockStream>();
    ON_CALL(*stream, getEventTarget()).WillByDefault(Return(stream));
    ON_CALL(*stream, getBufferedOutputSize()).WillByDefault(Return(0u));
    NoopBulkHandler handler;
    std::shared_ptr<barrier::BulkChannel> channel(
        new barrier::BulkChannel(stream, &handler, &events));
    const UInt32 transferId = barrier::FileTransferProtocol::makeTransferId(
        barrier::FileTransferRole::kPrimary, 8);
    std::shared_ptr<barrier::FileTransferSendState> state(
        new barrier::FileTransferSendState(transferId));
    ASSERT_TRUE(state->markStartQueued(3));

    Server server;
    server.m_sendFileTarget = &source;
    server.m_sendFileBulkChannel = channel;
    server.m_sendFileTransactionState = state;
    server.handleBulkDisconnected(&source, channel.get());

    EXPECT_EQ(barrier::FileTransferReason::kConnectionLost,
              state->waitForStartAck());
    channel->close();
}

TEST(ServerReconnectTests, transactionalReceiveQueueFullReturnsBusy)
{
    Server server;
    BoundBulkRecordingClient source("source");
    std::atomic<bool> releaseWriter(false);
    server.m_writeToDropDirThread = new Thread([&releaseWriter]() {
        while (!releaseWriter.load()) {
            ARCH->sleep(0.001);
            Thread::testCancel();
        }
    });
    for (int i = 0; i < 4; ++i) {
        server.testQueueDropDirTransfer("queued");
    }
    ASSERT_EQ(4u, server.testPendingDropDirTransferCount());

    Server::TransactionalFileReceiveContext context;
    context.source = &source;
    context.transferId = barrier::FileTransferProtocol::makeTransferId(
        barrier::FileTransferRole::kSecondary, 9);
    context.connectionBinding = source.connectionBinding;
    barrier::CompletedFilePayload payload;
    payload.data = "fifth";
    payload.expectedSize = payload.data.size();
    EXPECT_EQ(barrier::FileTransferReason::kBusy,
              server.acceptTransactionalFileReceive(
                  context, std::move(payload)));
    EXPECT_EQ(4u, server.testPendingDropDirTransferCount());

    server.releasePendingDropDirTransfers();
    releaseWriter.store(true);
    for (int i = 0; i < 500 && server.testHasWriteToDropDirThread(); ++i) {
        ARCH->sleep(0.001);
        server.testCleanupWriteToDropDirThread();
    }
    EXPECT_FALSE(server.testHasWriteToDropDirThread());
}

TEST(ServerReconnectTests, failedBulkInputPauseReleasesReceiveGeneration)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents,
                         serverEvents);

    ClipboardPrimaryClient primary;
    RecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);

    FileReceiveSession& session = server.getFileReceiveSession();
    ASSERT_TRUE(session.begin(4, FileChunk::kMemoryReceiveLimit, 64));
    server.bindFileReceiveClipboardRevision(&client, NULL);
    const std::uint64_t failedGeneration = session.generation();

    server.handleBulkInputPauseFailed(&client, NULL, failedGeneration);

    EXPECT_EQ(FileReceiveSession::kIdle, session.state());
    EXPECT_FALSE(session.matchesGeneration(failedGeneration));
    EXPECT_EQ(NULL, server.m_fileReceiveSource);
    EXPECT_EQ(NULL, server.m_fileReceiveBulkChannel);
    EXPECT_TRUE(session.begin(4, FileChunk::kMemoryReceiveLimit, 64));
}

TEST(ServerReconnectTests, completedBulkInputPauseFailureReleasesReceiveGeneration)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    IStreamEvents streamEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents,
                         serverEvents);

    ClipboardPrimaryClient primary;
    RecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);

    FileReceiveSession& session = server.getFileReceiveSession();
    ASSERT_TRUE(session.begin(0, FileChunk::kMemoryReceiveLimit, 64));
    ASSERT_TRUE(session.finish());
    ASSERT_EQ(FileReceiveSession::kComplete, session.state());
    server.bindFileReceiveClipboardRevision(&client, NULL);
    const std::uint64_t failedGeneration = session.generation();

    server.handleBulkDisconnected(&client, NULL, failedGeneration);

    EXPECT_EQ(FileReceiveSession::kIdle, session.state());
    EXPECT_FALSE(session.matchesGeneration(failedGeneration));
    EXPECT_TRUE(session.begin(4, FileChunk::kMemoryReceiveLimit, 64));
}

TEST(ServerReconnectTests, failedBulkCommitBarrierRenewsChannelAndReceiveSession)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    IStreamEvents streamEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents,
                         serverEvents);
    streamEvents.setEvents(&events);
    ON_CALL(events, forIStream()).WillByDefault(ReturnRef(streamEvents));

    ClipboardPrimaryClient primary;
    BulkRecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);

    NiceMock<MockStream>* stream = new NiceMock<MockStream>();
    ON_CALL(*stream, getEventTarget()).WillByDefault(Return(stream));
    ON_CALL(*stream, getBufferedOutputSize()).WillByDefault(Return(0u));
    NoopBulkHandler handler;
    std::shared_ptr<barrier::BulkChannel> channel =
        std::make_shared<barrier::BulkChannel>(stream, &handler, &events);

    FileReceiveSession& session = server.getFileReceiveSession();
    ASSERT_TRUE(session.begin(0, FileChunk::kMemoryReceiveLimit, 64));
    ASSERT_TRUE(session.finish());
    ASSERT_EQ(FileReceiveSession::kComplete, session.state());
    server.bindFileReceiveClipboardRevision(&client, channel.get());

    server.completeFileReceiveRoute(&client, channel.get());

    EXPECT_FALSE(channel->isActive());
    EXPECT_EQ(FileReceiveSession::kIdle, session.state());
    EXPECT_TRUE(session.begin(4, FileChunk::kMemoryReceiveLimit, 64));
    EXPECT_EQ(64u, client.offeredToken.size());
    EXPECT_EQ(1u, server.m_pendingBulkBindings.size());
}

TEST(ServerReconnectTests, staleBulkInputPauseFailureDoesNotResetNewReceive)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents,
                         serverEvents);

    ClipboardPrimaryClient primary;
    RecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);

    FileReceiveSession& session = server.getFileReceiveSession();
    ASSERT_TRUE(session.begin(3, FileChunk::kMemoryReceiveLimit, 64));
    const std::uint64_t staleGeneration = session.generation();
    session.reset();
    ASSERT_TRUE(session.begin(4, FileChunk::kMemoryReceiveLimit, 64));
    const std::uint64_t currentGeneration = session.generation();

    server.handleBulkDisconnected(&client, NULL, staleGeneration);

    EXPECT_TRUE(session.matchesGeneration(currentGeneration));
    EXPECT_EQ(FileReceiveSession::kReceiving, session.state());
    EXPECT_EQ(4u, session.expectedSize());
}

TEST(ServerReconnectTests, defaultMockConfigHasNoLockToScreenAction)
{
    NiceMock<MockConfig> config;

    EXPECT_FALSE(config.hasLockToScreenAction());
}

TEST(ServerReconnectTests, constructorInitializesTransferAndCursorState)
{
    TestEventQueue events;
    NiceMock<MockScreen> screen;
    NiceMock<MockPrimaryClient> primary;
    NiceMock<MockConfig> config;
    NiceMock<MockInputFilter> inputFilter;

    ON_CALL(config, isScreen(_)).WillByDefault(Return(true));
    ON_CALL(config, getInputFilter()).WillByDefault(Return(&inputFilter));
    ON_CALL(primary, getEventTarget()).WillByDefault(Return(&primary));
    ON_CALL(primary, getToggleMask()).WillByDefault(Return(0));

    ServerArgs args;
    Server server(config, &primary, &screen, &events, args);
    server.m_mock = true;

    EXPECT_FALSE(server.isReceivedFileSizeValid());
    EXPECT_EQ(0u, server.m_fileReceiveSession.expectedSize());
    EXPECT_TRUE(server.m_fileReceiveSession.data().empty());
    EXPECT_TRUE(server.m_fileReceiveSession.spoolPath().empty());
    EXPECT_EQ(0, server.m_x);
    EXPECT_EQ(0, server.m_y);
}

TEST(ServerReconnectTests, failedPrimaryEnableRetiresConstructorHandlersAndTimers)
{
    class ObservedQueue : public TestEventQueue {
    public:
        std::set<EventQueueTimer*> liveTimers;
        std::vector<std::pair<Event::Type, void*>> registrations;
        EventQueueTimer* newTimer(double interval, void* target) override {
            auto* timer = TestEventQueue::newTimer(interval, target);
            liveTimers.insert(timer);
            return timer;
        }
        EventQueueTimer* newOneShotTimer(double interval, void* target) override {
            auto* timer = TestEventQueue::newOneShotTimer(interval, target);
            liveTimers.insert(timer);
            return timer;
        }
        void deleteTimer(EventQueueTimer* timer) override {
            liveTimers.erase(timer);
            TestEventQueue::deleteTimer(timer);
        }
        void adoptHandler(Event::Type type, void* target, IEventJob* job) override {
            registrations.emplace_back(type, target);
            TestEventQueue::adoptHandler(type, target, job);
        }
    } events;
    NiceMock<MockScreen> screen;
    NiceMock<MockPrimaryClient> primary;
    NiceMock<MockConfig> config;
    NiceMock<MockInputFilter> inputFilter;
    ON_CALL(config, isScreen(_)).WillByDefault(Return(true));
    ON_CALL(config, getInputFilter()).WillByDefault(Return(&inputFilter));
    ON_CALL(primary, getEventTarget()).WillByDefault(Return(&primary));
    EXPECT_CALL(primary, enable()).WillOnce(Invoke([] { throw XInputUnavailable("tap unavailable"); }));
    ServerArgs args;

    EXPECT_THROW((Server(config, &primary, &screen, &events, args)), XInputUnavailable);

    EXPECT_TRUE(events.liveTimers.empty());
    for (const auto& registration : events.registrations) {
        EXPECT_EQ(nullptr, events.getHandler(registration.first, registration.second));
    }
}

TEST(ServerReconnectTests,
     asyncMaterializedClipboardQueueWaitsForPlatformCommit)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents,
                         clipboardEvents, serverEvents);

    ClipboardPrimaryClient primary;
    RecordingClient active("client");
    AsyncClipboardPublicationScreen screen;
    Server server;
    initializeServer(server, config, primary, events, active);
    server.m_screen = &screen;

    std::vector<std::string> paths(1, "/tmp/materialized.txt");
    server.testSetFileClipboardSessions(
        kMaterializedFileSessionId, kMaterializedFileSessionId, paths);
    server.testPublishMaterializedFileClipboard();

    ASSERT_NE(0u, screen.publicationId);
    EXPECT_EQ(screen.publicationId,
              server.testPendingClipboardPublicationId());
    EXPECT_EQ(kMaterializedFileSessionId,
              server.testRemoteFileClipboardSession());
    EXPECT_FALSE(server.testMaterializedClipboardCommitted());

    server.testHandleClipboardPublished(
        screen.publicationId,
        IScreen::ClipboardPublicationResult::Succeeded);

    EXPECT_EQ(0u, server.testPendingClipboardPublicationId());
    EXPECT_TRUE(server.testRemoteFileClipboardSession().empty());
    EXPECT_TRUE(server.testMaterializedClipboardCommitted());
}

TEST(ServerReconnectTests,
     failedOrStaleAsyncMaterializedClipboardDoesNotCommit)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents,
                         clipboardEvents, serverEvents);

    ClipboardPrimaryClient primary;
    RecordingClient active("client");
    AsyncClipboardPublicationScreen screen;
    Server server;
    initializeServer(server, config, primary, events, active);
    server.m_screen = &screen;

    std::vector<std::string> paths(1, "/tmp/materialized.txt");
    server.testSetFileClipboardSessions(
        kMaterializedFileSessionId, kMaterializedFileSessionId, paths);
    server.testPublishMaterializedFileClipboard();
    const std::uint64_t failedId = screen.publicationId;
    ASSERT_NE(0u, failedId);

    server.testHandleClipboardPublished(
        failedId, IScreen::ClipboardPublicationResult::Failed);
    EXPECT_EQ(kMaterializedFileSessionId,
              server.testRemoteFileClipboardSession());
    EXPECT_FALSE(server.testMaterializedClipboardCommitted());

    server.testPublishMaterializedFileClipboard();
    const std::uint64_t staleId = screen.publicationId;
    ASSERT_NE(failedId, staleId);
    server.testSupersedeFileClipboard("new local revision");
    server.testHandleClipboardPublished(
        staleId, IScreen::ClipboardPublicationResult::Succeeded);

    EXPECT_FALSE(server.testMaterializedClipboardCommitted());
}

TEST(ServerReconnectTests,
     failedSynchronousMaterializedClipboardRetainsPendingSession)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents,
                         clipboardEvents, serverEvents);

    ClipboardPrimaryClient primary;
    RecordingClient active("client");
    DragPlatformScreen* platform = new DragPlatformScreen();
    platform->acceptClipboardSet = false;
    barrier::Screen screen(platform, &events);
    Server server;
    initializeServer(server, config, primary, events, active);
    server.m_screen = &screen;

    std::vector<std::string> paths(1, "/tmp/materialized.txt");
    server.testSetFileClipboardSessions(
        kMaterializedFileSessionId, kMaterializedFileSessionId, paths);
    server.testPublishMaterializedFileClipboard();

    EXPECT_EQ(kMaterializedFileSessionId,
              server.testRemoteFileClipboardSession());
    EXPECT_FALSE(server.testMaterializedClipboardCommitted());
}

TEST(ServerReconnectTests, replayClipboardsToActiveDoesNotPublishForeignSourcePaths)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    ClipboardPrimaryClient primary;
    RecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_enableClipboard = true;
    server.m_active = &primary;

    Server::ClipboardInfo& clipboard = server.m_clipboards[kClipboardClipboard];
    clipboard.m_clipboardOwner = client.getName();
    clipboard.m_clipboard = makeSourcePathsClipboard(barrier::fs::u8path("/tmp/client-only-file.txt"));

    server.replayClipboardsToActive();

    EXPECT_EQ(primary.setClipboardIds.end(),
              std::find(primary.setClipboardIds.begin(),
                        primary.setClipboardIds.end(),
                        kClipboardClipboard));
}

TEST(ServerReconnectTests, replayClipboardsToActiveDoesNotOverwriteCurrentOwner)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents,
                         serverEvents);

    ClipboardPrimaryClient primary;
    RecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_enableClipboard = true;
    server.m_active = &client;

    Server::ClipboardInfo& clipboard = server.m_clipboards[kClipboardClipboard];
    clipboard.m_clipboardOwner = client.getName();
    clipboard.m_clipboard = makeTextClipboard("stale cached clipboard");

    server.replayClipboardsToActive();

    EXPECT_EQ(client.setClipboardIds.end(),
              std::find(client.setClipboardIds.begin(),
                        client.setClipboardIds.end(),
                        kClipboardClipboard));
}

TEST(ServerReconnectTests, lateFocusedFileSnapshotReschedulesMissedHandoffWithoutReplayingOlderData)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");
    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientEvents, screenEvents, clipboardEvents, serverEvents);
    auto* platform = new DragPlatformScreen();
    platform->asyncClipboardSnapshots = true;
    barrier::Screen screen(platform, &events);
    ClipboardPrimaryClient primary;
    RoutedBoundBulkRecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_screen = &screen;
    server.m_clients.emplace(primary.getName(), &primary);
    server.m_clientSet.insert(&primary);
    server.m_enableClipboard = true;
    server.m_clipboardFollowFocus = true;
    server.m_active = &primary;
    auto& clipboard = server.m_clipboards[kClipboardClipboard];
    clipboard.m_clipboardOwner = primary.getName();
    clipboard.m_clipboard = makeTextClipboard("old clipboard");
    IScreen::ClipboardInfo info{kClipboardClipboard, 10};
    const Event event(Event::kUnknown, nullptr, &info, Event::kDontFreeData);
    server.handleClipboardGrabbed(event, &primary);
    EXPECT_TRUE(clipboard.m_pendingClipboardFetch);
    server.m_active = &client;
    server.scheduleClipboardSync(false);
    server.handleClipboardSync(Event(), nullptr);
    EXPECT_EQ(nullptr, server.m_clipboardSyncTimer);
    EXPECT_EQ(0u, client.setClipboardCount);
    EXPECT_EQ(nullptr, server.m_pendingFileClipboardPrefetchTarget);

    // The provider finishes after the handoff timer. Keep file I/O off
    // the input callback, then route the committed selection exactly once.
    primary.sourceClipboard = makeSourcePathsClipboard(barrier::fs::u8path("/tmp/late-file.txt"));
    primary.clipboardAvailable = true;
    server.handleClipboardChanged(event, &primary);
    EXPECT_FALSE(clipboard.m_pendingClipboardFetch);
    ASSERT_NE(nullptr, server.m_clipboardSyncTimer);
    EXPECT_FALSE(server.m_clipboardFetchPending);
    EXPECT_EQ(nullptr, server.m_pendingFileClipboardPrefetchTarget);
    server.handleClipboardSync(Event(), nullptr);
    EXPECT_EQ(&client, server.m_pendingFileClipboardPrefetchTarget);
    ASSERT_EQ(1u, server.m_pendingFileClipboardPrefetchPaths.size());
    EXPECT_EQ(barrier::fs::u8path("/tmp/late-file.txt"), server.m_pendingFileClipboardPrefetchPaths[0]);
    // A newer active copy must still cancel the queued file.
    info.m_sequenceNumber = 11;
    server.handleClipboardGrabbed(event, &client);
    EXPECT_EQ(nullptr, server.m_pendingFileClipboardPrefetchTarget);
    EXPECT_TRUE(server.m_pendingFileClipboardPrefetchPaths.empty());
}

TEST(ServerReconnectTests, replayClipboardsToActivePrefetchesPrimarySourcePaths)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    IStreamEvents streamEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    ClipboardPrimaryClient primary;
    NoopBulkHandler bulkHandler;
    RoutedBoundBulkRecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);
    attachTestBulkRoute(client, events, streamEvents, bulkHandler);
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_enableClipboard = true;
    server.m_active = &client;

    Server::ClipboardInfo& clipboard = server.m_clipboards[kClipboardClipboard];
    clipboard.m_clipboardOwner = primary.getName();
    clipboard.m_clipboard = makeSourcePathsClipboard(barrier::fs::u8path("/tmp/primary-file.txt"));

    server.replayClipboardsToActive();

    EXPECT_NE(client.setClipboardIds.end(),
              std::find(client.setClipboardIds.begin(),
                        client.setClipboardIds.end(),
                        kClipboardClipboard));
    EXPECT_EQ(0u, client.fileChunkCount);
    EXPECT_TRUE(server.m_sendFileThread != NULL);
    EXPECT_EQ(&client, server.m_sendFileTarget);
    for (int i = 0; i < 200 && !server.cleanupSendFileThread(true); ++i) {
        ARCH->sleep(0.001);
    }
    EXPECT_TRUE(server.cleanupSendFileThread(true));
}

TEST(ServerReconnectTests, fileReplayQueuesMetadataEvenWhenTargetClipboardIsClean)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");
    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    IStreamEvents streamEvents;
    FileEvents fileEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);
    Event::Type nextType = Event::kLast;
    ON_CALL(events, registerTypeOnce(_, _)).WillByDefault(Invoke(
        [&nextType](Event::Type& type, const char*) {
            if (type == Event::kUnknown) { type = ++nextType; }
            return type;
        }));
    fileEvents.setEvents(&events);
    ON_CALL(events, forFile()).WillByDefault(ReturnRef(fileEvents));
    streamEvents.setEvents(&events);
    ON_CALL(events, forIStream()).WillByDefault(ReturnRef(streamEvents));
    ClipboardPrimaryClient primary;
    Server server;
    NiceMock<MockStream>* stream = new NiceMock<MockStream>();
    ON_CALL(*stream, getEventTarget()).WillByDefault(Return(stream));
    ClientProxy1_12 client("client", stream, &server, &events);
    initializeServer(server, config, primary, events, client);
    attachTestBulkRoute(client, events, streamEvents);
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_enableClipboard = true;
    server.m_active = &client;
    server.m_clipboards[kClipboardSelection].m_clipboardOwner = "client";
    Server::ClipboardInfo& clipboard = server.m_clipboards[kClipboardClipboard];
    clipboard.m_clipboardOwner = "primary";
    clipboard.m_clipboard = makeSourcePathsClipboard(barrier::fs::u8path("/tmp/primary-file.txt"));
    client.setClipboardDirty(kClipboardClipboard, false);
    std::atomic<unsigned> metadataChunks(0);
    ON_CALL(events, addEvent(_)).WillByDefault(Invoke([&](const Event& event) {
        if (event.getType() == clipboardEvents.clipboardSending()) {
            ++metadataChunks;
        }
        Event::deleteData(event);
    }));
    server.replayClipboardsToActive();
    EXPECT_EQ(3u, metadataChunks.load());
    for (int i = 0; i < 200 && !server.cleanupSendFileThread(true); ++i) {
        ARCH->sleep(0.001);
    }
    EXPECT_TRUE(server.cleanupSendFileThread(true));
}

TEST(ServerReconnectTests, replayClipboardsToActiveDoesNotWaitForExistingFileSender)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    IStreamEvents streamEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    ClipboardPrimaryClient primary;
    NoopBulkHandler bulkHandler;
    RoutedBoundBulkRecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);
    attachTestBulkRoute(client, events, streamEvents, bulkHandler);
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_enableClipboard = true;
    server.m_active = &client;

    Server::ClipboardInfo& clipboard = server.m_clipboards[kClipboardClipboard];
    clipboard.m_clipboardOwner = primary.getName();
    clipboard.m_clipboard = makeSourcePathsClipboard(barrier::fs::u8path("/tmp/primary-file.txt"));

    std::atomic<bool> releaseSender(false);
    std::atomic<bool> senderCancelled(false);
    std::shared_ptr<StreamChunker> chunker(new StreamChunker());
    server.m_sendFileTarget = &client;
    server.m_sendFileChunker = chunker;
    server.m_sendFileThread = new Thread([&releaseSender, &senderCancelled]() {
        try {
            while (!releaseSender.load()) {
                ARCH->sleep(0.01);
                Thread::testCancel();
            }
        }
        catch (XThread&) {
            senderCancelled.store(true);
        }
    });

    Stopwatch elapsed;
    server.replayClipboardsToActive();

    EXPECT_LT(elapsed.getTime(), 0.5);
    EXPECT_FALSE(senderCancelled.load());
    EXPECT_FALSE(chunker->testShouldInterrupt());
    EXPECT_TRUE(server.m_sendFileThread != NULL);
    EXPECT_EQ(&client, server.m_sendFileTarget);
    EXPECT_EQ(std::vector<barrier::fs::path>(
                  1, barrier::fs::u8path("/tmp/primary-file.txt")),
              server.m_pendingFileClipboardPrefetchPaths);
    EXPECT_EQ(&client, server.m_pendingFileClipboardPrefetchTarget);

    releaseSender.store(true);
    for (int i = 0; i < 200 && !server.cleanupSendFileThread(false); ++i) {
        ARCH->sleep(0.001);
    }
    EXPECT_TRUE(server.cleanupSendFileThread(false));
}

TEST(ServerReconnectTests, newestFileClipboardSupersedesActivePrefetchWithoutWaiting)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    FileEvents fileEvents;
    IStreamEvents streamEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);
    fileEvents.setEvents(&events);
    ON_CALL(events, forFile()).WillByDefault(ReturnRef(fileEvents));
    streamEvents.setEvents(&events);
    ON_CALL(events, forIStream()).WillByDefault(ReturnRef(streamEvents));

    Server server;
    ClipboardPrimaryClient primary;
    NiceMock<MockStream>* controlStream = new NiceMock<MockStream>();
    ON_CALL(*controlStream, getEventTarget()).WillByDefault(Return(controlStream));
    ON_CALL(*controlStream, getBufferedOutputSize()).WillByDefault(Return(0u));
    Protocol112RecordingClient client(
        "client", controlStream, &server, &events);
    initializeServer(server, config, primary, events, client);
    attachTestBulkRoute(client, events, streamEvents);
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_enableClipboard = true;
    server.m_active = &client;
    server.m_clipboardRevision.advance();

    Server::ClipboardInfo& clipboard = server.m_clipboards[kClipboardClipboard];
    clipboard.m_clipboardOwner = primary.getName();
    clipboard.m_clipboard = makeSourcePathsClipboard(barrier::fs::u8path("/tmp/first.txt"));

    const UInt32 oldTransferId =
        barrier::FileTransferProtocol::makeTransferId(
            barrier::FileTransferRole::kPrimary, 17);
    std::shared_ptr<barrier::FileTransferSendState> oldState(
        new barrier::FileTransferSendState(
            oldTransferId, barrier::FileTransferKind::kClipboard,
            server.m_clipboardRevision.sequence(), kLocalFileSessionId));
    ASSERT_TRUE(oldState->markStartQueued(0));
    ASSERT_TRUE(oldState->signalStartAck(
        oldTransferId, barrier::FileTransferReason::kNone));

    std::atomic<bool> releaseSender(false);
    std::shared_ptr<StreamChunker> chunker(new StreamChunker());
    server.m_sendFileTarget = &client;
    server.m_sendFileChunker = chunker;
    server.m_sendFileTransferId = oldTransferId;
    server.m_sendFileTransactionState = oldState;
    server.m_sendFileBulkChannel = client.acquireBulkChannel();
    server.m_sendFileStarted = true;
    server.m_sendFileIsClipboardPrefetch = true;
    server.m_sendFileThread = new Thread([&releaseSender]() {
        while (!releaseSender.load()) {
            ARCH->sleep(0.01);
            Thread::testCancel();
        }
    });

    server.replayClipboardsToActive();
    clipboard.m_clipboard = makeSourcePathsClipboard(barrier::fs::u8path("/tmp/latest.txt"));
    Stopwatch elapsed;
    server.replayClipboardsToActive();

    EXPECT_LT(elapsed.getTime(), 0.5);
    EXPECT_TRUE(chunker->testShouldInterrupt());
    EXPECT_EQ(&client, server.m_pendingFileClipboardPrefetchTarget);
    EXPECT_EQ(std::vector<barrier::fs::path>(
              1, barrier::fs::u8path("/tmp/latest.txt")),
              server.m_pendingFileClipboardPrefetchPaths);

    // Model the sender observing StreamChunker's interrupt and emitting the
    // protocol 1.12 cancellation frame for the active transaction.
    oldState->interrupt();
    ASSERT_TRUE(oldState->markCancelQueued(
        barrier::FileTransferReason::kCancelled));
    FileChunk* cancel = FileChunk::cancel(
        barrier::FileTransferReason::kCancelled);
    cancel->m_transferId = oldTransferId;
    server.onFileChunkSending(cancel);
    delete cancel;

    ASSERT_TRUE(server.m_sendFileCompletionPending);
    ASSERT_TRUE(server.m_sendFileCancelAckPending);
    releaseSender.store(true);
    for (int i = 0; i < 200 && server.m_sendFileThread != NULL; ++i) {
        server.handleFileKeepAliveEvent(Event(), NULL);
        ARCH->sleep(0.001);
    }

    // Worker exit is not a commit boundary: the old route remains pinned until
    // the peer acknowledges the transactional Cancel.
    EXPECT_EQ(NULL, server.m_sendFileThread);
    EXPECT_EQ(&client, server.m_sendFileTarget);
    EXPECT_FALSE(server.m_pendingFileClipboardPrefetchPaths.empty());
    EXPECT_EQ(oldState, server.m_sendFileTransactionState);

    ASSERT_TRUE(server.handleTransactionalFileAck(
        &client, barrier::FileTransferFrame::cancelAck(
            client.getConnectionBinding(), oldTransferId,
            barrier::FileTransferReason::kNone)));

    EXPECT_TRUE(server.m_pendingFileClipboardPrefetchPaths.empty());
    EXPECT_EQ(NULL, server.m_pendingFileClipboardPrefetchTarget);
    EXPECT_EQ(&client, server.m_sendFileTarget);
    EXPECT_EQ(barrier::FileTransferProtocol::makeTransferId(
                  barrier::FileTransferRole::kPrimary, 18),
              server.m_sendFileTransferId);
    EXPECT_NE(oldState, server.m_sendFileTransactionState);
    EXPECT_TRUE(server.m_sendFileThread != NULL);
    for (int i = 0; i < 200 && !server.cleanupSendFileThread(true); ++i) {
        ARCH->sleep(0.001);
    }
    EXPECT_TRUE(server.cleanupSendFileThread(true));
}

TEST(ServerReconnectTests, newerTextClipboardCancelsPendingFilePrefetch)
{
    Server server;
    RecordingClient client("client");
    std::shared_ptr<StreamChunker> chunker(new StreamChunker());
    server.m_sendFileTarget = &client;
    server.m_sendFileChunker = chunker;
    server.m_sendFileIsClipboardPrefetch = true;
    server.m_pendingFileClipboardPrefetchTarget = &client;
    server.m_pendingFileClipboardPrefetchPaths.push_back(
        barrier::fs::u8path("/tmp/stale.txt"));
    server.m_pendingFileClipboardPrefetchSession = kLocalFileSessionId;
    server.m_clipboardRevision.advance();
    server.m_pendingFileClipboardPrefetchRevision = server.m_clipboardRevision;

    server.supersedeFileClipboard("test text clipboard");

    EXPECT_EQ(NULL, server.m_pendingFileClipboardPrefetchTarget);
    EXPECT_TRUE(server.m_pendingFileClipboardPrefetchPaths.empty());
    EXPECT_TRUE(server.m_pendingFileClipboardPrefetchSession.empty());
    EXPECT_FALSE(server.m_pendingFileClipboardPrefetchRevision.valid());
    EXPECT_TRUE(chunker->testShouldInterrupt());

    server.m_sendFileTarget = NULL;
    server.m_sendFileChunker.reset();
    server.m_sendFileIsClipboardPrefetch = false;
}

TEST(ServerReconnectTests, pendingPrefetchWaitsForTransactionalCommitAck)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    FileEvents fileEvents;
    IStreamEvents streamEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);
    fileEvents.setEvents(&events);
    ON_CALL(events, forFile()).WillByDefault(ReturnRef(fileEvents));
    streamEvents.setEvents(&events);
    ON_CALL(events, forIStream()).WillByDefault(ReturnRef(streamEvents));

    Server server;
    NiceMock<MockPrimaryClient> primary;
    NiceMock<MockStream>* controlStream = new NiceMock<MockStream>();
    ON_CALL(*controlStream, getEventTarget()).WillByDefault(Return(controlStream));
    ON_CALL(*controlStream, getBufferedOutputSize()).WillByDefault(Return(0u));
    Protocol112RecordingClient client(
        "client", controlStream, &server, &events);
    initializeServer(server, config, primary, events, client);
    attachTestBulkRoute(client, events, streamEvents);
    server.m_clipboardRevision.advance();

    const UInt32 oldTransferId =
        barrier::FileTransferProtocol::makeTransferId(
            barrier::FileTransferRole::kPrimary, 29);
    std::shared_ptr<barrier::FileTransferSendState> oldState(
        new barrier::FileTransferSendState(
            oldTransferId, barrier::FileTransferKind::kClipboard,
            server.m_clipboardRevision.sequence(), kLocalFileSessionId));
    ASSERT_TRUE(oldState->markStartQueued(0));
    ASSERT_TRUE(oldState->signalStartAck(
        oldTransferId, barrier::FileTransferReason::kNone));
    ASSERT_TRUE(oldState->markEndQueued(0));

    std::atomic<bool> commitWaitReturned(false);
    std::atomic<UInt32> commitResult(
        static_cast<UInt32>(barrier::FileTransferReason::kProtocolError));
    server.m_sendFileTarget = &client;
    server.m_sendFileTransferId = oldTransferId;
    server.m_sendFileTransactionState = oldState;
    server.m_sendFileBulkChannel = client.acquireBulkChannel();
    server.m_sendFileIsClipboardPrefetch = true;
    server.m_sendFileStarted = true;
    server.m_sendFileCompletionPending = false;
    server.m_sendFileThread = new Thread(
        [&commitWaitReturned, &commitResult, oldState]() {
            commitResult.store(static_cast<UInt32>(
                oldState->waitForCommitAck()));
            commitWaitReturned.store(true);
        });
    server.m_pendingFileClipboardPrefetchTarget = &client;
    const std::vector<barrier::fs::path> latest(
        1, barrier::fs::u8path("/tmp/latest.txt"));
    server.m_pendingFileClipboardPrefetchPaths = latest;
    server.m_pendingFileClipboardPrefetchSession = kLocalFileSessionId;
    server.m_pendingFileClipboardPrefetchRevision = server.m_clipboardRevision;

    server.handleFileKeepAliveEvent(Event(), NULL);

    EXPECT_EQ(latest, server.m_pendingFileClipboardPrefetchPaths);
    EXPECT_EQ(&client, server.m_pendingFileClipboardPrefetchTarget);
    EXPECT_EQ(oldTransferId, server.m_sendFileTransferId);
    EXPECT_NE(nullptr, server.m_sendFileThread);
    EXPECT_FALSE(commitWaitReturned.load());

    ASSERT_TRUE(server.handleTransactionalFileAck(
        &client, barrier::FileTransferFrame::commitAck(
            client.getConnectionBinding(), oldTransferId,
            barrier::FileTransferReason::kNone)));
    for (int i = 0; i < 200 &&
            server.m_sendFileTransferId == oldTransferId; ++i) {
        server.handleFileKeepAliveEvent(Event(), NULL);
        ARCH->sleep(0.001);
    }

    EXPECT_TRUE(commitWaitReturned.load());
    EXPECT_EQ(static_cast<UInt32>(barrier::FileTransferReason::kNone),
              commitResult.load());
    EXPECT_TRUE(server.m_pendingFileClipboardPrefetchPaths.empty());
    EXPECT_EQ(NULL, server.m_pendingFileClipboardPrefetchTarget);
    EXPECT_EQ(barrier::FileTransferProtocol::makeTransferId(
                  barrier::FileTransferRole::kPrimary, 30),
              server.m_sendFileTransferId);
    EXPECT_NE(oldState, server.m_sendFileTransactionState);
    EXPECT_TRUE(server.m_sendFileThread != NULL);
    for (int i = 0; i < 200 && !server.cleanupSendFileThread(true); ++i) {
        ARCH->sleep(0.001);
    }
    EXPECT_TRUE(server.cleanupSendFileThread(true));
}

TEST(ServerReconnectTests, sendDragInfoUsesSynchronousPathAndClearsState)
{
    Config config;
    config.addScreen("target");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    NiceMock<MockPrimaryClient> primary;
    BoundBulkRecordingClient target("target");
    Server server;
    initializeServer(server, config, primary, events, target);

    const barrier::fs::path firstPath =
        barrier::fs::temp_directory_path() / barrier::fs::u8path("weave-drag-info-first.txt");
    const barrier::fs::path secondPath =
        barrier::fs::temp_directory_path() / barrier::fs::u8path("weave-drag-info-second.txt");
    {
        std::ofstream first(firstPath.u8string().c_str(), std::ios::out | std::ios::trunc);
        first << "first";
        std::ofstream second(secondPath.u8string().c_str(), std::ios::out | std::ios::trunc);
        second << "second";
    }

    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    platformScreen->draggingFilename =
        firstPath.u8string() + "\n" + secondPath.u8string() + "\n";
    barrier::Screen screen(platformScreen, &events);
    server.m_screen = &screen;

    server.sendDragInfo(&target);

    EXPECT_EQ(1u, target.dragInfoCount);
    EXPECT_EQ(2u, target.lastDragFileCount);
    EXPECT_EQ(target.lastDragInfo.size(), target.lastDragInfoSize);
    EXPECT_FALSE(target.lastDragInfo.empty());
    EXPECT_TRUE(server.m_dragFileList.empty());

    barrier::fs::remove(firstPath);
    barrier::fs::remove(secondPath);
}

TEST(ServerReconnectTests, legacyTargetDoesNotReceiveDragMetadata)
{
    Config config;
    config.addScreen("target");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents,
                         serverEvents);

    NiceMock<MockPrimaryClient> primary;
    RecordingClient target("target");
    Server server;
    initializeServer(server, config, primary, events, target);

    const barrier::fs::path path = barrier::fs::temp_directory_path() /
        barrier::fs::u8path("weave-legacy-drag-info.txt");
    {
        std::ofstream file(path.u8string().c_str(),
                           std::ios::out | std::ios::trunc);
        file << "legacy";
    }
    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    platformScreen->draggingFilename = path.u8string() + "\n";
    barrier::Screen screen(platformScreen, &events);
    server.m_screen = &screen;

    server.sendDragInfo(&target);

    EXPECT_EQ(0u, target.dragInfoCount);
    EXPECT_TRUE(server.m_dragFileList.empty());
    barrier::fs::remove(path);
}

TEST(ServerReconnectTests, primaryDragAtEdgeSendsDragInfoAndSwitchesToTarget)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("target");
    ASSERT_TRUE(config.connect("primary", kRight, 0.0f, 1.0f, "target", 0.0f, 1.0f));

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    EnterablePrimaryClient primary;
    BoundBulkRecordingClient target("target");
    Server server;
    initializeServer(server, config, primary, events, target);
    server.m_active = &primary;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_x = 1022;
    server.m_y = 100;
    server.m_args.m_enableDragDrop = true;

    const barrier::fs::path draggedPath =
        barrier::fs::temp_directory_path() / barrier::fs::u8path("weave-drag-switch.txt");
    {
        std::ofstream dragged(draggedPath.u8string().c_str(), std::ios::out | std::ios::trunc);
        dragged << "drag";
    }

    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    platformScreen->draggingStarted = true;
    platformScreen->draggingFilename = draggedPath.u8string() + "\n";
    barrier::Screen screen(platformScreen, &events);
    server.m_screen = &screen;

    EXPECT_TRUE(server.onMouseMovePrimary(1023, 100));

    EXPECT_EQ(&target, server.m_active);
    EXPECT_EQ(1u, target.dragInfoCount);
    EXPECT_EQ(1u, target.lastDragFileCount);
    EXPECT_EQ(1u, target.enterCount);
    EXPECT_EQ(0, target.enterX);
    EXPECT_EQ(100, target.enterY);

    barrier::fs::remove(draggedPath);
}

TEST(ServerReconnectTests, completedTransferSnapshotOwnsSpoolBeforeNextReceive)
{
    Config config;
    config.addScreen("primary");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    NiceMock<MockPrimaryClient> primary;
    RecordingClient active("primary");
    Server server;
    initializeServer(server, config, primary, events, active);

    server.m_clipboardRevision.advance();
    server.m_remoteFileClipboardSession = "session-1";
    server.m_remoteFileClipboardRevision = server.m_clipboardRevision;
    ASSERT_TRUE(server.m_fileReceiveSession.begin(7, 0, 0));
    server.bindFileReceiveClipboardRevision();
    ASSERT_TRUE(server.m_fileReceiveSession.append("payload"));
    ASSERT_TRUE(server.m_fileReceiveSession.finish());
    for (int i = 0; i < 500 && !server.m_fileReceiveSession.isComplete(); ++i) {
        ARCH->sleep(0.001);
    }
    ASSERT_TRUE(server.m_fileReceiveSession.isComplete());
    const barrier::fs::path spoolPath = server.m_fileReceiveSession.spoolPath();

    DragInformation entry;
    String filename("payload.txt");
    entry.setFilename(filename);

    server.m_fakeDragFileList.push_back(entry);

    auto transfer = server.testTakeCompletedFileTransfer();

    EXPECT_EQ(0u, server.m_fileReceiveSession.expectedSize());
    EXPECT_TRUE(server.m_fileReceiveSession.data().empty());
    EXPECT_TRUE(server.m_fileReceiveSession.spoolPath().empty());
    EXPECT_TRUE(server.m_fakeDragFileList.empty());
    EXPECT_TRUE(barrier::fs::exists(spoolPath));

    ASSERT_TRUE(transfer);
    EXPECT_EQ(7u, transfer->expectedSize);
    EXPECT_TRUE(transfer->data.empty());
    EXPECT_EQ(spoolPath, transfer->spoolPath);
    EXPECT_EQ(1u, transfer->dragFileList.size());
    EXPECT_EQ("session-1", transfer->remoteFileClipboardSession);

    FileChunk::releaseReceiveBuffer(transfer->data, transfer->expectedSize, &transfer->spoolPath);
    EXPECT_FALSE(barrier::fs::exists(spoolPath));
}

TEST(ServerReconnectTests, completedTransferKeepsClipboardRevisionBoundAtStart)
{
    Config config;
    config.addScreen("primary");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents,
                         serverEvents);

    NiceMock<MockPrimaryClient> primary;
    RecordingClient active("primary");
    Server server;
    initializeServer(server, config, primary, events, active);

    server.m_clipboardRevision.advance();
    server.m_remoteFileClipboardSession = "session-a";
    server.m_remoteFileClipboardRevision = server.m_clipboardRevision;
    const barrier::ClipboardRevision revisionA = server.m_clipboardRevision;

    ASSERT_TRUE(server.m_fileReceiveSession.begin(7, 1024, 1024));
    server.bindFileReceiveClipboardRevision();
    ASSERT_TRUE(server.m_fileReceiveSession.append("payload"));
    ASSERT_TRUE(server.m_fileReceiveSession.finish());

    server.m_clipboardRevision.advance();
    server.m_remoteFileClipboardSession = "session-b";
    server.m_remoteFileClipboardRevision = server.m_clipboardRevision;

    std::shared_ptr<Server::CompletedFileTransfer> transfer =
        server.testTakeCompletedFileTransfer();

    ASSERT_TRUE(transfer);
    EXPECT_EQ("session-a", transfer->remoteFileClipboardSession);
    EXPECT_EQ(revisionA, transfer->clipboardRevision);
    EXPECT_NE(server.m_clipboardRevision, transfer->clipboardRevision);
    EXPECT_EQ("session-b", server.m_remoteFileClipboardSession);
}

TEST(ServerReconnectTests, firstFileTransferGetsValidClipboardRevision)
{
    Server server;

    ASSERT_FALSE(server.m_clipboardRevision.valid());
    ASSERT_TRUE(server.m_fileReceiveSession.begin(7, 1024, 1024));
    server.bindFileReceiveClipboardRevision();
    ASSERT_TRUE(server.m_fileReceiveSession.append("payload"));
    ASSERT_TRUE(server.m_fileReceiveSession.finish());

    std::shared_ptr<Server::CompletedFileTransfer> transfer =
        server.testTakeCompletedFileTransfer();

    ASSERT_TRUE(transfer);
    EXPECT_TRUE(transfer->clipboardRevision.valid());
    EXPECT_EQ(server.m_clipboardRevision, transfer->clipboardRevision);
}

TEST(ServerReconnectTests, fileReceiveCompleteDoesNotBlockOnBusyDropDirWriter)
{
    Config config;
    config.addScreen("primary");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    FileEvents fileEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);
    fileEvents.setEvents(&events);
    ON_CALL(events, forFile()).WillByDefault(ReturnRef(fileEvents));

    NiceMock<MockPrimaryClient> primary;
    RecordingClient active("primary");
    Server server;
    initializeServer(server, config, primary, events, active);

    std::atomic<bool> releaseWriter(false);
    std::atomic<bool> writerCancelled(false);
    server.testSetWriteToDropDirThread(new Thread([&releaseWriter, &writerCancelled]() {
        try {
            while (!releaseWriter.load()) {
                ARCH->sleep(0.01);
                Thread::testCancel();
            }
        }
        catch (XThread&) {
            writerCancelled.store(true);
            throw;
        }
    }));

    ASSERT_TRUE(server.m_fileReceiveSession.begin(4, FileChunk::kMemoryReceiveLimit, 64));
    ASSERT_TRUE(server.m_fileReceiveSession.append("data"));
    ASSERT_TRUE(server.m_fileReceiveSession.finish());

    server.onFileRecieveCompleted(server.m_fileReceiveSession.generation());

    EXPECT_FALSE(writerCancelled.load());
    EXPECT_TRUE(server.testHasWriteToDropDirThread());
    EXPECT_EQ(1u, server.testPendingDropDirTransferCount());
    EXPECT_EQ(0u, server.m_fileReceiveSession.expectedSize());
    EXPECT_TRUE(server.m_fileReceiveSession.data().empty());
    EXPECT_TRUE(server.m_fileReceiveSession.spoolPath().empty());

    releaseWriter.store(true);
    for (int i = 0; i < 200 && server.testHasWriteToDropDirThread(); ++i) {
        server.testCleanupWriteToDropDirThread();
        ARCH->sleep(0.001);
    }
    ASSERT_FALSE(server.testHasWriteToDropDirThread());
    server.testDrainDropDirTransferQueue();
    EXPECT_EQ(0u, server.testPendingDropDirTransferCount());
    EXPECT_TRUE(server.testHasWriteToDropDirThread());
    for (int i = 0; i < 200 && server.testHasWriteToDropDirThread(); ++i) {
        server.testCleanupWriteToDropDirThread();
        ARCH->sleep(0.001);
    }
    EXPECT_FALSE(server.testHasWriteToDropDirThread());
}

TEST(ServerReconnectTests, dropDirWriterQueueCapsBufferedMemory)
{
    Config config;
    config.addScreen("primary");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    NiceMock<MockPrimaryClient> primary;
    RecordingClient active("primary");
    Server server;
    initializeServer(server, config, primary, events, active);

    const std::string payload(17 * 1024 * 1024, 'x');
    server.testQueueDropDirTransfer(payload);
    server.testQueueDropDirTransfer(payload);

    EXPECT_EQ(1u, server.testPendingDropDirTransferCount());
}

TEST(ServerReconnectTests, clientDisconnectReleasesPartialReceiveSpool)
{
    Config config;
    config.addScreen("primary");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    NiceMock<MockPrimaryClient> primary;
    RecordingClient active("primary");
    Server server;
    initializeServer(server, config, primary, events, active);

    RecordingClient* source = new RecordingClient("client");
    ASSERT_TRUE(server.m_fileReceiveSession.begin(1024, 0, 0));
    ASSERT_TRUE(server.m_fileReceiveSession.append("partial"));
    server.bindFileReceiveClipboardRevision(source, NULL);
    const barrier::fs::path spoolPath = server.m_fileReceiveSession.spoolPath();

    server.handleClientDisconnected(Event(), source);

    EXPECT_EQ(0u, server.m_fileReceiveSession.expectedSize());
    EXPECT_TRUE(server.m_fileReceiveSession.data().empty());
    EXPECT_TRUE(server.m_fileReceiveSession.spoolPath().empty());
    EXPECT_FALSE(barrier::fs::exists(spoolPath));
}

TEST(ServerReconnectTests, oldClientRemovalClearsInputHandoffHandler)
{
    Config config;
    config.addScreen("primary");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);
    Event::Type nextType = Event::kLast;
    ON_CALL(events, registerTypeOnce(_, _)).WillByDefault(
        Invoke([&nextType](Event::Type& type, const char*) {
            if (type == Event::kUnknown) {
                type = nextType++;
            }
            return type;
        }));

    NiceMock<MockPrimaryClient> primary;
    RecordingClient active("primary");
    RecordingClient oldClient("old-client");
    Server server;
    initializeServer(server, config, primary, events, active);
    EventQueueTimer* timer = reinterpret_cast<EventQueueTimer*>(1);
    server.m_oldClients.insert(std::make_pair(&oldClient, timer));

    EXPECT_CALL(events, removeHandler(_, _)).Times(AnyNumber());
    EXPECT_CALL(events, removeHandler(
        clientProxyEvents.inputHandoffReady(), &oldClient)).Times(1);

    server.removeOldClient(&oldClient);

    EXPECT_TRUE(server.m_oldClients.empty());
}

TEST(ServerReconnectTests, cleanupSendFileThreadReleasesAllDeferredClients)
{
    Config config;
    config.addScreen("primary");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    NiceMock<MockPrimaryClient> primary;
    RecordingClient active("primary");
    Server server;
    initializeServer(server, config, primary, events, active);

    UInt32 deletedCount = 0;
    server.m_deferredDeleteClients.insert(new RecordingClient("old-1", &deletedCount));
    server.m_deferredDeleteClients.insert(new RecordingClient("old-2", &deletedCount));

    EXPECT_TRUE(server.cleanupSendFileThread(true));

    EXPECT_EQ(2u, deletedCount);
    EXPECT_TRUE(server.m_deferredDeleteClients.empty());
}

TEST(ServerReconnectTests, reapSendFileThreadKeepsTargetUntilCompletionChunk)
{
    Config config;
    config.addScreen("primary");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    NiceMock<MockPrimaryClient> primary;
    RecordingClient active("primary");
    RecordingClient target("client");
    Server server;
    initializeServer(server, config, primary, events, active);
    server.m_clientSet.insert(&target);
    server.m_sendFileTarget = &target;

    std::atomic<bool> releaseSender(false);
    server.m_sendFileThread = new Thread([&releaseSender]() {
        while (!releaseSender.load()) {
            ARCH->sleep(0.01);
            Thread::testCancel();
        }
    });

    EXPECT_FALSE(server.reapSendFileThreadIfReady());
    EXPECT_EQ(&target, server.m_sendFileTarget);

    releaseSender.store(true);
    bool reaped = false;
    for (int i = 0; i < 100 && !reaped; ++i) {
        reaped = server.reapSendFileThreadIfReady();
        if (!reaped) {
            ARCH->sleep(0.01);
        }
    }

    EXPECT_TRUE(reaped);
    EXPECT_EQ(&target, server.m_sendFileTarget);

    server.m_sendFileTarget = NULL;
    server.m_clientSet.erase(&target);
}

TEST(ServerReconnectTests, clientProxy16DeleteDefersUntilClipboardSenderStops)
{
    Config config;
    config.addScreen("primary");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    IStreamEvents streamEvents;
    FileEvents fileEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);
    streamEvents.setEvents(&events);
    fileEvents.setEvents(&events);
    ON_CALL(events, forIStream()).WillByDefault(ReturnRef(streamEvents));
    ON_CALL(events, forFile()).WillByDefault(ReturnRef(fileEvents));
    ON_CALL(events, adoptHandler(_, _, _)).WillByDefault(Invoke([](Event::Type, void*, IEventJob* job) {
        delete job;
    }));

    NiceMock<MockPrimaryClient> primary;
    RecordingClient active("primary");
    Server server;
    initializeServer(server, config, primary, events, active);

    NiceMock<MockStream>* stream = new NiceMock<MockStream>();
    ON_CALL(*stream, getEventTarget()).WillByDefault(Return(stream));

    UInt32 deletedCount = 0;
    DeferringClientProxy16* client =
        new DeferringClientProxy16("client", stream, &server, &events, &deletedCount);

    EXPECT_FALSE(server.deleteClientIfReady(client));

    EXPECT_EQ(0u, deletedCount);
    EXPECT_EQ(1u, client->cleanupCalls);
    EXPECT_EQ(1u, server.m_deferredDeleteClients.count(client));

    client->cleanupAllowed = true;
    server.deleteDeferredClients();

    EXPECT_EQ(1u, deletedCount);
    EXPECT_TRUE(server.m_deferredDeleteClients.empty());
}

TEST(ServerReconnectTests, fileKeepAliveReapsDeferredClientAfterClipboardSenderStops)
{
    Config config;
    config.addScreen("primary");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    IStreamEvents streamEvents;
    FileEvents fileEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);
    streamEvents.setEvents(&events);
    fileEvents.setEvents(&events);
    ON_CALL(events, forIStream()).WillByDefault(ReturnRef(streamEvents));
    ON_CALL(events, forFile()).WillByDefault(ReturnRef(fileEvents));
    ON_CALL(events, adoptHandler(_, _, _)).WillByDefault(Invoke([](Event::Type, void*, IEventJob* job) {
        delete job;
    }));

    NiceMock<MockPrimaryClient> primary;
    RecordingClient active("primary");
    Server server;
    initializeServer(server, config, primary, events, active);

    NiceMock<MockStream>* stream = new NiceMock<MockStream>();
    ON_CALL(*stream, getEventTarget()).WillByDefault(Return(stream));

    UInt32 deletedCount = 0;
    DeferringClientProxy16* client =
        new DeferringClientProxy16("client", stream, &server, &events, &deletedCount);

    EXPECT_FALSE(server.deleteClientIfReady(client));
    ASSERT_EQ(1u, server.m_deferredDeleteClients.count(client));

    client->cleanupAllowed = true;
    server.handleFileKeepAliveEvent(Event(), NULL);

    EXPECT_EQ(1u, deletedCount);
    EXPECT_TRUE(server.m_deferredDeleteClients.empty());
}

TEST(ServerReconnectTests, fileKeepAliveDoesNotDeleteDeferredSendTargetUntilCompletionChunk)
{
    Config config;
    config.addScreen("primary");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    NiceMock<MockPrimaryClient> primary;
    RecordingClient active("primary");
    Server server;
    initializeServer(server, config, primary, events, active);

    UInt32 deletedCount = 0;
    RecordingClient* client = new RecordingClient("old-client", &deletedCount);
    server.m_sendFileTarget = client;
    server.m_deferredDeleteClients.insert(client);

    std::atomic<bool> releaseSender(false);
    server.m_sendFileThread = new Thread([&releaseSender]() {
        while (!releaseSender.load()) {
            ARCH->sleep(0.01);
            Thread::testCancel();
        }
    });

    server.handleFileKeepAliveEvent(Event(), NULL);
    EXPECT_EQ(0u, deletedCount);
    EXPECT_EQ(1u, server.m_deferredDeleteClients.count(client));

    releaseSender.store(true);
    for (int i = 0; i < 100 && server.m_sendFileThread != NULL; ++i) {
        server.handleFileKeepAliveEvent(Event(), NULL);
        if (server.m_sendFileThread != NULL) {
            ARCH->sleep(0.01);
        }
    }

    EXPECT_EQ(0u, deletedCount);
    EXPECT_EQ(1u, server.m_deferredDeleteClients.count(client));
    EXPECT_EQ(NULL, server.m_sendFileThread);
    EXPECT_EQ(client, server.m_sendFileTarget);

    FileChunk* chunk = FileChunk::end();
    server.onFileChunkSending(chunk);

    EXPECT_EQ(1u, deletedCount);
    EXPECT_TRUE(server.m_deferredDeleteClients.empty());
    EXPECT_EQ(NULL, server.m_sendFileTarget);

    delete chunk;
}

TEST(ServerReconnectTests, connectedLegacyTargetIsRetainedUntilTerminalChunkIsRejected)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    NiceMock<MockPrimaryClient> primary;
    RecordingClient active("primary");
    Server server;
    initializeServer(server, config, primary, events, active);

    UInt32 deletedCount = 0;
    RecordingClient* client = new RecordingClient("client", &deletedCount);
    server.m_clientSet.insert(client);
    server.m_sendFileTarget = client;
    server.m_sendFileThread = new Thread([]() { });

    for (int i = 0; i < 100 && server.m_sendFileThread != NULL; ++i) {
        server.handleFileKeepAliveEvent(Event(), NULL);
        if (server.m_sendFileThread != NULL) {
            ARCH->sleep(0.01);
        }
    }

    EXPECT_EQ(0u, deletedCount);
    EXPECT_EQ(client, server.m_sendFileTarget);
    EXPECT_EQ(NULL, server.m_sendFileThread);

    FileChunk* chunk = FileChunk::end();
    server.onFileChunkSending(chunk);

    EXPECT_EQ(0u, client->fileChunkCount);
    EXPECT_EQ(0u, client->lastFileChunkMark);
    EXPECT_EQ(NULL, server.m_sendFileTarget);
    EXPECT_FALSE(server.m_sendFilePreflightFailed.load());

    delete chunk;

    server.m_clientSet.erase(client);
    delete client;
}

TEST(ServerReconnectTests, activeClientDisconnectEntersPrimaryAndClearsPendingSwitch)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    UInt32 screenSwitchedCount = 0;
    const Event::Type screenSwitchedType = serverEvents.screenSwitched();
    ON_CALL(events, addEvent(_))
        .WillByDefault(Invoke([&screenSwitchedCount, screenSwitchedType](const Event& event) {
            if (event.getType() == screenSwitchedType && event.getData() != NULL) {
                ++screenSwitchedCount;
            }
            Event::deleteData(event);
        }));

    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    barrier::Screen screen(platformScreen, &events);
    EnterablePrimaryClient primary(&screen);
    RecordingClient* client = new RecordingClient("client");
    Server server;
    initializeServer(server, config, primary, events, *client);
    server.m_screen = &screen;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_switchScreen = client;
    server.m_x = 5;
    server.m_y = 100;

    server.handleClientDisconnected(Event(), client);

    EXPECT_EQ(&primary, server.m_active);
    EXPECT_EQ(NULL, server.m_switchScreen);
    EXPECT_EQ(1u, primary.enterCount);
    EXPECT_EQ(100, primary.enterX);
    EXPECT_EQ(100, primary.enterY);
    EXPECT_EQ(7u, primary.enterSeqNum);
    EXPECT_EQ(0u, primary.enterMask);
    EXPECT_FALSE(primary.enterForScreensaver);
    EXPECT_EQ(1u, screenSwitchedCount);
}

TEST(ServerReconnectTests, activeClientDisconnectRecoversNearRememberedPhysicalEdge)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents,
                         clipboardEvents, serverEvents);
    ON_CALL(events, addEvent(_)).WillByDefault(Invoke([](const Event& event) {
        Event::deleteData(event);
    }));

    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    barrier::Screen screen(platformScreen, &events);
    EnterablePrimaryClient primary(&screen);
    RecordingClient* client = new RecordingClient("client");
    Server server;
    initializeServer(server, config, primary, events, *client);
    server.m_screen = &screen;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.rememberPrimaryReturnAnchor(client, 0, 137, kLeft);

    server.handleClientDisconnected(Event(), client);

    EXPECT_EQ(&primary, server.m_active);
    EXPECT_EQ(1u, primary.enterCount);
    EXPECT_EQ(16, primary.enterX);
    EXPECT_EQ(137, primary.enterY);
}

TEST(ServerReconnectTests, activeClientDisconnectUsesCenterOnlyAfterInvalidLocalPoint)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents,
                         clipboardEvents, serverEvents);
    ON_CALL(events, addEvent(_)).WillByDefault(Invoke([](const Event& event) {
        Event::deleteData(event);
    }));

    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    barrier::Screen screen(platformScreen, &events);
    InvalidCursorPrimaryClient primary(&screen);
    RecordingClient* client = new RecordingClient("client");
    Server server;
    initializeServer(server, config, primary, events, *client);
    server.m_screen = &screen;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);

    server.handleClientDisconnected(Event(), client);

    EXPECT_EQ(&primary, server.m_active);
    EXPECT_EQ(1u, primary.enterCount);
    EXPECT_EQ(512, primary.enterX);
    EXPECT_EQ(384, primary.enterY);
}

TEST(ServerReconnectTests, activeClientDisconnectReleasesUnavailablePrimaryWithoutCoordinateEntry)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    UInt32 screenSwitchedCount = 0;
    const Event::Type screenSwitchedType = serverEvents.screenSwitched();
    ON_CALL(events, addEvent(_))
        .WillByDefault(Invoke([&screenSwitchedCount, screenSwitchedType](const Event& event) {
            if (event.getType() == screenSwitchedType && event.getData() != NULL) {
                ++screenSwitchedCount;
            }
            Event::deleteData(event);
        }));

    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    barrier::Screen screen(platformScreen, &events);
    UnenterablePrimaryClient primary(&screen);
    RecordingClient* client = new RecordingClient("client");
    Server server;
    initializeServer(server, config, primary, events, *client);
    server.m_screen = &screen;
    server.m_x = 5;
    server.m_y = 100;

    server.handleClientDisconnected(Event(), client);

    EXPECT_EQ(&primary, server.m_active);
    EXPECT_EQ(1u, primary.enterCount);
    EXPECT_TRUE(primary.enterForScreensaver);
    EXPECT_EQ(NULL, server.m_switchScreen);
    EXPECT_EQ(0, server.m_xDelta);
    EXPECT_EQ(0, server.m_yDelta);
    EXPECT_EQ(0u, screenSwitchedCount);
}

TEST(ServerReconnectTests, activeClientShapeChangedToUnusableRecoversToPrimary)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    UInt32 screenSwitchedCount = 0;
    const Event::Type screenSwitchedType = serverEvents.screenSwitched();
    ON_CALL(events, addEvent(_))
        .WillByDefault(Invoke([&screenSwitchedCount, screenSwitchedType](const Event& event) {
            if (event.getType() == screenSwitchedType && event.getData() != NULL) {
                ++screenSwitchedCount;
            }
            Event::deleteData(event);
        }));

    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    barrier::Screen screen(platformScreen, &events);
    EnterablePrimaryClient primary(&screen);
    RecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_screen = &screen;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_switchScreen = &client;
    server.m_x = 100;
    server.m_y = 100;

    client.shapeW = 0;
    client.shapeH = 0;

    ScopedWarningCapture warnings;
    server.handleShapeChanged(Event(), &client);

    EXPECT_EQ(&primary, server.m_active);
    EXPECT_EQ(NULL, server.m_switchScreen);
    EXPECT_EQ(1u, primary.enterCount);
	EXPECT_EQ(100, primary.enterX);
	EXPECT_EQ(100, primary.enterY);
    EXPECT_EQ(1u, screenSwitchedCount);
    EXPECT_EQ(1u, warnings.countContaining("unusable screen shape for \"client\""));
}

TEST(ServerReconnectTests, repeatedInvalidNeighborLookupDoesNotRepeatShapeWarnings)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");
    ASSERT_TRUE(config.connect("primary", kRight, 0.0f, 1.0f,
                               "client", 0.0f, 1.0f));

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents,
                         clipboardEvents, serverEvents);

    EnterablePrimaryClient primary;
    RecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, primary);
    server.m_clients.insert(std::make_pair(client.getName(), &client));
    server.m_clientSet.insert(&client);
    client.shapeW = 0;
    client.shapeH = 0;

    ScopedWarningCapture warnings;
    for (int attempt = 0; attempt < 3; ++attempt) {
        SInt32 x = 1023;
        SInt32 y = 100;
        EXPECT_EQ(NULL, server.getNeighbor(&primary, kRight, x, y));
    }

    EXPECT_EQ(0u, warnings.countContaining("unusable screen shape"));
}

TEST(ServerReconnectTests, initiallyUnusableClientShapeWarnsOnceWhenAdded)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents,
                         clipboardEvents, serverEvents);

    NiceMock<MockPrimaryClient> primary;
    ON_CALL(primary, getEventTarget()).WillByDefault(Return(&primary));
    RecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, primary);
    client.shapeW = 1;
    client.shapeH = 1;

    ScopedWarningCapture warnings;
    ASSERT_TRUE(server.addClient(&client));

    EXPECT_EQ(1u, warnings.countContaining(
        "initial unusable screen shape for \"client\": 0,0 1x1"));
}

TEST(ServerReconnectTests, activeClientShapeRecoveryUsesRememberedPhysicalEdge)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents,
                         clipboardEvents, serverEvents);
    ON_CALL(events, addEvent(_)).WillByDefault(Invoke([](const Event& event) {
        Event::deleteData(event);
    }));

    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    barrier::Screen screen(platformScreen, &events);
    EnterablePrimaryClient primary(&screen);
    RecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_screen = &screen;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.rememberPrimaryReturnAnchor(&client, 0, 137, kLeft);

    client.shapeW = 0;
    client.shapeH = 0;
    server.handleShapeChanged(Event(), &client);

    EXPECT_EQ(&primary, server.m_active);
    EXPECT_EQ(1u, primary.enterCount);
    EXPECT_EQ(16, primary.enterX);
    EXPECT_EQ(137, primary.enterY);
}

TEST(ServerReconnectTests, adoptClient_replacesActiveSameNameClient_entersNewClient)
{
    Config config;
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    bool connectedEventOwnsData = false;
    ON_CALL(events, addEvent(_))
        .WillByDefault(Invoke([&connectedEventOwnsData](const Event& event) {
            if (event.getDataObject() != NULL) {
                const Server::ScreenConnectedInfo* info =
                    static_cast<const Server::ScreenConnectedInfo*>(event.getDataObject());
                connectedEventOwnsData = true;
                EXPECT_EQ(event.getData(), event.getDataObject());
                EXPECT_EQ("client", info->m_screen);
            }
            Event::deleteData(event);
        }));

    NiceMock<MockPrimaryClient> primary;
    ON_CALL(primary, getToggleMask()).WillByDefault(Return(KeyModifierCapsLock));
    ON_CALL(primary, getEventTarget()).WillByDefault(Return(&primary));

    RecordingClient oldClient("client");
    RecordingClient newClient("client");
    Server server;
    initializeServer(server, config, primary, events, oldClient);

    server.adoptClient(&newClient);

    EXPECT_EQ(&newClient, server.m_active);
    EXPECT_EQ(1u, newClient.enterCount);
    EXPECT_EQ(321, newClient.enterX);
    EXPECT_EQ(654, newClient.enterY);
    EXPECT_EQ(8u, newClient.enterSeqNum);
    EXPECT_EQ(KeyModifierCapsLock, newClient.enterMask);
    EXPECT_FALSE(newClient.enterForScreensaver);
    EXPECT_TRUE(connectedEventOwnsData);
}

TEST(ServerReconnectTests, modernActiveReplacementWaitsForSourceLeaseRevoke)
{
    Config config;
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents,
                         clipboardEvents, serverEvents);
    ON_CALL(events, addEvent(_)).WillByDefault(Invoke([](const Event& event) {
        Event::deleteData(event);
    }));

    NiceMock<MockPrimaryClient> primary;
    ON_CALL(primary, getToggleMask()).WillByDefault(Return(0));
    ON_CALL(primary, getEventTarget()).WillByDefault(Return(&primary));

    RevocableRecordingClient oldClient("client");
    RecordingClient newClient("client");
    Server server;
    initializeServer(server, config, primary, events, oldClient);
    oldClient.inputEpoch = 41;
    server.m_seqNum = 41;

    server.adoptClient(&newClient);

    EXPECT_EQ(&oldClient, server.m_active);
    EXPECT_EQ(1u, oldClient.revokeCount);
    EXPECT_EQ(41u, oldClient.revokeInputEpoch);
    EXPECT_EQ(0u, newClient.enterCount);

    BaseClientProxy::InputHandoffReadyInfo revoked(
        oldClient.revokeHandoffSeqNum, true);
    Event revokedEvent(Event::kUnknown, &oldClient, &revoked,
                       Event::kDontFreeData);
    server.handleInputHandoffReady(revokedEvent, &oldClient);

    EXPECT_EQ(&newClient, server.m_active);
    EXPECT_EQ(1u, newClient.enterCount);
    EXPECT_EQ(0u, oldClient.leaveCount);
}

TEST(ServerReconnectTests, modernActiveReplacementTimeoutFencesBeforeNewEnter)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents,
                         clipboardEvents, serverEvents);
    ON_CALL(events, addEvent(_)).WillByDefault(Invoke([](const Event& event) {
        Event::deleteData(event);
    }));

    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    barrier::Screen screen(platformScreen, &events);
    EnterablePrimaryClient primary(&screen);
    RevocableRecordingClient* oldClient =
        new RevocableRecordingClient("client");
    RecordingClient newClient("client");
    Server server;
    initializeServer(server, config, primary, events, *oldClient);
    server.m_screen = &screen;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    oldClient->inputEpoch = 51;
    server.m_seqNum = 51;

    server.adoptClient(&newClient);
    ASSERT_EQ(0u, newClient.enterCount);

    server.handleActiveClientReplacementTimeout(Event(), NULL);

    EXPECT_EQ(&primary, server.m_active);
    EXPECT_EQ(0u, newClient.enterCount);
    EXPECT_EQ(0u, server.m_clientSet.count(oldClient));
    EXPECT_EQ(&newClient, server.m_activeReplacementTarget);

    server.handleClientDisconnected(Event(), oldClient);

    EXPECT_EQ(&primary, server.m_active);
    EXPECT_EQ(0u, newClient.enterCount);
    EXPECT_EQ(NULL, server.m_activeReplacementSource);
    EXPECT_EQ(NULL, server.m_activeReplacementTarget);
}

TEST(ServerReconnectTests, activeClientReentryRejectionRestoresPrimaryLease)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents,
                         clipboardEvents, serverEvents);
    ON_CALL(events, addEvent(_)).WillByDefault(Invoke([](const Event& event) {
        Event::deleteData(event);
    }));

    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    barrier::Screen screen(platformScreen, &events);
    EnterablePrimaryClient primary(&screen);
    RecordingClient oldClient("client");
    TransactionalRecordingClient newClient("client", true);
    Server server;
    initializeServer(server, config, primary, events, oldClient);
    server.m_screen = &screen;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.rememberPrimaryReturnAnchor(&oldClient, 0, 137, kLeft);

    server.adoptClient(&newClient);

    ASSERT_EQ(&newClient, server.m_active);
    ASSERT_EQ(1u, newClient.enterCount);
    ASSERT_TRUE(server.m_inputHandoffCommitted);
    ASSERT_TRUE(server.m_inputHandoffCommitAckPending);
    ASSERT_TRUE(server.m_inputHandoffTimer != NULL);
    EXPECT_EQ(&primary, server.m_inputHandoffSource);
    EXPECT_EQ(&newClient, server.m_inputHandoffTarget);
    EXPECT_EQ(newClient.enterSeqNum, server.m_inputHandoffSeqNum);

    BaseClientProxy::InputHandoffReadyInfo rejected(
        newClient.enterSeqNum, false);
    Event rejectedEvent(Event::kUnknown, &newClient, &rejected,
                        Event::kDontFreeData);
    server.handleInputHandoffReady(rejectedEvent, &newClient);

    EXPECT_EQ(&primary, server.m_active);
    EXPECT_FALSE(server.m_inputHandoffCommitted);
    EXPECT_FALSE(server.m_inputHandoffCommitAckPending);
    EXPECT_EQ(NULL, server.m_inputHandoffTimer);
    EXPECT_EQ(NULL, server.m_inputHandoffSource);
    EXPECT_EQ(NULL, server.m_inputHandoffTarget);
    EXPECT_EQ(1u, primary.enterCount);
    EXPECT_EQ(16, primary.enterX);
    EXPECT_EQ(137, primary.enterY);
}

TEST(ServerReconnectTests, adoptClientReplacingSameNameInterruptsOldSendTarget)
{
    Config config;
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    NiceMock<MockPrimaryClient> primary;
    ON_CALL(primary, getToggleMask()).WillByDefault(Return(0));
    ON_CALL(primary, getEventTarget()).WillByDefault(Return(&primary));

    RecordingClient oldClient("client");
    RecordingClient newClient("client");
    Server server;
    initializeServer(server, config, primary, events, oldClient);

    server.m_sendFileTarget = &oldClient;
    server.m_sendFileThread = new Thread([]() { });

    server.adoptClient(&newClient);

    for (int i = 0; i < 100 && server.m_sendFileThread != NULL; ++i) {
        server.handleFileKeepAliveEvent(Event(), NULL);
        if (server.m_sendFileThread != NULL) {
            ARCH->sleep(0.01);
        }
    }

    EXPECT_EQ(&newClient, server.m_active);
    EXPECT_EQ(NULL, server.m_sendFileThread);
    EXPECT_EQ(NULL, server.m_sendFileTarget);
    EXPECT_EQ(0u, oldClient.fileChunkCount);
}

TEST(ServerReconnectTests, secondaryMotion_clampsActiveClientWhenPrimaryCannotBeEntered)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");
    ASSERT_TRUE(config.connect("client", kLeft, 0.0f, 1.0f, "primary", 0.0f, 1.0f));

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    UnenterablePrimaryClient primary;
    RecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_x = 5;
    server.m_y = 100;

    server.onMouseMoveSecondary(-20, 0);

    EXPECT_EQ(&client, server.m_active);
    EXPECT_GE(server.m_x, client.shapeX);
    EXPECT_LT(server.m_x, client.shapeX + client.shapeW);
    EXPECT_EQ(100, server.m_y);
    EXPECT_EQ(1u, client.mouseMoveCount);
    EXPECT_EQ(server.m_x, client.mouseMoveX);
    EXPECT_EQ(100, client.mouseMoveY);
    EXPECT_EQ(NULL, server.m_switchScreen);
}

TEST(ServerReconnectTests, secondaryMotion_repeatedEdgePressureKeepsCursorInsideActiveClient)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");
    ASSERT_TRUE(config.connect("client", kLeft, 0.0f, 1.0f, "primary", 0.0f, 1.0f));

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    UnenterablePrimaryClient primary;
    RecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_x = 5;
    server.m_y = 100;

    server.onMouseMoveSecondary(-20, 0);
    EXPECT_EQ(&client, server.m_active);
    EXPECT_GE(server.m_x, client.shapeX);
    EXPECT_LT(server.m_x, client.shapeX + client.shapeW);
    EXPECT_EQ(NULL, server.m_switchScreen);

    server.onMouseMoveSecondary(30, 0);
    EXPECT_EQ(&client, server.m_active);
    EXPECT_GE(server.m_x, client.shapeX);
    EXPECT_LT(server.m_x, client.shapeX + client.shapeW);
    EXPECT_EQ(NULL, server.m_switchScreen);

    server.onMouseMoveSecondary(-100, 0);
    EXPECT_EQ(&client, server.m_active);
    EXPECT_GE(server.m_x, client.shapeX);
    EXPECT_LT(server.m_x, client.shapeX + client.shapeW);
    EXPECT_EQ(100, server.m_y);
    EXPECT_EQ(NULL, server.m_switchScreen);
    server.flushPendingMouseMove();
    EXPECT_EQ(server.m_x, client.mouseMoveX);
    EXPECT_EQ(server.m_y, client.mouseMoveY);
}

TEST(ServerReconnectTests, secondaryMotion_coalescesBurstAndFlushesBeforeMouseButton)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    NiceMock<MockPrimaryClient> primary;
    RecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_x = 100;
    server.m_y = 100;

    server.onMouseMoveSecondary(1, 0);
    server.onMouseMoveSecondary(1, 0);

    EXPECT_EQ(1u, client.mouseMoveCount);

    server.onMouseDown(1);

    EXPECT_EQ(2u, client.mouseMoveCount);
    EXPECT_EQ(102, client.mouseMoveX);
    EXPECT_EQ(100, client.mouseMoveY);
}

TEST(ServerReconnectTests, secondaryMotion_timerFlushesLatestBurstPosition)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    NiceMock<MockPrimaryClient> primary;
    RecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_x = 100;
    server.m_y = 100;

    server.onMouseMoveSecondary(1, 0);
    server.onMouseMoveSecondary(2, 0);
    ASSERT_EQ(1u, client.mouseMoveCount);

    server.handleMouseMoveFlush(Event(), NULL);

    EXPECT_EQ(2u, client.mouseMoveCount);
    EXPECT_EQ(103, client.mouseMoveX);
    EXPECT_EQ(100, client.mouseMoveY);
    EXPECT_EQ(NULL, server.m_mouseMoveTimer);
    EXPECT_FALSE(server.m_pendingMouseMove);
}

TEST(ServerReconnectTests, avoidJumpZoneIgnoresConfiguredButUnavailableNeighbor)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");
    ASSERT_TRUE(config.connect("primary", kRight, 0.0f, 1.0f, "client", 0.0f, 1.0f));

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    EnterablePrimaryClient primary;
    RecordingClient client("client");
    client.shapeW = 0;
    client.shapeH = 0;

    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_active = &primary;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);

    SInt32 x = 1023;
    SInt32 y = 100;

    server.avoidJumpZone(&primary, kLeft, x, y);

    EXPECT_EQ(1023, x);
    EXPECT_EQ(100, y);
}

TEST(ServerReconnectTests, avoidJumpZoneStillHonorsUsableNeighbor)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");
    ASSERT_TRUE(config.connect("primary", kRight, 0.0f, 1.0f, "client", 0.0f, 1.0f));

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    EnterablePrimaryClient primary;
    RecordingClient client("client");

    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_active = &primary;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);

    SInt32 x = 1023;
    SInt32 y = 100;

    server.avoidJumpZone(&primary, kLeft, x, y);

    EXPECT_EQ(1007, x);
    EXPECT_EQ(100, y);
}

TEST(ServerReconnectTests, avoidJumpZoneInsetsSecondaryScreenAwayFromReverseEdge)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");
    ASSERT_TRUE(config.connect("primary", kRight, 0.0f, 1.0f, "client", 0.0f, 1.0f));
    ASSERT_TRUE(config.connect("client", kLeft, 0.0f, 1.0f, "primary", 0.0f, 1.0f));

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    EnterablePrimaryClient primary;
    RecordingClient client("client");

    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_active = &primary;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);

    SInt32 x = 0;
    SInt32 y = 100;

    server.avoidJumpZone(&client, kRight, x, y);

    EXPECT_EQ(16, x);
    EXPECT_EQ(100, y);
}

TEST(ServerReconnectTests, firstLeftReverseMotionAfterEntryReturnsImmediately)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");
    ASSERT_TRUE(config.connect("primary", kRight, 0.0f, 1.0f, "client", 0.0f, 1.0f));
    ASSERT_TRUE(config.connect("client", kLeft, 0.0f, 1.0f, "primary", 0.0f, 1.0f));

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    barrier::Screen screen(platformScreen, &events);
    EnterablePrimaryClient primary(&screen);
    RecordingClient client("client");

    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_screen = &screen;
    server.m_active = &primary;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_x = 1022;
    server.m_y = 100;

    EXPECT_TRUE(server.onMouseMovePrimary(1023, 100));
    EXPECT_EQ(&client, server.m_active);
    EXPECT_EQ(16, client.enterX);
    EXPECT_EQ(100, client.enterY);
    server.onMouseMoveSecondary(-17, 0);
    EXPECT_EQ(&primary, server.m_active);
    EXPECT_EQ(1u, client.enterCount);
    EXPECT_EQ(1u, primary.enterCount);
    EXPECT_GE(primary.enterX, 0);
    EXPECT_LT(primary.enterX, 1024);
    EXPECT_EQ(100, primary.enterY);
}

TEST(ServerReconnectTests, firstRightReverseMotionAfterEntryReturnsImmediately)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");
    ASSERT_TRUE(config.connect("primary", kLeft, 0.0f, 1.0f, "client", 0.0f, 1.0f));
    ASSERT_TRUE(config.connect("client", kRight, 0.0f, 1.0f, "primary", 0.0f, 1.0f));

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    barrier::Screen screen(platformScreen, &events);
    EnterablePrimaryClient primary(&screen);
    RecordingClient client("client");

    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_screen = &screen;
    server.m_active = &primary;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_x = 1;
    server.m_y = 100;

    ASSERT_TRUE(server.onMouseMovePrimary(0, 100));
    ASSERT_EQ(&client, server.m_active);
    server.onMouseMoveSecondary(17, 0);
    EXPECT_EQ(&primary, server.m_active);
    EXPECT_EQ(1u, primary.enterCount);

    ASSERT_TRUE(server.onMouseMovePrimary(0, 100));
    ASSERT_EQ(&client, server.m_active);

    server.onMouseMoveSecondary(256, 0);
    EXPECT_EQ(&primary, server.m_active);
    EXPECT_EQ(2u, primary.enterCount);
}

TEST(ServerReconnectTests, repeatedRoundTripReturnsAtOriginalPrimaryEdge)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");
    ASSERT_TRUE(config.connect("primary", kLeft, 0.0f, 1.0f, "client", 0.0f, 1.0f));
    ASSERT_TRUE(config.connect("client", kRight, 0.0f, 1.0f, "primary", 0.0f, 1.0f));

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    barrier::Screen screen(platformScreen, &events);
    EnterablePrimaryClient primary(&screen);
    RecordingClient client("client");

    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_screen = &screen;
    server.m_active = &primary;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_x = 1;
    server.m_y = 100;

    ASSERT_TRUE(server.onMouseMovePrimary(0, 100));
    ASSERT_EQ(&client, server.m_active);
    ASSERT_EQ(1u, client.enterCount);

	// Move inward to confirm the first entry, then cross back with a large
	// relative-motion overshoot. The source-space overshoot must not strand the
	// pointer in the middle of an aggregate primary desktop.
    server.onMouseMoveSecondary(-160, 0);
    ASSERT_EQ(&client, server.m_active);
    server.onMouseMoveSecondary(660, 0);
    ASSERT_EQ(&primary, server.m_active);
    ASSERT_EQ(1u, primary.enterCount);
	ASSERT_EQ(16, primary.enterX);

    EXPECT_TRUE(server.onMouseMovePrimary(0, 100));
    EXPECT_EQ(&client, server.m_active);
    EXPECT_EQ(2u, client.enterCount);
}

TEST(ServerReconnectTests, nearEdgePrimaryReturnAllowsImmediateIntentionalRecross)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");
    ASSERT_TRUE(config.connect("primary", kLeft, 0.0f, 1.0f, "client", 0.0f, 1.0f));
    ASSERT_TRUE(config.connect("client", kRight, 0.0f, 1.0f, "primary", 0.0f, 1.0f));

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    barrier::Screen screen(platformScreen, &events);
    EnterablePrimaryClient primary(&screen);
    RecordingClient client("client");

    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_screen = &screen;
    server.m_active = &primary;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_x = 1;
    server.m_y = 100;

    ASSERT_TRUE(server.onMouseMovePrimary(0, 100));
    ASSERT_EQ(&client, server.m_active);
    server.onMouseMoveSecondary(-160, 0);
    ASSERT_EQ(&client, server.m_active);
    server.onMouseMoveSecondary(177, 0);
    ASSERT_EQ(&primary, server.m_active);
    ASSERT_EQ(16, primary.enterX);
    EXPECT_TRUE(server.onMouseMovePrimary(0, 100));
    EXPECT_EQ(&client, server.m_active);
}

TEST(ServerReconnectTests, repeatedEdgeRoundTripsRemainUsable)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");
    ASSERT_TRUE(config.connect("primary", kLeft, 0.0f, 1.0f,
                               "client", 0.0f, 1.0f));
    ASSERT_TRUE(config.connect("client", kRight, 0.0f, 1.0f,
                               "primary", 0.0f, 1.0f));

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents,
                         clipboardEvents, serverEvents);

    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    barrier::Screen screen(platformScreen, &events);
    EnterablePrimaryClient primary(&screen);
    RecordingClient client("client");

    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_screen = &screen;
    server.m_active = &primary;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_x = 1;
    server.m_y = 100;

    for (UInt32 round = 0; round < 100; ++round) {
        ASSERT_TRUE(server.onMouseMovePrimary(0, 100)) << "round " << round;
        ASSERT_EQ(&client, server.m_active) << "round " << round;

        server.onMouseMoveSecondary(-160, 0);
        server.onMouseMoveSecondary(177, 0);

        ASSERT_EQ(&primary, server.m_active) << "round " << round;
        ASSERT_EQ(16, primary.enterX) << "round " << round;
    }

    EXPECT_EQ(100u, client.enterCount);
    EXPECT_EQ(100u, primary.enterCount);
}

class ServerProjectionTests : public testing::Test
{
protected:
    Config config;
    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    AnchoringPlatformScreen* platform = new AnchoringPlatformScreen;
    barrier::Screen screen{platform, &events};
    EnterablePrimaryClient primary{&screen};
    RecordingClient client{"client"};
    Server server;

    void SetUp() override {
        setEventTypeDefaults(events, clientEvents, screenEvents, clipboardEvents, serverEvents);
        config.addScreen("primary");
        config.addScreen("client");
        initializeServer(server, config, primary, events, client);
        server.m_screen = &screen;
        server.m_active = &primary;
        server.m_clients.emplace(primary.getName(), &primary);
        server.m_clientSet.insert(&primary);
    }

    void connectRight() {
        ASSERT_TRUE(config.connect("primary", kRight, 0, 1, "client", 0, 1));
        ASSERT_TRUE(config.connect("client", kLeft, 0, 1, "primary", 0, 1));
    }
};

TEST_F(ServerProjectionTests, entireEdgesStayMonotoneAndIncludeBothCornersInAllDirections)
{
    primary.shapeX = -2560;
    primary.shapeY = -345;
    client.shapeX = -1080;
    client.shapeY = 160;
    for (auto dir : {kLeft, kRight, kTop, kBottom}) {
        ASSERT_TRUE(config.connect("primary", dir, 0, 1, "client", 0, 1));
        const bool vertical = dir == kLeft || dir == kRight;
        for (const auto& sizes : {std::make_pair(720, 2160), {3840, 1080}, {1440, 1440},
                                  {1366, 2560}, {1920, 3840}, {2560, 720}}) {
            (vertical ? primary.shapeH : primary.shapeW) = sizes.first;
            (vertical ? client.shapeH : client.shapeW) = sizes.second;
            const auto origin = vertical ? client.shapeY : client.shapeX;
            int previous = origin;
            for (int i = -1; i <= sizes.first; ++i) {
                auto x = primary.shapeX + i, y = primary.shapeY + i;
                ASSERT_EQ(&client, server.getNeighbor(&primary, dir, x, y));
                const auto pixel = vertical ? y : x;
                ASSERT_GE(pixel, previous);
                ASSERT_LT(pixel, origin + sizes.second);
                if (i <= 0) EXPECT_EQ(origin, pixel);
                if (i >= sizes.first - 1) EXPECT_EQ(origin + sizes.second - 1, pixel);
                if (i > 0 && i < sizes.first - 1) {
                    const double ideal = i * double(sizes.second - 1) / (sizes.first - 1);
                    ASSERT_NEAR(ideal, pixel - origin, 0.500001);
                }
                previous = pixel;
            }
        }
    }
}

TEST_F(ServerProjectionTests, unchangedRowReturnsExactlyButRemoteMotionIsHonored)
{
    connectRight();
    primary.shapeH = 2160;
    primary.shapeY = -360;
    client.shapeH = 720;
    client.shapeY = -100;
    for (int row = 0; row < primary.shapeH; ++row) {
        SInt32 x = primary.shapeW - 1, y = primary.shapeY + row;
        server.rememberPrimaryReturnAnchor(&client, x, y, kRight);
        ASSERT_EQ(&client, server.getNeighbor(&primary, kRight, x, y));
        ASSERT_EQ(&primary, server.getNeighbor(&client, kLeft, x, y));
        ASSERT_EQ(primary.shapeY + row, y);
    }
    SInt32 x = -1, y = client.shapeY + 120;
    ASSERT_EQ(&primary, server.getNeighbor(&client, kLeft, x, y));
    EXPECT_EQ(primary.shapeY + 360, y);
}

TEST_F(ServerProjectionTests, shorterOffsetOutputUsesItsOwnHeightInBothDirections)
{
    connectRight();
    primary.shapeW = 4480;
    primary.shapeH = 1440;
    platform->areas.emplace_back(0, 0, 2560, 1440);
    platform->areas.emplace_back(2560, 200, 1920, 1080);
    client.shapeH = 2160;
    ASSERT_TRUE(server.onMouseMovePrimary(4479, 200));
    ASSERT_EQ(&client, server.m_active);
    EXPECT_EQ(0, client.enterY);
    server.onMouseMoveSecondary(-100, 2159);
    ASSERT_EQ(&primary, server.m_active);
    EXPECT_EQ(1279, primary.enterY);
    EXPECT_EQ(4463, primary.enterX);
}

TEST_F(ServerProjectionTests, partialLinkUsesHalfOpenSegmentsAndNeverSnapsToOldRow)
{
    primary.shapeH = 1440;
    client.shapeH = 1080;
    ASSERT_TRUE(config.connect("primary", kRight, 0.5f, 1, "client", 0, 0.5f));
    ASSERT_TRUE(config.connect("client", kLeft, 0, 1, "primary", 0, 1));
    SInt32 x = 1023, y = 719;
    EXPECT_EQ(nullptr, server.getNeighbor(&primary, kRight, x, y));
    y = 720;
    server.rememberPrimaryReturnAnchor(&client, x, y, kRight);
    ASSERT_EQ(&client, server.getNeighbor(&primary, kRight, x, y));
    EXPECT_EQ(0, y);
    ASSERT_EQ(&primary, server.getNeighbor(&client, kLeft, x, y));
    EXPECT_EQ(0, y);
    y = 1800;
    ASSERT_EQ(&client, server.getNeighbor(&primary, kRight, x, y));
    EXPECT_EQ(539, y);
}

TEST_F(ServerProjectionTests, remoteResizeKeepsBothAxesRelativeAcrossOriginAndOrientationChanges)
{
    connectRight();
    client.shapeW = 2560;
    client.shapeH = 1440;
    ASSERT_TRUE(server.switchScreen(&client, 1920, 360, false, kRight));
    client.shapeX = -1080;
    client.shapeY = 15;
    client.shapeW = 1080;
    client.shapeH = 1920;
    server.handleShapeChanged(Event(), &client);
    EXPECT_EQ(&client, server.m_active);
    EXPECT_EQ(-270, client.mouseMoveX);
    EXPECT_EQ(495, client.mouseMoveY);
    server.handleShapeChanged(Event(), &client);
    EXPECT_EQ(-270, server.m_x);
    EXPECT_EQ(495, server.m_y);
}

TEST_F(ServerProjectionTests, localDisplayResizeDoesNotSimulateCrossing)
{
    connectRight();
    primary.shapeW = 101;
    server.handleShapeChanged(Event(), &primary);
    EXPECT_EQ(&primary, server.m_active);
    EXPECT_EQ(0u, client.enterCount);
    EXPECT_EQ(100, server.m_x);
    EXPECT_EQ(100, server.m_y);
}

TEST_F(ServerProjectionTests, disconnectedCycleCannotBlockLocalInput)
{
    config.addScreen("away");
    config.addScreen("offline");
    ASSERT_TRUE(config.connect("primary", kRight, 0, 1, "offline", 0, 1));
    ASSERT_TRUE(config.connect("offline", kRight, 0, 1, "away", 0, 1));
    ASSERT_TRUE(config.connect("away", kRight, 0, 1, "offline", 0, 1));
    SInt32 x = 1023, y = 300;
    EXPECT_EQ(nullptr, server.getNeighbor(&primary, kRight, x, y));
}

TEST(ServerReconnectTests, primaryReturnOvershootStaysAtOriginalExitEdge)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");
    ASSERT_TRUE(config.connect("primary", kLeft, 0.0f, 1.0f, "client", 0.0f, 1.0f));
    ASSERT_TRUE(config.connect("client", kRight, 0.0f, 1.0f, "primary", 0.0f, 1.0f));

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    barrier::Screen screen(platformScreen, &events);
    EnterablePrimaryClient primary(&screen);
    RecordingClient client("client");

    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_screen = &screen;
    server.m_active = &primary;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_x = 0;
    server.m_y = 100;

    ASSERT_TRUE(server.switchScreen(&client, 1022, 100, false, kLeft));
    ASSERT_EQ(&client, server.m_active);

    // A large relative delta from the client can map to the opposite side of
    // the aggregate primary desktop. Return to the edge that was actually
    // used to leave instead of stranding the pointer across two monitors.
    ASSERT_TRUE(server.switchScreen(&primary, 1022, 100, false, kRight));
    ASSERT_EQ(&primary, server.m_active);
    ASSERT_EQ(16, primary.enterX);

    EXPECT_TRUE(server.onMouseMovePrimary(0, 100));
    EXPECT_EQ(&client, server.m_active);
    EXPECT_EQ(2u, client.enterCount);
}

TEST(ServerReconnectTests, primaryReturnOvershootUsesPhysicalEdgeOnWideAggregateDesktop)
{
	Config config;
	config.addScreen("primary");
	config.addScreen("client");
	ASSERT_TRUE(config.connect("primary", kLeft, 0.0f, 1.0f,
		"client", 0.0f, 1.0f));
	ASSERT_TRUE(config.connect("client", kRight, 0.0f, 1.0f,
		"primary", 0.0f, 1.0f));

	NiceMock<MockEventQueue> events;
	ClientProxyEvents clientProxyEvents;
	IScreenEvents screenEvents;
	ClipboardEvents clipboardEvents;
	ServerEvents serverEvents;
	setEventTypeDefaults(events, clientProxyEvents, screenEvents,
		clipboardEvents, serverEvents);

	AnchoringPlatformScreen* platformScreen = new AnchoringPlatformScreen();
	platformScreen->areas.push_back(
		AnchoringPlatformScreen::Area(0, 0, 5120, 2880));
	platformScreen->areas.push_back(
		AnchoringPlatformScreen::Area(5120, 0, 5120, 2880));
	barrier::Screen screen(platformScreen, &events);
	EnterablePrimaryClient primary(&screen);
	primary.shapeW = 10240;
	primary.shapeH = 2880;
	RecordingClient client("client");
	client.shapeW = 2560;
	client.shapeH = 1440;

	Server server;
	initializeServer(server, config, primary, events, client);
	server.m_screen = &screen;
	server.m_active = &primary;
	server.m_clients.insert(std::make_pair(primary.getName(), &primary));
	server.m_clientSet.insert(&primary);
	server.m_x = 0;
	server.m_y = 720;

	ASSERT_TRUE(server.switchScreen(&client, 2542, 720, false, kLeft));
	ASSERT_TRUE(server.switchScreen(&primary, 2542, 720, false, kRight));

	EXPECT_EQ(&primary, server.m_active);
	EXPECT_EQ(16, primary.enterX);
	EXPECT_EQ(720, primary.enterY);
}

TEST(ServerReconnectTests, primaryReturnUsesLastPrimaryOutputAnchor)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");
    ASSERT_TRUE(config.connect("primary", kRight, 0.0f, 1.0f, "client", 0.0f, 1.0f));
    ASSERT_TRUE(config.connect("client", kLeft, 0.0f, 1.0f, "primary", 0.0f, 1.0f));

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    AnchoringPlatformScreen* platformScreen = new AnchoringPlatformScreen();
    platformScreen->areas.push_back(AnchoringPlatformScreen::Area(0, 0, 512, 768));
    platformScreen->areas.push_back(AnchoringPlatformScreen::Area(512, 0, 512, 768));
    barrier::Screen screen(platformScreen, &events);
    EnterablePrimaryClient primary(&screen);
    RecordingClient client("client");

    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_screen = &screen;
    server.m_active = &client;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.rememberPrimaryReturnAnchor(&client, 900, 100);

    ASSERT_TRUE(server.switchScreen(&primary, 16, 100, false));

    EXPECT_EQ(&primary, server.m_active);
    EXPECT_EQ(1u, primary.enterCount);
    EXPECT_EQ(512, primary.enterX);
    EXPECT_EQ(100, primary.enterY);
}

TEST(ServerReconnectTests, delayedSwitchAllowsImmediateReverseMotion)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");
    ASSERT_TRUE(config.connect("primary", kRight, 0.0f, 1.0f, "client", 0.0f, 1.0f));
    ASSERT_TRUE(config.connect("client", kLeft, 0.0f, 1.0f, "primary", 0.0f, 1.0f));

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    barrier::Screen screen(platformScreen, &events);
    EnterablePrimaryClient primary(&screen);
    RecordingClient client("client");

    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_screen = &screen;
    server.m_active = &primary;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_x = 1023;
    server.m_y = 100;
    server.m_switchScreen = &client;
    server.m_switchDir = kRight;
    server.m_switchWaitX = 16;
    server.m_switchWaitY = 100;

    server.handleSwitchWaitTimeout(Event(Event::kUnknown), NULL);

    EXPECT_EQ(&client, server.m_active);
    server.onMouseMoveSecondary(-17, 0);
    EXPECT_EQ(&primary, server.m_active);
    EXPECT_EQ(1u, client.enterCount);
    EXPECT_EQ(1u, primary.enterCount);
    EXPECT_GE(primary.enterX, 0);
    EXPECT_LT(primary.enterX, 1024);
    EXPECT_EQ(100, primary.enterY);
}

TEST(ServerReconnectTests, secondaryMotion_reanchorsActiveClientWhenLeaveFails)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");
    config.addScreen("other");
    ASSERT_TRUE(config.connect("client", kRight, 0.0f, 1.0f, "other", 0.0f, 1.0f));

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    NiceMock<MockPrimaryClient> primary;
    ON_CALL(primary, getToggleMask()).WillByDefault(Return(0));

    LeavingFailsClient client("client");
    RecordingClient other("other");
    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_clients.insert(std::make_pair(other.getName(), &other));
    server.m_clientSet.insert(&other);
    server.m_x = client.shapeX + client.shapeW - 2;
    server.m_y = 100;

    server.onMouseMoveSecondary(20, 0);

    EXPECT_EQ(&client, server.m_active);
    EXPECT_GE(server.m_x, client.shapeX);
    EXPECT_LT(server.m_x, client.shapeX + client.shapeW);
    EXPECT_EQ(100, server.m_y);
    EXPECT_EQ(0, server.m_xDelta);
    EXPECT_EQ(0, server.m_yDelta);
    EXPECT_EQ(NULL, server.m_switchScreen);
    EXPECT_EQ(1u, client.mouseMoveCount);
    EXPECT_EQ(server.m_x, client.mouseMoveX);
    EXPECT_EQ(server.m_y, client.mouseMoveY);
    EXPECT_EQ(0u, other.enterCount);
}

TEST(ServerReconnectTests, transactionalSwitchKeepsSourceLeaseUntilTargetReady)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    barrier::Screen screen(platformScreen, &events);
    EnterablePrimaryClient primary(&screen);
    TransactionalRecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_screen = &screen;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_active = &primary;
    server.m_x = 1023;
    server.m_y = 137;

    ASSERT_TRUE(server.switchScreen(&client, 0, 137, false, kRight));

    EXPECT_EQ(&primary, server.m_active);
    EXPECT_TRUE(server.m_inputHandoffPending);
    EXPECT_EQ(1u, client.prepareCount);
    EXPECT_EQ(0u, client.enterCount);
    EXPECT_EQ(0, client.preparedX);
    EXPECT_EQ(137, client.preparedY);

    BaseClientProxy::InputHandoffReadyInfo ready(client.preparedSeqNum, true);
    Event readyEvent(Event::kUnknown, &client, &ready, Event::kDontFreeData);
    server.handleInputHandoffReady(readyEvent, &client);

    EXPECT_EQ(&client, server.m_active);
    EXPECT_FALSE(server.m_inputHandoffPending);
    EXPECT_EQ(1u, client.enterCount);
    EXPECT_EQ(client.preparedSeqNum, client.enterSeqNum);

    server.handleInputHandoffReady(readyEvent, &client);

    EXPECT_EQ(&client, server.m_active);
    EXPECT_EQ(1u, client.enterCount);
}

TEST(ServerReconnectTests, repeatedSameEdgeMotionKeepsPreparedHandoff)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");
    ASSERT_TRUE(config.connect("primary", kLeft, 0.0f, 1.0f,
                               "client", 0.0f, 1.0f));
    ASSERT_TRUE(config.connect("client", kRight, 0.0f, 1.0f,
                               "primary", 0.0f, 1.0f));

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    barrier::Screen screen(platformScreen, &events);
    EnterablePrimaryClient primary(&screen);
    TransactionalRecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_screen = &screen;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_active = &primary;
    server.m_x = 1;
    server.m_y = 137;

    ASSERT_TRUE(server.onMouseMovePrimary(0, 137));
    const UInt32 preparedSeqNum = client.preparedSeqNum;
    EventQueueTimer* const pendingTimer = server.m_inputHandoffTimer;

    ASSERT_TRUE(server.onMouseMovePrimary(0, 140));

    EXPECT_EQ(&primary, server.m_active);
    EXPECT_TRUE(server.m_inputHandoffPending);
    EXPECT_EQ(&primary, server.m_inputHandoffSource);
    EXPECT_EQ(&client, server.m_inputHandoffTarget);
    EXPECT_EQ(preparedSeqNum, server.m_inputHandoffSeqNum);
    EXPECT_EQ(pendingTimer, server.m_inputHandoffTimer);
    EXPECT_EQ(1u, client.prepareCount);
    EXPECT_EQ(0u, client.abortCount);
    EXPECT_EQ(137, client.preparedY);
    EXPECT_EQ(NULL, server.m_switchScreen);
    EXPECT_EQ(kNoDirection, server.m_switchDir);

    BaseClientProxy::InputHandoffReadyInfo ready(preparedSeqNum, true);
    Event readyEvent(Event::kUnknown, &client, &ready, Event::kDontFreeData);
    server.handleInputHandoffReady(readyEvent, &client);

    EXPECT_EQ(&client, server.m_active);
    EXPECT_FALSE(server.m_inputHandoffPending);
    EXPECT_EQ(1u, client.enterCount);
    EXPECT_EQ(preparedSeqNum, client.enterSeqNum);
    EXPECT_EQ(0u, client.abortCount);
    EXPECT_TRUE(server.m_inputHandoffCommitted);
    EXPECT_FALSE(server.m_inputHandoffCommitAckPending);
    EXPECT_EQ(NULL, server.m_inputHandoffTimer);
    EXPECT_EQ(&primary, server.m_inputHandoffSource);
    EXPECT_EQ(&client, server.m_inputHandoffTarget);
}

TEST(ServerReconnectTests, nearEdgeBounceKeepsPreparedHandoffUntilPointerClearlyLeaves)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");
    ASSERT_TRUE(config.connect("primary", kLeft, 0.0f, 1.0f,
                               "client", 0.0f, 1.0f));
    ASSERT_TRUE(config.connect("client", kRight, 0.0f, 1.0f,
                               "primary", 0.0f, 1.0f));

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents,
                         clipboardEvents, serverEvents);

    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    barrier::Screen screen(platformScreen, &events);
    EnterablePrimaryClient primary(&screen);
    TransactionalRecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_screen = &screen;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_active = &primary;
    server.m_x = 1;
    server.m_y = 137;

    ASSERT_TRUE(server.onMouseMovePrimary(0, 137));
    ASSERT_TRUE(server.m_inputHandoffPending);
    const UInt32 preparedSeqNum = server.m_inputHandoffSeqNum;
    EventQueueTimer* const pendingTimer = server.m_inputHandoffTimer;

    EXPECT_FALSE(server.onMouseMovePrimary(16, 137));

    EXPECT_TRUE(server.m_inputHandoffPending);
    EXPECT_EQ(&primary, server.m_inputHandoffSource);
    EXPECT_EQ(&client, server.m_inputHandoffTarget);
    EXPECT_EQ(preparedSeqNum, server.m_inputHandoffSeqNum);
    EXPECT_EQ(pendingTimer, server.m_inputHandoffTimer);
    EXPECT_EQ(1u, client.prepareCount);
    EXPECT_EQ(0u, client.abortCount);

    EXPECT_FALSE(server.onMouseMovePrimary(64, 137));

    EXPECT_FALSE(server.m_inputHandoffPending);
    EXPECT_EQ(1u, client.abortCount);
    EXPECT_EQ(preparedSeqNum, client.abortedSeqNum);
    EXPECT_EQ(NULL, server.m_inputHandoffSource);
    EXPECT_EQ(NULL, server.m_inputHandoffTarget);
    EXPECT_EQ(NULL, server.m_inputHandoffTimer);
}

TEST(ServerReconnectTests, committedHandoffWaitsForMatchingPositiveAck)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");
    config.addScreen("other");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents,
                         clipboardEvents, serverEvents);

    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    barrier::Screen screen(platformScreen, &events);
    EnterablePrimaryClient primary(&screen);
    TransactionalRecordingClient client("client", true);
    TransactionalRecordingClient other("other", true);
    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_screen = &screen;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_clients.insert(std::make_pair(other.getName(), &other));
    server.m_clientSet.insert(&other);
    server.m_active = &primary;
    server.m_x = 1023;
    server.m_y = 137;

    ASSERT_TRUE(server.switchScreen(&client, 0, 137, false, kRight));
    const UInt32 seqNum = client.preparedSeqNum;
    BaseClientProxy::InputHandoffReadyInfo prepared(seqNum, true);
    Event preparedEvent(Event::kUnknown, &client, &prepared,
                        Event::kDontFreeData);
    server.handleInputHandoffReady(preparedEvent, &client);

    ASSERT_EQ(&client, server.m_active);
    ASSERT_TRUE(server.m_inputHandoffCommitted);
    ASSERT_TRUE(server.m_inputHandoffCommitAckPending);
    ASSERT_TRUE(server.m_inputHandoffTimer != NULL);

    BaseClientProxy::InputHandoffReadyInfo stale(seqNum - 1, true);
    Event staleEvent(Event::kUnknown, &client, &stale, Event::kDontFreeData);
    server.handleInputHandoffReady(staleEvent, &client);
    EXPECT_TRUE(server.m_inputHandoffCommitAckPending);

    BaseClientProxy::InputHandoffReadyInfo wrongPeer(seqNum, true);
    Event wrongPeerEvent(Event::kUnknown, &other, &wrongPeer,
                         Event::kDontFreeData);
    server.handleInputHandoffReady(wrongPeerEvent, &other);
    EXPECT_TRUE(server.m_inputHandoffCommitAckPending);

    BaseClientProxy::InputHandoffReadyInfo committed(seqNum, true);
    Event committedEvent(Event::kUnknown, &client, &committed,
                         Event::kDontFreeData);
    server.handleInputHandoffReady(committedEvent, &client);

    EXPECT_EQ(&client, server.m_active);
    EXPECT_FALSE(server.m_inputHandoffCommitted);
    EXPECT_FALSE(server.m_inputHandoffCommitAckPending);
    EXPECT_EQ(NULL, server.m_inputHandoffTimer);
    EXPECT_EQ(NULL, server.m_inputHandoffSource);
    EXPECT_EQ(NULL, server.m_inputHandoffTarget);
    EXPECT_EQ(0u, client.abortCount);
}

TEST(ServerReconnectTests, remoteSourceMustAcknowledgeRevokeBeforePrimaryEnter)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("source");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents,
                         clipboardEvents, serverEvents);

    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    barrier::Screen screen(platformScreen, &events);
    EnterablePrimaryClient primary(&screen);
    RevocableRecordingClient source("source");
    Server server;
    initializeServer(server, config, primary, events, source);
    server.m_screen = &screen;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_active = &source;
    server.m_seqNum = 41;
    source.inputEpoch = 41;
    server.m_x = 500;
    server.m_y = 250;

    ASSERT_TRUE(server.switchScreen(&primary, 100, 200, false,
                                    kNoDirection));

    ASSERT_TRUE(server.m_inputHandoffPending);
    ASSERT_TRUE(server.m_inputHandoffSourceRevokePending);
    EXPECT_EQ(&source, server.m_active);
    EXPECT_EQ(1u, source.revokeCount);
    EXPECT_EQ(server.m_inputHandoffSeqNum, source.revokeHandoffSeqNum);
    EXPECT_EQ(41u, source.revokeInputEpoch);
    EXPECT_EQ(0u, source.leaveCount);
    EXPECT_EQ(0u, primary.enterCount);

    BaseClientProxy::InputHandoffReadyInfo stale(
        source.revokeHandoffSeqNum - 1, true);
    Event staleEvent(Event::kUnknown, &source, &stale,
                     Event::kDontFreeData);
    server.handleInputHandoffReady(staleEvent, &source);
    EXPECT_EQ(&source, server.m_active);
    EXPECT_TRUE(server.m_inputHandoffSourceRevokePending);

    BaseClientProxy::InputHandoffReadyInfo revoked(
        source.revokeHandoffSeqNum, true);
    Event revokedEvent(Event::kUnknown, &source, &revoked,
                       Event::kDontFreeData);
    server.handleInputHandoffReady(revokedEvent, &source);

    EXPECT_EQ(&primary, server.m_active);
    EXPECT_EQ(0u, source.leaveCount);
    EXPECT_EQ(1u, primary.enterCount);
    EXPECT_FALSE(server.m_inputHandoffPending);
    EXPECT_FALSE(server.m_inputHandoffSourceRevokePending);
    EXPECT_EQ(NULL, server.m_inputHandoffTimer);
}

TEST(ServerReconnectTests, remoteTargetWaitsForPreparedSourceRevokeAck)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("source");
    config.addScreen("target");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents,
                         clipboardEvents, serverEvents);

    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    barrier::Screen screen(platformScreen, &events);
    EnterablePrimaryClient primary(&screen);
    RevocableRecordingClient source("source");
    TransactionalRecordingClient target("target", true);
    Server server;
    initializeServer(server, config, primary, events, source);
    server.m_screen = &screen;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_clients.insert(std::make_pair(target.getName(), &target));
    server.m_clientSet.insert(&target);
    server.m_active = &source;
    server.m_seqNum = 71;
    source.inputEpoch = 71;
    server.m_x = 500;
    server.m_y = 250;

    ASSERT_TRUE(server.switchScreen(&target, 30, 40, false, kRight));
    ASSERT_EQ(1u, target.prepareCount);
    ASSERT_EQ(0u, source.revokeCount);
    ASSERT_EQ(0u, target.enterCount);

    BaseClientProxy::InputHandoffReadyInfo targetReady(
        target.preparedSeqNum, true);
    Event targetReadyEvent(Event::kUnknown, &target, &targetReady,
                           Event::kDontFreeData);
    server.handleInputHandoffReady(targetReadyEvent, &target);

    ASSERT_TRUE(server.m_inputHandoffPending);
    ASSERT_TRUE(server.m_inputHandoffSourceRevokePending);
    EXPECT_EQ(1u, source.revokeCount);
    EXPECT_EQ(71u, source.revokeInputEpoch);
    EXPECT_EQ(0u, source.leaveCount);
    EXPECT_EQ(0u, target.enterCount);

    server.noSwitch(512, 250);
    EXPECT_TRUE(server.m_inputHandoffPending);
    EXPECT_TRUE(server.m_inputHandoffSourceRevokePending);
    EXPECT_EQ(0u, target.abortCount);

    BaseClientProxy::InputHandoffReadyInfo sourceRevoked(
        source.revokeHandoffSeqNum, true);
    Event sourceRevokedEvent(Event::kUnknown, &source, &sourceRevoked,
                             Event::kDontFreeData);
    server.handleInputHandoffReady(sourceRevokedEvent, &source);

    EXPECT_EQ(&target, server.m_active);
    EXPECT_EQ(0u, source.leaveCount);
    EXPECT_EQ(1u, target.enterCount);
    EXPECT_TRUE(server.m_inputHandoffCommitAckPending);

    BaseClientProxy::InputHandoffReadyInfo targetCommitted(
        target.enterSeqNum, true);
    Event targetCommittedEvent(Event::kUnknown, &target, &targetCommitted,
                               Event::kDontFreeData);
    server.handleInputHandoffReady(targetCommittedEvent, &target);
    EXPECT_FALSE(server.m_inputHandoffCommitted);
    EXPECT_FALSE(server.m_inputHandoffCommitAckPending);
}

TEST(ServerReconnectTests, rejectedSourceRevokeKeepsSourceLeaseAndAbortsTarget)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("source");
    config.addScreen("target");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents,
                         clipboardEvents, serverEvents);

    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    barrier::Screen screen(platformScreen, &events);
    EnterablePrimaryClient primary(&screen);
    RevocableRecordingClient source("source");
    TransactionalRecordingClient target("target", true);
    Server server;
    initializeServer(server, config, primary, events, source);
    server.m_screen = &screen;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_clients.insert(std::make_pair(target.getName(), &target));
    server.m_clientSet.insert(&target);
    server.m_active = &source;
    server.m_seqNum = 91;
    source.inputEpoch = 91;

    ASSERT_TRUE(server.switchScreen(&target, 30, 40, false, kRight));
    BaseClientProxy::InputHandoffReadyInfo targetReady(
        target.preparedSeqNum, true);
    Event targetReadyEvent(Event::kUnknown, &target, &targetReady,
                           Event::kDontFreeData);
    server.handleInputHandoffReady(targetReadyEvent, &target);
    ASSERT_TRUE(server.m_inputHandoffSourceRevokePending);

    BaseClientProxy::InputHandoffReadyInfo rejected(
        source.revokeHandoffSeqNum, false);
    Event rejectedEvent(Event::kUnknown, &source, &rejected,
                        Event::kDontFreeData);
    server.handleInputHandoffReady(rejectedEvent, &source);

    EXPECT_EQ(&source, server.m_active);
    EXPECT_EQ(0u, source.leaveCount);
    EXPECT_EQ(0u, target.enterCount);
    EXPECT_EQ(1u, target.abortCount);
    EXPECT_FALSE(server.m_inputHandoffPending);
    EXPECT_FALSE(server.m_inputHandoffSourceRevokePending);
    EXPECT_EQ(NULL, server.m_inputHandoffTimer);
}

TEST(ServerReconnectTests, canceledPrepareDoesNotAdvanceSourceLeaseEpoch)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("source");
    config.addScreen("target");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents,
                         clipboardEvents, serverEvents);

    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    barrier::Screen screen(platformScreen, &events);
    EnterablePrimaryClient primary(&screen);
    RevocableRecordingClient source("source");
    TransactionalRecordingClient target("target", true);
    Server server;
    initializeServer(server, config, primary, events, source);
    server.m_screen = &screen;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_clients.insert(std::make_pair(target.getName(), &target));
    server.m_clientSet.insert(&target);
    server.m_active = &source;
    server.m_seqNum = 41;
    source.inputEpoch = 41;
    server.m_x = 1023;
    server.m_y = 250;

    ASSERT_TRUE(server.switchScreen(&target, 0, 250, false, kRight));
    ASSERT_EQ(42u, target.preparedSeqNum);
    server.noSwitch(512, 250);
    ASSERT_FALSE(server.m_inputHandoffPending);
    ASSERT_EQ(1u, target.abortCount);

    ASSERT_TRUE(server.switchScreen(&target, 0, 250, false, kRight));
    ASSERT_EQ(43u, target.preparedSeqNum);
    BaseClientProxy::InputHandoffReadyInfo ready(
        target.preparedSeqNum, true);
    Event readyEvent(Event::kUnknown, &target, &ready,
                     Event::kDontFreeData);
    server.handleInputHandoffReady(readyEvent, &target);

    ASSERT_TRUE(server.m_inputHandoffSourceRevokePending);
    EXPECT_EQ(41u, source.revokeInputEpoch);
    EXPECT_EQ(43u, source.revokeHandoffSeqNum);
    EXPECT_EQ(&source, server.m_active);
}

TEST(ServerReconnectTests, targetDisconnectAfterRevokeRedirectsLeaseToPrimary)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("source");
    config.addScreen("target");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents,
                         clipboardEvents, serverEvents);

    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    barrier::Screen screen(platformScreen, &events);
    EnterablePrimaryClient primary(&screen);
    RevocableRecordingClient source("source");
    TransactionalRecordingClient target("target", true);
    Server server;
    initializeServer(server, config, primary, events, source);
    server.m_screen = &screen;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_clients.insert(std::make_pair(target.getName(), &target));
    server.m_clientSet.insert(&target);
    server.m_active = &source;
    server.m_seqNum = 51;
    source.inputEpoch = 51;
    server.m_x = 500;
    server.m_y = 250;

    ASSERT_TRUE(server.switchScreen(&target, 0, 250, false, kRight));
    BaseClientProxy::InputHandoffReadyInfo ready(
        target.preparedSeqNum, true);
    Event readyEvent(Event::kUnknown, &target, &ready,
                     Event::kDontFreeData);
    server.handleInputHandoffReady(readyEvent, &target);
    ASSERT_TRUE(server.m_inputHandoffSourceRevokePending);

    ASSERT_TRUE(server.removeClient(&target));
    EXPECT_TRUE(server.m_inputHandoffPending);
    EXPECT_TRUE(server.m_inputHandoffSourceRevokePending);
    EXPECT_EQ(&primary, server.m_inputHandoffTarget);
    EXPECT_EQ(&source, server.m_active);

    BaseClientProxy::InputHandoffReadyInfo revoked(
        source.revokeHandoffSeqNum, true);
    Event revokedEvent(Event::kUnknown, &source, &revoked,
                       Event::kDontFreeData);
    server.handleInputHandoffReady(revokedEvent, &source);

    EXPECT_EQ(&primary, server.m_active);
    EXPECT_EQ(1u, primary.enterCount);
    EXPECT_EQ(0u, source.leaveCount);
    EXPECT_FALSE(server.m_inputHandoffPending);
    EXPECT_FALSE(server.m_inputHandoffSourceRevokePending);
    EXPECT_EQ(NULL, server.m_inputHandoffTimer);
}

TEST(ServerReconnectTests, screensaverActivationPreservesFlagThroughSourceRevoke)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("source");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents,
                         clipboardEvents, serverEvents);

    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    barrier::Screen screen(platformScreen, &events);
    EnterablePrimaryClient primary(&screen);
    RevocableRecordingClient source("source");
    Server server;
    initializeServer(server, config, primary, events, source);
    server.m_screen = &screen;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_active = &source;
    server.m_seqNum = 61;
    source.inputEpoch = 61;
    primary.enterForScreensaver = false;

    server.onScreensaver(true);

    ASSERT_TRUE(server.m_inputHandoffSourceRevokePending);
    ASSERT_EQ(0u, primary.enterCount);
    ASSERT_EQ(&source, server.m_activeSaver);

    BaseClientProxy::InputHandoffReadyInfo revoked(
        source.revokeHandoffSeqNum, true);
    Event revokedEvent(Event::kUnknown, &source, &revoked,
                       Event::kDontFreeData);
    server.handleInputHandoffReady(revokedEvent, &source);

    EXPECT_EQ(&primary, server.m_active);
    EXPECT_EQ(1u, primary.enterCount);
    EXPECT_TRUE(primary.enterForScreensaver);
    EXPECT_EQ(&source, server.m_activeSaver);
}

TEST(ServerReconnectTests, sourceRevokeTimeoutFencesSourceWithoutGrantingTarget)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("source");
    config.addScreen("target");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents,
                         clipboardEvents, serverEvents);

    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    barrier::Screen screen(platformScreen, &events);
    EnterablePrimaryClient primary(&screen);
    RevocableRecordingClient source("source");
    TransactionalRecordingClient target("target", true);
    Server server;
    initializeServer(server, config, primary, events, source);
    server.m_screen = &screen;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_clients.insert(std::make_pair(target.getName(), &target));
    server.m_clientSet.insert(&target);
    server.m_active = &source;
    server.m_seqNum = 81;
    source.inputEpoch = 81;

    ASSERT_TRUE(server.switchScreen(&target, 0, 250, false, kRight));
    BaseClientProxy::InputHandoffReadyInfo ready(
        target.preparedSeqNum, true);
    Event readyEvent(Event::kUnknown, &target, &ready,
                     Event::kDontFreeData);
    server.handleInputHandoffReady(readyEvent, &target);
    ASSERT_TRUE(server.m_inputHandoffSourceRevokePending);

    server.handleInputHandoffTimeout(Event(), NULL);

    EXPECT_EQ(&primary, server.m_active);
    EXPECT_EQ(0u, target.enterCount);
    EXPECT_EQ(1u, target.abortCount);
    EXPECT_EQ(0u, server.m_clientSet.count(&source));
    EXPECT_FALSE(server.m_inputHandoffPending);
    EXPECT_FALSE(server.m_inputHandoffSourceRevokePending);
}

TEST(ServerReconnectTests, handoffTimersBoundEdgeWaitAndCoverWindowsCommitBudget)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents,
                         clipboardEvents, serverEvents);

    std::vector<double> timerIntervals;
    EXPECT_CALL(events, newOneShotTimer(_, _))
        .WillRepeatedly(Invoke([&timerIntervals](double interval, void*) {
            timerIntervals.push_back(interval);
            return reinterpret_cast<EventQueueTimer*>(1);
        }));

    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    barrier::Screen screen(platformScreen, &events);
    EnterablePrimaryClient primary(&screen);
    TransactionalRecordingClient client("client", true);
    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_screen = &screen;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_active = &primary;

    ASSERT_TRUE(server.switchScreen(&client, 0, 137, false, kRight));
    BaseClientProxy::InputHandoffReadyInfo prepared(
        client.preparedSeqNum, true);
    Event preparedEvent(Event::kUnknown, &client, &prepared,
                        Event::kDontFreeData);
    server.handleInputHandoffReady(preparedEvent, &client);

    ASSERT_EQ(2u, timerIntervals.size());
    EXPECT_GE(timerIntervals[0], 1.5);
    EXPECT_LE(timerIntervals[0], 2.0);
    EXPECT_GE(timerIntervals[1], 1.5);
    EXPECT_LE(timerIntervals[1], 2.0);
}

TEST(ServerReconnectTests, committedHandoffAckTimeoutRollsBackToSource)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents,
                         clipboardEvents, serverEvents);

    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    barrier::Screen screen(platformScreen, &events);
    EnterablePrimaryClient primary(&screen);
    TransactionalRecordingClient client("client", true);
    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_screen = &screen;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_active = &primary;
    server.m_x = 1023;
    server.m_y = 137;

    ASSERT_TRUE(server.switchScreen(&client, 0, 137, false, kRight));
    const UInt32 seqNum = client.preparedSeqNum;
    BaseClientProxy::InputHandoffReadyInfo prepared(seqNum, true);
    Event preparedEvent(Event::kUnknown, &client, &prepared,
                        Event::kDontFreeData);
    server.handleInputHandoffReady(preparedEvent, &client);
    ASSERT_EQ(&client, server.m_active);
    ASSERT_TRUE(server.m_inputHandoffCommitAckPending);

    server.handleInputHandoffTimeout(Event(), NULL);

    EXPECT_EQ(&primary, server.m_active);
    EXPECT_EQ(1u, primary.enterCount);
    EXPECT_EQ(0u, client.abortCount);
    EXPECT_EQ(1u, client.leaveCount);
    EXPECT_FALSE(server.m_inputHandoffCommitted);
    EXPECT_FALSE(server.m_inputHandoffCommitAckPending);
    EXPECT_EQ(NULL, server.m_inputHandoffTimer);
    EXPECT_EQ(NULL, server.m_inputHandoffSource);
    EXPECT_EQ(NULL, server.m_inputHandoffTarget);

    BaseClientProxy::InputHandoffReadyInfo lateAck(seqNum, true);
    Event lateAckEvent(Event::kUnknown, &client, &lateAck,
                       Event::kDontFreeData);
    server.handleInputHandoffReady(lateAckEvent, &client);
    EXPECT_EQ(&primary, server.m_active);
    EXPECT_EQ(1u, primary.enterCount);
    EXPECT_EQ(1u, client.enterCount);
    EXPECT_EQ(1u, client.leaveCount);
}

TEST(ServerReconnectTests, directRemoteSwitchWaitsForMatchingCommitAck)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents,
                         clipboardEvents, serverEvents);

    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    barrier::Screen screen(platformScreen, &events);
    EnterablePrimaryClient primary(&screen);
    TransactionalRecordingClient client("client", true);
    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_screen = &screen;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_active = &primary;
    server.m_x = 777;
    server.m_y = 321;

    ASSERT_TRUE(server.switchScreen(&client, 30, 40, false,
                                    kNoDirection));

    ASSERT_EQ(&client, server.m_active);
    EXPECT_EQ(0u, client.prepareCount);
    ASSERT_EQ(1u, client.enterCount);
    EXPECT_TRUE(server.m_inputHandoffCommitted);
    EXPECT_TRUE(server.m_inputHandoffCommitAckPending);
    EXPECT_EQ(&primary, server.m_inputHandoffSource);
    EXPECT_EQ(&client, server.m_inputHandoffTarget);
    EXPECT_EQ(client.enterSeqNum, server.m_inputHandoffSeqNum);
    EXPECT_EQ(777, server.m_inputHandoffSourceX);
    EXPECT_EQ(321, server.m_inputHandoffSourceY);

    BaseClientProxy::InputHandoffReadyInfo stale(
        client.enterSeqNum - 1, true);
    Event staleEvent(Event::kUnknown, &client, &stale,
                     Event::kDontFreeData);
    server.handleInputHandoffReady(staleEvent, &client);
    EXPECT_TRUE(server.m_inputHandoffCommitAckPending);

    BaseClientProxy::InputHandoffReadyInfo committed(
        client.enterSeqNum, true);
    Event committedEvent(Event::kUnknown, &client, &committed,
                         Event::kDontFreeData);
    server.handleInputHandoffReady(committedEvent, &client);

    EXPECT_EQ(&client, server.m_active);
    EXPECT_FALSE(server.m_inputHandoffCommitted);
    EXPECT_FALSE(server.m_inputHandoffCommitAckPending);
    EXPECT_EQ(NULL, server.m_inputHandoffTimer);
}

TEST(ServerReconnectTests, directLegacyRemoteFailureRollsBackWithoutAckTimer)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents,
                         clipboardEvents, serverEvents);

    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    barrier::Screen screen(platformScreen, &events);
    EnterablePrimaryClient primary(&screen);
    TransactionalRecordingClient client("client", false);
    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_screen = &screen;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_active = &primary;

    ASSERT_TRUE(server.switchScreen(&client, 30, 40, false,
                                    kNoDirection));

    EXPECT_EQ(&client, server.m_active);
    EXPECT_EQ(0u, client.prepareCount);
    EXPECT_EQ(1u, client.enterCount);
    EXPECT_TRUE(server.m_inputHandoffCommitted);
    EXPECT_FALSE(server.m_inputHandoffCommitAckPending);
    EXPECT_EQ(NULL, server.m_inputHandoffTimer);
    EXPECT_EQ(&primary, server.m_inputHandoffSource);
    EXPECT_EQ(&client, server.m_inputHandoffTarget);

    BaseClientProxy::InputHandoffReadyInfo rejected(
        client.enterSeqNum, false);
    Event rejectedEvent(Event::kUnknown, &client, &rejected,
                        Event::kDontFreeData);
    server.handleInputHandoffReady(rejectedEvent, &client);

    EXPECT_EQ(&primary, server.m_active);
    EXPECT_EQ(1u, client.leaveCount);
    EXPECT_EQ(1u, primary.enterCount);
    EXPECT_FALSE(server.m_inputHandoffCommitted);
    EXPECT_FALSE(server.m_inputHandoffCommitAckPending);
}

TEST(ServerReconnectTests, legacyTargetRejectsAfterSourceDisconnectReturnsPrimary)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("source");
    config.addScreen("target");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents,
                         clipboardEvents, serverEvents);

    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    barrier::Screen screen(platformScreen, &events);
    EnterablePrimaryClient primary(&screen);
    RecordingClient source("source");
    TransactionalRecordingClient target("target", false);
    Server server;
    initializeServer(server, config, primary, events, source);
    server.m_screen = &screen;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_clients.insert(std::make_pair(target.getName(), &target));
    server.m_clientSet.insert(&target);
    server.m_active = &source;

    ASSERT_TRUE(server.switchScreen(&target, 30, 40, false,
                                    kNoDirection));
    const UInt32 seqNum = target.enterSeqNum;
    ASSERT_TRUE(server.m_inputHandoffCommitted);
    ASSERT_FALSE(server.m_inputHandoffCommitAckPending);

    ASSERT_TRUE(server.removeClient(&source));
    ASSERT_TRUE(server.m_inputHandoffCommitted);
    ASSERT_EQ(NULL, server.m_inputHandoffSource);
    ASSERT_EQ(&target, server.m_inputHandoffTarget);

    BaseClientProxy::InputHandoffReadyInfo rejected(seqNum, false);
    Event rejectedEvent(Event::kUnknown, &target, &rejected,
                        Event::kDontFreeData);
    server.handleInputHandoffReady(rejectedEvent, &target);

    EXPECT_EQ(&primary, server.m_active);
    EXPECT_EQ(1u, target.leaveCount);
    EXPECT_EQ(1u, primary.enterCount);
    EXPECT_FALSE(server.m_inputHandoffCommitted);
    EXPECT_FALSE(server.m_inputHandoffCommitAckPending);
}

TEST(ServerReconnectTests, directRemoteCommitRejectionRollsBackToPrimary)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents,
                         clipboardEvents, serverEvents);

    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    barrier::Screen screen(platformScreen, &events);
    EnterablePrimaryClient primary(&screen);
    TransactionalRecordingClient client("client", true);
    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_screen = &screen;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_active = &primary;
    server.m_x = 700;
    server.m_y = 300;

    ASSERT_TRUE(server.switchScreen(&client, 30, 40, false,
                                    kNoDirection));
    const UInt32 seqNum = client.enterSeqNum;
    BaseClientProxy::InputHandoffReadyInfo rejected(seqNum, false);
    Event rejectedEvent(Event::kUnknown, &client, &rejected,
                        Event::kDontFreeData);
    server.handleInputHandoffReady(rejectedEvent, &client);

    EXPECT_EQ(&primary, server.m_active);
    EXPECT_EQ(1u, client.leaveCount);
    EXPECT_EQ(1u, primary.enterCount);
    EXPECT_EQ(700, primary.enterX);
    EXPECT_EQ(300, primary.enterY);
    EXPECT_FALSE(server.m_inputHandoffCommitted);
    EXPECT_FALSE(server.m_inputHandoffCommitAckPending);
    EXPECT_EQ(NULL, server.m_inputHandoffTimer);
}

TEST(ServerReconnectTests, directRemoteCommitTimeoutRollsBackAndIgnoresLateAck)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents,
                         clipboardEvents, serverEvents);

    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    barrier::Screen screen(platformScreen, &events);
    EnterablePrimaryClient primary(&screen);
    TransactionalRecordingClient client("client", true);
    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_screen = &screen;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_active = &primary;
    server.m_x = 701;
    server.m_y = 301;

    ASSERT_TRUE(server.switchScreen(&client, 30, 40, false,
                                    kNoDirection));
    const UInt32 seqNum = client.enterSeqNum;
    ASSERT_TRUE(server.m_inputHandoffCommitAckPending);

    server.handleInputHandoffTimeout(Event(), NULL);

    ASSERT_EQ(&primary, server.m_active);
    ASSERT_EQ(1u, client.leaveCount);
    ASSERT_EQ(1u, primary.enterCount);
    EXPECT_FALSE(server.m_inputHandoffCommitted);
    EXPECT_FALSE(server.m_inputHandoffCommitAckPending);

    BaseClientProxy::InputHandoffReadyInfo late(seqNum, true);
    Event lateEvent(Event::kUnknown, &client, &late,
                    Event::kDontFreeData);
    server.handleInputHandoffReady(lateEvent, &client);

    EXPECT_EQ(&primary, server.m_active);
    EXPECT_EQ(1u, primary.enterCount);
    EXPECT_EQ(1u, client.enterCount);
    EXPECT_EQ(1u, client.leaveCount);
}

TEST(ServerReconnectTests, directRemoteToRemoteRollbackRequiresSourceAck)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("source");
    config.addScreen("target");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents,
                         clipboardEvents, serverEvents);

    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    barrier::Screen screen(platformScreen, &events);
    EnterablePrimaryClient primary(&screen);
    TransactionalRecordingClient source("source", true);
    TransactionalRecordingClient target("target", true);
    Server server;
    initializeServer(server, config, primary, events, source);
    server.m_screen = &screen;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_clients.insert(std::make_pair(target.getName(), &target));
    server.m_clientSet.insert(&target);
    server.m_active = &source;
    server.m_x = 500;
    server.m_y = 250;

    ASSERT_TRUE(server.switchScreen(&target, 30, 40, false,
                                    kNoDirection));
    const UInt32 targetSeqNum = target.enterSeqNum;
    ASSERT_TRUE(server.m_inputHandoffCommitAckPending);
    ASSERT_EQ(&source, server.m_inputHandoffSource);

    BaseClientProxy::InputHandoffReadyInfo targetRejected(
        targetSeqNum, false);
    Event targetRejectedEvent(Event::kUnknown, &target, &targetRejected,
                              Event::kDontFreeData);
    server.handleInputHandoffReady(targetRejectedEvent, &target);

    ASSERT_EQ(&source, server.m_active);
    ASSERT_EQ(1u, source.enterCount);
    ASSERT_TRUE(server.m_inputHandoffCommitAckPending);
    EXPECT_EQ(&primary, server.m_inputHandoffSource);
    EXPECT_EQ(&source, server.m_inputHandoffTarget);
    EXPECT_EQ(source.enterSeqNum, server.m_inputHandoffSeqNum);

    BaseClientProxy::InputHandoffReadyInfo sourceCommitted(
        source.enterSeqNum, true);
    Event sourceCommittedEvent(Event::kUnknown, &source, &sourceCommitted,
                               Event::kDontFreeData);
    server.handleInputHandoffReady(sourceCommittedEvent, &source);

    EXPECT_EQ(&source, server.m_active);
    EXPECT_FALSE(server.m_inputHandoffCommitted);
    EXPECT_FALSE(server.m_inputHandoffCommitAckPending);
    EXPECT_EQ(0u, primary.enterCount);
}

TEST(ServerReconnectTests, rejectedRemoteRollbackDoesNotBounceToBadTarget)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("source");
    config.addScreen("target");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents,
                         clipboardEvents, serverEvents);

    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    barrier::Screen screen(platformScreen, &events);
    EnterablePrimaryClient primary(&screen);
    TransactionalRecordingClient source("source", true);
    TransactionalRecordingClient target("target", true);
    Server server;
    initializeServer(server, config, primary, events, source);
    server.m_screen = &screen;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_clients.insert(std::make_pair(target.getName(), &target));
    server.m_clientSet.insert(&target);
    server.m_active = &source;
    server.m_x = 500;
    server.m_y = 250;

    ASSERT_TRUE(server.switchScreen(&target, 30, 40, false,
                                    kNoDirection));
    BaseClientProxy::InputHandoffReadyInfo targetRejected(
        target.enterSeqNum, false);
    Event targetRejectedEvent(Event::kUnknown, &target, &targetRejected,
                              Event::kDontFreeData);
    server.handleInputHandoffReady(targetRejectedEvent, &target);
    ASSERT_EQ(&source, server.m_active);
    ASSERT_TRUE(server.m_inputHandoffCommitAckPending);

    BaseClientProxy::InputHandoffReadyInfo sourceRejected(
        source.enterSeqNum, false);
    Event sourceRejectedEvent(Event::kUnknown, &source, &sourceRejected,
                              Event::kDontFreeData);
    server.handleInputHandoffReady(sourceRejectedEvent, &source);

    EXPECT_EQ(&primary, server.m_active);
    EXPECT_EQ(1u, target.enterCount);
    EXPECT_EQ(1u, source.enterCount);
    EXPECT_EQ(1u, primary.enterCount);
    EXPECT_EQ(1u, target.leaveCount);
    EXPECT_EQ(2u, source.leaveCount);
    EXPECT_FALSE(server.m_inputHandoffCommitted);
    EXPECT_FALSE(server.m_inputHandoffCommitAckPending);
}

TEST(ServerReconnectTests, switchBackToSourceDuringCommitWaitRollsBackImmediately)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents,
                         clipboardEvents, serverEvents);

    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    barrier::Screen screen(platformScreen, &events);
    EnterablePrimaryClient primary(&screen);
    TransactionalRecordingClient client("client", true);
    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_screen = &screen;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_active = &primary;
    server.m_x = 1023;
    server.m_y = 137;

    ASSERT_TRUE(server.switchScreen(&client, 0, 137, false, kRight));
    const UInt32 seqNum = client.preparedSeqNum;
    BaseClientProxy::InputHandoffReadyInfo prepared(seqNum, true);
    Event preparedEvent(Event::kUnknown, &client, &prepared,
                        Event::kDontFreeData);
    server.handleInputHandoffReady(preparedEvent, &client);
    ASSERT_EQ(&client, server.m_active);
    ASSERT_TRUE(server.m_inputHandoffCommitAckPending);

    EXPECT_TRUE(server.switchScreen(&primary, 1007, 137, false,
                                    kNoDirection));

    EXPECT_EQ(&primary, server.m_active);
    EXPECT_EQ(1u, client.leaveCount);
    EXPECT_EQ(1u, primary.enterCount);
    EXPECT_FALSE(server.m_inputHandoffCommitted);
    EXPECT_FALSE(server.m_inputHandoffCommitAckPending);
    EXPECT_EQ(NULL, server.m_inputHandoffTimer);
    EXPECT_EQ(NULL, server.m_inputHandoffSource);
    EXPECT_EQ(NULL, server.m_inputHandoffTarget);
}

TEST(ServerReconnectTests, largeReverseMotionReturnsPrimaryDuringCommitAckWait)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");
    ASSERT_TRUE(config.connect("primary", kLeft, 0.0f, 1.0f,
                               "client", 0.0f, 1.0f));
    ASSERT_TRUE(config.connect("client", kRight, 0.0f, 1.0f,
                               "primary", 0.0f, 1.0f));

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents,
                         clipboardEvents, serverEvents);

    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    barrier::Screen screen(platformScreen, &events);
    EnterablePrimaryClient primary(&screen);
    TransactionalRecordingClient client("client", true);
    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_screen = &screen;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_active = &primary;
    server.m_x = 1;
    server.m_y = 137;

    ASSERT_TRUE(server.onMouseMovePrimary(0, 137));
    const UInt32 seqNum = client.preparedSeqNum;
    BaseClientProxy::InputHandoffReadyInfo prepared(seqNum, true);
    Event preparedEvent(Event::kUnknown, &client, &prepared,
                        Event::kDontFreeData);
    server.handleInputHandoffReady(preparedEvent, &client);
    ASSERT_EQ(&client, server.m_active);
    ASSERT_TRUE(server.m_inputHandoffCommitAckPending);
    // A deliberate return must not wait for the commit acknowledgment or a
    // second motion event. This is the live path that previously stranded the
    // hidden primary cursor at its center warp.
    server.onMouseMoveSecondary(256, 0);

    EXPECT_EQ(&primary, server.m_active);
    EXPECT_EQ(1u, client.enterCount);
    EXPECT_EQ(1u, client.leaveCount);
    EXPECT_EQ(1u, primary.enterCount);
    EXPECT_FALSE(server.m_inputHandoffPending);
    EXPECT_FALSE(server.m_inputHandoffCommitted);
    EXPECT_FALSE(server.m_inputHandoffCommitAckPending);
    EXPECT_EQ(NULL, server.m_inputHandoffTimer);
    EXPECT_EQ(NULL, server.m_inputHandoffSource);
    EXPECT_EQ(NULL, server.m_inputHandoffTarget);

    BaseClientProxy::InputHandoffReadyInfo lateAck(seqNum, true);
    Event lateAckEvent(Event::kUnknown, &client, &lateAck,
                       Event::kDontFreeData);
    server.handleInputHandoffReady(lateAckEvent, &client);

    EXPECT_EQ(&primary, server.m_active);
    EXPECT_EQ(1u, client.leaveCount);
    EXPECT_EQ(1u, primary.enterCount);
    EXPECT_FALSE(server.m_inputHandoffCommitAckPending);
}

TEST(ServerReconnectTests, reverseDuringCommitWaitDoesNotReanchorRevocableClient)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");
    ASSERT_TRUE(config.connect("primary", kLeft, 0.0f, 1.0f,
                               "client", 0.0f, 1.0f));
    ASSERT_TRUE(config.connect("client", kRight, 0.0f, 1.0f,
                               "primary", 0.0f, 1.0f));

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents,
                         clipboardEvents, serverEvents);

    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    barrier::Screen screen(platformScreen, &events);
    EnterablePrimaryClient primary(&screen);
    HandoffInputClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_screen = &screen;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_active = &primary;
    server.m_x = 1;
    server.m_y = 137;

    ASSERT_TRUE(server.onMouseMovePrimary(0, 137));
    const UInt32 commitSeqNum = client.preparedSeqNum;
    BaseClientProxy::InputHandoffReadyInfo committed(commitSeqNum, true);
    Event committedEvent(Event::kUnknown, &client, &committed,
                         Event::kDontFreeData);
    server.handleInputHandoffReady(committedEvent, &client);
    ASSERT_EQ(&client, server.m_active);
    ASSERT_TRUE(server.m_inputHandoffCommitAckPending);
    ASSERT_TRUE(client.input.empty());

    // Honor the first deliberate return without waiting for commit ACK, but
    // keep the old target fenced while its asynchronous revoke is pending.
    server.onMouseMoveSecondary(256, 0);
    ASSERT_EQ(1u, client.revokeCount);
    const UInt32 revokeSeqNum = client.revokeHandoffSeqNum;
    EXPECT_NE(commitSeqNum, revokeSeqNum);
    EXPECT_EQ(commitSeqNum, client.revokeInputEpoch);
    ASSERT_TRUE(server.m_inputHandoffSourceRevokePending);
    EXPECT_EQ(&client, server.m_active);
    EXPECT_EQ(0u, primary.enterCount);
    EXPECT_TRUE(client.input.empty());

    // The late commit ACK belongs to the superseded transaction, not revoke.
    server.handleInputHandoffReady(committedEvent, &client);
    EXPECT_TRUE(server.m_inputHandoffSourceRevokePending);
    EXPECT_EQ(revokeSeqNum, server.m_inputHandoffSeqNum);
    EXPECT_EQ(&client, server.m_active);
    EXPECT_EQ(0u, primary.enterCount);
    EXPECT_TRUE(client.input.empty());

    BaseClientProxy::InputHandoffReadyInfo revoked(revokeSeqNum, true);
    Event revokedEvent(Event::kUnknown, &client, &revoked,
                       Event::kDontFreeData);
    server.handleInputHandoffReady(revokedEvent, &client);
    EXPECT_EQ(&primary, server.m_active);
    EXPECT_EQ(1u, primary.enterCount);
    EXPECT_EQ(1u, client.enterCount);
    EXPECT_TRUE(client.input.empty());
    EXPECT_FALSE(server.m_inputHandoffPending);
    EXPECT_FALSE(server.m_inputHandoffSourceRevokePending);
    EXPECT_FALSE(server.m_inputHandoffCommitAckPending);

    server.handleInputHandoffReady(committedEvent, &client);
    server.handleInputHandoffReady(revokedEvent, &client);
    EXPECT_EQ(&primary, server.m_active);
    EXPECT_EQ(1u, primary.enterCount);
    EXPECT_EQ(1u, client.revokeCount);
}

TEST(ServerReconnectTests, staleCommitAckCannotBreakImmediateSecondHandoff)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");
    ASSERT_TRUE(config.connect("primary", kLeft, 0.0f, 1.0f,
                               "client", 0.0f, 1.0f));
    ASSERT_TRUE(config.connect("client", kRight, 0.0f, 1.0f,
                               "primary", 0.0f, 1.0f));

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents,
                         clipboardEvents, serverEvents);

    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    barrier::Screen screen(platformScreen, &events);
    EnterablePrimaryClient primary(&screen);
    TransactionalRecordingClient client("client", true);
    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_screen = &screen;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_active = &primary;
    server.m_x = 1;
    server.m_y = 137;

    ASSERT_TRUE(server.onMouseMovePrimary(0, 137));
    const UInt32 firstSeqNum = client.preparedSeqNum;
    BaseClientProxy::InputHandoffReadyInfo firstReady(firstSeqNum, true);
    Event firstReadyEvent(Event::kUnknown, &client, &firstReady,
                          Event::kDontFreeData);
    server.handleInputHandoffReady(firstReadyEvent, &client);
    ASSERT_EQ(&client, server.m_active);
    ASSERT_TRUE(server.m_inputHandoffCommitAckPending);

    server.onMouseMoveSecondary(-160, 0);
    ASSERT_EQ(&client, server.m_active);
    server.onMouseMoveSecondary(177, 0);
    ASSERT_EQ(&primary, server.m_active);
    ASSERT_EQ(16, primary.enterX);
    ASSERT_FALSE(server.m_inputHandoffPending);
    ASSERT_FALSE(server.m_inputHandoffCommitted);
    ASSERT_FALSE(server.m_inputHandoffCommitAckPending);
    ASSERT_EQ(NULL, server.m_inputHandoffTimer);

    ASSERT_TRUE(server.onMouseMovePrimary(0, 137));
    const UInt32 secondSeqNum = client.preparedSeqNum;
    ASSERT_NE(firstSeqNum, secondSeqNum);
    ASSERT_TRUE(server.m_inputHandoffPending);
    ASSERT_EQ(&primary, server.m_active);

    BaseClientProxy::InputHandoffReadyInfo staleAck(firstSeqNum, true);
    Event staleAckEvent(Event::kUnknown, &client, &staleAck,
                        Event::kDontFreeData);
    server.handleInputHandoffReady(staleAckEvent, &client);
    ASSERT_TRUE(server.m_inputHandoffPending);
    ASSERT_EQ(secondSeqNum, server.m_inputHandoffSeqNum);
    ASSERT_EQ(&primary, server.m_active);
    ASSERT_EQ(1u, client.enterCount);

    BaseClientProxy::InputHandoffReadyInfo secondReady(secondSeqNum, true);
    Event secondReadyEvent(Event::kUnknown, &client, &secondReady,
                           Event::kDontFreeData);
    server.handleInputHandoffReady(secondReadyEvent, &client);
    ASSERT_EQ(&client, server.m_active);
    ASSERT_TRUE(server.m_inputHandoffCommitAckPending);

    BaseClientProxy::InputHandoffReadyInfo staleReject(firstSeqNum, false);
    Event staleRejectEvent(Event::kUnknown, &client, &staleReject,
                           Event::kDontFreeData);
    server.handleInputHandoffReady(staleRejectEvent, &client);
    ASSERT_EQ(&client, server.m_active);
    ASSERT_TRUE(server.m_inputHandoffCommitAckPending);
    ASSERT_EQ(secondSeqNum, server.m_inputHandoffSeqNum);

    server.handleInputHandoffReady(secondReadyEvent, &client);
    EXPECT_EQ(&client, server.m_active);
    EXPECT_EQ(2u, client.prepareCount);
    EXPECT_EQ(2u, client.enterCount);
    EXPECT_EQ(1u, client.leaveCount);
    EXPECT_EQ(1u, primary.enterCount);
    EXPECT_FALSE(server.m_inputHandoffPending);
    EXPECT_FALSE(server.m_inputHandoffCommitted);
    EXPECT_FALSE(server.m_inputHandoffCommitAckPending);
    EXPECT_EQ(NULL, server.m_inputHandoffTimer);
    EXPECT_EQ(NULL, server.m_inputHandoffSource);
    EXPECT_EQ(NULL, server.m_inputHandoffTarget);
    EXPECT_EQ(0u, client.abortCount);
}

TEST(ServerReconnectTests, switchToThirdScreenDuringCommitWaitRollsBackAndRejectsThird)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");
    config.addScreen("other");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents,
                         clipboardEvents, serverEvents);

    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    barrier::Screen screen(platformScreen, &events);
    EnterablePrimaryClient primary(&screen);
    TransactionalRecordingClient client("client", true);
    TransactionalRecordingClient other("other", true);
    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_screen = &screen;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_clients.insert(std::make_pair(other.getName(), &other));
    server.m_clientSet.insert(&other);
    server.m_active = &primary;
    server.m_x = 1023;
    server.m_y = 137;

    ASSERT_TRUE(server.switchScreen(&client, 0, 137, false, kRight));
    BaseClientProxy::InputHandoffReadyInfo prepared(
        client.preparedSeqNum, true);
    Event preparedEvent(Event::kUnknown, &client, &prepared,
                        Event::kDontFreeData);
    server.handleInputHandoffReady(preparedEvent, &client);
    ASSERT_EQ(&client, server.m_active);
    ASSERT_TRUE(server.m_inputHandoffCommitAckPending);

    EXPECT_FALSE(server.switchScreen(&other, 0, 137, false, kRight));

    EXPECT_EQ(&primary, server.m_active);
    EXPECT_EQ(1u, client.leaveCount);
    EXPECT_EQ(1u, primary.enterCount);
    EXPECT_EQ(0u, other.prepareCount);
    EXPECT_EQ(0u, other.enterCount);
    EXPECT_FALSE(server.m_inputHandoffCommitted);
    EXPECT_FALSE(server.m_inputHandoffCommitAckPending);
    EXPECT_EQ(NULL, server.m_inputHandoffTimer);
}

TEST(ServerReconnectTests, targetDisconnectDuringCommitWaitReturnsPrimaryLease)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents,
                         clipboardEvents, serverEvents);

    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    barrier::Screen screen(platformScreen, &events);
    EnterablePrimaryClient primary(&screen);
    TransactionalRecordingClient client("client", true);
    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_screen = &screen;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_active = &primary;
    server.m_x = 1023;
    server.m_y = 137;

    ASSERT_TRUE(server.switchScreen(&client, 0, 137, false, kRight));
    BaseClientProxy::InputHandoffReadyInfo prepared(
        client.preparedSeqNum, true);
    Event preparedEvent(Event::kUnknown, &client, &prepared,
                        Event::kDontFreeData);
    server.handleInputHandoffReady(preparedEvent, &client);
    ASSERT_EQ(&client, server.m_active);
    ASSERT_TRUE(server.m_inputHandoffCommitAckPending);

    server.removeActiveClient(&client);

    EXPECT_EQ(&primary, server.m_active);
    EXPECT_EQ(1u, primary.enterCount);
    EXPECT_FALSE(server.m_inputHandoffCommitted);
    EXPECT_FALSE(server.m_inputHandoffCommitAckPending);
    EXPECT_EQ(NULL, server.m_inputHandoffTimer);
    EXPECT_EQ(NULL, server.m_inputHandoffSource);
    EXPECT_EQ(NULL, server.m_inputHandoffTarget);
    EXPECT_EQ(0u, server.m_clientSet.count(&client));
}

TEST(ServerReconnectTests, sourceDisconnectDuringCommitWaitTimeoutReturnsPrimaryLease)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("source");
    config.addScreen("target");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents,
                         clipboardEvents, serverEvents);

    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    barrier::Screen screen(platformScreen, &events);
    EnterablePrimaryClient primary(&screen);
    RecordingClient source("source");
    TransactionalRecordingClient target("target", true);
    Server server;
    initializeServer(server, config, primary, events, source);
    server.m_screen = &screen;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_clients.insert(std::make_pair(target.getName(), &target));
    server.m_clientSet.insert(&target);
    server.m_active = &source;
    server.m_x = 1023;
    server.m_y = 137;

    ASSERT_TRUE(server.switchScreen(&target, 0, 137, false, kRight));
    BaseClientProxy::InputHandoffReadyInfo prepared(
        target.preparedSeqNum, true);
    Event preparedEvent(Event::kUnknown, &target, &prepared,
                        Event::kDontFreeData);
    server.handleInputHandoffReady(preparedEvent, &target);
    ASSERT_EQ(&target, server.m_active);
    ASSERT_TRUE(server.m_inputHandoffCommitAckPending);
    ASSERT_EQ(&source, server.m_inputHandoffSource);

    ASSERT_TRUE(server.removeClient(&source));
    EXPECT_EQ(NULL, server.m_inputHandoffSource);
    EXPECT_TRUE(server.m_inputHandoffCommitAckPending);

    server.handleInputHandoffTimeout(Event(), NULL);

    EXPECT_EQ(&primary, server.m_active);
    EXPECT_EQ(1u, target.leaveCount);
    EXPECT_EQ(1u, primary.enterCount);
    EXPECT_FALSE(server.m_inputHandoffCommitted);
    EXPECT_FALSE(server.m_inputHandoffCommitAckPending);
    EXPECT_EQ(NULL, server.m_inputHandoffTimer);
    EXPECT_EQ(NULL, server.m_inputHandoffTarget);
}

TEST(ServerReconnectTests, rejectedTransactionalSwitchKeepsSourceAndIgnoresLateReady)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    barrier::Screen screen(platformScreen, &events);
    EnterablePrimaryClient primary(&screen);
    TransactionalRecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_screen = &screen;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_active = &primary;
    server.m_x = 1023;
    server.m_y = 137;

    ASSERT_TRUE(server.switchScreen(&client, 0, 137, false, kRight));
    const UInt32 preparedSeqNum = client.preparedSeqNum;

    BaseClientProxy::InputHandoffReadyInfo rejected(preparedSeqNum, false);
    Event rejectedEvent(Event::kUnknown, &client, &rejected, Event::kDontFreeData);
    server.handleInputHandoffReady(rejectedEvent, &client);

    EXPECT_EQ(&primary, server.m_active);
    EXPECT_FALSE(server.m_inputHandoffPending);
    EXPECT_EQ(1u, client.abortCount);
    EXPECT_EQ(0u, client.enterCount);

    BaseClientProxy::InputHandoffReadyInfo lateReady(preparedSeqNum, true);
    Event lateReadyEvent(Event::kUnknown, &client, &lateReady, Event::kDontFreeData);
    server.handleInputHandoffReady(lateReadyEvent, &client);

    EXPECT_EQ(&primary, server.m_active);
    EXPECT_EQ(0u, client.enterCount);
}

TEST(ServerReconnectTests, commitRejectionRollsBackToSourceLease)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    barrier::Screen screen(platformScreen, &events);
    EnterablePrimaryClient primary(&screen);
    TransactionalRecordingClient client("client", true);
    RecordingClient unavailable("unavailable");
    unavailable.shapeW = 0;
    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_screen = &screen;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_clients.insert(std::make_pair(unavailable.getName(), &unavailable));
    server.m_clientSet.insert(&unavailable);
    server.m_active = &primary;
    server.m_x = 1023;
    server.m_y = 137;

    ASSERT_TRUE(server.switchScreen(&client, 0, 137, false, kRight));
    const UInt32 preparedSeqNum = client.preparedSeqNum;

    BaseClientProxy::InputHandoffReadyInfo ready(preparedSeqNum, true);
    Event readyEvent(Event::kUnknown, &client, &ready, Event::kDontFreeData);
    server.handleInputHandoffReady(readyEvent, &client);
    ASSERT_EQ(&client, server.m_active);

    // A failed unrelated switch does not prove that the committed target
    // accepted its lease, so the source rollback record must remain intact.
    ASSERT_FALSE(server.switchScreen(&unavailable, 0, 0, false, kNoDirection));

    BaseClientProxy::InputHandoffReadyInfo rejected(preparedSeqNum, false);
    Event rejectedEvent(Event::kUnknown, &client, &rejected, Event::kDontFreeData);
    server.handleInputHandoffReady(rejectedEvent, &client);

    EXPECT_EQ(&primary, server.m_active);
    EXPECT_EQ(1u, primary.enterCount);
    EXPECT_EQ(0u, client.abortCount);
    EXPECT_EQ(1u, client.leaveCount);
    EXPECT_FALSE(server.m_inputHandoffCommitted);
    EXPECT_FALSE(server.m_inputHandoffCommitAckPending);
    EXPECT_EQ(NULL, server.m_inputHandoffTimer);
}

TEST(ServerReconnectTests, transactionalSwitchTimeoutKeepsSourceAndAbortsTarget)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    barrier::Screen screen(platformScreen, &events);
    EnterablePrimaryClient primary(&screen);
    TransactionalRecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_screen = &screen;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_active = &primary;
    server.m_x = 1023;
    server.m_y = 137;

    ASSERT_TRUE(server.switchScreen(&client, 0, 137, false, kRight));
    server.handleInputHandoffTimeout(Event(), NULL);

    EXPECT_EQ(&primary, server.m_active);
    EXPECT_FALSE(server.m_inputHandoffPending);
    EXPECT_EQ(1u, client.abortCount);
    EXPECT_EQ(client.preparedSeqNum, client.abortedSeqNum);
    EXPECT_EQ(0u, client.enterCount);
    EXPECT_EQ(1023, server.m_x);
    EXPECT_EQ(137, server.m_y);
    EXPECT_FALSE(server.canLeavePrimaryNow("edge switch", kRight));
    EXPECT_FALSE(server.canLeavePrimaryNow("edge switch", kRight));
    EXPECT_TRUE(server.canLeavePrimaryNow("explicit switch", kNoDirection));
    server.clearPrimaryLeaveFailureIfMovedAway(900, 137);
    EXPECT_TRUE(server.canLeavePrimaryNow("edge switch", kRight));
}

TEST(ServerReconnectTests, transactionalTargetDisconnectKeepsAndReanchorsSource)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    barrier::Screen screen(platformScreen, &events);
    EnterablePrimaryClient primary(&screen);
    TransactionalRecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_screen = &screen;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_active = &primary;
    server.m_x = 1023;
    server.m_y = 137;

    ASSERT_TRUE(server.switchScreen(&client, 0, 137, false, kRight));
    ASSERT_TRUE(server.removeClient(&client));

    EXPECT_EQ(&primary, server.m_active);
    EXPECT_FALSE(server.m_inputHandoffPending);
    EXPECT_EQ(0u, client.abortCount);
    EXPECT_EQ(0u, client.enterCount);
    EXPECT_EQ(1023, server.m_x);
}

TEST(ServerReconnectTests, leavingSwitchEdgeCancelsPreparedHandoff)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    barrier::Screen screen(platformScreen, &events);
    EnterablePrimaryClient primary(&screen);
    TransactionalRecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_screen = &screen;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_active = &primary;

    ASSERT_TRUE(server.switchScreen(&client, 0, 137, false, kRight));
    server.noSwitch(512, 137);

    EXPECT_EQ(&primary, server.m_active);
    EXPECT_FALSE(server.m_inputHandoffPending);
    EXPECT_EQ(1u, client.abortCount);
    EXPECT_EQ(0u, client.enterCount);
}

TEST(ServerReconnectTests, failedPrimaryLeaveRecoversNearAttemptedRightEdge)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    barrier::Screen screen(platformScreen, &events);
    LeavingFailsPrimaryClient primary(&screen);

    RecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_screen = &screen;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_active = &primary;
    server.m_x = 1023;
    server.m_y = 137;

    EXPECT_FALSE(server.switchScreen(&client, 0, 137, false, kRight));

    EXPECT_EQ(1u, primary.mouseMoveCount);
    EXPECT_EQ(1007, primary.mouseMoveX);
    EXPECT_EQ(137, primary.mouseMoveY);
    EXPECT_EQ(primary.mouseMoveX, server.m_x);
    EXPECT_EQ(primary.mouseMoveY, server.m_y);
    EXPECT_EQ(&primary, server.m_active);
}

TEST(ServerReconnectTests, failedEdgeGateSuppressesOneSyntheticEventThenRetries)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");
    ASSERT_TRUE(config.connect("primary", kRight, 0.0f, 1.0f,
                               "client", 0.0f, 1.0f));

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents,
                         clipboardEvents, serverEvents);

    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    barrier::Screen screen(platformScreen, &events);
    LeaveFailsOncePrimaryClient primary(&screen);
    RecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_screen = &screen;
    server.m_active = &primary;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_x = 1023;
    server.m_y = 137;

    EXPECT_FALSE(server.onMouseMovePrimary(1023, 137));
    ASSERT_EQ(&primary, server.m_active);
    ASSERT_EQ(1u, primary.leaveCount);
    ASSERT_TRUE(server.m_primaryLeaveFailedRecently);
    ASSERT_EQ(kRight, server.m_primaryLeaveFailureDir);

    // Continued pressure at the same edge is the synthetic loop this gate is
    // meant to absorb. It must not issue another leave immediately.
    EXPECT_FALSE(server.onMouseMovePrimary(1023, 137));
    EXPECT_EQ(&primary, server.m_active);
    EXPECT_EQ(1u, primary.leaveCount);
    EXPECT_FALSE(server.m_primaryLeaveFailedRecently);
    EXPECT_EQ(kNoDirection, server.m_primaryLeaveFailureDir);

    // The failed warp's one stale edge event has been consumed. Continued
    // physical pressure can retry without first moving inward.
    EXPECT_TRUE(server.onMouseMovePrimary(1023, 137));
    EXPECT_EQ(&client, server.m_active);
    EXPECT_EQ(2u, primary.leaveCount);
    EXPECT_EQ(1u, client.enterCount);
}

TEST(ServerReconnectTests, switchScreenDoesNotReadPrimaryClipboardDuringDeferredSync)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    barrier::Screen screen(platformScreen, &events);
    ClipboardPrimaryClient primary(&screen);
    RecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_screen = &screen;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_active = &primary;
    server.m_enableClipboard = true;
    server.m_x = 1023;
    server.m_y = 100;

    Server::ClipboardInfo& clipboard = server.m_clipboards[kClipboardClipboard];
    clipboard.m_clipboardOwner = primary.getName();
    clipboard.m_clipboardSeqNum = 10;
    clipboard.m_pendingClipboardFetch = true;
    clipboard.m_clipboard = makeTextClipboard("last committed clipboard");
    clipboard.m_clipboardData.set(clipboard.m_clipboard.marshall());
    primary.sourceClipboard = makeTextClipboard("clipboard read must be deferred");
    primary.clipboardAvailable = true;

    EXPECT_TRUE(server.switchScreen(&client, 0, 100, false, kRight));

    EXPECT_EQ(0u, primary.getClipboardCount);
    EXPECT_EQ(0u, client.setClipboardCount);
    EXPECT_EQ(&client, server.m_active);
    EXPECT_TRUE(server.m_clipboardSyncTimer != NULL);
    EXPECT_FALSE(server.m_clipboardFetchPending);

    server.handleClipboardSync(Event(), NULL);

    EXPECT_EQ(0u, primary.getClipboardCount);
    EXPECT_GT(client.setClipboardCount, 0u);

    ASSERT_TRUE(screen.enter(0));
}

TEST(ServerReconnectTests, asyncPrimaryClipboardGrabNeverSchedulesProviderRead)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    platformScreen->asyncClipboardSnapshots = true;
    barrier::Screen screen(platformScreen, &events);
    ClipboardPrimaryClient primary(&screen);
    RecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_screen = &screen;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_active = &primary;
    server.m_enableClipboard = true;

    Server::ClipboardInfo& clipboard = server.m_clipboards[kClipboardClipboard];
    clipboard.m_clipboard = makeTextClipboard("stale clipboard");
    clipboard.m_clipboardData.set(clipboard.m_clipboard.marshall());
    primary.sourceClipboard = makeTextClipboard("fresh clipboard");
    primary.clipboardAvailable = true;

    IScreen::ClipboardInfo eventInfo;
    eventInfo.m_id = kClipboardClipboard;
    eventInfo.m_sequenceNumber = 10;
    server.handleClipboardGrabbed(
        Event(Event::kUnknown, NULL, &eventInfo, Event::kDontFreeData),
        &primary);
    EXPECT_FALSE(server.m_clipboardFetchPending);
    EXPECT_EQ(NULL, server.m_clipboardSyncTimer);
    EXPECT_EQ(0u, primary.getClipboardCount);

    ASSERT_TRUE(server.switchScreen(&client, 0, 100, false, kRight));
    EXPECT_FALSE(server.m_clipboardFetchPending);
    EXPECT_EQ(0u, primary.getClipboardCount);

    // The platform emits this only after its isolated worker has populated
    // getClipboard's in-memory snapshot cache.
    server.handleClipboardChanged(
        Event(Event::kUnknown, NULL, &eventInfo, Event::kDontFreeData),
        &primary);
    EXPECT_EQ(1u, primary.getClipboardCount);

    server.handleClipboardSync(Event(), NULL);

    EXPECT_EQ(1u, primary.getClipboardCount);
    EXPECT_FALSE(server.m_clipboardFetchPending);
    EXPECT_FALSE(clipboard.m_pendingClipboardFetch);
    EXPECT_NE(client.setClipboardIds.end(),
              std::find(client.setClipboardIds.begin(),
                        client.setClipboardIds.end(), kClipboardClipboard));
    ASSERT_TRUE(clipboard.m_clipboard.open(0));
    ASSERT_TRUE(clipboard.m_clipboard.has(IClipboard::kText));
    EXPECT_EQ("fresh clipboard", clipboard.m_clipboard.get(IClipboard::kText));
    clipboard.m_clipboard.close();

    ASSERT_TRUE(screen.enter(0));
}

TEST(ServerReconnectTests, asyncPrimaryFallbackWaitsForSnapshotReadyEvent)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents,
                         clipboardEvents, serverEvents);

    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    platformScreen->asyncClipboardSnapshots = true;
    barrier::Screen screen(platformScreen, &events);
    ClipboardPrimaryClient primary(&screen);
    RecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_screen = &screen;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clients.insert(std::make_pair(client.getName(), &client));
    server.m_clientSet.insert(&primary);
    server.m_clientSet.insert(&client);
    server.m_active = &primary;
    server.m_enableClipboard = true;

    Server::ClipboardInfo& clipboard =
        server.m_clipboards[kClipboardClipboard];
    clipboard.m_clipboardOwner = client.getName();
    clipboard.m_clipboardSeqNum = 10;
    clipboard.m_pendingClipboardFetch = false;
    clipboard.m_clipboard = makeTextClipboard("last committed clipboard");
    clipboard.m_clipboardData.set(clipboard.m_clipboard.marshall());
    primary.sourceClipboard = makeTextClipboard("worker snapshot not announced");
    primary.clipboardAvailable = true;

    EXPECT_TRUE(screen.isOnScreen());
    server.fetchPendingPrimaryClipboards();
    EXPECT_TRUE(screen.isOnScreen());

    EXPECT_EQ(0u, primary.getClipboardCount);
    EXPECT_EQ(client.getName(), clipboard.m_clipboardOwner);
    ASSERT_TRUE(clipboard.m_clipboard.open(0));
    ASSERT_TRUE(clipboard.m_clipboard.has(IClipboard::kText));
    EXPECT_EQ("last committed clipboard",
              clipboard.m_clipboard.get(IClipboard::kText));
    clipboard.m_clipboard.close();

}

TEST(ServerReconnectTests, supersededAsyncClipboardChangedDoesNotRetryOnEventQueue)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents,
                         clipboardEvents, serverEvents);

    DragPlatformScreen* platformScreen = new DragPlatformScreen();
    platformScreen->asyncClipboardSnapshots = true;
    barrier::Screen screen(platformScreen, &events);
    ClipboardPrimaryClient primary(&screen);
    RecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_screen = &screen;
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_active = &primary;
    server.m_enableClipboard = true;
    primary.clipboardAvailable = false;

    IScreen::ClipboardInfo eventInfo;
    eventInfo.m_id = kClipboardClipboard;
    eventInfo.m_sequenceNumber = 10;
    server.handleClipboardGrabbed(
        Event(Event::kUnknown, NULL, &eventInfo, Event::kDontFreeData),
        &primary);
    server.handleClipboardChanged(
        Event(Event::kUnknown, NULL, &eventInfo, Event::kDontFreeData),
        &primary);

    EXPECT_EQ(1u, primary.getClipboardCount);
    EXPECT_TRUE(
        server.m_clipboards[kClipboardClipboard].m_pendingClipboardFetch);
    EXPECT_EQ(NULL, server.m_clipboardSyncTimer);
}

TEST(ServerReconnectTests, staleClipboardCompletionFromPreviousOwnerIsRejected)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents,
                         clipboardEvents, serverEvents);

    ClipboardPrimaryClient primary;
    RecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);

    Server::ClipboardInfo& clipboard =
        server.m_clipboards[kClipboardClipboard];
    clipboard.m_clipboardOwner = client.getName();
    clipboard.m_clipboardSeqNum = 10;
    clipboard.m_clipboard = makeTextClipboard("current owner data");
    primary.sourceClipboard = makeTextClipboard("stale primary data");
    primary.clipboardAvailable = true;

    EXPECT_FALSE(server.onClipboardChanged(
        &primary, kClipboardClipboard, 10));
    EXPECT_EQ(0u, primary.getClipboardCount);
    EXPECT_EQ(client.getName(), clipboard.m_clipboardOwner);
    ASSERT_TRUE(clipboard.m_clipboard.open(0));
    ASSERT_TRUE(clipboard.m_clipboard.has(IClipboard::kText));
    EXPECT_EQ("current owner data",
              clipboard.m_clipboard.get(IClipboard::kText));
    clipboard.m_clipboard.close();
}

TEST(ServerReconnectTests, staleFileChunkAfterReconnectDoesNotWriteToNewTarget)
{
    Config config;
    config.addScreen("target");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    NiceMock<MockPrimaryClient> primary;
    RecordingClient target("target");
    Server server;
    initializeServer(server, config, primary, events, target);
    server.setFileTransferForTest(&target, 2);

    FileChunk* chunk = FileChunk::data(reinterpret_cast<const UInt8*>("abc"), 3);
    chunk->m_transferId = 1;

    server.onFileChunkSending(chunk);

    EXPECT_EQ(0u, target.fileChunkCount);

    delete chunk;
}

TEST(ServerReconnectTests, generationlessLegacyFileChunkIsRejected)
{
    Config config;
    config.addScreen("target");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    NiceMock<MockPrimaryClient> primary;
    RecordingClient target("target");
    Server server;
    initializeServer(server, config, primary, events, target);
    server.setFileTransferForTest(&target, 0);
    std::shared_ptr<StreamChunker> chunker(new StreamChunker());
    server.m_sendFileChunker = chunker;

    FileChunk* chunk = FileChunk::data(reinterpret_cast<const UInt8*>("abc"), 3);

    server.onFileChunkSending(chunk);

    EXPECT_EQ(0u, target.fileChunkCount);
    EXPECT_EQ(0u, target.lastFileChunkMark);
    EXPECT_EQ(0u, target.lastFileChunkSize);
    EXPECT_TRUE(chunker->testShouldInterrupt());
    EXPECT_EQ(NULL, server.m_sendFileTarget);
    EXPECT_FALSE(server.m_sendFileCompletionPending);
    EXPECT_FALSE(server.m_sendFilePreflightFailed.load());

    delete chunk;
}

TEST(ServerReconnectTests, fileChunkSendingDropsChunkWhenTransferTargetDisconnected)
{
    Config config;
    config.addScreen("target");
    config.addScreen("other");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    NiceMock<MockPrimaryClient> primary;
    RecordingClient target("target");
    RecordingClient other("other");
    Server server;
    initializeServer(server, config, primary, events, target);
    server.m_clients.insert(std::make_pair(other.getName(), &other));
    server.m_clientSet.insert(&other);
    server.m_clientSet.erase(&target);
    server.m_active = &other;
    server.setFileTransferForTest(&target, 7);

    FileChunk* chunk = FileChunk::data(reinterpret_cast<const UInt8*>("abc"), 3);
    chunk->m_transferId = 7;

    server.onFileChunkSending(chunk);

    EXPECT_EQ(0u, target.fileChunkCount);
    EXPECT_EQ(0u, other.fileChunkCount);

    delete chunk;
}

TEST(ServerReconnectTests, onClipboardChangedCachesLocalFileListForActiveReplay)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    ClipboardPrimaryClient primary;
    RecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_enableClipboard = true;
    server.m_active = &client;
    server.m_remoteFileClipboardSession = "stale-session";
    server.m_readyFileClipboardSession = "ready-session";
    server.m_readyFileClipboardPaths.push_back(
        barrier::fs::u8path("/tmp/stale").u8string());

    Server::ClipboardInfo& clipboard = server.m_clipboards[kClipboardClipboard];
    clipboard.m_clipboardOwner = primary.getName();
    clipboard.m_clipboardSeqNum = 10;
    clipboard.m_pendingClipboardFetch = true;
    primary.sourceClipboard = makeSourcePathsClipboard(barrier::fs::u8path("/tmp/local-file.txt"));
    primary.clipboardAvailable = true;

    server.onClipboardChanged(&primary, kClipboardClipboard, 10);

    EXPECT_FALSE(clipboard.m_pendingClipboardFetch);
    EXPECT_TRUE(server.m_remoteFileClipboardSession.empty());
    EXPECT_TRUE(server.m_readyFileClipboardSession.empty());
    EXPECT_TRUE(server.m_readyFileClipboardPaths.empty());
    EXPECT_EQ(1u, client.clipboardDirtyCount);
    EXPECT_TRUE(client.lastClipboardDirty);
    EXPECT_EQ(0u, client.setClipboardCount);
    EXPECT_EQ(1u, primary.clipboardDirtyCount);
    EXPECT_EQ(0u, primary.setClipboardCount);

	RemoteFileClipboard::Data remoteFileClipboard;
	ASSERT_TRUE(RemoteFileClipboard::readFromClipboard(
	    clipboard.m_clipboard, remoteFileClipboard));
	EXPECT_EQ(RemoteFileClipboard::Mode::SourcePaths, remoteFileClipboard.mode);
	ASSERT_EQ(1u, remoteFileClipboard.paths.size());
	EXPECT_EQ("/tmp/local-file.txt", remoteFileClipboard.paths[0].u8string());
}

TEST(ServerReconnectTests, handlePrimaryClipboardGrabSchedulesSnapshotOutsideInputHandoff)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    ClipboardPrimaryClient primary;
    RecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_enableClipboard = true;
    server.m_active = &client;
    server.m_remoteFileClipboardSession = "stale-session";
    server.m_readyFileClipboardSession = "ready-session";
    server.m_readyFileClipboardPaths.push_back(
        barrier::fs::u8path("/tmp/stale").u8string());
    primary.sourceClipboard = makeTextClipboard("fresh local clipboard");
    primary.clipboardAvailable = true;

    IScreen::ClipboardInfo eventInfo;
    eventInfo.m_id = kClipboardClipboard;
    eventInfo.m_sequenceNumber = 10;
    server.handleClipboardGrabbed(
        Event(Event::kUnknown, NULL, &eventInfo, Event::kDontFreeData),
        &primary);

    Server::ClipboardInfo& clipboard = server.m_clipboards[kClipboardClipboard];
    EXPECT_EQ(primary.getName(), clipboard.m_clipboardOwner);
    EXPECT_EQ(10u, clipboard.m_clipboardSeqNum);
    EXPECT_TRUE(clipboard.m_pendingClipboardFetch);
    EXPECT_TRUE(server.m_clipboardSyncTimer != NULL);
    EXPECT_TRUE(server.m_clipboardFetchPending);
    EXPECT_EQ(0u, primary.getClipboardCount);
    EXPECT_EQ(0u, client.grabClipboardCount);
    EXPECT_EQ(0u, client.clipboardDirtyCount);
    EXPECT_EQ(0u, client.setClipboardCount);
    EXPECT_EQ(0u, primary.clipboardDirtyCount);

    server.handleClipboardSync(Event(), NULL);

    EXPECT_EQ(NULL, server.m_clipboardSyncTimer);
    EXPECT_FALSE(server.m_clipboardFetchPending);
    EXPECT_FALSE(clipboard.m_pendingClipboardFetch);
    EXPECT_EQ(1u, primary.getClipboardCount);
    EXPECT_EQ(1u, client.clipboardDirtyCount);
    EXPECT_TRUE(client.lastClipboardDirty);
    EXPECT_GT(client.setClipboardCount, 0u);
    EXPECT_NE(client.setClipboardIds.end(),
              std::find(client.setClipboardIds.begin(),
                        client.setClipboardIds.end(), kClipboardClipboard));
    ASSERT_TRUE(clipboard.m_clipboard.open(0));
    ASSERT_TRUE(clipboard.m_clipboard.has(IClipboard::kText));
    EXPECT_EQ("fresh local clipboard",
              clipboard.m_clipboard.get(IClipboard::kText));
    clipboard.m_clipboard.close();
}

TEST(ServerReconnectTests, handleClipboardGrabbedOnActivePrimaryDefersReadAndBroadcast)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    ClipboardPrimaryClient primary;
    RecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_enableClipboard = true;
    server.m_active = &primary;
    primary.sourceClipboard = makeSourcePathsClipboard(barrier::fs::u8path("/tmp/local-file.txt"));
    primary.clipboardAvailable = true;

    IScreen::ClipboardInfo eventInfo;
    eventInfo.m_id = kClipboardClipboard;
    eventInfo.m_sequenceNumber = 10;
    server.handleClipboardGrabbed(
        Event(Event::kUnknown, NULL, &eventInfo, Event::kDontFreeData),
        &primary);

    Server::ClipboardInfo& clipboard = server.m_clipboards[kClipboardClipboard];
    EXPECT_EQ(primary.getName(), clipboard.m_clipboardOwner);
    EXPECT_EQ(10u, clipboard.m_clipboardSeqNum);
    EXPECT_TRUE(clipboard.m_pendingClipboardFetch);
    EXPECT_TRUE(server.m_clipboardSyncTimer != NULL);
    EXPECT_TRUE(server.m_clipboardFetchPending);
    EXPECT_EQ(0u, primary.getClipboardCount);
    EXPECT_EQ(0u, primary.clipboardDirtyCount);
    EXPECT_EQ(0u, primary.setClipboardCount);
    EXPECT_EQ(0u, client.grabClipboardCount);
    EXPECT_EQ(0u, client.clipboardDirtyCount);
    EXPECT_EQ(0u, client.setClipboardCount);
}

TEST(ServerReconnectTests, remoteClipboardGrabDoesNotSchedulePrimarySnapshot)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    ClipboardPrimaryClient primary;
    RecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_enableClipboard = true;
    server.m_active = &primary;

    IScreen::ClipboardInfo eventInfo;
    eventInfo.m_id = kClipboardClipboard;
    eventInfo.m_sequenceNumber = 10;
    server.handleClipboardGrabbed(
        Event(Event::kUnknown, NULL, &eventInfo, Event::kDontFreeData),
        &client);

    Server::ClipboardInfo& clipboard = server.m_clipboards[kClipboardClipboard];
    EXPECT_EQ(client.getName(), clipboard.m_clipboardOwner);
    EXPECT_TRUE(clipboard.m_pendingClipboardFetch);
    EXPECT_EQ(NULL, server.m_clipboardSyncTimer);
    EXPECT_FALSE(server.m_clipboardFetchPending);
    EXPECT_EQ(0u, primary.getClipboardCount);
}

TEST(ServerReconnectTests, fetchPendingPrimaryClipboardsCapturesTextWithoutGrabEvent)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    ClipboardPrimaryClient primary;
    RecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clients.insert(std::make_pair(client.getName(), &client));
    server.m_clientSet.insert(&primary);
    server.m_clientSet.insert(&client);
    server.m_enableClipboard = true;
    server.m_active = &primary;

    Server::ClipboardInfo& clipboard = server.m_clipboards[kClipboardClipboard];
    clipboard.m_clipboardOwner = client.getName();
    clipboard.m_clipboardSeqNum = 10;
    clipboard.m_pendingClipboardFetch = false;
    clipboard.m_clipboard = makeTextClipboard("stale remote text");
    clipboard.m_clipboardData.set(clipboard.m_clipboard.marshall());
    primary.sourceClipboard = makeTextClipboard("fresh primary text");
    primary.clipboardAvailable = true;

    server.fetchPendingPrimaryClipboards();

    EXPECT_EQ(1u, primary.getClipboardCount);
    EXPECT_EQ(primary.getName(), clipboard.m_clipboardOwner);
    EXPECT_FALSE(clipboard.m_pendingClipboardFetch);
    ASSERT_TRUE(clipboard.m_clipboard.open(0));
    ASSERT_TRUE(clipboard.m_clipboard.has(IClipboard::kText));
    EXPECT_EQ("fresh primary text", clipboard.m_clipboard.get(IClipboard::kText));
    clipboard.m_clipboard.close();
    EXPECT_EQ(1u, client.clipboardDirtyCount);
    EXPECT_TRUE(client.lastClipboardDirty);
}

TEST(ServerReconnectTests, fetchPendingPrimaryClipboardsDoesNotSupersedePendingRemoteGrab)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    ClipboardPrimaryClient primary;
    RecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clients.insert(std::make_pair(client.getName(), &client));
    server.m_clientSet.insert(&primary);
    server.m_clientSet.insert(&client);
    server.m_enableClipboard = true;
    server.m_active = &client;

    Server::ClipboardInfo& clipboard = server.m_clipboards[kClipboardClipboard];
    clipboard.m_clipboardOwner = client.getName();
    clipboard.m_clipboardSeqNum = 11;
    clipboard.m_pendingClipboardFetch = true;
    clipboard.m_clipboard = makeTextClipboard("last committed clipboard");
    clipboard.m_clipboardData.set(clipboard.m_clipboard.marshall());
    primary.sourceClipboard = makeTextClipboard("stale primary clipboard");
    primary.clipboardAvailable = true;

    server.fetchPendingPrimaryClipboards();

    EXPECT_EQ(0u, primary.getClipboardCount);
    EXPECT_EQ(client.getName(), clipboard.m_clipboardOwner);
    EXPECT_TRUE(clipboard.m_pendingClipboardFetch);
    EXPECT_EQ(0u, client.clipboardDirtyCount);
    EXPECT_EQ(0u, client.setClipboardCount);
}

TEST(ServerReconnectTests, fetchPendingPrimaryClipboardsPreservesRemoteOwnerForEmptyFallback)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    ClipboardPrimaryClient primary;
    RecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clients.insert(std::make_pair(client.getName(), &client));
    server.m_clientSet.insert(&primary);
    server.m_clientSet.insert(&client);
    server.m_enableClipboard = true;
    server.m_active = &primary;

    Server::ClipboardInfo& clipboard = server.m_clipboards[kClipboardClipboard];
    clipboard.m_clipboardOwner = client.getName();
    clipboard.m_clipboardSeqNum = 10;
    clipboard.m_pendingClipboardFetch = false;
    clipboard.m_clipboard = makeTextClipboard("last synchronized text");
    clipboard.m_clipboardData.set(clipboard.m_clipboard.marshall());
    primary.sourceClipboard = Clipboard();
    primary.clipboardAvailable = true;

    server.fetchPendingPrimaryClipboards();

    EXPECT_EQ(client.getName(), clipboard.m_clipboardOwner);
    EXPECT_FALSE(clipboard.m_pendingClipboardFetch);
    ASSERT_TRUE(clipboard.m_clipboard.open(0));
    ASSERT_TRUE(clipboard.m_clipboard.has(IClipboard::kText));
    EXPECT_EQ("last synchronized text", clipboard.m_clipboard.get(IClipboard::kText));
    clipboard.m_clipboard.close();
    EXPECT_EQ(0u, client.clipboardDirtyCount);
}

TEST(ServerReconnectTests, fetchPendingPrimaryClipboardsDoesNotEchoMaterializedRemoteFile)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    ClipboardPrimaryClient primary;
    RecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_enableClipboard = true;
    server.m_active = &primary;

    const barrier::fs::path cachedPath =
        barrier::fs::u8path("/tmp/clipboard-cache/remote-copy.txt");
    Server::ClipboardInfo& clipboard = server.m_clipboards[kClipboardClipboard];
    clipboard.m_clipboardOwner = client.getName();
    clipboard.m_clipboardSeqNum = 10;
    clipboard.m_pendingClipboardFetch = false;
    Clipboard materializedClipboard = makeMaterializedPathsClipboard(cachedPath);
    clipboard.m_clipboard = materializedClipboard;
    clipboard.m_clipboardData.set(materializedClipboard.marshall());
    primary.sourceClipboard = makeSourcePathsClipboard(cachedPath);
    primary.clipboardAvailable = true;
    server.m_readyFileClipboardSession = kMaterializedFileSessionId;
    server.m_readyFileClipboardPaths.push_back(cachedPath.u8string());
    server.m_clipboardRevision.advance();
    server.m_readyFileClipboardRevision = server.m_clipboardRevision;

    server.fetchPendingPrimaryClipboards();

    EXPECT_EQ(client.getName(), clipboard.m_clipboardOwner);
    EXPECT_FALSE(clipboard.m_pendingClipboardFetch);
    EXPECT_EQ(0u, client.clipboardDirtyCount);
    EXPECT_TRUE(server.m_readyFileClipboardSession.empty());
    EXPECT_TRUE(server.m_readyFileClipboardPaths.empty());
    RemoteFileClipboard::Data retained;
    ASSERT_TRUE(RemoteFileClipboard::readFromClipboard(clipboard.m_clipboard, retained));
    EXPECT_EQ(RemoteFileClipboard::Mode::MaterializedPaths, retained.mode);
}

TEST(ServerReconnectTests, onClipboardChangedForwardsTextAfterBlockingLocalFileList)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    ClipboardPrimaryClient primary;
    RecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_enableClipboard = true;
    server.m_active = &client;
    server.m_remoteFileClipboardSession = "stale-session";
    server.m_readyFileClipboardSession = "ready-session";
    server.m_readyFileClipboardPaths.push_back(
        barrier::fs::u8path("/tmp/stale").u8string());

    Server::ClipboardInfo& clipboard = server.m_clipboards[kClipboardClipboard];
    clipboard.m_clipboardOwner = primary.getName();
    clipboard.m_clipboardSeqNum = 10;
    clipboard.m_pendingClipboardFetch = true;
    primary.sourceClipboard = makeSourcePathsClipboard(barrier::fs::u8path("/tmp/local-file.txt"));
    primary.clipboardAvailable = true;

    server.onClipboardChanged(&primary, kClipboardClipboard, 10);

    EXPECT_FALSE(clipboard.m_pendingClipboardFetch);
    EXPECT_TRUE(server.m_remoteFileClipboardSession.empty());
    EXPECT_TRUE(server.m_readyFileClipboardSession.empty());
    EXPECT_TRUE(server.m_readyFileClipboardPaths.empty());
    EXPECT_EQ(1u, client.clipboardDirtyCount);
    EXPECT_TRUE(client.lastClipboardDirty);
    EXPECT_EQ(0u, client.setClipboardCount);

    clipboard.m_pendingClipboardFetch = true;
    primary.sourceClipboard = makeTextClipboard("plain text after local file copy");

    server.onClipboardChanged(&primary, kClipboardClipboard, 11);

    EXPECT_FALSE(clipboard.m_pendingClipboardFetch);
    EXPECT_EQ(2u, client.clipboardDirtyCount);
    EXPECT_TRUE(client.lastClipboardDirty);
    EXPECT_EQ(1u, client.setClipboardCount);
    ASSERT_TRUE(clipboard.m_clipboard.open(0));
    ASSERT_TRUE(clipboard.m_clipboard.has(IClipboard::kText));
    EXPECT_EQ("plain text after local file copy", clipboard.m_clipboard.get(IClipboard::kText));
    clipboard.m_clipboard.close();
    ASSERT_TRUE(client.lastSetClipboard.open(0));
    ASSERT_TRUE(client.lastSetClipboard.has(IClipboard::kText));
    EXPECT_EQ("plain text after local file copy", client.lastSetClipboard.get(IClipboard::kText));
    EXPECT_FALSE(client.lastSetClipboard.has(IClipboard::kFileList));
    client.lastSetClipboard.close();
}

TEST(ServerReconnectTests, onClipboardChangedRejectsUntrustedMaterializedFileList)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    ClipboardPrimaryClient primary;
    RecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_enableClipboard = true;
    server.m_active = &client;

    Server::ClipboardInfo& clipboard = server.m_clipboards[kClipboardClipboard];
    clipboard.m_clipboardOwner = primary.getName();
    clipboard.m_clipboardSeqNum = 10;
    clipboard.m_pendingClipboardFetch = true;
    primary.sourceClipboard = makeMaterializedPathsClipboard(
        barrier::fs::u8path("/tmp/weave-cache/remote-file.txt"));
    primary.clipboardAvailable = true;

    Clipboard previousClipboard = makeTextClipboard("previous safe clipboard");
    clipboard.m_clipboardData.set(previousClipboard.marshall());

    EXPECT_FALSE(server.onClipboardChanged(
        &primary, kClipboardClipboard, 10));

    EXPECT_FALSE(clipboard.m_pendingClipboardFetch);
    EXPECT_EQ(0u, client.clipboardDirtyCount);
    EXPECT_FALSE(client.lastClipboardDirty);
    EXPECT_EQ(0u, client.setClipboardCount);
    EXPECT_EQ(0u, primary.clipboardDirtyCount);
    EXPECT_EQ(0u, primary.setClipboardCount);
    EXPECT_TRUE(clipboard.m_clipboardData.matches(previousClipboard.marshall()));
}

TEST(ServerReconnectTests, legacyRemoteSourcePathsClipboardIsRejected)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("legacy");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents,
                         clipboardEvents, serverEvents);

    ClipboardPrimaryClient primary;
    RecordingClient legacy("legacy");
    Server server;
    initializeServer(server, config, primary, events, legacy);
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_enableClipboard = true;
    server.m_active = &primary;

    Server::ClipboardInfo& clipboard =
        server.m_clipboards[kClipboardClipboard];
    clipboard.m_clipboardOwner = legacy.getName();
    clipboard.m_clipboardSeqNum = 10;
    clipboard.m_pendingClipboardFetch = true;
    clipboard.m_previousClipboardOwner = primary.getName();
    clipboard.m_previousClipboardSeqNum = 9;
    clipboard.m_hasClipboardRollback = true;
    clipboard.m_clipboard = makeTextClipboard("last safe clipboard");
    clipboard.m_clipboardData.set(clipboard.m_clipboard.marshall());
    legacy.sourceClipboard = makeSourcePathsClipboard(
        barrier::fs::u8path("C:/legacy-remote.txt"));
    legacy.clipboardAvailable = true;

    EXPECT_FALSE(server.onClipboardChanged(
        &legacy, kClipboardClipboard, 10));

    EXPECT_EQ(primary.getName(), clipboard.m_clipboardOwner);
    EXPECT_FALSE(clipboard.m_pendingClipboardFetch);
    EXPECT_TRUE(server.m_remoteFileClipboardSession.empty());
    ASSERT_TRUE(clipboard.m_clipboard.open(0));
    ASSERT_TRUE(clipboard.m_clipboard.has(IClipboard::kText));
    EXPECT_EQ("last safe clipboard",
              clipboard.m_clipboard.get(IClipboard::kText));
    EXPECT_FALSE(clipboard.m_clipboard.has(IClipboard::kFileList));
    clipboard.m_clipboard.close();
}

TEST(ServerReconnectTests, trustedMaterializedFileEchoCommitsReadyPathsForReplay)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("source");
    config.addScreen("target");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents,
                         clipboardEvents, serverEvents);

    ClipboardPrimaryClient primary;
    RecordingClient source("source");
    BoundBulkRecordingClient target("target");
    Server server;
    initializeServer(server, config, primary, events, target);
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clients.insert(std::make_pair(source.getName(), &source));
    server.m_clientSet.insert(&primary);
    server.m_clientSet.insert(&source);
    server.m_enableClipboard = true;
    server.m_active = &primary;

    const barrier::fs::path staleSourcePath =
        barrier::fs::u8path("/remote/source/original.txt");
    const barrier::fs::path readyPath =
        barrier::fs::u8path("/tmp/weave-cache/materialized.txt");
    Server::ClipboardInfo& clipboard =
        server.m_clipboards[kClipboardClipboard];
    clipboard.m_clipboardOwner = primary.getName();
    clipboard.m_clipboardSeqNum = 11;
    clipboard.m_pendingClipboardFetch = true;
    clipboard.m_previousClipboardOwner = source.getName();
    clipboard.m_previousClipboardSeqNum = 10;
    clipboard.m_hasClipboardRollback = true;
    clipboard.m_clipboard = makeSourcePathsClipboard(staleSourcePath);
    clipboard.m_clipboardData.set(clipboard.m_clipboard.marshall());

    server.m_clipboardRevision.advance();
    server.m_readyFileClipboardSession = kMaterializedFileSessionId;
    server.m_readyFileClipboardPaths.push_back(readyPath.u8string());
    server.m_readyFileClipboardRevision = server.m_clipboardRevision;
    primary.sourceClipboard = makeMaterializedPathsClipboard(readyPath);
    primary.clipboardAvailable = true;

    ASSERT_TRUE(server.onClipboardChanged(
        &primary, kClipboardClipboard, clipboard.m_clipboardSeqNum));
    EXPECT_EQ(source.getName(), clipboard.m_clipboardOwner);
    EXPECT_TRUE(server.m_readyFileClipboardSession.empty());

    server.m_active = &target;
    server.m_clipboards[kClipboardSelection].m_clipboardOwner =
        target.getName();
    server.replayClipboardsToActive();

    // A remote client cannot use the primary's local materialized paths.
    // Queue a package from the trusted local cache; absent bulk connectivity
    // must leave it pending, not publish those paths over the control wire.
    EXPECT_EQ(0u, target.setClipboardCount);
    EXPECT_EQ(&target, server.m_pendingFileClipboardPrefetchTarget);
    ASSERT_EQ(1u, server.m_pendingFileClipboardPrefetchPaths.size());
    EXPECT_EQ(readyPath, server.m_pendingFileClipboardPrefetchPaths.front());
}

TEST(ServerReconnectTests, invalidRemoteClipboardRollsBackPendingGrab)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents,
                         clipboardEvents, serverEvents);

    ClipboardPrimaryClient primary;
    RecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clients.insert(std::make_pair(client.getName(), &client));
    server.m_clientSet.insert(&primary);
    server.m_clientSet.insert(&client);
    server.m_enableClipboard = true;
    server.m_active = &primary;

    Server::ClipboardInfo& clipboard =
        server.m_clipboards[kClipboardClipboard];
    clipboard.m_clipboardOwner = primary.getName();
    clipboard.m_clipboardSeqNum = 5;
    clipboard.m_clipboard = makeTextClipboard("last committed clipboard");
    clipboard.m_clipboardData.set(clipboard.m_clipboard.marshall());

    IScreen::ClipboardInfo grab;
    grab.m_id = kClipboardClipboard;
    grab.m_sequenceNumber = 10;
    server.handleClipboardGrabbed(
        Event(Event::kUnknown, NULL, &grab, Event::kDontFreeData), &client);
    ASSERT_EQ(client.getName(), clipboard.m_clipboardOwner);
    ASSERT_TRUE(clipboard.m_pendingClipboardFetch);

    client.sourceClipboard = makeMaterializedPathsClipboard(
        barrier::fs::u8path("/tmp/untrusted-cache/remote-file.txt"));
    client.clipboardAvailable = true;

    EXPECT_FALSE(server.onClipboardChanged(
        &client, kClipboardClipboard, 10));

    EXPECT_EQ(primary.getName(), clipboard.m_clipboardOwner);
    EXPECT_EQ(5u, clipboard.m_clipboardSeqNum);
    EXPECT_FALSE(clipboard.m_pendingClipboardFetch);
    ASSERT_TRUE(clipboard.m_clipboard.open(0));
    ASSERT_TRUE(clipboard.m_clipboard.has(IClipboard::kText));
    EXPECT_EQ("last committed clipboard",
              clipboard.m_clipboard.get(IClipboard::kText));
    clipboard.m_clipboard.close();
}

TEST(ServerReconnectTests, onClipboardChangedStripsImageFileListMetadataBeforeForwarding)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    ClipboardPrimaryClient primary;
    RecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_enableClipboard = true;
    server.m_active = &client;

    Server::ClipboardInfo& clipboard = server.m_clipboards[kClipboardClipboard];
    clipboard.m_clipboardOwner = primary.getName();
    clipboard.m_clipboardSeqNum = 10;
    clipboard.m_pendingClipboardFetch = true;
    primary.sourceClipboard = makeImageClipboardWithSourcePathMetadata(
        barrier::fs::u8path("/tmp/image-copy.png"));
    primary.clipboardAvailable = true;

    server.onClipboardChanged(&primary, kClipboardClipboard, 10);

    EXPECT_FALSE(clipboard.m_pendingClipboardFetch);
    EXPECT_EQ(1u, client.clipboardDirtyCount);
    EXPECT_TRUE(client.lastClipboardDirty);
    EXPECT_EQ(1u, client.setClipboardCount);
    ASSERT_TRUE(clipboard.m_clipboard.open(0));
    EXPECT_TRUE(clipboard.m_clipboard.has(IClipboard::kPNG));
    EXPECT_FALSE(clipboard.m_clipboard.has(IClipboard::kFileList));
    EXPECT_FALSE(clipboard.m_clipboard.has(IClipboard::kText));
    clipboard.m_clipboard.close();
    ASSERT_TRUE(client.lastSetClipboard.open(0));
    ASSERT_TRUE(client.lastSetClipboard.has(IClipboard::kPNG));
    EXPECT_FALSE(client.lastSetClipboard.has(IClipboard::kFileList));
    EXPECT_FALSE(client.lastSetClipboard.has(IClipboard::kText));
    client.lastSetClipboard.close();
}

TEST(ServerReconnectTests, delayedSwitchReanchorsActiveWhenPrimaryCannotBeEntered)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    UnenterablePrimaryClient primary;
    RecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_x = client.shapeX - 20;
    server.m_y = 100;
    server.m_switchScreen = &primary;
    server.m_switchWaitX = 0;
    server.m_switchWaitY = 0;

    server.handleSwitchWaitTimeout(Event(Event::kUnknown), NULL);

    EXPECT_EQ(&client, server.m_active);
    EXPECT_GE(server.m_x, client.shapeX);
    EXPECT_LT(server.m_x, client.shapeX + client.shapeW);
    EXPECT_EQ(100, server.m_y);
    EXPECT_EQ(1u, client.mouseMoveCount);
    EXPECT_EQ(server.m_x, client.mouseMoveX);
    EXPECT_EQ(100, client.mouseMoveY);
    EXPECT_EQ(NULL, server.m_switchScreen);
}

TEST(ServerReconnectTests, invalidFileCompletionReleasesReceiveState)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    NiceMock<MockPrimaryClient> primary;
    ON_CALL(primary, getToggleMask()).WillByDefault(Return(KeyModifierCapsLock));
    ON_CALL(primary, getEventTarget()).WillByDefault(Return(&primary));

    RecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);

    ASSERT_TRUE(server.getFileReceiveSession().begin(1024, 0, 0));
    ASSERT_TRUE(server.getFileReceiveSession().append("partial"));
    const barrier::fs::path spoolPath = server.getFileReceiveSession().spoolPath();

    server.onFileRecieveCompleted(
        server.getFileReceiveSession().generation());

    EXPECT_EQ(0u, server.getFileReceiveSession().expectedSize());
    EXPECT_TRUE(server.getFileReceiveSession().data().empty());
    EXPECT_TRUE(server.getFileReceiveSession().spoolPath().empty());
    EXPECT_FALSE(barrier::fs::exists(spoolPath));
}

TEST(ServerReconnectTests, staleFileCompletionDoesNotResetNewReceive)
{
    Config config;
    config.addScreen("primary");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    NiceMock<MockPrimaryClient> primary;
    RecordingClient active("primary");
    Server server;
    initializeServer(server, config, primary, events, active);

    ASSERT_TRUE(server.getFileReceiveSession().begin(3, 1024, 1024));
    const std::uint64_t staleGeneration =
        server.getFileReceiveSession().generation();
    ASSERT_TRUE(server.getFileReceiveSession().append("old"));
    ASSERT_TRUE(server.getFileReceiveSession().finish());

    std::string completedData;
    size_t completedSize = 0;
    barrier::fs::path completedSpool;
    server.getFileReceiveSession().takeCompleted(
        completedData, completedSize, completedSpool);
    ASSERT_EQ("old", completedData);
    ASSERT_EQ(3u, completedSize);
    ASSERT_TRUE(server.getFileReceiveSession().begin(4, 1024, 1024));
    const std::uint64_t currentGeneration =
        server.getFileReceiveSession().generation();
    server.onFileRecieveCompleted(staleGeneration);

    EXPECT_GT(currentGeneration, staleGeneration);
    EXPECT_TRUE(server.getFileReceiveSession().matchesGeneration(currentGeneration));
    EXPECT_EQ(FileReceiveSession::kReceiving,
              server.getFileReceiveSession().state());
    EXPECT_EQ(4u, server.getFileReceiveSession().expectedSize());
}

TEST(ServerReconnectTests, singleFileTransferRejectsSymlinkSource)
{
    Server server;

    const barrier::fs::path target =
        barrier::fs::temp_directory_path() / barrier::fs::u8path("weave-server-regular-source.txt");
    const barrier::fs::path link =
        barrier::fs::temp_directory_path() / barrier::fs::u8path("weave-server-symlink-source.txt");
    std::error_code ec;
    barrier::fs::remove(target, ec);
    barrier::fs::remove(link, ec);
    {
        std::ofstream file(target.u8string().c_str(), std::ios::out | std::ios::binary | std::ios::trunc);
        file << "payload";
    }
    barrier::fs::create_symlink(target, link, ec);
    if (ec) {
        barrier::fs::remove(target, ec);
        GTEST_SKIP() << "filesystem does not allow symlink creation: " << ec.message();
    }

    barrier::fs::path sourcePath;
    barrier::fs::path tempPackagePath;
    std::string error;
    EXPECT_FALSE(testServerPrepareTransferSource(link.u8string().c_str(),
                                                 sourcePath,
                                                 tempPackagePath,
                                                 error));
    EXPECT_EQ("transfer source must be a regular file", error);
    EXPECT_TRUE(tempPackagePath.empty());

    barrier::fs::remove(link, ec);
    barrier::fs::remove(target, ec);
}

TEST(ServerReconnectTests, invalidRemoteClipboardPackageDoesNotPublishReadyClipboard)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    UInt32 readyEvents = 0;
    ON_CALL(events, addEvent(_))
        .WillByDefault(Invoke([&readyEvents](const Event& event) {
            if (event.getDataObject() != NULL) {
                ++readyEvents;
            }
            Event::deleteData(event);
        }));

    NiceMock<MockPrimaryClient> primary;
    RecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);

    server.testWriteRemoteClipboardTransfer(invalidTransferPackageData(), "bad-session");

    EXPECT_EQ(0u, readyEvents);
}

TEST(ServerReconnectTests, manualAndDragDropsPreserveClipboardWhileWritingFiles)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    FileEvents fileEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents,
                         serverEvents);
    fileEvents.setEvents(&events);
    ON_CALL(events, forFile()).WillByDefault(ReturnRef(fileEvents));

    UInt32 publishRequests = 0;
    ON_CALL(events, addEvent(_))
        .WillByDefault(Invoke([&publishRequests](const Event& event) {
            if (event.getDataObject() != NULL) {
                Server::FileClipboardReadyInfo* info =
                    static_cast<Server::FileClipboardReadyInfo*>(
                        event.getDataObject());
                if (info->m_publishClipboard) {
                    ++publishRequests;
                }
            }
            Event::deleteData(event);
        }));

    NiceMock<MockPrimaryClient> primary;
    RecordingClient active("primary");
    Server server;
    initializeServer(server, config, primary, events, active);
    const barrier::fs::path root =
        barrier::fs::temp_directory_path() /
        barrier::fs::u8path("weave-server-transfer-kind-clipboard-test");
    barrier::fs::remove_all(root);
    barrier::fs::create_directories(root);

    server.testWriteDroppedFileTransfer(
        barrier::FileTransferKind::kManual, root.u8string(),
        "manual.txt", "manual payload");
    server.testWriteDroppedFileTransfer(
        barrier::FileTransferKind::kDrag, root.u8string(),
        "drag.txt", "drag payload");

    EXPECT_EQ(0u, publishRequests);
    EXPECT_TRUE(barrier::fs::exists(root / "manual.txt"));
    EXPECT_TRUE(barrier::fs::exists(root / "drag.txt"));

    server.testWriteDroppedFileTransfer(
        barrier::FileTransferKind::kClipboard, root.u8string(),
        "clipboard.txt", "clipboard payload");

    EXPECT_EQ(1u, publishRequests);
    EXPECT_TRUE(barrier::fs::exists(root / "clipboard.txt"));
    barrier::fs::remove_all(root);
}

TEST(ServerReconnectTests, staleFileClipboardReadyDoesNotReplacePendingSession)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents, serverEvents);

    UInt32 publishedEvents = 0;
    ON_CALL(events, addEvent(_))
        .WillByDefault(Invoke([&publishedEvents](const Event& event) {
            if (event.getDataObject() != NULL) {
                ++publishedEvents;
            }
            Event::deleteData(event);
        }));

    NiceMock<MockPrimaryClient> primary;
    RecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_remoteFileClipboardSession = "current-session";
    server.m_readyFileClipboardSession = "ready-session";
    server.m_readyFileClipboardPaths.push_back("/tmp/current-ready.txt");

    Server::FileClipboardReadyInfo info;
    info.m_sessionId = "stale-session";
    info.m_paths.push_back("/tmp/stale-ready.txt");
    info.m_publishClipboard = false;
    Event event(Event::kUnknown, &server, &info, Event::kDontFreeData);

    server.handleFileClipboardReadyEvent(event, NULL);

    EXPECT_EQ("current-session", server.m_remoteFileClipboardSession);
    EXPECT_EQ("ready-session", server.m_readyFileClipboardSession);
    ASSERT_EQ(1u, server.m_readyFileClipboardPaths.size());
    EXPECT_EQ("/tmp/current-ready.txt", server.m_readyFileClipboardPaths[0]);
    EXPECT_EQ(0u, publishedEvents);
}

TEST(ServerReconnectTests, primaryClipboardGrabSupersedesPendingRemoteFileClipboard)
{
    Config config;
    config.addScreen("primary");
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents,
                         serverEvents);

    ClipboardPrimaryClient primary;
    RecordingClient client("client");
    Server server;
    initializeServer(server, config, primary, events, client);
    server.m_clients.insert(std::make_pair(primary.getName(), &primary));
    server.m_clientSet.insert(&primary);
    server.m_enableClipboard = true;
    server.m_clipboardRevision.advance();
    server.m_remoteFileClipboardSession = "remote-file-a";
    server.m_remoteFileClipboardRevision = server.m_clipboardRevision;

    IScreen::ClipboardInfo grabbed;
    grabbed.m_id = kClipboardClipboard;
    grabbed.m_sequenceNumber = 11;
    server.handleClipboardGrabbed(
        Event(Event::kUnknown, NULL, &grabbed, Event::kDontFreeData),
        &primary);

    Server::FileClipboardReadyInfo ready;
    ready.m_sessionId = "remote-file-a";
    ready.m_paths.push_back("/tmp/materialized-a.txt");
    Event readyEvent(Event::kUnknown, &server, &ready, Event::kDontFreeData);
    server.handleFileClipboardReadyEvent(readyEvent, NULL);

    EXPECT_TRUE(server.m_remoteFileClipboardSession.empty());
    EXPECT_TRUE(server.m_readyFileClipboardSession.empty());
    EXPECT_TRUE(server.m_readyFileClipboardPaths.empty());
    EXPECT_EQ(0u, primary.setClipboardCount);
}

TEST(ServerReconnectTests, newerClipboardRevisionRejectsOlderFileCompletion)
{
    Config config;
    config.addScreen("primary");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents, clipboardEvents,
                         serverEvents);

    ClipboardPrimaryClient primary;
    RecordingClient active("primary");
    Server server;
    initializeServer(server, config, primary, events, active);

    server.m_clipboardRevision.advance();
    const barrier::ClipboardRevision fileRevision = server.m_clipboardRevision;
    server.m_remoteFileClipboardSession = "remote-file-a";
    server.m_remoteFileClipboardRevision = fileRevision;

    server.supersedeFileClipboard("newer text clipboard");

    Server::FileClipboardReadyInfo ready;
    ready.m_sessionId = "remote-file-a";
    ready.m_paths.push_back("/tmp/materialized-a.txt");
    ready.m_revision = fileRevision;
    Event readyEvent(Event::kUnknown, &server, &ready, Event::kDontFreeData);
    server.handleFileClipboardReadyEvent(readyEvent, NULL);

    EXPECT_NE(fileRevision, server.m_clipboardRevision);
    EXPECT_TRUE(server.m_readyFileClipboardSession.empty());
    EXPECT_TRUE(server.m_readyFileClipboardPaths.empty());
    EXPECT_EQ(0u, primary.setClipboardCount);
}

TEST(ServerReconnectTests, replacementTransfersScreensaverOwnershipBeforeOldClientRetires)
{
    Config config;
    config.addScreen("client");

    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientProxyEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    setEventTypeDefaults(events, clientProxyEvents, screenEvents,
                         clipboardEvents, serverEvents);
    ON_CALL(events, addEvent(_)).WillByDefault(Invoke([](const Event& event) {
        Event::deleteData(event);
    }));

    NiceMock<MockPrimaryClient> primary;
    ON_CALL(primary, getToggleMask()).WillByDefault(Return(0));
    ON_CALL(primary, getEventTarget()).WillByDefault(Return(&primary));

    RevocableRecordingClient oldClient("client");
    RecordingClient newClient("client");
    Server server;
    initializeServer(server, config, primary, events, oldClient);
    oldClient.inputEpoch = 41;
    server.m_seqNum = 41;

    server.adoptClient(&newClient);

    EXPECT_EQ(&oldClient, server.m_active);
    EXPECT_EQ(1u, oldClient.revokeCount);
    EXPECT_EQ(41u, oldClient.revokeInputEpoch);
    EXPECT_EQ(0u, newClient.enterCount);

    server.m_activeSaver = &oldClient;
    server.m_active = &primary;

    BaseClientProxy::InputHandoffReadyInfo revoked(
        oldClient.revokeHandoffSeqNum, true);
    Event revokedEvent(Event::kUnknown, &oldClient, &revoked,
                       Event::kDontFreeData);
    server.handleInputHandoffReady(revokedEvent, &oldClient);

    EXPECT_EQ(&primary, server.m_active);
    EXPECT_EQ(&newClient, server.m_activeSaver);
    EXPECT_EQ(0u, newClient.enterCount);
    EXPECT_EQ(0u, oldClient.leaveCount);
}

class DeviceClipboardPolicyTests : public ::testing::Test {
protected:
    Config config;
    NiceMock<MockEventQueue> events;
    ClientProxyEvents clientEvents;
    IScreenEvents screenEvents;
    ClipboardEvents clipboardEvents;
    ServerEvents serverEvents;
    ClipboardPrimaryClient primary;
    RecordingClient book{"book"}, ubuntu{"ubuntu"};
    Server server;
    void SetUp() override {
        config.addScreen("primary"); config.addScreen("book"); config.addScreen("ubuntu");
        config.addOption("", kOptionClipboardSharing, 1);
        config.addOption("book", kOptionClipboardSharing, 0);
        setEventTypeDefaults(events, clientEvents, screenEvents, clipboardEvents, serverEvents);
        initializeServer(server, config, primary, events, book);
        server.m_enableClipboard = true;
        server.m_clients["ubuntu"] = &ubuntu; server.m_clientSet.insert(&ubuntu);
        server.m_clients[primary.getName()] = &primary; server.m_clientSet.insert(&primary);
        auto& clipboard = server.m_clipboards[kClipboardClipboard];
        clipboard.m_clipboardOwner = primary.getName();
        clipboard.m_clipboard = makeTextClipboard("private fixture");
        server.m_clipboards[kClipboardSelection].m_clipboardOwner = "ubuntu";
    }
};

TEST_F(DeviceClipboardPolicyTests, SendsOneEffectiveOptionAndKeepsInputConnection)
{
    for (auto* client : {&book, &ubuntu}) {
        server.sendOptions(client);
        unsigned count=0;
        for (size_t i=0; i+1<client->receivedOptions.size(); i+=2) {
            if(client->receivedOptions[i]==kOptionClipboardSharing) {
                ++count;
                EXPECT_EQ(client==&book ? 0u : 1u, client->receivedOptions[i+1]);
            }
        }
        EXPECT_EQ(1u,count);
        EXPECT_EQ(1u,server.m_clientSet.count(client));
    }
}

TEST_F(DeviceClipboardPolicyTests, ExcludedDeviceReceivesNeitherReplayNorImmediateUpdate)
{
    server.replayClipboardsToActive();
    EXPECT_EQ(0u,book.setClipboardCount);
    auto next=makeTextClipboard("new private fixture");
    ASSERT_TRUE(server.onClipboardChanged(&primary,kClipboardClipboard,0,&next));
    EXPECT_EQ(0u,book.setClipboardCount);
    EXPECT_FALSE(book.lastClipboardDirty);
    EXPECT_TRUE(ubuntu.lastClipboardDirty);
    server.m_active=&ubuntu;
    server.replayClipboardsToActive();
    EXPECT_GT(ubuntu.setClipboardCount,0u);
    EXPECT_EQ("new private fixture",ubuntu.lastSetClipboard.get(IClipboard::kText));
}

TEST_F(DeviceClipboardPolicyTests, ExcludedDeviceCannotTakeOwnershipOrPublishLateData)
{
    IScreen::ClipboardInfo info{kClipboardClipboard,10};
    server.handleClipboardGrabbed(Event(Event::kUnknown,NULL,&info,Event::kDontFreeData),&book);
    EXPECT_EQ(primary.getName(),server.m_clipboards[kClipboardClipboard].m_clipboardOwner);
    auto data=makeTextClipboard("excluded fixture");
    EXPECT_FALSE(server.onClipboardChanged(&book,kClipboardClipboard,10,&data));
    EXPECT_EQ("private fixture",server.m_clipboards[kClipboardClipboard].m_clipboard.get(IClipboard::kText));
}

TEST_F(DeviceClipboardPolicyTests, focusAcceptsOnlyTheAnnouncedCopyAcrossHandoff)
{
    server.m_clipboardFollowFocus = true;
    server.m_active = &primary;
    auto& clipboard = server.m_clipboards[kClipboardClipboard];
    IScreen::ClipboardInfo info{kClipboardClipboard, 7};
    const auto grab = [&](BaseClientProxy* client) {
        server.handleClipboardGrabbed(Event(Event::kUnknown, nullptr, &info, Event::kDontFreeData), client);
    };
    grab(&ubuntu);
    EXPECT_EQ(primary.getName(), clipboard.m_clipboardOwner);
    server.m_active = &ubuntu;
    grab(&ubuntu);
    EXPECT_EQ(ubuntu.getName(), clipboard.m_clipboardOwner);
    ASSERT_TRUE(clipboard.m_pendingClipboardFetch);
    server.m_active = &primary;
    server.replayClipboardsToActive();
    auto text = makeTextClipboard("explicit copy");
    ASSERT_TRUE(server.onClipboardChanged(&ubuntu, kClipboardClipboard, 7, &text));
    auto late = makeTextClipboard("late background write");
    EXPECT_FALSE(server.onClipboardChanged(&ubuntu, kClipboardClipboard, 7, &late));
    EXPECT_FALSE(server.onClipboardChanged(&ubuntu, kClipboardSelection, 7, &late));
    info.m_sequenceNumber = 6;
    grab(&primary);
    EXPECT_EQ(ubuntu.getName(), clipboard.m_clipboardOwner);
    EXPECT_EQ("explicit copy", clipboard.m_clipboard.get(IClipboard::kText));
}

TEST_F(DeviceClipboardPolicyTests, FileReplayToExcludedDeviceDoesNotStartTransfer)
{
    server.m_clipboards[kClipboardClipboard].m_clipboard =
        makeSourcePathsClipboard(barrier::fs::u8path("/tmp/nonexistent-policy-fixture"));
    server.replayClipboardsToActive();
    EXPECT_EQ(0u,book.setClipboardCount);
    EXPECT_EQ(nullptr,server.m_pendingFileClipboardPrefetchTarget);
    EXPECT_EQ(nullptr,server.m_sendFileThread);
}

TEST_F(DeviceClipboardPolicyTests, BulkRetryDoesNotSendCachedClipboardToExcludedDevice)
{
    FileEvents fileEvents; fileEvents.setEvents(&events);
    ON_CALL(events, forFile()).WillByDefault(ReturnRef(fileEvents));
    IStreamEvents streamEvents; streamEvents.setEvents(&events);
    ON_CALL(events, forIStream()).WillByDefault(ReturnRef(streamEvents));
    auto* stream = new NiceMock<MockStream>;
    ON_CALL(*stream, getEventTarget()).WillByDefault(Return(stream));
    ClientProxy1_6 proxy("book",stream,&server,&events);
    auto data = makeTextClipboard("excluded retry fixture");
    EXPECT_CALL(*stream, write(_, _)).Times(0);
    proxy.setClipboard(kClipboardClipboard,&data);
    proxy.testRunClipboardSendRetry();
    EXPECT_FALSE(proxy.testClipboardDirty(kClipboardClipboard));
    EXPECT_FALSE(proxy.testHasClipboardSendRetryTimer());
    EXPECT_FALSE(proxy.queueFileClipboardMetadata(&data));
}
