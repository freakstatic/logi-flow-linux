#include "logi/flow/ui/QtClipboardAccess.hpp"

#include <QClipboard>
#include <QGuiApplication>
#include <QMimeData>

namespace logi::flow::ui {

ClipboardAccess qtClipboardAccess() {
    return {
        .read = []() -> std::optional<ClipboardSnapshot> {
            const auto* mimeData = QGuiApplication::clipboard()->mimeData();
            if (!mimeData)
                return std::nullopt;
            return ClipboardSnapshot{mimeData->urls(), mimeData->hasText() ? mimeData->text().toUtf8() : QByteArray()};
        },
        .applyText = [](const QString& text) {
            auto* clipboard = QGuiApplication::clipboard();
            clipboard->setText(text);
            return clipboard->text() == text;
        },
        .applyFiles = [](const QList<QUrl>& urls) {
            auto* mimeData = new QMimeData;
            mimeData->setUrls(urls);
            mimeData->setData(QStringLiteral("x-special/gnome-copied-files"), gnomeCopiedFilesClipboardData(urls));
            auto* clipboard = QGuiApplication::clipboard();
            clipboard->setMimeData(mimeData);
            const auto* applied = clipboard->mimeData();
            return applied && applied->urls() == urls;
        },
    };
}

}  // namespace logi::flow::ui
