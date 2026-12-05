#include "kwinhelper.h"

#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QStandardPaths>
#include <QTimer>

#include "birdtrayapp.h"
#include "log.h"
#include "settings.h"

namespace {

const char * DBUS_SERVICE   = "com.ulduzsoft.Birdtray";
const char * DBUS_PATH      = "/KWinHelper";
const char * DBUS_INTERFACE = "com.ulduzsoft.Birdtray.KWinHelper";
const char * DBUS_DONE_METHOD = "commandDone";

const char * KWIN_SERVICE   = "org.kde.KWin";
const char * KWIN_SCRIPTING = "org.kde.kwin.Scripting";
const char * LISTENER_PLUGIN = "birdtray-listener";

const int DBUS_TIMEOUT_MS = 2000;

/*
 * Persistent listener: reports every window to Birdtray whenever something
 * changes. Guarded so that re-running the script only triggers a new report
 * instead of installing duplicate signal handlers.
 */
const char * LISTENER_SCRIPT = R"JS(
function __btId(w) {
    var id = null;
    try { id = w.internalId; } catch (e) { id = null; }
    if (id !== null && id !== undefined) {
        try { return String(id.toString()); } catch (e) { return String(id); }
    }
    return String(w.windowId);
}

function __btReport() {
    var out = [];
    var list = workspace.windowList();
    for (var i = 0; i < list.length; i++) {
        var w = list[i];
        out.push({
            uuid: __btId(w),
            caption: w.caption || "",
            cls: w.resourceClass || "",
            res: w.resourceName || "",
            pid: w.pid || 0,
            minimized: !!w.minimized,
            skipTaskbar: !!w.skipTaskbar,
            skipPager: !!w.skipPager,
            active: (workspace.activeWindow === w),
            normal: !!w.normalWindow,
            transient: !!w.transient
        });
    }
    callDBus("com.ulduzsoft.Birdtray", "/KWinHelper",
             "com.ulduzsoft.Birdtray.KWinHelper", "report", JSON.stringify(out));
}

if (typeof __btInstalled === "undefined") {
    __btInstalled = true;
    var __btHook = function(w) {
        try {
            w.minimizedChanged.connect(__btReport);
            w.skipTaskbarChanged.connect(__btReport);
            w.skipPagerChanged.connect(__btReport);
            w.skipSwitcherChanged.connect(__btReport);
            w.captionChanged.connect(__btReport);
            w.transientChanged.connect(__btReport);
            w.activeChanged.connect(__btReport);
        } catch (e) {}
    };
    workspace.windowAdded.connect(function(w) { __btHook(w); __btReport(); });
    workspace.windowRemoved.connect(__btReport);
    workspace.windowActivated.connect(__btReport);
    var __btExisting = workspace.windowList();
    for (var i = 0; i < __btExisting.length; i++) {
        __btHook(__btExisting[i]);
    }
}

__btReport();
)JS";

/*
 * One-shot snapshot: reports the current window state without installing any
 * hooks. Used to refresh the state without re-running the persistent listener
 * (KWin reuses script ids, so a stored id must never be run again later).
 */
const char * SNAPSHOT_SCRIPT = R"JS(
function __btId(w) {
    var id = null;
    try { id = w.internalId; } catch (e) { id = null; }
    if (id !== null && id !== undefined) {
        try { return String(id.toString()); } catch (e) { return String(id); }
    }
    return String(w.windowId);
}
(function() {
    var out = [];
    var list = workspace.windowList();
    for (var i = 0; i < list.length; i++) {
        var w = list[i];
        out.push({
            uuid: __btId(w),
            caption: w.caption || "",
            cls: w.resourceClass || "",
            res: w.resourceName || "",
            pid: w.pid || 0,
            minimized: !!w.minimized,
            skipTaskbar: !!w.skipTaskbar,
            skipPager: !!w.skipPager,
            active: (workspace.activeWindow === w),
            normal: !!w.normalWindow,
            transient: !!w.transient
        });
    }
    callDBus("com.ulduzsoft.Birdtray", "/KWinHelper",
             "com.ulduzsoft.Birdtray.KWinHelper", "report", JSON.stringify(out));
})();
)JS";

QString buildCommandScript( const QString& action, const QStringList& uuids,
                            const QString& activateUuid, const QString& token )
{
    QJsonArray uuidArray;
    for ( const QString& uuid : uuids )
        uuidArray.append( uuid );
    const QString ids = QString::fromUtf8(
            QJsonDocument( uuidArray ).toJson( QJsonDocument::Compact ) );

    QString body;
    if ( action == "show" )
    {
        body = "        w.skipTaskbar = false;\n"
               "        w.skipPager = false;\n"
               "        try { w.skipSwitcher = false; } catch (e) {}\n"
               "        w.minimized = false;\n"
               "        if (activateId === \"\" || id === activateId) activate = w;\n";
    }
    else if ( action == "close" )
    {
        body = "        w.closeWindow();\n";
    }
    else
    {
        // skipTaskbar alone does not remove the window from the Alt-Tab
        // switcher: KWin filters that list by skipSwitcher.
        body = "        w.skipTaskbar = true;\n"
               "        w.skipPager = true;\n"
               "        try { w.skipSwitcher = true; } catch (e) {}\n"
               "        w.minimized = true;\n";
    }

    return QString(
            "function __btId(w) {\n"
            "    var id = null;\n"
            "    try { id = w.internalId; } catch (e) { id = null; }\n"
            "    if (id !== null && id !== undefined) {\n"
            "        try { return String(id.toString()); } catch (e) { return String(id); }\n"
            "    }\n"
            "    return String(w.windowId);\n"
            "}\n"
            "(function() {\n"
            "    var ids = %1;\n"
            "    var activateId = \"%2\";\n"
            "    var activate = null;\n"
            "    var list = workspace.windowList();\n"
            "    for (var i = 0; i < list.length; i++) {\n"
            "        var w = list[i];\n"
            "        var id = __btId(w);\n"
            "        if (ids.indexOf(id) === -1) continue;\n"
            "%3"
            "    }\n"
            "    if (activate !== null) { workspace.activeWindow = activate; }\n"
            "    callDBus(\"%4\", \"%5\", \"%6\", \"%7\", \"%8\");\n"
            "})();\n" )
            .arg( ids )
            .arg( QString( activateUuid ).replace( "\"", "\\\"" ) )
            .arg( body )
            .arg( DBUS_SERVICE )
            .arg( DBUS_PATH )
            .arg( DBUS_INTERFACE )
            .arg( DBUS_DONE_METHOD )
            .arg( token );
}

}  // namespace

KWinHelper::KWinHelper( QObject * parent )
    : QObject( parent )
{
    mRuntimeDir = runtimeDir();

    QDBusConnection bus = QDBusConnection::sessionBus();
    if ( bus.isConnected() )
    {
        mServiceRegistered = bus.registerService( DBUS_SERVICE );
        if ( mServiceRegistered )
        {
            bus.registerObject( DBUS_PATH, this, QDBusConnection::ExportAllSlots );
        }
        else
        {
            Log::debug( "KWinHelper: could not register D-Bus service %s", DBUS_SERVICE );
        }
    }
}

KWinHelper::~KWinHelper()
{
    if ( mAvailable )
    {
        QDBusMessage unload = QDBusMessage::createMethodCall(
                KWIN_SERVICE, "/Scripting", KWIN_SCRIPTING, "unloadScript" );
        unload << QString( LISTENER_PLUGIN );
        QDBusConnection::sessionBus().call( unload, QDBus::Block, DBUS_TIMEOUT_MS );

        QFile::remove( mRuntimeDir + "/kwin-listener.js" );
    }

    QDBusConnection bus = QDBusConnection::sessionBus();
    bus.unregisterObject( DBUS_PATH );
    if ( mServiceRegistered )
        bus.unregisterService( DBUS_SERVICE );
}

QString KWinHelper::runtimeDir()
{
    QString dir = QStandardPaths::writableLocation( QStandardPaths::RuntimeLocation );
    if ( dir.isEmpty() )
        dir = QDir::tempPath();
    return dir + "/birdtray";
}

bool KWinHelper::isAvailable() const
{
    return mAvailable;
}

bool KWinHelper::start()
{
    if ( mStarted )
        return mAvailable;

    mStarted = true;

    if ( !mServiceRegistered )
        return false;

    // Remove a listener left over from a previous Birdtray instance.
    QDBusMessage unload = QDBusMessage::createMethodCall(
            KWIN_SERVICE, "/Scripting", KWIN_SCRIPTING, "unloadScript" );
    unload << QString( LISTENER_PLUGIN );
    QDBusConnection::sessionBus().call( unload, QDBus::Block, DBUS_TIMEOUT_MS );

    QDir dir( mRuntimeDir );
    if ( !dir.mkpath( QStringLiteral( "." ) ) )
    {
        Log::debug( "KWinHelper: cannot create runtime directory %s", qPrintable( mRuntimeDir ) );
        return false;
    }

    // Remove one-shot command scripts left behind by a previous Birdtray run.
    const QStringList staleFiles = dir.entryList(
            { QStringLiteral( "birdtray-cmd-*.js" ) }, QDir::Files );
    for ( const QString& stale : staleFiles )
        QFile::remove( dir.filePath( stale ) );

    const QString scriptPath = mRuntimeDir + "/kwin-listener.js";
    QFile script( scriptPath );
    if ( !script.open( QIODevice::WriteOnly | QIODevice::Truncate ) )
    {
        Log::debug( "KWinHelper: cannot write %s", qPrintable( scriptPath ) );
        return false;
    }
    script.write( LISTENER_SCRIPT );
    script.close();

    QDBusMessage load = QDBusMessage::createMethodCall(
            KWIN_SERVICE, "/Scripting", KWIN_SCRIPTING, "loadScript" );
    load << scriptPath << QString( LISTENER_PLUGIN );
    QDBusMessage reply = QDBusConnection::sessionBus().call( load, QDBus::Block, DBUS_TIMEOUT_MS );

    // KWin returns -1 on failure and a list index (0 is valid) on success.
    int id = -1;
    if ( reply.type() == QDBusMessage::ReplyMessage && !reply.arguments().isEmpty() )
        id = reply.arguments().at( 0 ).toInt();

    if ( id < 0 )
    {
        Log::debug( "KWinHelper: KWin scripting unavailable (%s)",
                    qPrintable( reply.errorMessage() ) );
        QFile::remove( scriptPath );
        return false;
    }

    mAvailable = true;

    // Run all loaded scripts: this starts the listener (it installs its hooks
    // and sends the initial report). Script ids returned by KWin are list
    // indices and are not stable, so /Scripting/Script<id> is never used.
    if ( !runLoadedScripts() )
        Log::debug( "KWinHelper: failed to start the listener script" );

    Log::debug( "KWinHelper: listener script loaded (plugin %s)", LISTENER_PLUGIN );
    return true;
}

bool KWinHelper::requestRefresh()
{
    if ( !mAvailable )
        return false;

    const QString plugin = QString( "birdtray-refresh-%1" ).arg( ++mTokenCounter );
    const QString scriptPath = mRuntimeDir + "/" + plugin + ".js";

    QFile script( scriptPath );
    if ( !script.open( QIODevice::WriteOnly | QIODevice::Truncate ) )
        return false;
    script.write( SNAPSHOT_SCRIPT );
    script.close();

    QDBusMessage load = QDBusMessage::createMethodCall(
            KWIN_SERVICE, "/Scripting", KWIN_SCRIPTING, "loadScript" );
    load << scriptPath << plugin;
    const QDBusMessage loadReply = QDBusConnection::sessionBus().call(
            load, QDBus::Block, DBUS_TIMEOUT_MS );

    const bool loaded = loadReply.type() == QDBusMessage::ReplyMessage
            && !loadReply.arguments().isEmpty()
            && loadReply.arguments().at( 0 ).toInt() >= 0;

    bool success = false;
    if ( loaded )
    {
        success = runLoadedScripts();
        if ( success )
            waitForReport( 500 );
    }

    QDBusMessage unload = QDBusMessage::createMethodCall(
            KWIN_SERVICE, "/Scripting", KWIN_SCRIPTING, "unloadScript" );
    unload << plugin;
    QDBusConnection::sessionBus().call( unload, QDBus::Block, DBUS_TIMEOUT_MS );
    QFile::remove( scriptPath );

    return success;
}

bool KWinHelper::runLoadedScripts()
{
    // KWin runs each script asynchronously; start() runs every loaded script
    // that is not running yet, which keeps us independent of fragile ids.
    QDBusMessage start = QDBusMessage::createMethodCall(
            KWIN_SERVICE, "/Scripting", KWIN_SCRIPTING, "start" );
    const QDBusMessage reply = QDBusConnection::sessionBus().call(
            start, QDBus::Block, DBUS_TIMEOUT_MS );
    return reply.type() == QDBusMessage::ReplyMessage;
}

void KWinHelper::waitForReport( int timeoutMs )
{
    QEventLoop loop;
    QTimer timer;
    timer.setSingleShot( true );
    connect( &timer, &QTimer::timeout, &loop, &QEventLoop::quit );
    connect( this, &KWinHelper::windowsChanged, &loop, &QEventLoop::quit );
    timer.start( timeoutMs );
    loop.exec();
}

void KWinHelper::waitForFirstReport( int timeoutMs )
{
    if ( mGotReport )
        return;
    waitForReport( timeoutMs );
}

void KWinHelper::report( const QString& json )
{
    QJsonParseError error{};
    const QJsonDocument document = QJsonDocument::fromJson( json.toUtf8(), &error );
    if ( error.error != QJsonParseError::NoError || !document.isArray() )
    {
        Log::debug( "KWinHelper: invalid window report: %s", qPrintable( error.errorString() ) );
        return;
    }

    Settings * settings = BirdtrayApp::get()->getSettings();
    const QString processName = settings->mThunderbirdProcessName.trimmed();
    const QString windowMatch = settings->mThunderbirdWindowMatch.trimmed();

    QVector<Window> windows;
    QHash<qint64, bool> processCache;

    const QJsonArray array = document.array();
    for ( const QJsonValue& value : array )
    {
        const QJsonObject object = value.toObject();

        Window window;
        window.uuid = object.value( "uuid" ).toString();
        window.caption = object.value( "caption" ).toString();
        window.resourceClass = object.value( "cls" ).toString();
        window.resourceName = object.value( "res" ).toString();
        window.pid = static_cast<qint64>( object.value( "pid" ).toDouble() );
        window.minimized = object.value( "minimized" ).toBool();
        window.skipTaskbar = object.value( "skipTaskbar" ).toBool();
        window.skipPager = object.value( "skipPager" ).toBool();
        window.active = object.value( "active" ).toBool();
        window.normal = object.value( "normal" ).toBool();
        window.transient = object.value( "transient" ).toBool();

        if ( window.uuid.isEmpty() || !window.normal || window.transient )
            continue;

        bool matches = false;

        if ( !processName.isEmpty()
             && ( window.resourceClass.contains( processName, Qt::CaseInsensitive )
                  || window.resourceName.contains( processName, Qt::CaseInsensitive ) ) )
        {
            matches = true;
        }
        else if ( !windowMatch.isEmpty()
                  && window.caption.contains( windowMatch, Qt::CaseInsensitive ) )
        {
            matches = true;
        }
        else if ( window.pid > 0 && !processName.isEmpty() )
        {
            if ( !processCache.contains( window.pid ) )
                processCache.insert( window.pid, processMatches( window.pid, processName ) );
            matches = processCache.value( window.pid, false );
        }

        if ( matches )
            windows.append( window );
    }

    mWindows = windows;
    mGotReport = true;
    emit windowsChanged();
}

bool KWinHelper::processMatches( qint64 pid, const QString& processName )
{
    // Match on the process identity (comm / executable name), never on an
    // arbitrary command-line argument: otherwise a shell running a command
    // that merely mentions "thunderbird" would count as a running Thunderbird.
    QFile commFile( QString( "/proc/%1/comm" ).arg( pid ) );
    QString comm;
    if ( commFile.open( QIODevice::ReadOnly ) )
        comm = QString::fromLocal8Bit( commFile.readAll() ).trimmed();

    if ( comm.contains( processName, Qt::CaseInsensitive ) )
        return true;

    const QFileInfo exe( QString( "/proc/%1/exe" ).arg( pid ) );
    const QString exeName = exe.isSymLink() ? exe.symLinkTarget() : QString();
    if ( !exeName.isEmpty()
         && QFileInfo( exeName ).fileName().contains( processName, Qt::CaseInsensitive ) )
    {
        return true;
    }

    // Sandboxes hide the real executable: for those, inspect the arguments of
    // known wrappers (Flatpak runs Thunderbird as a bwrap argument).
    if ( !comm.startsWith( "bwrap" ) && !comm.startsWith( "flatpak" ) )
        return false;

    QFile cmdline( QString( "/proc/%1/cmdline" ).arg( pid ) );
    if ( !cmdline.open( QIODevice::ReadOnly ) )
        return false;

    const QList<QByteArray> args = cmdline.readAll().split( '\0' );
    for ( const QByteArray& arg : args )
    {
        if ( arg.isEmpty() )
            continue;
        if ( QString::fromLocal8Bit( arg ).contains( processName, Qt::CaseInsensitive ) )
            return true;
    }
    return false;
}

bool KWinHelper::isProcessRunning( const QString& processName )
{
    if ( processName.isEmpty() )
        return false;

    const QDir procDir( "/proc" );
    const QStringList entries = procDir.entryList( QDir::Dirs | QDir::NoDotAndDotDot );
    for ( const QString& entry : entries )
    {
        bool ok = false;
        const qint64 pid = entry.toLongLong( &ok );
        if ( !ok || pid <= 0 )
            continue;
        if ( processMatches( pid, processName ) )
            return true;
    }
    return false;
}

bool KWinHelper::allHidden() const
{
    if ( mWindows.isEmpty() )
        return false;

    for ( const Window& window : mWindows )
    {
        if ( !window.minimized && !window.skipTaskbar )
            return false;
    }
    return true;
}

bool KWinHelper::anyUserMinimized() const
{
    for ( const Window& window : mWindows )
    {
        if ( window.minimized && !window.skipTaskbar )
            return true;
    }
    return false;
}

QString KWinHelper::mainUuid() const
{
    for ( const Window& window : mWindows )
    {
        if ( window.active )
            return window.uuid;
    }

    for ( const Window& window : mWindows )
    {
        if ( window.caption.contains( "Thunderbird", Qt::CaseInsensitive ) )
            return window.uuid;
    }

    return mWindows.isEmpty() ? QString() : mWindows.first().uuid;
}

QStringList KWinHelper::uuids() const
{
    QStringList result;
    for ( const Window& window : mWindows )
        result.append( window.uuid );
    return result;
}

bool KWinHelper::hideWindows( const QStringList& uuids )
{
    return sendCommand( QStringLiteral( "hide" ), uuids, QString() );
}

bool KWinHelper::showWindows( const QStringList& uuids, const QString& activateUuid )
{
    return sendCommand( QStringLiteral( "show" ), uuids, activateUuid );
}

bool KWinHelper::closeWindows( const QStringList& uuids )
{
    return sendCommand( QStringLiteral( "close" ), uuids, QString() );
}

bool KWinHelper::sendCommand( const QString& action, const QStringList& uuids,
                              const QString& activateUuid )
{
    if ( !mAvailable || uuids.isEmpty() )
        return false;

    const QString token = QString( "%1-%2" )
            .arg( QCoreApplication::applicationPid() ).arg( ++mTokenCounter );
    const QString plugin = QString( "birdtray-cmd-%1" ).arg( token );

    QDir dir( mRuntimeDir );
    if ( !dir.mkpath( QStringLiteral( "." ) ) )
        return false;

    const QString scriptPath = mRuntimeDir + "/" + plugin + ".js";
    QFile script( scriptPath );
    if ( !script.open( QIODevice::WriteOnly | QIODevice::Truncate ) )
    {
        Log::debug( "KWinHelper: cannot write command script %s", qPrintable( scriptPath ) );
        return false;
    }
    script.write( buildCommandScript( action, uuids, activateUuid, token ).toUtf8() );
    script.close();

    QDBusConnection bus = QDBusConnection::sessionBus();

    QDBusMessage load = QDBusMessage::createMethodCall(
            KWIN_SERVICE, "/Scripting", KWIN_SCRIPTING, "loadScript" );
    load << scriptPath << plugin;
    const QDBusMessage loadReply = bus.call( load, QDBus::Block, DBUS_TIMEOUT_MS );

    const bool loaded = loadReply.type() == QDBusMessage::ReplyMessage
            && !loadReply.arguments().isEmpty()
            && loadReply.arguments().at( 0 ).toInt() >= 0;

    if ( !loaded )
    {
        Log::debug( "KWinHelper: failed to load command script: %s",
                    qPrintable( loadReply.errorMessage() ) );
        QFile::remove( scriptPath );
        return false;
    }

    // The command script calls us back via commandDone() when it has run, at
    // which point it is unloaded again. Keep a fallback in case it never does.
    QTimer::singleShot( 5000, this, [ this, token ]() { cleanupCommand( token ); } );

    if ( !runLoadedScripts() )
    {
        Log::debug( "KWinHelper: failed to run command script" );
        cleanupCommand( token );
        return false;
    }

    Log::debug( "KWinHelper: %s command sent for %d window(s)",
                qPrintable( action ), static_cast<int>( uuids.size() ) );
    return true;
}

void KWinHelper::commandDone( const QString& token )
{
    cleanupCommand( token );
}

void KWinHelper::cleanupCommand( const QString& token )
{
    const QString plugin = QString( "birdtray-cmd-%1" ).arg( token );

    QDBusMessage unload = QDBusMessage::createMethodCall(
            KWIN_SERVICE, "/Scripting", KWIN_SCRIPTING, "unloadScript" );
    unload << plugin;
    QDBusConnection::sessionBus().call( unload, QDBus::Block, DBUS_TIMEOUT_MS );

    QFile::remove( mRuntimeDir + "/" + plugin + ".js" );
}
