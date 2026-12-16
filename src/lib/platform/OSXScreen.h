/*
 * barrier -- mouse and keyboard sharing utility
 * Copyright (C) 2012-2016 Symless Ltd.
 * Copyright (C) 2004 Chris Schoeneman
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

#pragma once

#include "platform/OSXClipboard.h"
#include "platform/OSXClipboardWorker.h"
#include "platform/OSXInputLoop.h"
#include "platform/OSXScrollSettings.h"
#include "barrier/PlatformScreen.h"
#include "barrier/DragInformation.h"
#include "base/EventTypes.h"
#include "common/stdmap.h"
#include "common/stdvector.h"

#include <bitset>
#include <atomic>
#include <mutex>
#include <chrono>
#include <deque>
#include <Carbon/Carbon.h>
#include <mach/mach_port.h>
#include <mach/mach_interface.h>
#include <mach/mach_init.h>
#include <IOKit/pwr_mgt/IOPMLib.h>
#include <IOKit/IOMessage.h>

extern "C" {
    typedef int CGSConnectionID;
    CGError CGSSetConnectionProperty(CGSConnectionID cid, CGSConnectionID targetCID, CFStringRef key, CFTypeRef value);
    int _CGSDefaultConnection();
}


template <class T>
class CondVar;
class EventQueueTimer;
class Mutex;
class Thread;
class OSXKeyState;
class OSXScreenSaver;
class IEventQueue;
class Mutex;

//! Implementation of IPlatformScreen for OS X
class OSXScreen : public PlatformScreen {
public:
    OSXScreen(IEventQueue* events, bool isPrimary, bool autoShowHideCursor=true,
              CFStringRef pasteboardName=kPasteboardClipboard,
              OSXClipboardWorker::SnapshotReader clipboardReader = {});
    virtual ~OSXScreen();

    IEventQueue*        getEvents() const { return m_events; }

    // IScreen overrides
    virtual void*        getEventTarget() const override;
    virtual bool        getClipboard(ClipboardID id, IClipboard*) const override;
    virtual void        getShape(SInt32& x, SInt32& y,
                            SInt32& width, SInt32& height) const override;
    virtual void        getCursorPos(SInt32& x, SInt32& y) const override;
    bool                getVisibleAreaAt(SInt32, SInt32, SInt32&, SInt32&,
                            SInt32&, SInt32&) const override;
    bool                adjustPointToVisibleAreaNearAnchor(
                            SInt32, SInt32, SInt32&, SInt32&) override;

    // IPrimaryScreen overrides
    virtual void        reconfigure(UInt32 activeSides) override;
    virtual void        warpCursor(SInt32 x, SInt32 y) override;
    virtual UInt32        registerHotKey(KeyID key, KeyModifierMask mask) override;
    virtual void        unregisterHotKey(UInt32 id) override;
    virtual void        fakeInputBegin() override;
    virtual void        fakeInputEnd() override;
    virtual SInt32        getJumpZoneSize() const override;
    virtual bool        isAnyMouseButtonDown(UInt32& buttonID) const override;
    virtual void        getCursorCenter(SInt32& x, SInt32& y) const override;

    // ISecondaryScreen overrides
    virtual void        fakeMouseButton(ButtonID id, bool press) override;
    virtual void        fakeMouseMove(SInt32 x, SInt32 y) override;
    virtual void        fakeMouseRelativeMove(SInt32 dx, SInt32 dy) const override;
    virtual void        fakeMouseWheel(SInt32 xDelta, SInt32 yDelta) const override;

    // IKeyState overrides: the primary tap and all shadow-state access share
    // the input owner. Secondary/disabled screens remain synchronous.
    void                updateKeyMap() override;
    void                updateKeyState() override;
    void                setHalfDuplexMask(KeyModifierMask mask) override;
    void                fakeKeyDown(KeyID id, KeyModifierMask mask, KeyButton button) override;
    bool                fakeKeyRepeat(KeyID id, KeyModifierMask mask, SInt32 count, KeyButton button) override;
    bool                fakeKeyUp(KeyButton button) override;
    void                fakeKeyDownForHandoff(KeyID, KeyModifierMask, KeyButton, std::uint64_t) override;
    bool                fakeKeyUpForHandoff(KeyButton, std::uint64_t) override;
    void                fakeMouseButtonForHandoff(ButtonID, bool, std::uint64_t) override;
    void                fakeAllKeysUp() override;
    bool                fakeCtrlAltDel() override;
    bool                isKeyDown(KeyButton button) const override;
    KeyModifierMask     getActiveModifiers() const override;
    KeyModifierMask     pollActiveModifiers() const override;
    SInt32              pollActiveGroup() const override;
    void                pollPressedKeys(KeyButtonSet& pressedKeys) const override;

    // IPlatformScreen overrides
    virtual void        enable() override;
    virtual void        disable() override;
    virtual void        enter() override;
    bool                tryEnter() override;
    bool                tryEnterAt(SInt32 x, SInt32 y) override;
    virtual bool        leave() override;
    virtual bool        setClipboard(ClipboardID, const IClipboard*) override;
    bool                getClipboardSnapshot(ClipboardID, std::shared_ptr<const String>*, UInt32*) const override;
    bool                setClipboardSnapshot(ClipboardID, const std::shared_ptr<const String>&) override;
    bool                setClipboardSnapshot(ClipboardID, const std::shared_ptr<const String>&,
                                             std::uint64_t publicationId) override;
    bool                hasAsyncClipboardSnapshots() const override { return true; }
    bool                hasAsyncClipboardPublications() const override { return true; }
    virtual void        checkClipboards() override;
    virtual void        openScreensaver(bool notify) override;
    virtual void        closeScreensaver() override;
    virtual void        screensaver(bool activate) override;
    virtual void        resetOptions() override;
    virtual void        setOptions(const OptionsList& options) override;
    virtual void        setSequenceNumber(UInt32) override;
    virtual bool        isPrimary() const override;
    virtual void        fakeDraggingFiles(DragFileList fileList) override;
    virtual std::string& getDraggingFilename() override;

    const std::string& getDropTarget() const override;
    void                setDropTarget(const std::string& target) override;
    void                waitForCarbonLoop() const;

protected:
    // IPlatformScreen overrides
    virtual void        handleSystemEvent(const Event&, void*) override;
    virtual void        updateButtons() override;
    virtual IKeyState*    getKeyState() const override;

private:
    friend class OSXScreenCursorTestAccess;
    friend class OSXScreenShapeTestAccess;
    friend class OSXScreenInputStateTestAccess;
    bool                needsInputDispatch() const;
    bool                invokeInputState(std::function<void()> operation) const;
    OSXInputLoop::ReleaseResult invokeInputRelease(std::function<void()> operation) const;
    void                initializeInputState();
    void                updateScreenShape();
    void                handleDisplayChange(const Event&, void*);
    void                postMouseEvent(CGPoint&) const;

    // convenience function to send events
    void                sendEvent(Event::Type type, void* = NULL) const;
    void                sendClipboardEvent(Event::Type type, ClipboardID id) const;

    // message handlers
    bool                onMouseMove(CGFloat mx, CGFloat my);
    // mouse button handler.  pressed is true if this is a mousedown
    // event, false if it is a mouseup event.  macButton is the index
    // of the button pressed using the mac button mapping.
    bool                onMouseButton(bool pressed, UInt16 macButton);
    bool                completeLocalKeyRelease(KeyButton localButton);
    bool                onMouseWheel(SInt32 xDelta, SInt32 yDelta) const;

    void                constructMouseButtonEventMap();

    bool                onKey(CGEventRef event);
    void                onModifierFlags(CGEventFlags flags, bool flagsChanged);

    void                onMediaKey(CGEventRef event);

    bool                onHotKey(EventRef event) const;

    // Added here to allow the carbon cursor hack to be called.
    void                showCursor();
    void                hideCursor();
    bool                setPointerDetached(bool detached);
    void                createEventTap();
    void                destroyEventTap();
    void                setInputCapture(bool capture);
    static CGEventRef handleLocalInput(CGEventTapProxy, CGEventType, CGEventRef, void*);
    static CGEventRef handleCapturedInput(CGEventTapProxy, CGEventType, CGEventRef, void*);
    void                initializePointerMotion();
    CGError             warpPointer(CGPoint, bool skipIfAlreadyParked = false);
    bool                recordPointerPosition(CGPoint, CGEventTimestamp, bool);
    void                compensatePointerMotion(CGEventRef, CGEventTimestamp, double&, double&);

    // map barrier mouse button to mac buttons
    ButtonID            mapBarrierButtonToMac(UInt16) const;

    // map mac mouse button to barrier buttons
    ButtonID            mapMacButtonToBarrier(UInt16) const;

    // map mac scroll wheel value to a barrier scroll wheel value
    SInt32                mapScrollWheelToBarrier(float) const;

    // map barrier scroll wheel value to a mac scroll wheel value
    SInt32                mapScrollWheelFromBarrier(float) const;

    // enable/disable drag handling for buttons 3 and up
    void                enableDragTimer(bool enable);

    // drag timer handler
    void                handleDrag(const Event&, void*);

    // clipboard check timer handler
    void                handleClipboardCheck(const Event&, void*);

    // Resolution switch callback
    static void    displayReconfigurationCallback(CGDirectDisplayID,
                            CGDisplayChangeSummaryFlags, void*);

    // fast user switch callback
    static pascal OSStatus
                        userSwitchCallback(EventHandlerCallRef nextHandler,
                           EventRef theEvent, void* inUserData);

    // sleep / wakeup support
    void watchSystemPowerThread();
    static void            testCanceled(CFRunLoopTimerRef timer, void*info);
    static void            powerChangeCallback(void* refcon, io_service_t service,
                            natural_t messageType, void* messageArgument);
    void                handlePowerChangeRequest(natural_t messageType,
                             void* messageArgument);

    void                handleConfirmSleep(const Event& event, void*);

    // global hotkey operating mode
    static bool            isGlobalHotKeyOperatingModeAvailable();
    static void            setGlobalHotKeysEnabled(bool enabled);
    static bool            getGlobalHotKeysEnabled();

    // Quartz event tap support
    static CGEventRef    handleCGInputEvent(CGEventTapProxy proxy,
                                           CGEventType type,
                                           CGEventRef event,
                                           void* refcon);
    static CGEventRef    handleCGInputEventSecondary(CGEventTapProxy proxy,
                                                    CGEventType type,
                                                    CGEventRef event,
                                                    void* refcon);

    // convert CFString to char*
    static char*        CFStringRefToUTF8String(CFStringRef aString);

    void get_drop_target_thread();
    void finishFakeDrag();

private:
    struct HotKeyItem {
    public:
        HotKeyItem(UInt32, UInt32);
        HotKeyItem(EventHotKeyRef, UInt32, UInt32);

        EventHotKeyRef    getRef() const;

        bool            operator<(const HotKeyItem&) const;

    private:
        EventHotKeyRef    m_ref;
        UInt32            m_keycode;
        UInt32            m_mask;
    };

    enum EMouseButtonState {
        kMouseButtonUp = 0,
        kMouseButtonDragged,
        kMouseButtonDown,
        kMouseButtonStateMax
    };


    class MouseButtonState {
    public:
        void set(UInt32 button, EMouseButtonState state);
        bool any();
        void reset();
        void overwrite(UInt32 buttons);

        bool test(UInt32 button) const;
        SInt8 getFirstButtonDown() const;
    private:
        std::bitset<NumButtonIDs>      m_buttons;
    };

    typedef std::map<UInt32, HotKeyItem> HotKeyMap;
    typedef std::vector<UInt32> HotKeyIDList;
    typedef std::map<KeyModifierMask, UInt32> ModifierHotKeyMap;
    typedef std::map<HotKeyItem, UInt32> HotKeyToIDMap;

    // true if screen is being used as a primary screen, false otherwise
    bool                m_isPrimary;

    // true if mouse has entered the screen
    std::atomic<bool>   m_isOnScreen;

    // the display
    CGDirectDisplayID    m_displayID;

    // screen shape stuff
    mutable std::mutex    m_shapeMutex;
    std::vector<CGRect>   m_visibleAreas;
    SInt32                m_x = 0, m_y = 0;
    SInt32                m_w = 0, m_h = 0;
    SInt32                m_xCenter = 0, m_yCenter = 0;
    bool                  m_displayConfiguring = false;
    bool                  m_shapeNeedsNotify = false;
    std::chrono::steady_clock::time_point m_displayConfigurationStarted;
    UInt64                m_displayGeneration = 0;
    Event::Type           m_displayChangeEvent = Event::kUnknown;

    // mouse state
    mutable std::atomic<SInt32> m_xCursor{0}, m_yCursor{0};
    mutable std::atomic<bool> m_cursorPosValid;

    /* FIXME: this data structure is explicitly marked mutable due
       to a need to track the state of buttons since the remote
       side only lets us know of change events, and because the
       fakeMouseButton button method is marked 'const'. This is
       Evil, and this should be moved to a place where it need not
       be mutable as soon as possible. */
    mutable MouseButtonState m_buttonState;
    typedef std::map<UInt16, CGEventType> MouseButtonEventMapType;
    std::vector<MouseButtonEventMapType> MouseButtonEventMap;

    bool                m_cursorHidden;
    bool                m_pointerDetached = false;
    CGPoint             m_parkPoint = CGPointZero;
    CGEventTimestamp    m_localMotionAfterTicks = 0;
    // Input-owner only. Programmatic positions enter the next native HID
    // delta, but not direct CGEventPost deltas. Preserve capture ordering.
    struct PointerPositionChange {
        CGEventTimestamp ticks;
        CGPoint value;
        bool absolute; // direct-CG anchor, otherwise an actual warp offset
        bool entryPark = false;
    };
    std::deque<PointerPositionChange> m_pointerPositionChanges;
    CGPoint             m_lastNativePointer = CGPointZero;
    bool                m_lastNativePointerValid = false;
    SInt32                m_dragNumButtonsDown;
    Point                m_dragLastPoint;
    EventQueueTimer*    m_dragTimer;

    // keyboard stuff
    OSXKeyState*        m_keyState;
    // Physical polling can be newer than queued Quartz releases. Keep the
    // event stream's pairing independently of the reconciled shadow state.
    std::bitset<IKeyState::kNumButtons> m_primaryKeysDown;
    // Publish the observed mask without making the server wait for input work.
    std::atomic<KeyModifierMask> m_primaryModifiers{0};
    KeyModifierMask     m_pendingNativeModifierReleases = 0;
    // Input-owner only. A locally delivered native up retires the exact
    // replay generation immediately; queued release commands carry that id.
    std::map<KeyButton, std::uint64_t> m_handoffKeyGenerations;
    std::map<ButtonID, std::uint64_t> m_handoffButtonGenerations;

    // Native settings refresh is asynchronous; input only reads a scalar.
    OSXScrollSettings   m_scrollSettings;
    std::chrono::steady_clock::time_point m_nextScrollSettingsRefresh{};

    // clipboards
    std::unique_ptr<OSXClipboardWorker> m_clipboardWorker;
    std::atomic<bool> m_clipboardSharingEnabled{true};
    bool m_clipboardFollowFocus = false;
    std::atomic<bool> m_clipboardActivity{false};
    UInt32                m_sequenceNumber;

    // screen saver stuff
    OSXScreenSaver*    m_screensaver;
    bool                m_screensaverNotify;

    // clipboard stuff
    bool                m_ownClipboard;
    EventQueueTimer*    m_clipboardTimer;

    // window object that gets user input events when the server
    // has focus.
    WindowRef            m_hiddenWindow;
    // window object that gets user input events when the server
    // does not have focus.
    WindowRef            m_userInputWindow;

    // fast user switching
    EventHandlerRef            m_switchEventHandlerRef;

    // sleep / wakeup
    Mutex*                    m_pmMutex;
    Thread*                m_pmWatchThread;
    CondVar<bool>*            m_pmThreadReady;
    CFRunLoopRef            m_pmRunloop;
    io_connect_t            m_pmRootPort;

    // hot key stuff
    HotKeyMap                m_hotKeys;
    HotKeyIDList            m_oldHotKeyIDs;
    ModifierHotKeyMap        m_modifierHotKeys;
    UInt32                    m_activeModifierHotKey;
    KeyModifierMask            m_activeModifierHotKeyMask;
    HotKeyToIDMap            m_hotKeyToIDMap;

    // global hotkey operating mode
    static bool                s_testedForGHOM;
    static bool                s_hasGHOM;

    // Quartz input event support
    CFMachPortRef            m_eventTapPort;
    CFRunLoopSourceRef        m_eventTapRLSR;
    std::unique_ptr<OSXInputLoop> m_inputLoop;
    CFMachPortRef m_localEventTapPort = nullptr;
    CFRunLoopSourceRef m_localEventTapSource = nullptr;

    // for double click coalescing.
    double                    m_lastClickTime;
    int                     m_clickState;
    SInt32                    m_lastSingleClickXCursor;
    SInt32                    m_lastSingleClickYCursor;

    // cursor will hide and show on enable and disable if true.
    bool                    m_autoShowHideCursor;

    IEventQueue*            m_events;

    Thread*                m_getDropTargetThread;
    mutable std::mutex m_dropTargetMutex;
    std::string m_configuredDropTarget;
    std::string m_dropTarget;

#if defined(MAC_OS_X_VERSION_10_7)
    Mutex*                    m_carbonLoopMutex;
    CondVar<bool>*            m_carbonLoopReady;
#endif

    class OSXScreenImpl*    m_impl;
};
