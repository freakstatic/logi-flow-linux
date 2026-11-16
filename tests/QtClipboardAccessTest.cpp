#include "logi/flow/ui/QtClipboardAccess.hpp"

#include <QClipboard>
#include <QGuiApplication>
#include <QMimeData>

#include <iostream>

int main(int argc, char** argv) {
    // This adapter test must never connect to the user's real desktop clipboard.
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);
    const auto clipboard = logi::flow::ui::qtClipboardAccess();
    if (!clipboard.canApplyRemote || !clipboard.canApplyRemote() || !clipboard.confirmApplication) {
        std::cerr << "Qt clipboard readiness/confirmation adapter missing\n";
        return 1;
    }
    const QString text = QString::fromUtf8("plain text é");
    if (!clipboard.applyText(text) || !clipboard.read() || clipboard.read()->text != text.toUtf8()) {
        std::cerr << "Qt text clipboard adapter failed\n";
        return 1;
    }
    bool confirmed = false;
    clipboard.confirmApplication([&](bool accepted) { confirmed = accepted; });
    if (!confirmed) {
        std::cerr << "Offscreen clipboard confirmation changed its synchronous contract\n";
        return 1;
    }
    const QList<QUrl> urls{QUrl::fromLocalFile("/fixture/one.txt"), QUrl::fromLocalFile("/fixture/two.txt")};
    if (!clipboard.applyFiles(urls) || !clipboard.read() || clipboard.read()->urls != urls ||
        QGuiApplication::clipboard()->mimeData()->data("x-special/gnome-copied-files") !=
            logi::flow::ui::gnomeCopiedFilesClipboardData(urls)) {
        std::cerr << "Qt file clipboard adapter failed\n";
        return 1;
    }
    return 0;
}
