#pragma once

#include "logi/flow/ui/ClipboardController.hpp"

#include <QObject>

#include <memory>

namespace logi::flow::ui {
class PortalClipboardPrivate;

// A separate, explicitly consented clipboard-only RemoteDesktop session.
// Never shares the InputCapture session or requests input/screen capabilities.
class PortalClipboard final : public QObject {
    Q_OBJECT
public:
    explicit PortalClipboard(QObject* parent = nullptr);
    ~PortalClipboard() override;
    static bool compiledIn();
    ClipboardAccess access();
    void start();
    void stop();
    bool requested() const;
    bool approvalPending() const;
    QString status() const;

signals:
    void localChanged();
    void statusChanged();

private:
    std::unique_ptr<PortalClipboardPrivate> _private;
};
}  // namespace logi::flow::ui
