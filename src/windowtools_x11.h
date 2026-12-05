#ifndef WINDOWTOOLS_X11_H
#define WINDOWTOOLS_X11_H

#include "windowtools.h"

#include <QTimer>
#include <QRegularExpression>
#include <QList>

#include <X11/Xatom.h>
#include <X11/Xlib-xcb.h>
#include <X11/Xutil.h>

class KWinHelper;

class WindowTools_X11 : public WindowTools
{
    Q_OBJECT

    public:
        WindowTools_X11();
        ~WindowTools_X11();

        // Looks up and remembers Thunderbird window handle. Returns true if found,
        // false if not found.
        virtual bool    lookup();

        // Shows/activates the window
        virtual bool    show();

        // Hides/closes the window (without closing the process)
        virtual bool    hide();

        // Whether window is hidden or not
        virtual bool    isHidden();

        // Closes the application via WM_CLOSE or similar
        virtual bool    closeWindow();

        // Return true if Thunderbird window is valid (hidden or shown)
        virtual bool    isValid();

        // Return true if Thunderbird is running, even without a window
        virtual bool    isApplicationRunning();

    private slots:
        void    doHide();
        void    timerWindowState();

        // KWin (Wayland) mode
        void    onKWinWindowsChanged();
        void    checkAutoHide();

    private:
        Display *x11_display();
        Window  x11_appRootWindow();

        // Makes sure our window ID is still valid, or reinitializes it
        bool    checkWindow();

        // Makes sure the KWin helper is started; returns true if it is usable.
        bool    ensureKWinHelper();

        // Our Window ID
        Window      mWinId;

        // Size
        XSizeHints  mSizeHint;

        // State counter
        int         mHiddenStateCounter;

        // State check timer
        QTimer      mWindowStateTimer;

        // True when TB is detected via /proc but not via X11 (Wayland-native mode
        // without KWin scripting support)
        bool        mProcessOnly;

        // KWin / Wayland window management
        KWinHelper * mKwin;
        bool        mKwinMode;
        bool        mKwinStateInitialized;
        bool        mLastEmittedHidden;
        bool        mAutoHideScheduled;

        // Optimistic hidden state while a KWin command is in flight (-1 = unknown)
        int         mOptimisticHidden;
};

#endif // WINDOWTOOLS_X11_H
