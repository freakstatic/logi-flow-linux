#pragma once

#include <QByteArray>
#include <QProcess>

#include <functional>

namespace logi::flow::ui {

enum class CliProcessOutcome { Exited, FailedToStart };

struct CliProcessResult {
    CliProcessOutcome outcome = CliProcessOutcome::Exited;
    int exitCode = 0;
    QProcess::ExitStatus exitStatus = QProcess::NormalExit;
    QByteArray standardOutput;
    QByteArray standardError;

    [[nodiscard]] bool succeeded() const {
        return outcome == CliProcessOutcome::Exited && exitStatus == QProcess::NormalExit && exitCode == 0;
    }
};

// One short-lived CLI invocation. Keeps stdout/stderr separate, drains final
// bytes and reports either failed start or exit exactly once. Command-specific
// validation, decoding and signals belong to the caller. No caps/timeouts are
// introduced here; long-running owned daemons must not use this capture adapter.
// Allocate as a QObject child, assign the owner's active pointer, then start once.
class CliProcessJob final : public QProcess {
public:
    using Completion = std::function<void(CliProcessResult)>;

    CliProcessJob(QObject* parent, Completion completion);
    ~CliProcessJob() override;

private:
    void complete(CliProcessOutcome outcome, int exitCode, QProcess::ExitStatus exitStatus);

    Completion completion_;
    QByteArray standardOutput_;
    QByteArray standardError_;
    bool completed_ = false;
};

}  // namespace logi::flow::ui
