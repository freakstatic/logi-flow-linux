#include "logi/flow/ui/AddComputerDialog.hpp"

#include "logi/flow/ui/DaemonControlClient.hpp"
#include "logi/flow/ui/FlowWidgets.hpp"

#include <QAbstractSocket>
#include <QComboBox>
#include <QCoreApplication>
#include <QDialog>
#include <QFrame>
#include <QHBoxLayout>
#include <QHostAddress>
#include <QLabel>
#include <QLineEdit>
#include <QPointer>
#include <QPushButton>
#include <QRegularExpression>
#include <QSet>
#include <QTimer>
#include <QVBoxLayout>

namespace logi::flow::ui {

namespace {

bool isUnicastIpv4(const QString& text, QHostAddress* out) {
    QHostAddress address;
    if (!address.setAddress(text) || address.protocol() != QAbstractSocket::IPv4Protocol || address.isNull() ||
        address.isMulticast() || address.isLoopback() || address.toIPv4Address() == 0xffffffffU ||
        address.toIPv4Address() == 0) {
        return false;
    }
    if (out)
        *out = address;
    return true;
}

QString selectedAddressText(QComboBox* choices) {
    const auto index = choices->currentIndex();
    if (index >= 0 && choices->currentText() == choices->itemText(index))
        return choices->itemData(index).toString();
    return choices->currentText().trimmed();
}

}

std::optional<QString> runAddComputerDialog(QWidget* parent, DaemonControlClient* controlClient, quint16 controlPort,
                                            const QString& daemonInstance,
                                            std::function<QString()> currentDaemonInstance) {
    QDialog dialog(parent);
    dialog.setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
    dialog.setObjectName("root");
    dialog.setWindowTitle(QCoreApplication::translate("MainWindow", "Add computer"));
    dialog.setFixedWidth(520);
    dialog.setStyleSheet(mainWindowStyleSheet());

    auto* outerLayout = new QVBoxLayout(&dialog);
    outerLayout->setContentsMargins(0, 0, 0, 0);
    outerLayout->setSpacing(0);

    auto* windowBar = new WindowHeaderBar(&dialog, false);
    auto* windowBarLayout = new QHBoxLayout(windowBar);
    windowBarLayout->setContentsMargins(14, 0, 8, 0);
    windowBarLayout->setSpacing(4);
    auto* leftSpacer = new QWidget(windowBar);
    leftSpacer->setFixedWidth(30);
    auto* windowTitle = new QLabel(QCoreApplication::translate("MainWindow", "Add computer"), windowBar);
    windowTitle->setObjectName("windowBarTitle");
    windowTitle->setAlignment(Qt::AlignCenter);
    auto* closeBtn = new QPushButton(windowBar);
    closeBtn->setObjectName("windowCloseButton");
    closeBtn->setIcon(windowCloseIcon());
    closeBtn->setIconSize(QSize(13, 13));
    closeBtn->setFixedSize(30, 26);
    closeBtn->setCursor(Qt::PointingHandCursor);
    closeBtn->setToolTip(QCoreApplication::translate("MainWindow", "Close"));
    closeBtn->setAccessibleName(QCoreApplication::translate("MainWindow", "Close"));
    QObject::connect(closeBtn, &QPushButton::clicked, &dialog, &QDialog::reject);
    windowBarLayout->addWidget(leftSpacer);
    windowBarLayout->addStretch(1);
    windowBarLayout->addWidget(windowTitle);
    windowBarLayout->addStretch(1);
    windowBarLayout->addWidget(closeBtn);
    outerLayout->addWidget(windowBar);

    auto* content = new QWidget(&dialog);
    auto* layout = new QVBoxLayout(content);
    layout->setContentsMargins(24, 20, 24, 20);
    layout->setSpacing(14);

    auto* heading = new QLabel(QCoreApplication::translate("MainWindow", "Pair a Flow computer"), content);
    heading->setStyleSheet("font-size: 18px; font-weight: 700; color: #f7f8fa;");
    layout->addWidget(heading);

    auto* statusPill = new QLabel(
        QCoreApplication::translate("MainWindow", "●  Searching your local network… Existing pairings are kept."),
        content);
    statusPill->setWordWrap(true);
    statusPill->setStyleSheet(
        "background: #212226; border: 1px solid #30323a; border-radius: 8px; "
        "padding: 10px 12px; color: #a7acb8; font-size: 12px;");
    layout->addWidget(statusPill);

    auto* fieldSection = new QVBoxLayout;
    fieldSection->setSpacing(6);
    auto* fieldLabel = new QLabel(QCoreApplication::translate("MainWindow", "Computer or IPv4 address"), content);
    fieldLabel->setObjectName("fieldLabel");
    fieldSection->addWidget(fieldLabel);

    auto* pickerRow = new QHBoxLayout;
    pickerRow->setSpacing(8);
    auto* choices = new DarkComboBox(content);
    choices->setEditable(true);
    choices->setMinimumHeight(40);
    choices->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    choices->setAccessibleName(QCoreApplication::translate("MainWindow", "Discovered computer or manual IPv4 address"));
    if (auto* edit = choices->lineEdit())
        edit->setPlaceholderText(
            QCoreApplication::translate("MainWindow", "Select discovered computer or enter IPv4 (e.g. 192.168.1.50)"));
    pickerRow->addWidget(choices, 1);

    auto* discover = new QPushButton(QCoreApplication::translate("MainWindow", "Rescan"), content);
    discover->setObjectName("ghostButton");
    discover->setMinimumHeight(40);
    discover->setMinimumWidth(88);
    discover->setCursor(Qt::PointingHandCursor);
    pickerRow->addWidget(discover);
    fieldSection->addLayout(pickerRow);

    auto* validationLabel = new QLabel(content);
    validationLabel->setStyleSheet("color: #f6d465; font-size: 12px;");
    validationLabel->hide();
    fieldSection->addWidget(validationLabel);
    layout->addLayout(fieldSection);

    auto* divider = new QFrame(content);
    divider->setObjectName("settingsDivider");
    divider->setFrameShape(QFrame::HLine);
    layout->addWidget(divider);

    auto* footer = new QHBoxLayout;
    footer->setSpacing(10);
    footer->addStretch(1);

    auto* cancelBtn = new QPushButton(QCoreApplication::translate("MainWindow", "Cancel"), content);
    cancelBtn->setObjectName("ghostButton");
    cancelBtn->setMinimumHeight(38);
    cancelBtn->setMinimumWidth(92);
    cancelBtn->setCursor(Qt::PointingHandCursor);
    footer->addWidget(cancelBtn);

    auto* addBtn = new QPushButton(QCoreApplication::translate("MainWindow", "Add computer"), content);
    addBtn->setObjectName("accentButton");
    addBtn->setMinimumHeight(38);
    addBtn->setMinimumWidth(132);
    addBtn->setCursor(Qt::PointingHandCursor);
    addBtn->setDefault(true);
    addBtn->setEnabled(false);
    footer->addWidget(addBtn);
    layout->addLayout(footer);

    outerLayout->addWidget(content);

    const auto updateValidation = [choices, addBtn, validationLabel] {
        const QString text = selectedAddressText(choices);
        QHostAddress address;
        const bool valid = isUnicastIpv4(text, &address);
        addBtn->setEnabled(valid);
        if (text.isEmpty() || valid) {
            validationLabel->hide();
        } else {
            validationLabel->setText(
                QCoreApplication::translate("MainWindow", "Enter a valid local IPv4 address (e.g. 192.168.1.50)."));
            validationLabel->show();
        }
    };

    QObject::connect(choices, &QComboBox::currentTextChanged, &dialog, updateValidation);
    QObject::connect(choices, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, updateValidation);
    if (auto* edit = choices->lineEdit()) {
        QObject::connect(edit, &QLineEdit::returnPressed, &dialog, [addBtn, &dialog] {
            if (addBtn->isEnabled())
                dialog.accept();
        });
    }
    QObject::connect(cancelBtn, &QPushButton::clicked, &dialog, &QDialog::reject);
    QObject::connect(addBtn, &QPushButton::clicked, &dialog, &QDialog::accept);

    const QPointer<QDialog> guard(&dialog);
    QObject::connect(
        discover, &QPushButton::clicked, &dialog,
        [controlClient, controlPort, guard, choices, discover, statusPill, updateValidation, daemonInstance,
         currentDaemonInstance = std::move(currentDaemonInstance)] {
            discover->setEnabled(false);
            discover->setText(QCoreApplication::translate("MainWindow", "Scanning…"));
            statusPill->setStyleSheet(
                "background: #212226; border: 1px solid #30323a; border-radius: 8px; "
                "padding: 10px 12px; color: #a7acb8; font-size: 12px;");
            statusPill->setText(QCoreApplication::translate(
                "MainWindow", "●  Discovering computers on your local network… Existing pairings are kept."));
            controlClient->send(
                QStringLiteral("scan timeout-ms 1500\n"), controlPort, 4000,
                [guard, choices, discover, statusPill, updateValidation, daemonInstance,
                 currentDaemonInstance](const DaemonControlReply& reply) {
                    if (!guard)
                        return;
                    discover->setEnabled(true);
                    discover->setText(QCoreApplication::translate("MainWindow", "Rescan"));
                    if (!reply.transportSucceeded || !reply.text.startsWith("ok ") ||
                        (currentDaemonInstance && currentDaemonInstance() != daemonInstance)) {
                        statusPill->setStyleSheet(
                            "background: rgba(245, 194, 17, 0.08); border: 1px solid rgba(245, 194, 17, 0.28); "
                            "border-radius: 8px; padding: 10px 12px; color: #f6d465; font-size: 12px;");
                        statusPill->setText(QCoreApplication::translate(
                            "MainWindow", "●  Discovery unavailable. Enter the computer's IPv4 address manually."));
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
                            QCoreApplication::translate("MainWindow", "%1 (%2)").arg(host, address.toString()),
                            address.toString());
                        if (seen.size() >= 64)
                            break;
                    }
                    if (!manual.trimmed().isEmpty())
                        choices->setEditText(manual);
                    if (seen.isEmpty()) {
                        statusPill->setStyleSheet(
                            "background: #212226; border: 1px solid #30323a; border-radius: 8px; "
                            "padding: 10px 12px; color: #a7acb8; font-size: 12px;");
                        statusPill->setText(QCoreApplication::translate(
                            "MainWindow",
                            "●  No Flow computers responded. Make sure Flow is open on the other computer, "
                            "or enter its IPv4 address below."));
                    } else {
                        statusPill->setStyleSheet(
                            "background: rgba(87, 209, 186, 0.10); border: 1px solid rgba(87, 209, 186, 0.34); "
                            "border-radius: 8px; padding: 10px 12px; color: #7ddbc9; font-size: 12px;");
                        statusPill->setText(
                            QCoreApplication::translate("MainWindow",
                                                        "●  Found %1 computer(s). Select one or enter an IPv4 address.")
                                .arg(seen.size()));
                    }
                    updateValidation();
                });
        });

    QTimer::singleShot(0, discover, &QPushButton::click);

    if (dialog.exec() != QDialog::Accepted)
        return std::nullopt;

    QHostAddress address;
    if (!isUnicastIpv4(selectedAddressText(choices), &address))
        return std::nullopt;
    return address.toString();
}

}
