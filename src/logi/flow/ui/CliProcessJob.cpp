#include "logi/flow/ui/CliProcessJob.hpp"

#include <utility>

namespace logi::flow::ui {

CliProcessJob::CliProcessJob(QObject* parent, Completion completion)
    : QProcess(parent), completion_(std::move(completion)) {
    connect(this, &QProcess::readyReadStandardOutput, this, [this] {
        standardOutput_ += readAllStandardOutput();
    });
    connect(this, &QProcess::readyReadStandardError, this, [this] {
        standardError_ += readAllStandardError();
    });
    connect(this, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this,
            [this](int code, QProcess::ExitStatus status) {
                complete(CliProcessOutcome::Exited, code, status);
            });
    connect(this, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        // Crashed is followed by finished; only FailedToStart completes here.
        if (error == QProcess::FailedToStart)
            complete(CliProcessOutcome::FailedToStart, 0, QProcess::NormalExit);
    });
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

void CliProcessJob::complete(CliProcessOutcome outcome, int exitCode, QProcess::ExitStatus exitStatus) {
    if (completed_)
        return;
    completed_ = true;
    standardOutput_ += readAllStandardOutput();
    standardError_ += readAllStandardError();
    CliProcessResult result{outcome, exitCode, exitStatus, std::move(standardOutput_), std::move(standardError_)};
    auto completion = std::move(completion_);
    deleteLater();
    // The callback may start a replacement job or destroy the owner (and us).
    // Do not access members after invoking it.
    if (completion)
        completion(std::move(result));
}

}  // namespace logi::flow::ui
