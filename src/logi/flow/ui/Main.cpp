#include "logi/flow/ui/MainWindow.hpp"
#include "logi/flow/ui/PortalEdgeDetector.hpp"
#include "logi/flow/ui/TrayIcon.hpp"

#include <QApplication>
#include <QCommandLineParser>
#include <QCoreApplication>

#include <cstring>

int main(int argc, char* argv[]) {
    const bool continuous = argc >= 2 && std::strcmp(argv[1], "--portal-edge-helper-continuous") == 0;
    if (continuous || (argc >= 2 && std::strcmp(argv[1], "--portal-edge-helper") == 0)) {
        if (argc < 3 || argc > (continuous ? 6 : 3))
            return 2;
        bool guard = false, remember = false, prepare = false;
        for (int i = 3; i < argc; ++i) {
            if (std::strcmp(argv[i], "guard") == 0 && !guard)
                guard = true;
            else if (std::strcmp(argv[i], "remember") == 0 && !remember)
                remember = true;
            else if (std::strcmp(argv[i], "prepare") == 0 && !prepare)
                prepare = true;
            else
                return 2;
        }
        QCoreApplication helper(argc, argv);
        bool valid = false;
        const int side = QString::fromLocal8Bit(argv[2]).toInt(&valid);
        return valid ? logi::flow::ui::runPortalEdgeHelper(side, continuous, guard, remember, prepare) : 1;
    }
    QApplication::setAttribute(Qt::AA_EnableHighDpiScaling);
    QApplication::setAttribute(Qt::AA_UseHighDpiPixmaps);

    QApplication app(argc, argv);
    QApplication::setApplicationName("Logi Flow GUI");
    QApplication::setApplicationVersion("0.2.0");
    QApplication::setOrganizationName("LogiOptionsLinux");
    QApplication::setQuitOnLastWindowClosed(!QSystemTrayIcon::isSystemTrayAvailable());

    QCommandLineParser parser;
    parser.addHelpOption();
    parser.addVersionOption();
    const QCommandLineOption edgeTestOnly(QStringLiteral("edge-test-only"),
                                          QStringLiteral("Test UI edges without daemon, HID or clipboard operations"));
    parser.addOption(edgeTestOnly);
    parser.process(app);

    // GUI is a client to the daemon's control port.
    // The daemon (logi-flow-cli daemon) must be running separately.

    logi::flow::ui::MainWindow window(nullptr, parser.isSet(edgeTestOnly));
    window.show();

    logi::flow::ui::TrayIcon tray(&window);
    tray.show();

    return QApplication::exec();
}
