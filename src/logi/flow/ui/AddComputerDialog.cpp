// SPDX-License-Identifier: GPL-2.0-or-later

#include "logi/flow/ui/AddComputerDialog.hpp"

#include "logi/flow/ui/DaemonControlClient.hpp"

#include <QAbstractSocket>
#include <QComboBox>
#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QHostAddress>
#include <QLabel>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <QRegularExpression>
#include <QSet>
#include <QVBoxLayout>

namespace logi::flow::ui {

namespace {

bool isUnicastIpv4(const QString& text, QHostAddress* out) {
    QHostAddress address;
    if (!address.setAddress(text) || address.protocol() != QAbstractSocket::IPv4Protocol || address.isNull() ||
        address.isMulticast() || address.isLoopback() || address.toIPv4Address() == 0xffffffffu ||
        address.toIPv4Address() == 0) {
        return false;
    }
    if (out)
        *out = address;
    return true;
}

}  // namespace

std::optional<QString> runAddComputerDialog(QWidget* parent, DaemonControlClient* controlClient, quint16 controlPort,
                                            const QString& daemonInstance,
                                            std::function<QString()> currentDaemonInstance) {
    QDialog dialog(parent);
    dialog.setWindowTitle(QCoreApplication::translate("MainWindow", "Add computer"));
    auto* layout = new QVBoxLayout(&dialog);
    auto* hint = new QLabel(QCoreApplication::translate(
        "MainWindow", "Discover a computer running Flow, or enter its IPv4 address. Existing pairings are kept."));
    hint->setWordWrap(true);
    layout->addWidget(hint);

    auto* choices = new QComboBox(&dialog);
    choices->setEditable(true);
    choices->setMinimumWidth(380);
    choices->setAccessibleName(QCoreApplication::translate("MainWindow", "Discovered computer or manual IPv4 address"));
    layout->addWidget(choices);

    auto* discover = new QPushButton(QCoreApplication::translate("MainWindow", "Discover computers"), &dialog);
    layout->addWidget(discover);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Ok)->setText(QCoreApplication::translate("MainWindow", "Add computer"));
    layout->addWidget(buttons);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    const QPointer<QDialog> guard(&dialog);
    QObject::connect(
        discover, &QPushButton::clicked, &dialog,
        [controlClient, controlPort, guard, choices, discover, hint, daemonInstance,
         currentDaemonInstance = std::move(currentDaemonInstance)] {
            discover->setEnabled(false);
            hint->setText(QCoreApplication::translate(
                "MainWindow", "Discovering… No pairing is changed until you choose Add computer."));
            controlClient->send(
                QStringLiteral("scan timeout-ms 1500\n"), controlPort, 4000,
                [guard, choices, discover, hint, daemonInstance, currentDaemonInstance](DaemonControlReply reply) {
                    if (!guard)
                        return;
                    discover->setEnabled(true);
                    if (!reply.transportSucceeded || !reply.text.startsWith("ok ") ||
                        (currentDaemonInstance && currentDaemonInstance() != daemonInstance)) {
                        hint->setText(QCoreApplication::translate(
                            "MainWindow", "Discovery unavailable. You may enter a unicast IPv4 address."));
                        return;
                    }
                    const auto manual = choices->currentText();
                    choices->clear();
                    static const QRegularExpression row(QStringLiteral("^([0-9.]+):[0-9]+\\s+host=([^\\r\\n]*)"));
                    QSet<QString> seen;
                    for (const auto& line : reply.text.split('\n')) {
                        const auto match = row.match(line.left(1024));
                        const QHostAddress address(match.captured(1));
                        if (!match.hasMatch() || address.protocol() != QAbstractSocket::IPv4Protocol ||
                            seen.contains(address.toString()))
                            continue;
                        seen.insert(address.toString());
                        const auto host = match.captured(2).section(QStringLiteral(" flowChannel="), 0, 0);
                        choices->addItem(
                            QCoreApplication::translate("MainWindow", "%1 @ %2").arg(host, address.toString()),
                            address.toString());
                        if (seen.size() >= 64)
                            break;
                    }
                    if (!manual.trimmed().isEmpty())
                        choices->setEditText(manual);
                    hint->setText(QCoreApplication::translate(
                        "MainWindow", "Choose a discovered computer or enter its IPv4 address."));
                });
        });

    if (dialog.exec() != QDialog::Accepted)
        return std::nullopt;

    const auto index = choices->currentIndex();
    const auto text = index >= 0 && choices->currentText() == choices->itemText(index)
                          ? choices->itemData(index).toString()
                          : choices->currentText().trimmed();
    QHostAddress address;
    if (!isUnicastIpv4(text, &address)) {
        QMessageBox::warning(parent, QCoreApplication::translate("MainWindow", "Invalid address"),
                             QCoreApplication::translate("MainWindow", "Enter a unicast IPv4 address."));
        return std::nullopt;
    }
    return address.toString();
}

}  // namespace logi::flow::ui
