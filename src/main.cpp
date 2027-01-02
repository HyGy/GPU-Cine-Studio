#include "core/GradePictureLoader.h"
#include "core/TitleFonts.h"
#include "core/TitleHighlighter.h"
#include "core/X11ThreadInit.h"
#include "core/AppPaths.h"
#include <QFont>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QLibraryInfo>
#include <QQmlApplicationEngine>
#include <QTimer>
#include <QSettings>
#include <QIcon>
#include <QPalette>
#include <QColor>
#include <QStandardPaths>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QScopedPointer>
#include <gst/gst.h>
#include <glib.h>
#include "core/VideoEngine.h"
#include "core/Qml6GLSink.h"
#include "core/TimelineEngine.h"
#include "core/ClipThumbnailer.h"
#include "core/MemoryTrim.h"
#include "core/ScopeEngine.h"
#include "core/StillGallery.h"
#include "core/SubtitlePainter.h"
#include "core/LutLibrary.h"
#include "core/ml/AutoColour.h"
#include "core/ml/MaskStore.h"
#include "core/ml/MaskEdges.h"
#include "core/ml/MaskTracker.h"
#include "core/ml/ObjectMask.h"
#include "core/ml/PictureParts.h"
#include "core/stab/Stabiliser.h"
#include "core/ObjectLinks.h"
#include "core/ColourMatte.h"
#include "core/WindowTracker.h"
#include "core/ProjectBinModel.h"
#include "core/BinSectionModel.h"
#include "core/BinFilterModel.h"
#include "core/UpdateChecker.h"
#include "core/BackendManager.h"
#include "core/GpuLoadMonitor.h"
#include "core/Theme.h"
#include "core/ColorSchemeWatcher.h"
#include "core/CodecCheck.h"
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include "core/TestApiServer.h"
#include "core/edit/EditCommands.h"
#include "core/edit/UndoStack.h"
#include "core/ai/ToolRegistry.h"
#include "core/ai/AiControl.h"
#include "core/ai/McpRelay.h"
#include "core/CameraList.h"
#include "core/ml/AiModels.h"
#include "core/ml/AiWorker.h"
#include "core/ml/AiWorkerHost.h"
#include "core/SharedStorage.h"
#include "core/speech/Speech.h"
#include "core/speech/SpeechWorker.h"
#include "core/voice/CleanVoice.h"
#include "core/voice/VoiceWorker.h"
#include "core/HangWatchdog.h"
#include "core/ProblemReport.h"
#include "core/RunLog.h"
#include "core/DesktopPortal.h"
#include "core/gl/gstgllut3d.h"
#include "core/gl/gstglcurves.h"
#include "core/gl/gstglgrade.h"
#include "core/cpu/gstcsgrade.h"
#include "core/gl/gstglgradegraph.h"
#include "core/cpu/gstcsgradegraph.h"
#include "core/cpu/gstcsvoice.h"
#include "core/cpu/gstcut.h"
#include "core/cpu/gstcsrgbtoyuv.h"
#include "core/NodeThumbs.h"
#include "core/gl/gstglbrightcontrast.h"
#include "core/gl/gstglchroma.h"
#include "core/gl/gstglbalance.h"
#include "core/gl/gstglgamma.h"
#include "core/gl/gstglunpremultiply.h"
#include "core/gl/gstglwipe.h"
#include "core/gl/gstgloverlay.h"
#include "ui/VideoOutput.h"

#include <QSocketNotifier>

#include <csignal>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <unistd.h>
#include <fcntl.h>
#include <execinfo.h>
#include <sys/socket.h>

namespace {

// Written once at startup so the signal handler never has to allocate.
char g_crashLogPath[1024] = {0};
char g_programPath[1024] = {0};
char g_crashStack[128 * 1024];   // a stack of its own: the crash may be a full stack
// GCS_CRASH_NO_CORE=1 (test harnesses): exit without a core dump. systemd-
// coredump stores cores even under `ulimit -c 0`, and a crash canary or stress
// run would otherwise fill /var/lib/systemd/coredump with tens of MB per crash.
bool g_crashNoCore = false;

void crashSignalHandler(int sig) {
    const char *name = "UNKNOWN";
    switch (sig) {
        case SIGSEGV: name = "SIGSEGV (segmentation fault)"; break;
        case SIGABRT: name = "SIGABRT (abort)"; break;
        case SIGFPE:  name = "SIGFPE (floating point exception)"; break;
        case SIGILL:  name = "SIGILL (illegal instruction)"; break;
        case SIGBUS:  name = "SIGBUS (bus error)"; break;
    }

    void *frames[64];
    int frameCount = backtrace(frames, 64);

    // backtrace_symbols_fd is async-signal-safe enough for our purposes
    // (no malloc on our part); write to stderr and, if available, to a log file.
    dprintf(STDERR_FILENO, "\n=== GPU Cine Studio crashed: %s ===\n", name);
    backtrace_symbols_fd(frames, frameCount, STDERR_FILENO);
    dprintf(STDERR_FILENO, "=== end of backtrace (%d frames) ===\n", frameCount);
    dprintf(STDERR_FILENO, "Tip: run under gdb for a symbolized backtrace:\n"
                           "  gdb -batch -ex run -ex bt --args %s\n", g_programPath);

    if (g_crashLogPath[0] != '\0') {
        int fd = open(g_crashLogPath, O_WRONLY | O_CREAT | O_APPEND, 0644);
        if (fd >= 0) {
            dprintf(fd, "\n=== GPU Cine Studio crashed: %s ===\n", name);
            dprintf(fd, "version %s, build %s, time %ld\n", APP_VERSION, RunLog::buildId(), long(time(nullptr)));
            backtrace_symbols_fd(frames, frameCount, fd);
            dprintf(fd, "=== end of backtrace (%d frames) ===\n", frameCount);
            close(fd);
        }
    }

    RunLog::echoFromSignal();

    if (g_crashNoCore)
        _exit(128 + sig);

    // Re-raise with default disposition so the OS still produces a core dump / correct exit code.
    signal(sig, SIG_DFL);
    raise(sig);
}

void installCrashHandler(const char *programPath) {
    const QString logDir = AppPaths::configDir();
    QDir().mkpath(logDir);
    const QByteArray path = (logDir + "/crash.log").toLocal8Bit();
    snprintf(g_crashLogPath, sizeof(g_crashLogPath), "%s", path.constData());
    snprintf(g_programPath, sizeof(g_programPath), "%s", programPath);
    g_crashNoCore = qEnvironmentVariableIntValue("GCS_CRASH_NO_CORE") == 1;

    // The first backtrace() loads a library: not in the handler.
    void *frame[1];
    backtrace(frame, 1);

    stack_t stack = {};
    stack.ss_sp = g_crashStack;
    stack.ss_size = sizeof(g_crashStack);
    sigaltstack(&stack, nullptr);
    struct sigaction action = {};
    action.sa_handler = crashSignalHandler;
    action.sa_flags = SA_ONSTACK;
    sigemptyset(&action.sa_mask);
    for (int sig : {SIGSEGV, SIGABRT, SIGFPE, SIGILL, SIGBUS})
        sigaction(sig, &action, nullptr);
}

// Ctrl+C in the launching terminal (SIGINT) previously fell through to
// the OS default disposition - an immediate, unclean process kill that
// never ran the app's own safe-shutdown sequence (main.qml's
// onClosing/checkCleanupAndQuit, which waits for the GES/GStreamer
// engines to tear down before actually exiting). A signal handler
// can't safely call into Qt/GLib itself (not async-signal-safe), so
// this uses the standard self-pipe trick: the handler only writes one
// byte to a socketpair, and a QSocketNotifier on the Qt event loop
// (set up in main(), after QGuiApplication exists) does the actual
// QCoreApplication::quit() call once that byte arrives. SIGTERM (a
// plain `kill`, no -9) gets the same treatment for consistency.
int g_sigintFd[2] = {-1, -1};

void sigintHandler(int) {
    char marker = 1;
    ssize_t written = ::write(g_sigintFd[1], &marker, sizeof(marker));
    (void)written; // nothing useful to do with a failed write here
}

void installSigintHandler() {
    if (::socketpair(AF_UNIX, SOCK_STREAM, 0, g_sigintFd) != 0) {
        return; // best-effort - Ctrl+C just falls back to the OS default
    }
    signal(SIGINT, sigintHandler);
    signal(SIGTERM, sigintHandler);
}

// Validates (and, if needed, rewrites) the fontconfig cache before Qt touches
// any fonts. A stale/corrupt cache entry crashes deep inside Qt's font
// shaping code (FcCharSetHasChar) with no useful diagnostics, so we run
// fontconfig's own up-to-date check up front instead of waiting to hit it.
// Unforced fc-cache only re-validates what looks out-of-date, so on a
// healthy cache this costs a few milliseconds - cheap enough to always run.
void validateFontCache() {
    int rc = std::system("fc-cache");
    if (rc != 0)
        fprintf(stderr, "fc-cache validation failed (exit %d); continuing anyway.\n", rc);
}

} // namespace

// QSettings identity: <XDG_CONFIG_HOME>/gpu-cine-studio/gpu-cine-studio.conf
// (same folder as config.json, hang reports, operation_log.txt). Before
// this was set, QSettings wrote to "Unknown Organization/gpu-cine-studio.conf"
// - a folder other apps (e.g. DaVinci Resolve) share. One-time migration:
// copy the old file over if the new one does not exist yet. The old file
// is never moved or deleted.
void setupSettingsIdentityAndMigrate() {
    QCoreApplication::setOrganizationName(QStringLiteral("gpu-cine-studio"));
    QCoreApplication::setApplicationName(QStringLiteral("gpu-cine-studio"));

    const QString base = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
    const QString newPath = base + QStringLiteral("/gpu-cine-studio/gpu-cine-studio.conf");
    const QString oldPath = base + QStringLiteral("/Unknown Organization/gpu-cine-studio.conf");
    if (!QFileInfo::exists(newPath) && QFileInfo::exists(oldPath)) {
        QDir().mkpath(QFileInfo(newPath).absolutePath());
        if (QFile::copy(oldPath, newPath))
            qInfo().noquote() << "Settings migrated (copied):" << oldPath << "->" << newPath;
        else
            qWarning().noquote() << "Settings migration failed:" << oldPath << "->" << newPath;
    }
}

// True when the machine has an Intel or AMD GPU and the NVIDIA driver is not
// loaded, i.e. X11 OpenGL comes from Mesa.
static bool onlyMesaVaGpus()
{
    if (QFile::exists(QStringLiteral("/proc/driver/nvidia/version")))
        return false;
    const QDir drm(QStringLiteral("/sys/class/drm"));
    const QStringList nodes = drm.entryList({QStringLiteral("renderD*")}, QDir::Dirs | QDir::System);
    for (const QString &node : nodes) {
        QFile vendor(drm.filePath(node + QStringLiteral("/device/vendor")));
        if (!vendor.open(QIODevice::ReadOnly))
            continue;
        const QByteArray id = vendor.readAll().trimmed();
        if (id == "0x8086" || id == "0x1002")
            return true;
    }
    return false;
}

// Without this Qt plugin, asking for xcb_egl would leave the app without OpenGL.
static bool haveQtXcbEglPlugin()
{
    QStringList dirs = QString::fromLocal8Bit(qgetenv("QT_PLUGIN_PATH")).split(QLatin1Char(':'), Qt::SkipEmptyParts);
    dirs << QLibraryInfo::path(QLibraryInfo::PluginsPath);
    for (const QString &dir : std::as_const(dirs)) {
        if (QFile::exists(dir + QStringLiteral("/xcbglintegrations/libqxcb-egl-integration.so")))
            return true;
    }
    return false;
}

int main(int argc, char *argv[]) {
    // `gpu-cine-studio --mcp ...`: the stdio MCP relay for AI clients. MUST
    // stay the very first statement: the relay is a QCoreApplication-only
    // program that never touches settings, X11, GL, GStreamer or the GPU
    // (src/core/ai/McpRelay.h).
    if (argc > 1 && strcmp(argv[1], "--mcp") == 0) return McpRelay::run(argc, argv, APP_VERSION);
    // `--ai-worker`: the process that runs AI models, started by the editor
    // (src/core/ml/AiWorker.h). No settings, X11 or GStreamer here either.
    if (argc > 1 && strcmp(argv[1], "--ai-worker") == 0) return AiWorker::run(argc, argv);
    // `--speech-worker`: one speech recognition (src/core/speech/SpeechWorker.h).
    if (argc > 1 && strcmp(argv[1], "--speech-worker") == 0) return SpeechWorker::run(argc, argv);
    // `--voice-worker`: cleans the sound of one recording (src/core/voice/VoiceWorker.h).
    if (argc > 1 && strcmp(argv[1], "--voice-worker") == 0) return VoiceWorker::run(argc, argv);

    // Must run before any QSettings is constructed anywhere.
    setupSettingsIdentityAndMigrate();

    // Xlib docs require this be the very first Xlib-touching call in
    // the process if more than one thread will ever touch an X11
    // Display - true here regardless of video sink path: GStreamer
    // streaming threads hand off buffers while the Qt/main thread
    // renders, and some decode/sink elements (VA-API, the native-
    // window fallback path) talk to X11 directly. Cheap, one-time,
    // defensive - NOT a fix for any specific bug (an earlier version
    // of this comment blamed it for the installGLSink/autovideosink
    // fallback issue; that turned out to be an unrelated GES state-
    // check bug in TimelineEngine.cpp's installGLSink(), fixed there -
    // disabling it did not actually fix that issue when tested live).
    gcsInitXThreads();

    RunLog::start();
    installCrashHandler(argv[0]);
    installSigintHandler();
    validateFontCache();

    // Initialize GStreamer
    gst_init(&argc, &argv);
    // Errors of GStreamer belong into the program's log, unless the user asked for something else.
    if (qEnvironmentVariableIsEmpty("GST_DEBUG")) {
        gst_debug_set_color_mode(GST_DEBUG_COLOR_MODE_OFF);
        gst_debug_set_default_threshold(GST_LEVEL_ERROR);
    }

    // Register our own "gcclut3d" 3D LUT GL filter (ClipEffects.cpp's
    // "lut3d" registry entry) into the default registry - this app is
    // self-contained and should not depend on third-party GStreamer
    // plugin discovery/GST_PLUGIN_PATH for an element it ships itself.
    if (!gst_gl_lut3d_register()) {
        fprintf(stderr, "warning: could not register gcclut3d; 3D LUT effect unavailable\n");
    }
    // "gcccurves" tonal-curves GL filter (ClipEffects.cpp's "curves"
    // registry entry) - same self-contained-registration rationale as
    // gcclut3d above.
    if (!gst_gl_curves_register()) {
        fprintf(stderr, "warning: could not register gcccurves; Curves effect unavailable\n");
    }
    // "gccgrade" (GPU) / "gcsgrade" (CPU): one colour-grade "corrector" node
    // (ClipEffects.cpp's "corrector" registry entry, used by the Colour
    // tab's grade). Same self-contained-registration rationale as above.
    if (!gst_gl_grade_register()) {
        fprintf(stderr, "warning: could not register gccgrade; GPU grade corrector unavailable (CPU fallback)\n");
    }
    if (!gst_cs_grade_register()) {
        fprintf(stderr, "warning: could not register gcsgrade; CPU grade corrector unavailable\n");
    }
    // "gccgradegraph" (GPU) / "gcsgradegraph" (CPU): a clip's whole grade
    // as one node-graph element (ClipEffects.cpp's "gradegraph" entry).
    GradePictureLoader::install();      // the pictures of its Media nodes
    if (!gst_gl_grade_graph_register()) {
        fprintf(stderr, "warning: could not register gccgradegraph; GPU colour grade unavailable (CPU fallback)\n");
    }
    if (!gst_cs_grade_graph_register()) {
        fprintf(stderr, "warning: could not register gcsgradegraph; CPU colour grade unavailable\n");
    }
    // "gcsvoice": the Clean Voice effect (core/voice/CleanVoice.h)
    if (!gst_cs_voice_register()) {
        fprintf(stderr, "warning: could not register gcsvoice; the Clean Voice effect is unavailable\n");
    }
    if (!gcc_cut_register()) {
        fprintf(stderr, "warning: could not register gcccuttap; the Track Between node is unavailable\n");
    }
    // "gcsrgbtoyuv": the CPU export's canvas -> encoder format step.
    if (!gst_cs_rgb_to_yuv_register()) {
        fprintf(stderr, "warning: could not register gcsrgbtoyuv; CPU exports use videoconvert (slightly darker)\n");
    }
    // "gccbc" GPU brightness/contrast (frei0r-compatible) - used by the
    // "brightness"/"contrast" registry entries in GL timeline mode.
    if (!gst_gl_bright_contrast_register()) {
        fprintf(stderr, "warning: could not register gccbc; GPU brightness/contrast unavailable\n");
    }
    // "gccbalance"/"gccgamma": GPU ports of videobalance/gamma ("colorbalance"
    // and "gamma" registry entries, GL timeline mode; CPU fallback otherwise).
    if (!gst_gl_balance_register()) {
        fprintf(stderr, "warning: could not register gccbalance; GPU color balance unavailable (CPU fallback)\n");
    }
    if (!gst_gl_gamma_register()) {
        fprintf(stderr, "warning: could not register gccgamma; GPU gamma unavailable (CPU fallback)\n");
    }
    // "gccunpremult": straight alpha for a nested timeline's canvas (GL mode).
    if (!gst_gl_unpremultiply_register()) {
        fprintf(stderr, "warning: could not register gccunpremult; nested timelines unavailable in GL mode\n");
    }
    // "gccoverlay": GPU image overlay ("imageoverlay" registry entry, GL
    // timeline mode; CPU gdkpixbufoverlay otherwise / if this is missing).
    if (!gst_gl_overlay_register()) {
        fprintf(stderr, "warning: could not register gccoverlay; GPU image overlay unavailable (CPU fallback)\n");
    }
    // "gccchroma" GPU chroma key (select0r + alpha0ps shrink) - used by the
    // "colorkey" registry entry in GL timeline mode; falls back to the CPU chain.
    if (!gst_gl_chroma_register()) {
        fprintf(stderr, "warning: could not register gccchroma; GPU chroma key unavailable (CPU fallback)\n");
    }
    // "gccwipe": GPU smptealpha for GL-mode transitions (GES, patched, builds
    // its wipe/dissolve alpha with it when present; the CPU smptealpha
    // bracket is used otherwise).
    if (!gst_gl_wipe_register()) {
        fprintf(stderr, "warning: could not register gccwipe; GL transitions use the CPU wipe bracket\n");
    }

    // Spike: force-load the "qml6" GStreamer plugin NOW, before the QML
    // engine parses anything. qml6glsink's QML type (GstGLQt6VideoItem,
    // import org.freedesktop.gstreamer.Qt6GLVideoItem) is NOT registered
    // via a qmldir/qmltypes file - this build's ext/qt6/meson.build never
    // runs qmltyperegistrar, so QML_ELEMENT on Qt6GLVideoItem is inert.
    // The actual registration is imperative, in the qml6 plugin's
    // plugin_init (gstqt6element.cc's qt6_element_init(), wired via
    // GST_ELEMENT_REGISTER_DEFINE_WITH_CODE on the qml6glsink factory) -
    // it only runs once that plugin is loaded, and it must run before
    // QQmlApplicationEngine::load() or the import fails with "module not
    // installed". A throwaway factory probe is enough to trigger plugin
    // load; it's immediately discarded.
    if (GstElement *probe = gst_element_factory_make("qml6glsink", nullptr)) {
        gst_object_unref(probe);
    } else {
        fprintf(stderr, "warning: qml6glsink not available - qml6-gl-video-sink spike inactive\n");
    }

    // Never let a host platform-theme plugin (GTK3/KDE bridge) inject
    // its own palette on top of ours. On this dev machine (Cinnamon/
    // GTK desktop) the .deb install picks up libqgtk3.so automatically
    // via apt dependencies and happens to apply a dark palette that
    // looked consistent with ours - but the AppImage never bundles
    // that plugin (it's loaded dynamically at runtime, invisible to
    // linuxdeploy's static dependency walk), so it fell back to Qt's
    // own neutral/light default for any control reading
    // control.palette.* without an explicit color override (confirmed
    // via QtQuick.Controls.Basic's ToolButton.qml/MenuBarItem.qml
    // source - they correctly read control.palette.buttonText /
    // .windowText, so the component logic was never the bug). Forcing
    // this empty makes BOTH packaging forms resolve colors purely from
    // our own QPalette below, deterministically, regardless of the
    // host desktop's theme.
    // One thing does have to come from the desktop: its file dialogs. A package
    // without the theme plugins asks the desktop for them through its portal; where
    // there is none, Qt Quick draws them (see setExtraFileSelectors below).
    qputenv("QT_QPA_PLATFORMTHEME", qEnvironmentVariableIsSet("GCS_APPIMAGE") && portalHasFileDialogs() ? QByteArray("xdgdesktopportal") : QByteArray());

    // Partial custom Qt Quick Controls style (src/ui/styles/GCSStyle/):
    // only the control types that have a .qml file there (the MenuBar /
    // Menu family - the components that stayed broken even after the
    // platform-theme fix above) are overridden; everything else comes
    // from the fallback style set just below. This is NOT
    // the same thing as a blanket QQuickStyle::setStyle("Basic")/
    // ("Fusion") call - that was tried earlier this session and broke
    // the .deb build too, because it switches every control's styling
    // wholesale instead of leaving unlisted ones on the fallback path.
    // QQuickStyle::addStylePath() is a newer-Qt-only convenience (not
    // present in Qt 6.4.2's QQuickStyle, confirmed against this build's
    // headers). setStyle() itself rejects a path outright ("Style names
    // must not contain paths" - confirmed live), and
    // QT_QUICK_CONTROLS_STYLE_PATH did not make the qrc-embedded style
    // resolve either (also confirmed live: "module GCSStyle is not
    // installed" - that env var appears to search real filesystem
    // directories, not qrc paths). So: a bare style NAME here, with the
    // qrc path registered as a normal QML import path on the engine
    // instead (see engine.addImportPath() below) - that mechanism is
    // documented to support qrc paths.
    //
    // The fallback is NOT optional and NOT cosmetic. A custom style only
    // provides the control types it has files for; every other control
    // comes from the fallback style, which defaults to "Basic" - but the
    // style this machine resolved by itself before GCSStyle existed was
    // Fusion (measured: a bare Button is 24px tall under the default
    // resolution and under an explicit QT_QUICK_CONTROLS_STYLE=Fusion,
    // 40px under =Basic). So merely naming a custom style silently
    // re-styled the whole app Basic and changed every uncovered
    // control's metrics AND which palette roles it reads - that is the
    // single cause of all three regressions reported after a932715:
    //   - Basic/TabButton.qml paints inactive tab text with
    //     palette.brightText (Fusion uses buttonText for both states),
    //     which our palette had set to Qt::red -> red "Properties" tab,
    //   - Basic's Button background is implicitly 100x40 vs Fusion's
    //     80x24, so the Media Browser path bar's 30px-tall row (20px
    //     after margins) could no longer fit its buttons,
    //   - Basic's CheckBox indicator is 28x28 vs Fusion's 14x14 (40px
    //     vs 27px implicit control height), which is the "giant Show
    //     Subtitles checkbox" pushing the Clip Monitor transport row.
    // Pinning the fallback explicitly also removes the last piece of
    // host dependence: style resolution is now stated in code instead of
    // inferred from the environment, same as the palette above.
    QQuickStyle::setFallbackStyle(QStringLiteral("Fusion"));
    QQuickStyle::setStyle(QStringLiteral("GCSStyle"));

    // Qt platform selection. On a Wayland session the app runs NATIVE Wayland
    // by default. X11 (XWayland, xcb) is used instead when
    //   - QT_QPA_PLATFORM is set explicitly (always wins; "xcb" forces X11),
    //   - GCS_FORCE_X11=1, or Settings > Playback > "Force X11" is ticked
    //     (QSettings key display/forceX11; read here, before QGuiApplication -
    //     the organisation/application name are already set by
    //     setupSettingsIdentityAndMigrate() above, which QSettings needs), or
    //   - safety fallback: the GStreamer qml6 plugin lacks Wayland support
    //     (Qml6GLSink::pluginSupportsWayland(); gst_init() above already made the
    //     plugin registry available), because the video preview would stay
    //     black. GCS_NATIVE_WAYLAND=1 is kept as a developer override that
    //     skips this check and stays native.
    {
        const QByteArray qpa = qgetenv("QT_QPA_PLATFORM");
        const bool haveX = !qEnvironmentVariableIsEmpty("DISPLAY");
        const bool nativeForced = qgetenv("GCS_NATIVE_WAYLAND") == "1";
        const bool pluginOk = nativeForced || Qml6GLSink::pluginSupportsWayland();
        const char *noPluginMsg =
            "WARNING: native Wayland would be used, but the GStreamer qml6 plugin was built "
            "without Wayland support (libQt6WaylandClient is not linked)";
        const char *rebuildMsg =
            "Rebuild GStreamer with scripts/build-gstreamer.sh (needs qt6-wayland-dev) for native Wayland.";

        if (!qpa.isEmpty()) {
            if (qpa.startsWith("wayland") && !pluginOk) {
                if (haveX) {
                    qputenv("QT_QPA_PLATFORM", "xcb");
                    fprintf(stderr, "%s - falling back to xcb (XWayland). %s\n", noPluginMsg, rebuildMsg);
                } else {
                    fprintf(stderr, "%s and there is no DISPLAY to fall back to: the video preview will not work.\n", noPluginMsg);
                }
            }
        } else if (!qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY")
                   || qgetenv("XDG_SESSION_TYPE") == "wayland") {
            const bool forceX11 = qgetenv("GCS_FORCE_X11") == "1"
                || QSettings().value(QStringLiteral("display/forceX11"), false).toBool();
            if (forceX11 && haveX) {
                qputenv("QT_QPA_PLATFORM", "xcb");
                fprintf(stderr, "Wayland session: X11 (XWayland, xcb) forced by GCS_FORCE_X11 / Settings.\n");
            } else if (!pluginOk && haveX) {
                qputenv("QT_QPA_PLATFORM", "xcb");
                fprintf(stderr, "%s - falling back to xcb (XWayland). %s\n", noPluginMsg, rebuildMsg);
            } else {
                if (forceX11)
                    fprintf(stderr, "Warning: X11 forced but there is no DISPLAY (no XWayland) - using native Wayland.\n");
                else if (!pluginOk)
                    fprintf(stderr, "%s and there is no DISPLAY to fall back to: the video preview will not work.\n", noPluginMsg);
                else
                    fprintf(stderr, "Wayland session detected: using native Wayland "
                                    "(GCS_FORCE_X11=1 or Settings > Playback forces X11).\n");
            }
        }
    }

    // Machines with an Intel/AMD GPU and no NVIDIA driver default to EGL on X11
    // (see below why). An explicit QT_XCB_GL_INTEGRATION always wins
    // ("xcb_glx" brings GLX back); Wayland is EGL anyway.
    {
        const QByteArray qpa = qgetenv("QT_QPA_PLATFORM");
        const bool x11 = qpa.isEmpty()
            ? qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY") && qgetenv("XDG_SESSION_TYPE") != "wayland"
            : qpa.startsWith("xcb");
        if (x11 && qEnvironmentVariableIsEmpty("QT_XCB_GL_INTEGRATION")
            && qEnvironmentVariableIsEmpty("GST_GL_PLATFORM") && onlyMesaVaGpus()
            && haveQtXcbEglPlugin())
            qputenv("QT_XCB_GL_INTEGRATION", "xcb_egl");
    }

    // X11 with Qt on EGL instead of GLX: GStreamer's own GL contexts must be
    // EGL too, or they cannot share textures with Qt's. Only EGL can import the
    // VA-API decoder's DMABufs; with GLX every frame goes through system memory.
    if (qgetenv("QT_XCB_GL_INTEGRATION") == "xcb_egl" && qEnvironmentVariableIsEmpty("GST_GL_PLATFORM"))
        qputenv("GST_GL_PLATFORM", "egl");

    QGuiApplication app(argc, argv);

    // Wayland compositors match the window to its launcher/icon through the
    // app id, which Qt derives from the desktop file name (must equal
    // packaging/gpu-cine-studio.desktop minus ".desktop").
    QGuiApplication::setDesktopFileName(QStringLiteral("gpu-cine-studio"));
    // qml6glsink renders through OpenGL textures: pin Qt Quick's scene graph to
    // OpenGL (before any window exists) so a different default RHI backend
    // cannot be picked on some platform.
    QQuickWindow::setGraphicsApi(QSGRendererInterface::OpenGL);

    // Wires the SIGINT/SIGTERM self-pipe (installSigintHandler(), called
    // above before Qt existed) into the Qt event loop: once the signal
    // handler writes its marker byte, this notifier fires and runs the
    // app's normal clean-shutdown path instead of the OS just killing
    // the process - a plain OS-default SIGINT never gave the GES/
    // GStreamer engines a chance to tear down (main.qml's
    // onClosing/checkCleanupAndQuit).
    if (g_sigintFd[0] >= 0) {
        QSocketNotifier *sigintNotifier = new QSocketNotifier(g_sigintFd[0], QSocketNotifier::Read, &app);
        QObject::connect(sigintNotifier, &QSocketNotifier::activated, &app, [sigintNotifier]() {
            char marker;
            ssize_t bytesRead = ::read(sigintNotifier->socket(), &marker, sizeof(marker));
            (void)bytesRead;
            qInfo() << "Received interrupt - starting clean shutdown...";
            BackendManager::markSignalQuit();
            QCoreApplication::quit();
        });
    }

    // Single source of truth for every color in the app - see Theme.h.
    // Declared here (not inside a narrower scope) so it outlives
    // QQmlApplicationEngine below; qmlRegisterSingletonInstance() shares
    // this exact instance with QML further down.
    Theme theme;
    app.setPalette(theme.palette());
    // The same for the font: it came from the desktop's theme plugin, which the
    // AppImage does not have, so its texts were smaller than in a build of our own.
    QFont font(QStringLiteral("Sans"));
    font.setPixelSize(13);
    app.setFont(font);
    // The signs used as icons (film, lock, eye ...): not every system has them.
    for (const char *f : {":/fonts/symbols2.ttf", ":/fonts/symbols.ttf", ":/fonts/symbols-math.ttf"})
        QFontDatabase::addApplicationFont(QString::fromLatin1(f));

    // Portal-based system light/dark detection (see ColorSchemeWatcher.h).
    // Not wired to Theme's mode yet - this phase only proves the
    // detection itself works, logged via qInfo(); nothing visually
    // changes until a later phase consumes detectedMode().
    ColorSchemeWatcher colorSchemeWatcher;

    // Set application icon
    app.setWindowIcon(QIcon(":/icons/app_icon.svg"));

    // Integrate GLib main context with Qt event loop
    // This is essential for GES and other async GStreamer operations
    QTimer glibTimer;
    QObject::connect(&glibTimer, &QTimer::timeout, []() {
        g_main_context_iteration(g_main_context_default(), FALSE);
    });
    glibTimer.start(10); // Iterate GLib context every 10ms

    // Register C++ types for QML
    qmlRegisterType<VideoEngine>("VideoEditor", 1, 0, "VideoEngine");
    qmlRegisterType<TimelineEngine>("VideoEditor", 1, 0, "TimelineEngine");
    qmlRegisterType<VideoOutput>("VideoEditor", 1, 0, "VideoOutput");
    // Uncreatable: QML only ever reaches this through Backend.projectBinModel
    // (a live C++-owned instance), never instantiates its own. Registering
    // it at all is what's needed for its Roles enum (DurationRole,
    // ResolutionRole, ...) to resolve from QML - without a QML type
    // registration, "Backend.projectBinModel.DurationRole" is silently
    // undefined even with Q_ENUM(Roles) in the C++ class (confirmed live:
    // every SourceMonitor.qml metadata field was reading back role 0 /
    // Qt::DisplayRole instead, i.e. showing the filename for every field).
    qmlRegisterType<BinSectionModel>("VideoEditor", 1, 0, "BinSectionModel");
    qmlRegisterType<BinFilterModel>("VideoEditor", 1, 0, "BinFilterModel");
    qmlRegisterUncreatableType<ProjectBinModel>("VideoEditor", 1, 0, "ProjectBinModel",
        "ProjectBinModel is only accessible via Backend.projectBinModel");

    // Register BackendManager as QML singleton
    qmlRegisterSingletonType<BackendManager>("VideoEditor", 1, 0, "Backend",
        [](QQmlEngine *engine, QJSEngine *scriptEngine) -> QObject * {
            Q_UNUSED(engine)
            Q_UNUSED(scriptEngine)
            return new BackendManager();
        }
    );

    qmlRegisterSingletonType<ProblemReport>("VideoEditor", 1, 0, "ProblemReport",
        [](QQmlEngine *engine, QJSEngine *) -> QObject * {
            return new ProblemReport(engine->singletonInstance<BackendManager *>(qmlTypeId("VideoEditor", 1, 0, "Backend")));
        }
    );

    // Register GpuLoadMonitor as QML singleton
    qmlRegisterSingletonType<GpuLoadMonitor>("VideoEditor", 1, 0, "GpuMonitor",
        [](QQmlEngine *engine, QJSEngine *scriptEngine) -> QObject * {
            Q_UNUSED(engine)
            Q_UNUSED(scriptEngine)
            return new GpuLoadMonitor();
        }
    );

    // Shares the single Theme/ColorSchemeWatcher instances constructed
    // above with QML, rather than letting qmlRegisterSingletonType's
    // factory lambda create its own separate instance (that would be a
    // second, out-of-sync copy of the SAME theme - the opposite of the
    // "one source of truth" this class exists for).
    qmlRegisterSingletonInstance<Theme>("VideoEditor", 1, 0, "Theme", &theme);
    qmlRegisterSingletonInstance<ColorSchemeWatcher>("VideoEditor", 1, 0, "ColorSchemeWatcher",
                                                      &colorSchemeWatcher);

    // Which codec features work with the registered GStreamer plugins (the
    // AppImage takes H.264/H.265/AAC from the host distribution) - drives
    // the "missing codecs" dialog and Settings > Codecs.
    CodecCheck codecCheck;
    qmlRegisterSingletonInstance<CodecCheck>("VideoEditor", 1, 0, "Codecs", &codecCheck);

    // Notice about a newer release on GitHub (Help > Check for Updates).
    UpdateChecker updateChecker;
    qmlRegisterSingletonInstance<UpdateChecker>("VideoEditor", 1, 0, "Updates", &updateChecker);

    // Settings > AI > Models (src/core/ml/): the downloaded models, and the
    // process that runs them.
    CameraList cameras;
    qmlRegisterSingletonInstance<CameraList>("VideoEditor", 1, 0, "Cameras", &cameras);
    AiModels aiModels;
    qmlRegisterSingletonInstance<AiModels>("VideoEditor", 1, 0, "AiModels", &aiModels);
    AiWorkerHost aiWorker(&aiModels);
    qmlRegisterSingletonInstance<AiWorkerHost>("VideoEditor", 1, 0, "AiWorker", &aiWorker);
    Speech speech(&aiModels);
    qmlRegisterSingletonInstance<Speech>("VideoEditor", 1, 0, "Speech", &speech);
    SharedStorage sharedStorage(&aiModels);
    qmlRegisterSingletonInstance<SharedStorage>("VideoEditor", 1, 0, "SharedStorage", &sharedStorage);

    // Typed edit front-end (MCP plan phase 1a, src/core/edit/): one undo
    // history per TimelinePanel, edits as QML singleton "Edit".
    qmlRegisterType<UndoStack>("VideoEditor", 1, 0, "UndoHistory");
    qmlRegisterType<SubtitleItem>("VideoEditor", 1, 0, "SubtitleItem");
    // Colour tab clip thumbnails (src/core/ClipThumbnailer.h): one background
    // worker, served as image://clipthumb/..., URLs built by ClipThumbs.url().
    ClipThumbnailer clipThumbs;
    qmlRegisterSingletonInstance<ClipThumbnailer>("VideoEditor", 1, 0, "ClipThumbs", &clipThumbs);

    // Colour tab scopes (src/core/ScopeEngine.h), image://scope/<kind>/<rev>.
    ScopeEngine scopeEngine;
    qmlRegisterSingletonInstance<ScopeEngine>("VideoEditor", 1, 0, "Scopes", &scopeEngine);
    // Colour tab Gallery (src/core/StillGallery.h), image://still/<id>; the
    // scopes measure the split picture while a still is compared.
    StillGallery stillGallery;
    qmlRegisterSingletonInstance<StillGallery>("VideoEditor", 1, 0, "Stills", &stillGallery);
    QObject::connect(&stillGallery, &StillGallery::compareChanged, &scopeEngine,
                     [&] { scopeEngine.setOverlay(stillGallery.overlay()); });
    // Colour tab, Tracker palette (src/core/WindowTracker.h)
    WindowTracker windowTracker;
    qmlRegisterSingletonInstance<WindowTracker>("VideoEditor", 1, 0, "Tracker", &windowTracker);
    // Colour tab qualifier picker + Highlight view (src/core/ColourMatte.h), image://matte/<rev>.
    ColourMatte colourMatte;
    qmlRegisterSingletonInstance<ColourMatte>("VideoEditor", 1, 0, "Matte", &colourMatte);
    // The project's LUTs (Gallery > LUTs), and the AI modes of the A button that make them.
    LutLibrary lutLibrary;
    qmlRegisterSingletonInstance<LutLibrary>("VideoEditor", 1, 0, "Luts", &lutLibrary);
    AutoColour autoColour(&aiModels, &aiWorker, &colourMatte, &lutLibrary);
    qmlRegisterSingletonInstance<AutoColour>("VideoEditor", 1, 0, "AutoColour", &autoColour);
    // Colour tab, Object Mask palette (src/core/ml/ObjectMask.h), image://objectmask/...
    const auto maskStore = std::make_shared<MaskStore>();
    ObjectMask objectMask(&aiModels, &aiWorker, maskStore);
    qmlRegisterSingletonInstance<ObjectMask>("VideoEditor", 1, 0, "ObjectMask", &objectMask);
    // Stabilisation tab of Logging: sky, road, vehicle in the picture, image://pictureparts/...
    PictureParts pictureParts(&aiModels, &aiWorker, maskStore);
    qmlRegisterSingletonInstance<PictureParts>("VideoEditor", 1, 0, "PictureParts", &pictureParts);
    // ... and the stabilising itself
    Stabiliser stabiliser(&aiModels, &aiWorker, &cameras);
    qmlRegisterSingletonInstance<Stabiliser>("VideoEditor", 1, 0, "Stabiliser", &stabiliser);
    CleanVoice cleanVoice(&aiModels);
    qmlRegisterSingletonInstance<CleanVoice>("VideoEditor", 1, 0, "CleanVoice", &cleanVoice);
    ObjectLinks::voice = CleanVoice::resolved;
    ObjectLinks objectLinks;
    qmlRegisterSingletonInstance<ObjectLinks>("VideoEditor", 1, 0, "ObjectLinks", &objectLinks);
    MaskTracker maskTracker(&aiModels, &aiWorker, maskStore);
    qmlRegisterSingletonInstance<MaskTracker>("VideoEditor", 1, 0, "MaskTracker", &maskTracker);
    MaskEdges maskEdges(&aiModels, &aiWorker, maskStore);
    qmlRegisterSingletonInstance<MaskEdges>("VideoEditor", 1, 0, "MaskEdges", &maskEdges);

    qmlRegisterType<TitleHighlighter>("VideoEditor", 1, 0, "TitleHighlighter");
    TitleFonts titleFonts;
    qmlRegisterSingletonInstance<TitleFonts>("VideoEditor", 1, 0, "TitleFonts", &titleFonts);

    EditCommands editCommands;
    qmlRegisterSingletonInstance<EditCommands>("VideoEditor", 1, 0, "Edit", &editCommands);
    ToolRegistry toolRegistry(&editCommands);

    // This window's MCP server (MCP phase 2, src/core/ai/AiControl.h): ON by
    // default (ai/enableForNewWindows), --mcp-server=off / GCS_MCP_SERVER=0
    // switch it off. Listens only after engine.load() (attach() below).
    AiControl aiControl(QCoreApplication::arguments());
    qmlRegisterSingletonInstance<AiControl>("VideoEditor", 1, 0, "AiControl", &aiControl);

    QQmlApplicationEngine engine;
    // Qt Quick's own file dialogs come in one look per style. For a style of our own
    // it takes the plain one, whose path bar is white under our white text.
    engine.setExtraFileSelectors({QStringLiteral("Fusion")});
    engine.addImageProvider(QStringLiteral("clipthumb"), clipThumbs.createProvider());
    engine.addImageProvider(QStringLiteral("still"), stillGallery.createProvider());
    engine.addImageProvider(QStringLiteral("scope"), scopeEngine.createProvider());
    engine.addImageProvider(QStringLiteral("matte"), colourMatte.createProvider());
    engine.addImageProvider(QStringLiteral("objectmask"), objectMask.createProvider());
    engine.addImageProvider(QStringLiteral("pictureparts"), pictureParts.createProvider());
    engine.addImageProvider(QStringLiteral("nodethumb"), NodeThumbs::createProvider());
    engine.addImageProvider(QStringLiteral("heldframe"), TimelineEngine::createHeldFrameProvider());
    // Makes the qrc-embedded GCSStyle module (src/ui/styles/GCSStyle/)
    // resolvable by name via QQuickStyle::setStyle() above - the
    // engine's own import-path mechanism supports qrc paths directly,
    // unlike QT_QUICK_CONTROLS_STYLE_PATH (see the comment above).
    engine.addImportPath(QStringLiteral(":/ui/styles"));
    const QUrl url(QStringLiteral("qrc:/ui/main.qml"));

    QObject::connect(&engine, &QQmlApplicationEngine::objectCreated,
                     &app, [url](QObject *obj, const QUrl &objUrl) {
        if (!obj && url == objUrl)
            QCoreApplication::exit(-1);
    }, Qt::QueuedConnection);

    engine.load(url);

    // Opt-in local automation API, used to drive the app from an external
    // test script (see src/core/TestApiServer.h) instead of simulated
    // mouse/keyboard input. OFF unless explicitly requested - a creative
    // app must never open a listener of any kind by default.
    QString testApiPath;
    bool testApiRequested = qEnvironmentVariableIsSet("GCS_TEST_API");
    for (int i = 1; i < argc; ++i) {
        const QString a = QString::fromLocal8Bit(argv[i]);
        if (a == QLatin1String("--test-api")) testApiRequested = true;
        else if (a.startsWith(QLatin1String("--test-api="))) {
            testApiRequested = true;
            testApiPath = a.mid(11);
        }
    }
    if (testApiPath.isEmpty()) testApiPath = qEnvironmentVariable("GCS_TEST_API_SOCKET");

    QScopedPointer<TestApiServer> testApi;
    if (testApiRequested && !engine.rootObjects().isEmpty()) {
        testApi.reset(new TestApiServer(&engine, engine.rootObjects().first(), testApiPath));
        testApi->setToolRegistry(&toolRegistry);
        testApi->listen();
    }

    // Thumbnail decode device: BackendManager (a QML singleton, alive since
    // main.qml touched it) resolves the app-wide setting; the thumbnailer just
    // follows its decision.
    {
        const int backendId = qmlTypeId("VideoEditor", 1, 0, "Backend");
        auto *backend = backendId >= 0 ? engine.singletonInstance<BackendManager *>(backendId) : nullptr;
        windowTracker.setBackend(backend);
        objectMask.setBackend(backend);
        maskTracker.setBackend(backend);
        maskEdges.setBackend(backend);
        stabiliser.setBackend(backend);
        // At the top of the log: what it runs on, should it crash later.
        if (backend) qInfo().noquote() << "System:\n" + ProblemReport(backend).systemText();
        if (backend) {
            auto apply = [backend, &clipThumbs]() {
                clipThumbs.setDecodePolicy(backend->thumbnailDecodeEffective(), backend->thumbnailDecodeElements());
            };
            QObject::connect(backend, &BackendManager::thumbnailDecodeChanged, &clipThumbs, apply);
            apply();
            // Thumbnails are also used by the timeline's filmstrip: the disk
            // cache dir follows the project cache from the start (the Colour
            // tab's own binding sets the same value).
            auto *cm = backend->cacheManager();
            auto applyDir = [cm, &clipThumbs]() {
                clipThumbs.setCacheDir(cm->cacheDir().isEmpty() ? QString() : cm->cacheDir() + "/thumbs");
            };
            QObject::connect(cm, &CacheManager::cacheDirChanged, &clipThumbs, applyDir);
            applyDir();
            // AI models run on the GPU chosen in the top bar (CPU mode: none).
            // The signal also comes with every change of the decoder / CPU mode.
            auto applyAi = [backend, &aiWorker, &aiModels]() { aiModels.setGpus(backend->aiDevice(), backend->aiDevices()); aiWorker.setDevice(backend->aiDevice()); };
            QObject::connect(backend, &BackendManager::thumbnailDecodeChanged, &aiWorker, applyAi);
            applyAi();
        }
    }

    if (!engine.rootObjects().isEmpty())
        toolRegistry.setGallery(&stillGallery);
        aiControl.attach(&engine, engine.rootObjects().first(), &toolRegistry, &editCommands);

    // Started only now, right before the event loop: the startup work
    // above (QML singleton creation incl. BackendManager's CUDA/GPU probe,
    // measured at ~2.5 s here) runs before any event loop and would
    // otherwise count as a stall. Writes hang-*.txt with a gdb backtrace
    // if the UI thread stalls later (see core/HangWatchdog.h;
    // GCS_HANG_WATCHDOG=0 disables it).
    HangWatchdog::start();

    MemoryTrim memoryTrim;
    int result = app.exec();
    HangWatchdog::stop();
    // Closes the AI clients' sessions and removes <pid>.sock / <pid>.json
    // while the QML engine (tools, window) still exists.
    aiControl.shutdown();
    aiWorker.shutdown();
    speech.shutdown();
    cleanVoice.shutdown();
    testApi.reset();

    // Cleanup GStreamer
    gst_deinit();

    return result;
}
