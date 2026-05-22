#include "ui/MainWindow.h"
#include "ui/TrayIcon.h"

#include <QApplication>
#include <QCommandLineParser>
#include <QDebug>

using namespace logi;

int main(int argc, char *argv[])
{
    QApplication::setAttribute(Qt::AA_UseHighDpiPixmaps);

    QApplication app(argc, argv);
    app.setApplicationName("Logi Flow GUI");
    app.setApplicationVersion("0.2.0");
    app.setOrganizationName("LogiOptionsLinux");
    app.setQuitOnLastWindowClosed(false); // keep running in tray

    QCommandLineParser parser;
    parser.addHelpOption();
    parser.addVersionOption();
    parser.process(app);

    // GUI is a client to the daemon's control port.
    // The daemon (logi-flow-cli daemon) must be running separately.

    MainWindow window;
    window.show();

    TrayIcon tray(&window);
    tray.show();

    const int rc = app.exec();
    return rc;
}