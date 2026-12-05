#include "logi/flow/ui/AppIcons.hpp"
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
        bool guard = false;
        bool remember = false;
        bool prepare = false;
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
    QApplication app(argc, argv);
    QApplication::setApplicationName("Logi Flow GUI");
    QApplication::setApplicationVersion(QStringLiteral(LOGI_FLOW_VERSION));
    QApplication::setOrganizationName("LogiFlowLinux");
    QGuiApplication::setDesktopFileName(QStringLiteral("logi-flow-ui"));
    app.setWindowIcon(logi::flow::ui::appIcon());
    QApplication::setQuitOnLastWindowClosed(!QSystemTrayIcon::isSystemTrayAvailable());

    QCommandLineParser parser;
    parser.addHelpOption();
    parser.addVersionOption();
    const QCommandLineOption edgeTestOnly(QStringLiteral("edge-test-only"),
                                          QStringLiteral("Test UI edges without daemon, HID or clipboard operations"));
    parser.addOption(edgeTestOnly);
    parser.process(app);

    logi::flow::ui::MainWindow window(nullptr, parser.isSet(edgeTestOnly));
    window.show();

    logi::flow::ui::TrayIcon tray(&window);
    tray.show();

    return QApplication::exec();
}
