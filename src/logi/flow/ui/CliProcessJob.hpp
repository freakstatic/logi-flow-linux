#pragma once

#include <QByteArray>
#include <QProcess>

#include <functional>

namespace logi::flow::ui {

enum class CliProcessOutcome {
    Exited,
    FailedToStart,
    TimedOut
};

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
// bytes and reports failed start, timeout, or exit exactly once. Command-specific
// validation, decoding and signals belong to the caller. Long-running owned
// daemons must not use this capture adapter.
// Allocate as a QObject child, assign the owner's active pointer, then start once.
class CliProcessJob final : public QProcess {
public:
    using Completion = std::function<void(CliProcessResult)>;
    static constexpr int kMaxCaptureBytes = 8 * 1024 * 1024;

    CliProcessJob(QObject* parent, Completion completion, int timeoutMs = 0);
    ~CliProcessJob() override;

private:
    void appendCapped(QByteArray& target, QByteArray chunk) const;
    void complete(CliProcessOutcome outcome, int exitCode, QProcess::ExitStatus exitStatus);

    Completion _completion;
    QByteArray _standard_output;
    QByteArray _standard_error;
    bool _completed = false;
};

}  // namespace logi::flow::ui
