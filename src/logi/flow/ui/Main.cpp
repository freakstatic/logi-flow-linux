#include "logi/flow/ui/MainWindow.hpp"
#include "logi/flow/ui/TrayIcon.hpp"

#include <QApplication>
#include <QCommandLineParser>

int main(int argc, char* argv[]) {
    QApplication::setAttribute(Qt::AA_EnableHighDpiScaling);
    QApplication::setAttribute(Qt::AA_UseHighDpiPixmaps);

    QApplication app(argc, argv);
    app.setApplicationName("Logi Flow GUI");
    app.setApplicationVersion("0.2.0");
    app.setOrganizationName("LogiOptionsLinux");
    app.setQuitOnLastWindowClosed(false);  // keep running in tray

    QCommandLineParser parser;
    parser.addHelpOption();
    parser.addVersionOption();
    parser.process(app);

    // GUI is a client to the daemon's control port.
    // The daemon (logi-flow-cli daemon) must be running separately.

    logi::flow::ui::MainWindow window;
    window.show();

    logi::flow::ui::TrayIcon tray(&window);
    tray.show();

    const int rc = app.exec();
    return rc;
}
