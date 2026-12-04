#include "logi/flow/ui/CliProcessJob.hpp"
#include "logi/flow/ui/DaemonManager.hpp"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEvent>
#include <QEventLoop>
#include <QFile>
#include <QPointer>
#include <QTemporaryDir>
#include <QTimer>

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>

namespace {
namespace ui = logi::flow::ui;

void require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

bool await(const std::function<bool()>& done, int timeoutMs = 5000) {
    QElapsedTimer elapsed;
    elapsed.start();
    while (!done() && elapsed.elapsed() < timeoutMs)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    return done();
}

void settle() {
    QElapsedTimer elapsed;
    elapsed.start();
    require(await([&] { return elapsed.elapsed() >= 30; }), "settle timer failed");
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
}

void writeBytes(int fd, const QByteArray& data) {
    QFile file;
    require(file.open(fd, QIODevice::WriteOnly), "fake child could not open stream");
    qint64 sent = 0;
    while (sent < data.size()) {
        const auto count = file.write(data.constData() + sent, data.size() - sent);
        require(count > 0, "fake child stream write failed");
        sent += count;
    }
    require(file.flush(), "fake child stream flush failed");
}

int fakeCli(QCoreApplication& app) {
    const auto arguments = app.arguments().mid(1);
    const auto mode =
        arguments.first() == "job-test" ? arguments.value(1) : qEnvironmentVariable("LOGI_FLOW_TEST_JOB_MODE");
    const auto markerPath = qEnvironmentVariable("LOGI_FLOW_TEST_JOB_MARKER");
    if (!markerPath.isEmpty()) {
        QFile marker(markerPath);
        require(marker.open(QIODevice::WriteOnly), "fake child marker failed");
        marker.write(arguments.join('\n').toUtf8());
    }
    if (mode == "hold")
        return app.exec();
    if (mode == "fragmented") {
        writeBytes(1, QByteArray("first\0", 6));
        writeBytes(2, "err-one");
        QTimer::singleShot(10, &app, [&] {
            writeBytes(1, "last");
            writeBytes(2, "-two");
            app.quit();
        });
        return app.exec();
    }
    if (mode == "large") {
        writeBytes(1, QByteArray(2 * 1024 * 1024, 'x'));
        writeBytes(2, QByteArray(1024 * 1024, 'y'));
        return 0;
    }
    if (mode == "fail" || mode == "fail-empty" || mode == "crash") {
        writeBytes(1, "partial stdout");
        if (mode != "fail-empty")
            writeBytes(2, "  diagnostic detail \n");
        if (mode == "crash")
            std::raise(SIGKILL);  // No core dump or real CLI involved.
        return 7;
    }
    const auto output = [&] {
        if (mode == "malformed") {
            writeBytes(1, "not-json-or-settings");
        } else if (arguments.first() == "hid-list") {
            writeBytes(
                1, "{\"devices\":[{\"path\":\"/synthetic/keyboard\",\"name\":\"MX Keys\",\"vendorId\":\"046D\"}]}\n");
        } else if (arguments.value(1) == "show") {
            writeBytes(1, "flowDevice.resolved=/synthetic/mouse\nkeyboardDevice.resolved=missing\n");
        } else {
            writeBytes(1, "  ok stdout\n");
            writeBytes(2, " stderr detail \n");
        }
    };
    if (mode == "delayed") {
        QTimer::singleShot(40, &app, [&] {
            output();
            app.quit();
        });
        return app.exec();
    }
    output();
    return 0;
}

struct Environment {
    const QByteArray oldMode = qgetenv("LOGI_FLOW_TEST_JOB_MODE");
    const QByteArray oldMarker = qgetenv("LOGI_FLOW_TEST_JOB_MARKER");
    const bool hadMode = qEnvironmentVariableIsSet("LOGI_FLOW_TEST_JOB_MODE");
    const bool hadMarker = qEnvironmentVariableIsSet("LOGI_FLOW_TEST_JOB_MARKER");
    QTemporaryDir directory{QStringLiteral("/tmp/opencode/flow-cli-job-test-XXXXXX")};

    Environment() {
        require(directory.isValid(), "test temporary directory failed");
        qputenv("LOGI_FLOW_TEST_JOB_MODE", "ok");
        qunsetenv("LOGI_FLOW_TEST_JOB_MARKER");
    }
    ~Environment() {
        if (hadMode)
            qputenv("LOGI_FLOW_TEST_JOB_MODE", oldMode);
        else
            qunsetenv("LOGI_FLOW_TEST_JOB_MODE");
        if (hadMarker)
            qputenv("LOGI_FLOW_TEST_JOB_MARKER", oldMarker);
        else
            qunsetenv("LOGI_FLOW_TEST_JOB_MARKER");
    }
    void mode(const char* value) { qputenv("LOGI_FLOW_TEST_JOB_MODE", value); }
    QString markArguments() {
        const auto path = directory.filePath("arguments");
        qputenv("LOGI_FLOW_TEST_JOB_MARKER", path.toUtf8());
        return path;
    }
    QString invalidExecutable() {
        const auto path = directory.filePath("invalid-cli");
        QFile file(path);
        require(file.open(QIODevice::WriteOnly), "invalid executable creation failed");
        file.write("#!/nonexistent/flow-test-interpreter\n");
        file.close();
        require(file.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner),
                "executable permissions failed");
        return path;
    }
};

QString readFile(const QString& path) {
    QFile file(path);
    require(file.open(QIODevice::ReadOnly), "fake child marker missing");
    return QString::fromUtf8(file.readAll());
}

void captureAndOutcomes() {
    for (const auto* mode : {"fragmented", "large", "fail", "crash", "missing"}) {
        QObject owner;
        int completions = 0;
        std::optional<ui::CliProcessResult> result;
        QPointer<ui::CliProcessJob> job = new ui::CliProcessJob(&owner, [&](ui::CliProcessResult value) {
            ++completions;
            result = std::move(value);
        });
        const bool missing = QByteArray(mode) == "missing";
        job->start(missing ? QStringLiteral("/nonexistent/flow-test-cli") : QCoreApplication::applicationFilePath(),
                   {"job-test", mode});
        require(await([&] { return completions == 1; }), "CLI process job did not complete");
        const QByteArray name(mode);
        if (missing) {
            require(result->outcome == ui::CliProcessOutcome::FailedToStart && !result->succeeded(),
                    "failed start became an exit");
        } else if (name == "fragmented") {
            require(result->succeeded() && result->standardOutput == QByteArray("first\0last", 10) &&
                        result->standardError == "err-one-two",
                    "fragmented/binary/final output capture changed");
        } else if (name == "large") {
            require(result->succeeded() && result->standardOutput == QByteArray(2 * 1024 * 1024, 'x') &&
                        result->standardError == QByteArray(1024 * 1024, 'y'),
                    "capture introduced a cap or lost a stream");
        } else {
            require(!result->succeeded() && result->outcome == ui::CliProcessOutcome::Exited &&
                        result->standardOutput == "partial stdout" &&
                        result->standardError == "  diagnostic detail \n" &&
                        (name == "crash" ? result->exitStatus == QProcess::CrashExit
                                         : result->exitStatus == QProcess::NormalExit && result->exitCode == 7),
                    "nonzero/crashed exit classification or tail bytes changed");
        }
        settle();
        require(completions == 1 && job.isNull(), "job completed twice or was not deleted later");
    }
}

void helperOwnerTeardown() {
    auto owner = std::make_unique<QObject>();
    int completions = 0;
    QPointer<ui::CliProcessJob> job = new ui::CliProcessJob(owner.get(), [&](ui::CliProcessResult) { ++completions; });
    bool started = false;
    QObject::connect(job, &QProcess::started, owner.get(), [&] { started = true; });
    job->start(QCoreApplication::applicationFilePath(), {"job-test", "hold"});
    require(await([&] { return started; }), "held fake child did not start");
    const auto pid = job->processId();
    owner.reset();
    require(job.isNull() && ::kill(static_cast<pid_t>(pid), 0) == -1 && errno == ESRCH,
            "owner destruction leaked the process job or child process");
    settle();
    require(completions == 0, "destroyed helper delivered a late callback");
}

struct Observations {
    int hid = 0, settings = 0, devices = 0, errors = 0;
    QString error, mouse, keyboard, action, kind, path, output;
    bool success = false;
    QVector<ui::DaemonManager::HidDevice> hidDevices;

    void bind(ui::DaemonManager& manager) {
        auto* context = QCoreApplication::instance();
        QObject::connect(&manager, &ui::DaemonManager::hidDevicesEnumerated, context, [&](const auto& value) {
            ++hid;
            hidDevices = value;
        });
        QObject::connect(&manager, &ui::DaemonManager::configuredDevicesEnumerated, context,
                         [&](const QString& a, const QString& b) {
                             ++settings;
                             mouse = a;
                             keyboard = b;
                         });
        QObject::connect(&manager, &ui::DaemonManager::deviceCommandFinished, context,
                         [&](const QString& a, const QString& k, const QString& p, bool ok, const QString& text) {
                             ++devices;
                             action = a;
                             kind = k;
                             path = p;
                             success = ok;
                             output = text;
                         });
        QObject::connect(&manager, &ui::DaemonManager::errorOccurred, context, [&](const QString& text) {
            ++errors;
            error = text;
        });
    }
};

void managerSuccessAndArguments() {
    Environment env;
    const auto marker = env.markArguments();
    Observations seen;
    ui::DaemonManager manager;
    manager.setCliBinaryPath(QCoreApplication::applicationFilePath());
    manager.setControlPort(61234);
    seen.bind(manager);
    manager.enumerateHidDevices();
    require(await([&] { return seen.hid == 1; }) && seen.errors == 0 && seen.hidDevices.size() == 1 &&
                seen.hidDevices[0].path == "/synthetic/keyboard" && seen.hidDevices[0].isKeyboard &&
                seen.hidDevices[0].isLogitech && !seen.hidDevices[0].isMouse &&
                readFile(marker) == "hid-list\n--json\n--timeout-ms\n250",
            "HID arguments or decoding changed");
    manager.queryConfiguredDevices();
    require(await([&] { return seen.settings == 1; }) && seen.mouse == "/synthetic/mouse" && seen.keyboard.isEmpty() &&
                readFile(marker) == "device\nshow",
            "settings arguments or missing mapping changed");
    manager.addDevice("keyboard", "/synthetic/path with spaces");
    require(await([&] { return seen.devices == 1; }) && seen.success && seen.action == "add" &&
                seen.kind == "keyboard" && seen.path == "/synthetic/path with spaces" &&
                seen.output == "ok stdout\n stderr detail" &&
                readFile(marker) ==
                    "device\nadd\n--kind\nkeyboard\n--control-port\n61234\n--path\n/synthetic/path with spaces",
            "add-device arguments, stream concatenation or result signal changed");
    manager.removeDevice("keyboard");
    require(await([&] { return seen.devices == 2; }) && seen.success && seen.action == "remove" &&
                seen.path.isEmpty() && readFile(marker) == "device\nremove\n--kind\nkeyboard\n--control-port\n61234",
            "remove-device arguments changed");
    settle();
    require(seen.errors == 0 && seen.hid == 1 && seen.settings == 1 && seen.devices == 2,
            "success signalled more than once");
}

void managerFailures() {
    Environment env;
    for (const auto* mode : {"fail", "fail-empty", "crash", "malformed", "failed-start", "preflight"}) {
        env.mode(mode);
        Observations seen;
        ui::DaemonManager manager;
        manager.setCliBinaryPath(QByteArray(mode) == "failed-start" ? env.invalidExecutable()
                                 : QByteArray(mode) == "preflight"  ? env.directory.filePath("missing-cli")
                                                                    : QCoreApplication::applicationFilePath());
        seen.bind(manager);
        const QByteArray name(mode);
        manager.enumerateHidDevices();
        require(await([&] { return seen.errors == 1; }), "HID failure did not signal");
        if (name == "malformed")
            require(seen.error.startsWith("Could not parse HID device list: "), "malformed HID diagnostic changed");
        else
            require(seen.error == (name == "preflight"      ? "Could not find an executable logi-flow-cli binary"
                                   : name == "failed-start" ? "Could not start HID device enumeration"
                                   : name == "fail-empty"   ? "HID device enumeration failed"
                                                            : "diagnostic detail"),
                    "HID failure message changed");
        manager.queryConfiguredDevices();
        if (name == "malformed") {
            require(await([&] { return seen.settings == 1; }) && seen.mouse.isEmpty() && seen.keyboard.isEmpty(),
                    "unrecognized settings output no longer maps to empty selections");
        } else {
            require(await([&] { return seen.errors == 2; }) &&
                        seen.error == (name == "preflight"      ? "Could not find an executable logi-flow-cli binary"
                                       : name == "failed-start" ? "Could not start CLI device settings query"
                                       : name == "fail-empty"   ? "Could not read CLI device settings"
                                                                : "diagnostic detail"),
                    "settings failure classification or message changed");
        }
        manager.addDevice("keyboard", "/synthetic/path");
        require(await([&] { return seen.devices == 1; }) && seen.success == (name == "malformed") &&
                    seen.output == (name == "preflight"      ? "Could not find an executable logi-flow-cli binary"
                                    : name == "failed-start" ? "Could not start logi-flow-cli device command"
                                    : name == "malformed"    ? "not-json-or-settings"
                                    : name == "fail-empty"   ? "partial stdout"
                                                             : "partial stdout  diagnostic detail"),
                "device failure signal or concatenated output changed");
        settle();
        require(seen.hid == 0 && seen.devices == 1 && seen.errors == (name == "malformed" ? 1 : 2),
                "failed-start/crash/finish signalled twice");
    }
}

void managerConcurrencyAndReentrancy() {
    Environment env;
    env.mode("delayed");
    Observations seen;
    ui::DaemonManager manager;
    manager.setCliBinaryPath(QCoreApplication::applicationFilePath());
    seen.bind(manager);
    manager.enumerateHidDevices();
    manager.enumerateHidDevices();  // Duplicate enumeration is ignored.
    manager.queryConfiguredDevices();
    manager.queryConfiguredDevices();  // But different categories may overlap.
    manager.addDevice("keyboard", "/synthetic/path");
    manager.removeDevice("keyboard");
    require(seen.devices == 1 && !seen.success && seen.output == "Another device command is still running",
            "busy device command behavior changed");
    require(await([&] { return seen.hid == 1 && seen.settings == 1 && seen.devices == 2; }) && seen.success &&
                seen.errors == 0,
            "independent jobs blocked each other or a busy request replaced active work");
    env.mode("ok");
    int replacements = 0;
    QObject::connect(&manager, &ui::DaemonManager::hidDevicesEnumerated, &manager, [&](const auto&) {
        if (++replacements == 1)
            manager.enumerateHidDevices();
    });
    manager.enumerateHidDevices();
    require(await([&] { return replacements == 2; }) && seen.hid == 3, "completion retained a stale busy pointer");
    settle();
    require(seen.hid == 3, "old job completion cleared or duplicated a replacement");
}

void managerTeardownAndSignalDeletion() {
    Environment env;
    env.mode("hold");
    Observations seen;
    auto manager = std::make_unique<ui::DaemonManager>();
    manager->setCliBinaryPath(QCoreApplication::applicationFilePath());
    seen.bind(*manager);
    manager->enumerateHidDevices();
    manager->queryConfiguredDevices();
    manager->addDevice("keyboard", "/synthetic/path");
    require(await([&] {
                const auto children = manager->findChildren<QProcess*>();
                return children.size() == 3 && std::all_of(children.begin(), children.end(), [](const auto* p) {
                           return p->state() == QProcess::Running;
                       });
            }),
            "held manager jobs did not start");
    QList<qint64> pids;
    for (const auto* process : manager->findChildren<QProcess*>())
        pids.push_back(process->processId());
    manager.reset();
    // Preserve existing manager teardown: explicit kill/wait delivers failures
    // while the manager is still alive; no further callbacks follow destruction.
    require(seen.errors == 2 && seen.devices == 1 && !seen.success, "manager shutdown completion behavior changed");
    for (const auto pid : pids)
        require(::kill(static_cast<pid_t>(pid), 0) == -1 && errno == ESRCH,
                "manager teardown left a child process running");
    settle();
    require(seen.errors == 2 && seen.devices == 1, "manager delivered a callback after destruction");

    env.mode("ok");
    QObject parent;
    QPointer<ui::DaemonManager> deleting = new ui::DaemonManager(&parent);
    deleting->setCliBinaryPath(QCoreApplication::applicationFilePath());
    QObject::connect(deleting, &ui::DaemonManager::hidDevicesEnumerated, QCoreApplication::instance(),
                     [&](const auto&) { delete deleting.data(); });
    deleting->enumerateHidDevices();
    require(await([&] { return deleting.isNull(); }), "completion could not delete the manager");
    settle();
}
void timeoutEnforcement() {
    QObject owner;
    int calls = 0;
    std::optional<ui::CliProcessResult> result;
    auto* job = new ui::CliProcessJob(
        &owner,
        [&](ui::CliProcessResult r) {
            ++calls;
            result = std::move(r);
        },
        100);
    job->start(QCoreApplication::applicationFilePath(), {"job-test", "hold"});
    require(await([&] { return result.has_value(); }, 2000), "timed-out CLI job did not complete");
    require(calls == 1, "timed-out CLI job completed more than once");
    require(result->outcome == ui::CliProcessOutcome::TimedOut, "expected TimedOut outcome");
    require(!result->succeeded(), "timed-out job must not report success");
    settle();
    require(calls == 1, "timed-out CLI job emitted a duplicate completion");
}
}  // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    try {
        if (app.arguments().value(1) == "job-test" || app.arguments().value(1) == "hid-list" ||
            app.arguments().value(1) == "device")
            return fakeCli(app);
        captureAndOutcomes();
        timeoutEnforcement();
        helperOwnerTeardown();
        managerSuccessAndArguments();
        managerFailures();
        managerConcurrencyAndReentrancy();
        managerTeardownAndSignalDeletion();
    } catch (const std::exception& error) {
        std::cerr << "CLI process job test failed: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
