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

}
