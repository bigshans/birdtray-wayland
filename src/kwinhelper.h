#ifndef KWINHELPER_H
#define KWINHELPER_H

#include <QObject>
#include <QString>
#include <QStringList>
#include <QVector>

/**
 * Talks to the KWin compositor on Plasma Wayland.
 *
 * A small persistent KWin script is loaded once; it watches every window and
 * reports the full window list back to Birdtray over D-Bus whenever anything
 * changes. This makes the window state reported by the compositor the single
 * source of truth, independent of which process started Thunderbird.
 *
 * Commands (hide/show/close) are sent by loading a tiny one-shot script that
 * contains the target window uuids, running it and unloading it again.
 */
class KWinHelper : public QObject
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "com.ulduzsoft.Birdtray.KWinHelper")

    public:
        struct Window
        {
            QString uuid;
            QString caption;
            QString resourceClass;
            QString resourceName;
            qint64  pid = 0;
            bool    minimized = false;
            bool    skipTaskbar = false;
            bool    skipPager = false;
            bool    active = false;
            bool    normal = false;
            bool    transient = false;
        };

        explicit KWinHelper( QObject * parent = nullptr );
        ~KWinHelper() override;

        /**
         * True if KWin scripting is available and our persistent script is loaded.
         */
        bool isAvailable() const;

        /**
         * Loads the persistent KWin helper script. Idempotent.
         */
        bool start();

        /**
         * The Thunderbird windows as last reported by KWin.
         */
        const QVector<Window>& windows() const { return mWindows; }
        bool hasWindows() const { return !mWindows.isEmpty(); }

        /**
         * True if all Thunderbird windows are minimized and removed from the taskbar.
         */
        bool allHidden() const;

        /**
         * True if at least one window was minimized by the user but is still
         * present in the taskbar (i.e. Birdtray should hide it).
         */
        bool anyUserMinimized() const;

        /**
         * The window that should be activated by showWindows().
         */
        QString mainUuid() const;

        QStringList uuids() const;

        bool hideWindows( const QStringList& uuids );
        bool showWindows( const QStringList& uuids, const QString& activateUuid );
        bool closeWindows( const QStringList& uuids );

        /**
         * Asks KWin to send a fresh window report.
         */
        bool requestRefresh();

        /**
         * Waits until the first window report has arrived (or the timeout expires).
         * Only used during startup.
         */
        void waitForFirstReport( int timeoutMs = 300 );

        /**
         * Scans /proc for a process whose command-line contains processName.
         */
        static bool isProcessRunning( const QString& processName );

    signals:
        void windowsChanged();

    public slots:
        void report( const QString& json );
        void commandDone( const QString& token );

    private:
        bool sendCommand( const QString& action, const QStringList& uuids,
                          const QString& activateUuid );
        bool runLoadedScripts();
        void waitForReport( int timeoutMs );
        static bool processMatches( qint64 pid, const QString& processName );
        void cleanupCommand( const QString& token );
        static QString runtimeDir();

        QString         mRuntimeDir;
        int             mTokenCounter = 0;
        bool            mStarted = false;
        bool            mAvailable = false;
        bool            mServiceRegistered = false;
        bool            mGotReport = false;
        QVector<Window> mWindows;
};

#endif // KWINHELPER_H
