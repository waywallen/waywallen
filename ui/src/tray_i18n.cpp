#include <QtCore/QCoreApplication>

namespace
{
[[maybe_unused]] constexpr const char* kTrayMenuTranslationSources[] = {
    QT_TRANSLATE_NOOP("TrayMenu", "1 hour"),
    QT_TRANSLATE_NOOP("TrayMenu", "1 minute"),
    QT_TRANSLATE_NOOP("TrayMenu", "15 minutes"),
    QT_TRANSLATE_NOOP("TrayMenu", "30 seconds"),
    QT_TRANSLATE_NOOP("TrayMenu", "5 minutes"),
    QT_TRANSLATE_NOOP("TrayMenu", "Linux wallpaper daemon"),
    QT_TRANSLATE_NOOP("TrayMenu", "Mute"),
    QT_TRANSLATE_NOOP("TrayMenu", "Next"),
    QT_TRANSLATE_NOOP("TrayMenu", "Off"),
    QT_TRANSLATE_NOOP("TrayMenu", "Open UI"),
    QT_TRANSLATE_NOOP("TrayMenu", "Pause"),
    QT_TRANSLATE_NOOP("TrayMenu", "Previous"),
    QT_TRANSLATE_NOOP("TrayMenu", "Quit"),
    QT_TRANSLATE_NOOP("TrayMenu", "Rescan wallpapers"),
    QT_TRANSLATE_NOOP("TrayMenu", "Resume"),
    QT_TRANSLATE_NOOP("TrayMenu", "Rotate"),
    QT_TRANSLATE_NOOP("TrayMenu", "Shuffle"),
    QT_TRANSLATE_NOOP("TrayMenu", "Unmute"),
};

[[maybe_unused]] constexpr const char* kDaemonNotificationTranslationSources[] = {
    QT_TRANSLATE_NOOP("DaemonNotification", "%1 is available."),
    QT_TRANSLATE_NOOP("DaemonNotification", "%1 more"),
    QT_TRANSLATE_NOOP("DaemonNotification", "%1 plugin updates available"),
    QT_TRANSLATE_NOOP("DaemonNotification", "Available: %1."),
    QT_TRANSLATE_NOOP("DaemonNotification", "Display connection failed"),
    QT_TRANSLATE_NOOP("DaemonNotification", "Plugin update available"),
};
} // namespace
