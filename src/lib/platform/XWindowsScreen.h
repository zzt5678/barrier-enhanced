/*
 * barrier -- mouse and keyboard sharing utility
 * Copyright (C) 2012-2016 Symless Ltd.
 * Copyright (C) 2002 Chris Schoeneman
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

#include "barrier/PlatformScreen.h"
#include "barrier/KeyMap.h"
#include "common/stdset.h"
#include "common/stdvector.h"
#include "XWindowsImpl.h"

#include <X11/Xlib.h>

#include <memory>
#include <string>

class XWindowsClipboard;
struct XWindowsClipboardSnapshotWorkerContext;
class XWindowsKeyState;
class XWindowsScreenSaver;
class Thread;

//! Implementation of IPlatformScreen for X11
class XWindowsScreen : public PlatformScreen {
public:
	struct VisibleArea {
	public:
		VisibleArea();
		VisibleArea(SInt32 x, SInt32 y, SInt32 width, SInt32 height,
			bool primary);

		SInt32            x;
		SInt32            y;
		SInt32            width;
		SInt32            height;
		bool              primary;
	};
	typedef std::vector<VisibleArea> VisibleAreas;

    XWindowsScreen(IXWindowsImpl* impl, const char* displayName, bool isPrimary,
        bool disableXInitThreads, int mouseScrollDelta,
        IEventQueue* events);
    virtual ~XWindowsScreen();

    //! @name manipulators
    //@{

    //@}

    // IScreen overrides
    virtual void*        getEventTarget() const override;
    virtual bool        getClipboard(ClipboardID id, IClipboard*) const override;
    virtual void        getShape(SInt32& x, SInt32& y,
                            SInt32& width, SInt32& height) const override;
    virtual void        getCursorPos(SInt32& x, SInt32& y) const override;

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

    // IPlatformScreen overrides
    virtual void        enable() override;
    virtual void        disable() override;
    virtual void        enter() override;
    virtual bool        leave() override;
    virtual bool        setClipboard(ClipboardID, const IClipboard*) override;
    virtual void        checkClipboards() override;
    virtual bool        hasAsyncClipboardSnapshots() const override;
    virtual void        openScreensaver(bool notify) override;
    virtual void        closeScreensaver() override;
    virtual void        screensaver(bool activate) override;
    virtual void        resetOptions() override;
    virtual void        setOptions(const OptionsList& options) override;
    virtual void        setSequenceNumber(UInt32) override;
    virtual bool        isPrimary() const override;
	virtual bool        canEnter() const override;
	static bool         isPrimaryDisplayEnterableForTest(
	                            bool hasUsableDrmDisplay,
	                            SInt32 width,
	                            SInt32 height);
	static bool         isSecondaryDisplayAdvertisableForTest(
	                            bool hasUsableDrmDisplay,
	                            SInt32 width,
	                            SInt32 height);
	static bool         isDrmConnectorEnterableForTest(
	                            const std::string& status,
	                            const std::string& enabled,
                            const std::string& dpms);
	static bool         clampPointToRectForTest(SInt32 rx, SInt32 ry,
	                            SInt32 rw, SInt32 rh,
	                            SInt32& x, SInt32& y);
	static bool         adjustPointToVisibleAreaForTest(
	                            const VisibleAreas& areas,
	                            SInt32& x, SInt32& y);
	static bool         adjustPointToVisibleAreaNearAnchorForTest(
	                            const VisibleAreas& areas,
	                            SInt32 anchorX, SInt32 anchorY,
	                            SInt32& x, SInt32& y);
	static bool         visibleAreaTopologiesEqualForTest(
	                            const VisibleAreas& first,
	                            const VisibleAreas& second);
	static bool         isExternalSelectionOwnerChangeForTest(
	                            int eventType,
	                            int selectionEventType,
	                            int subtype,
	                            int setOwnerSubtype,
	                            Window owner,
	                            Window ownWindow);
	static bool         shouldObserveClipboardOnCheckForTest(
	                            bool hasXFixes,
	                            Window owner,
	                            Window knownOwner,
	                            Window ownWindow);
	static double       primaryLeaveGrabTimeoutForTest(
	                            bool lowLatencyMode);
	static double       primaryLeaveGrabRetrySleepForTest(
	                            bool lowLatencyMode);
	static bool         shouldProcessCoreMotionForTest(
	                            bool isPrimary,
	                            bool isOnScreen,
	                            bool xi2Detected,
	                            bool xi2RawMotionOwned);
	bool                xi2DetectedForTest() const;
#ifdef HAVE_XI2
	static bool         xInputCookieUsableForTest(
	                            const XGenericEventCookie& cookie,
	                            int expectedExtension);
	static bool         xInputEventNeedsPayloadForTest(int eventType);
	static bool         xInputRawMotionDeltasForTest(
	                            const XIRawEvent& event,
	                            double& dx,
	                            double& dy);
#endif
    bool                getVisibleAreaAt(SInt32, SInt32, SInt32&, SInt32&,
                            SInt32&, SInt32&) const override;
	virtual bool        adjustPointToVisibleAreaNearAnchor(
	                            SInt32 anchorX, SInt32 anchorY,
	                            SInt32& x, SInt32& y) override;
    virtual void        fakeDraggingFiles(DragFileList fileList) override;
    virtual const String& getDropTarget() const override;
    virtual void        setDropTarget(const String& target) override;

protected:
    // IPlatformScreen overrides
    virtual void        handleSystemEvent(const Event&, void*) override;
    virtual void        updateButtons() override;
    virtual IKeyState*    getKeyState() const override;

private:
    // event sending
    void                sendEvent(Event::Type, void* = NULL);
    void                sendClipboardEvent(Event::Type, ClipboardID);

    // create the transparent cursor
    Cursor                createBlankCursor() const;

    // determine the clipboard from the X selection.  returns
    // kClipboardEnd if no such clipboard.
    ClipboardID            getClipboardID(Atom selection) const;

    // continue processing a selection request
    void                processClipboardRequest(Window window,
                            Time time, Atom property);

    // terminate a selection request
    void                destroyClipboardRequest(Window window);
    bool                queueClipboardSnapshot(ClipboardID id, Window owner,
                            Time timestamp, bool announceGrab);
    void                wakeClipboardSnapshotWorker();
    void                observeClipboardOwner(ClipboardID id, Window owner,
                            Time timestamp, bool contentChanged,
                            bool announceGrab);
    void                bootstrapClipboardSnapshots();
    void                stopClipboardSnapshotWorker();

    // X I/O error handler
    void                onError();
    static int            ioErrorHandler(Display*);

private:
    class KeyEventFilter {
    public:
        int                m_event;
        Window            m_window;
        Time            m_time;
        KeyCode            m_keycode;
    };

    Display*            openDisplay(const char* displayName);
    void                saveShape();
    Window                openWindow() const;
    void                openIM();
	void                releaseResources(bool eventBufferInstalled,
	                            bool systemHandlerInstalled);

    void                wakeDisplayFromPowerSave();
    bool                updateVisibleAreasFromRandR();
    void                setPrimaryVisibleArea(SInt32 x, SInt32 y,
                            SInt32 width, SInt32 height);
    void                setVisibleAreas(const VisibleAreas& areas);
    bool                adjustPointToVisibleArea(const char* operation,
                            SInt32& x, SInt32& y) const;
    bool                grabMouseAndKeyboard();
    void                onKeyPress(XKeyEvent&);
    void                onKeyRelease(XKeyEvent&, bool isRepeat);
    bool                onHotKey(XKeyEvent&, bool isRepeat);
    void                onMousePress(const XButtonEvent&);
    void                onMouseRelease(const XButtonEvent&);
    void                onMouseMove(const XMotionEvent&);

    // Returns the number of scroll events needed after the current delta has
    // been taken into account
    int                 x_accumulateMouseScroll(SInt32 xDelta) const;
    int                 y_accumulateMouseScroll(SInt32 yDelta) const;

    bool                detectXI2();
    bool                detectXFixesSelectionNotifications();
#ifdef HAVE_XI2
    bool                selectXIRawMotion();
    void                handleXIRawButtonEvent(const XIRawButtonEvent* event);
#endif
    void                selectEvents(Window) const;
    void                doSelectEvents(Window) const;

    KeyID                mapKeyFromX(XKeyEvent*) const;
    ButtonID            mapButtonFromX(const XButtonEvent*) const;
    unsigned int        mapButtonToX(ButtonID id) const;

    void                warpCursorNoFlush(SInt32 x, SInt32 y);

    void                refreshKeyboard(XEvent*);

    static Bool            findKeyEvent(Display*, XEvent* xevent, XPointer arg);

private:
    struct HotKeyItem {
    public:
        HotKeyItem(int, unsigned int);

        bool            operator<(const HotKeyItem&) const;

    private:
        int                m_keycode;
        unsigned int    m_mask;
    };
    typedef std::set<bool> FilteredKeycodes;
    typedef std::vector<std::pair<int, unsigned int> > HotKeyList;
    typedef std::map<UInt32, HotKeyList> HotKeyMap;
    typedef std::vector<UInt32> HotKeyIDList;
    typedef std::map<HotKeyItem, UInt32> HotKeyToIDMap;

    IXWindowsImpl*       m_impl;

    // true if screen is being used as a primary screen, false otherwise
    bool                m_isPrimary;

    // The size of a smallest supported scroll event, in points
    int                 m_mouseScrollDelta;

    // Accumulates scrolls of less than m_?_mouseScrollDelta across multiple
    // scroll events. We dispatch a scroll event whenever the accumulated scroll
    // becomes larger than m_?_mouseScrollDelta
    mutable int         m_x_accumulatedScroll;
    mutable int         m_y_accumulatedScroll;

    Display*            m_display;
    Window                m_root;
    Window                m_window;

    // true if mouse has entered the screen
    bool                m_isOnScreen;
    bool                m_clipboardFollowFocus = false;

    // screen shape stuff
    SInt32                m_x, m_y;
    SInt32                m_w, m_h;
    SInt32                m_xCenter, m_yCenter;
    SInt32                m_primaryVisibleX, m_primaryVisibleY;
    SInt32                m_primaryVisibleW, m_primaryVisibleH;
    VisibleAreas        m_visibleAreas;

    // last mouse position
    SInt32                m_xCursor, m_yCursor;

    // keyboard stuff
    XWindowsKeyState*    m_keyState;

    // hot key stuff
    HotKeyMap            m_hotKeys;
    HotKeyIDList        m_oldHotKeyIDs;
    HotKeyToIDMap        m_hotKeyToIDMap;

    // input focus stuff
    Window                m_lastFocus;
    int                    m_lastFocusRevert;

    // input method stuff
    XIM                    m_im;
    XIC                    m_ic;
    KeyCode                m_lastKeycode;
    FilteredKeycodes    m_filtered;

    // clipboards
    XWindowsClipboard*    m_clipboard[kClipboardEnd];
    UInt32                m_sequenceNumber;
    std::shared_ptr<XWindowsClipboardSnapshotWorkerContext>
                        m_clipboardSnapshotContext;
    Thread*             m_clipboardSnapshotThread;
    bool                m_clipboardSnapshotsBootstrapped;
    bool                m_clipboardSnapshotThreadingEnabled;
    mutable String        m_dropTargetPath;

    // screen saver stuff
    XWindowsScreenSaver*    m_screensaver;
    bool                m_screensaverNotify;

    // Maps physical button number (index) to logical button ID (value).
    // Populated by updateButtons() but currently unused — button mapping
    // is done via hardcoded switch in mapButtonFromX/mapButtonToX.
    // Kept for potential future dynamic button mapping support.
    std::vector<unsigned char>    m_buttons;

    // true if global auto-repeat was enabled before we turned it off
    bool                m_autoRepeat;

    // stuff to workaround xtest being xinerama unaware.  attempting
    // to fake a mouse motion under xinerama may behave strangely,
    // especially if screen 0 is not at 0,0 or if faking a motion on
    // a screen other than screen 0.
    bool                m_xtestIsXineramaUnaware;
    bool                m_xinerama;

    // stuff to work around lost focus issues on certain systems
    // (ie: a MythTV front-end).
    bool                m_preserveFocus;

    // XKB extension stuff
    bool                m_xkb;
    int                    m_xkbEventBase;

    bool                m_xi2detected;
    bool                m_xi2RawMotionOwned;
    double              m_xi2MotionRemainderX;
    double              m_xi2MotionRemainderY;

    // low latency mode - reduces sleep times and increases responsiveness
    bool                m_lowLatencyMode;

    // XRandR extension stuff
    bool                m_xrandr;
    int                 m_xrandrEventBase;

    // XFixes reports owner changes even when Weave did not own the selection.
    bool                m_xfixes;
    int                 m_xfixesEventBase;

    IEventQueue*        m_events;
    barrier::KeyMap                m_keyMap;

    // pointer to (singleton) screen.  this is only needed by
    // ioErrorHandler().
    static XWindowsScreen*    s_screen;
};
