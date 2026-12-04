#include "logi/flow/ui/QtClipboardAccess.hpp"

#include <QClipboard>
#include <QDebug>
#include <QGuiApplication>
#include <QMimeData>
#include <QPointer>
#include <QTimer>
#include <QVariant>

#include <chrono>
#include <memory>
#include <utility>

namespace logi::flow::ui {
namespace {
bool diagnosticsEnabled() {
    return qEnvironmentVariableIntValue("LOGI_FLOW_CLIPBOARD_DIAGNOSTICS") == 1;
}

void traceClipboard(const char* stage, const QClipboard* clipboard) {
    if (!diagnosticsEnabled())
        return;
    const auto ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count();
    // Metadata only. In particular, ownsClipboard() is Qt's local source state,
    // not proof that a compositor accepted a set-selection request.
    qInfo().nospace() << "[monotonicMs=" << ms << "] clipboard adapter stage=" << stage
                      << " platform=" << QGuiApplication::platformName()
                      << " focused=" << (QGuiApplication::applicationState() == Qt::ApplicationActive)
                      << " qtOwns=" << clipboard->ownsClipboard();
}

bool nativeWayland() {
    return QGuiApplication::platformName().startsWith(QStringLiteral("wayland"));
}

struct ApplicationState {
    QPointer<QMimeData> candidate;
    bool blocked = false;
};

bool applicationReady(const ApplicationState& state) {
    return !nativeWayland() || (!state.blocked && QGuiApplication::applicationState() == Qt::ApplicationActive);
}

void confirmApplication(const std::shared_ptr<ApplicationState>& state, std::function<void(bool)> complete) {
    if (!nativeWayland()) {
        complete(true);  // Other Qt backends keep their existing adapter contract.
        return;
    }
    auto* clipboard = QGuiApplication::clipboard();
    const auto candidate = state->candidate;
    if (!applicationReady(*state) || !candidate || !clipboard->ownsClipboard() || clipboard->mimeData() != candidate) {
        complete(false);
        return;
    }
    // Qt's synchronous dataChanged/read-back describes its local cache. Wait
    // for the subsequent selection event (or cancellation), not a timer-based
    // assumption of success. A timeout/focus loss always rejects confirmation.
    auto* context = new QObject(clipboard);
    const QPointer<QObject> guard(context);
    const auto done = std::make_shared<bool>(false);
    auto finish = std::make_shared<std::function<void(bool)>>(
        [state, clipboard, candidate, guard, done, complete = std::move(complete)](bool accepted) {
            if (std::exchange(*done, true))
                return;
            if (!accepted && state->candidate == candidate)
                state->blocked = true;  // A new focus grant, not repeated retries, clears this.
            traceClipboard(accepted ? "selection-confirmed" : "selection-rejected-or-unconfirmed", clipboard);
            if (guard)
                guard->deleteLater();
            complete(accepted);
        });
    QObject::connect(clipboard, &QClipboard::dataChanged, context, [clipboard, candidate, context, finish] {
        // Let the current native event batch update focus/cancellation state.
        QTimer::singleShot(0, context, [clipboard, candidate, finish] {
            (*finish)(QGuiApplication::applicationState() == Qt::ApplicationActive && candidate &&
                      clipboard->ownsClipboard() && clipboard->mimeData() == candidate);
        });
    });
    QObject::connect(qGuiApp, &QGuiApplication::applicationStateChanged, context, [finish](Qt::ApplicationState value) {
        if (value != Qt::ApplicationActive)
            (*finish)(false);
    });
    QTimer::singleShot(1500, context, [finish] { (*finish)(false); });
}
}  // namespace

ClipboardAccess qtClipboardAccess() {
    auto* clipboard = QGuiApplication::clipboard();
    const auto state = std::make_shared<ApplicationState>();
    const auto connection = std::make_shared<QMetaObject::Connection>();
    *connection =
        QObject::connect(qGuiApp, &QGuiApplication::applicationStateChanged, clipboard,
                         [weak = std::weak_ptr<ApplicationState>(state), connection](Qt::ApplicationState value) {
                             if (auto live = weak.lock()) {
                                 if (value == Qt::ApplicationActive)
                                     live->blocked = false;
                             } else {
                                 QObject::disconnect(*connection);
                             }
                         });
    if (diagnosticsEnabled() && !clipboard->property("logiClipboardDiagnostics").toBool()) {
        clipboard->setProperty("logiClipboardDiagnostics", true);
        QObject::connect(clipboard, &QClipboard::dataChanged, clipboard,
                         [clipboard] { traceClipboard("selection-change", clipboard); });
        QObject::connect(qGuiApp, &QGuiApplication::applicationStateChanged, clipboard,
                         [clipboard] { traceClipboard("focus-change", clipboard); });
    }
    return {
        .read = []() -> std::optional<ClipboardSnapshot> {
            const auto* mimeData = QGuiApplication::clipboard()->mimeData();
            if (!mimeData)
                return std::nullopt;
            return ClipboardSnapshot{mimeData->urls(), mimeData->hasText() ? mimeData->text().toUtf8() : QByteArray()};
        },
        .applyText =
            [state](const QString& text) {
                if (!applicationReady(*state))
                    return false;
                auto* clipboard = QGuiApplication::clipboard();
                traceClipboard("text-set-begin", clipboard);
                auto* data = new QMimeData;
                data->setText(text);
                state->candidate = data;
                clipboard->setMimeData(data);
                const bool matches = clipboard->text() == text;
                traceClipboard(matches ? "text-local-check-match" : "text-local-check-mismatch", clipboard);
                if (diagnosticsEnabled())
                    QTimer::singleShot(100, clipboard, [clipboard] { traceClipboard("text-after-events", clipboard); });
                return matches;
            },
        .applyFiles =
            [state](const QList<QUrl>& urls) {
                if (!applicationReady(*state))
                    return false;
                auto* mimeData = new QMimeData;
                mimeData->setUrls(urls);
                mimeData->setData(QStringLiteral("x-special/gnome-copied-files"), gnomeCopiedFilesClipboardData(urls));
                auto* clipboard = QGuiApplication::clipboard();
                traceClipboard("files-set-begin", clipboard);
                state->candidate = mimeData;
                clipboard->setMimeData(mimeData);
                const auto* applied = clipboard->mimeData();
                return applied && applied->urls() == urls;
            },
        .canApplyRemote = [state] { return applicationReady(*state); },
        .confirmApplication =
            [state](std::function<void(bool)> complete) { confirmApplication(state, std::move(complete)); },
    };
}

}  // namespace logi::flow::ui
