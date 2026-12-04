#include "logi/flow/ui/CliProcessJob.hpp"

#include <QTimer>

#include <algorithm>
#include <utility>

namespace logi::flow::ui {

CliProcessJob::CliProcessJob(QObject* parent, Completion completion, int timeoutMs)
    : QProcess(parent), _completion(std::move(completion)) {
    connect(this, &QProcess::readyReadStandardOutput, this,
            [this] { appendCapped(_standard_output, readAllStandardOutput()); });
    connect(this, &QProcess::readyReadStandardError, this,
            [this] { appendCapped(_standard_error, readAllStandardError()); });
    connect(this, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this,
            [this](int code, QProcess::ExitStatus status) { complete(CliProcessOutcome::Exited, code, status); });
    connect(this, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        // Crashed is followed by finished; only FailedToStart completes here.
        if (error == QProcess::FailedToStart)
            complete(CliProcessOutcome::FailedToStart, 0, QProcess::NormalExit);
    });
    if (timeoutMs > 0) {
        auto* timer = new QTimer(this);
        timer->setSingleShot(true);
        connect(timer, &QTimer::timeout, this, [this] {
            if (_completed)
                return;
            if (state() != QProcess::NotRunning)
                kill();
            complete(CliProcessOutcome::TimedOut, 0, QProcess::CrashExit);
        });
        connect(this, &QProcess::started, timer, [timer, timeoutMs] { timer->start(timeoutMs); });
    }
}

CliProcessJob::~CliProcessJob() {
    // QProcess's base destructor may kill/wait and emit signals. Disconnect
    // self-handlers before these derived buffers/callbacks are destroyed.
    disconnect(this, nullptr, this, nullptr);
    if (state() != QProcess::NotRunning) {
        kill();
        waitForFinished(1000);
    }
}

void CliProcessJob::appendCapped(QByteArray& target, QByteArray chunk) const {
    if (chunk.isEmpty() || target.size() >= kMaxCaptureBytes)
        return;
    const int remaining = kMaxCaptureBytes - target.size();
    if (chunk.size() > remaining)
        chunk.truncate(remaining);
    target += chunk;
}

void CliProcessJob::complete(CliProcessOutcome outcome, int exitCode, QProcess::ExitStatus exitStatus) {
    if (_completed)
        return;
    _completed = true;
    appendCapped(_standard_output, readAllStandardOutput());
    appendCapped(_standard_error, readAllStandardError());
    CliProcessResult result{outcome, exitCode, exitStatus, std::move(_standard_output), std::move(_standard_error)};
    auto completion = std::move(_completion);
    deleteLater();
    // The callback may start a replacement job or destroy the owner (and us).
    // Do not access members after invoking it.
    if (completion)
        completion(std::move(result));
}

}  // namespace logi::flow::ui
