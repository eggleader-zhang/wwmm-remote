#include "main_window.h"
#include "dialog_kit.h"
#include "wwmm_theme.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPushButton>
#include <QVBoxLayout>

namespace wwmm {
namespace {
bool darkPalette(const QPalette &palette)
{
    return qGray(palette.color(QPalette::Window).rgb()) < 128;
}
} // 匿名命名空间

MainWindow::MainWindow(LanProbe &probe, QWidget *parent) : QWidget(parent), probe_(probe)
{
    setWindowTitle(tr("WWMM Remote · 局域网连接检测"));
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(16, 14, 16, 14);
    layout->setSpacing(14);
    layout->setSizeConstraint(QLayout::SetMinimumSize);

    // 本机卡片：沿用与统一弹窗一致的圆角表面与按钮层级。
    auto *localCard = new QFrame(this);
    localCard->setObjectName("lanLocalCard");
    localCard->setProperty("dialogPart", "card");
    auto *local = new QVBoxLayout(localCard);
    local->setContentsMargins(16, 14, 16, 14);
    local->setSpacing(8);
    auto *localTitle = UnifiedDialog::makeLabel(localCard, tr("本机"), UnifiedDialog::TextRole::Primary);
    auto localTitleFont = localTitle->font();
    localTitleFont.setPixelSize(13);
    localTitleFont.setWeight(QFont::DemiBold);
    localTitle->setFont(localTitleFont);
    local->addWidget(localTitle);
    local->addWidget(UnifiedDialog::makeDivider(localCard));
    receive_ = UnifiedDialog::makeCheckBox(localCard, tr("允许局域网设备发现和检测本机"));
    receive_->setObjectName(QStringLiteral("receiveToggle"));
    receive_->setChecked(probe.receiving());
    local->addWidget(receive_);
    auto *row = new QHBoxLayout;
    row->setSpacing(8);
    addresses_ = new QComboBox(localCard);
    addresses_->setProperty("dialogInput", true);
    addresses_->setFixedHeight(32);
    addresses_->setAccessibleName(tr("本机接收地址"));
    addresses_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    row->addWidget(addresses_, 1);
    copy_ = UnifiedDialog::makeRoleButton(localCard, tr("复制地址"), UnifiedDialog::ButtonRole::Secondary, 12);
    copy_->setObjectName(QStringLiteral("copyAddress"));
    copy_->setFixedHeight(32);
    row->addWidget(copy_);
    auto *refresh = UnifiedDialog::makeRoleButton(localCard, tr("刷新"), UnifiedDialog::ButtonRole::Ghost, 12);
    refresh->setFixedHeight(32);
    row->addWidget(refresh);
    local->addLayout(row);
    localStatus_ = UnifiedDialog::makeLabel(localCard, {}, UnifiedDialog::TextRole::Secondary);
    localStatus_->setWordWrap(true);
    local->addWidget(localStatus_);
    layout->addWidget(localCard);

    auto *peerCard = new QFrame(this);
    peerCard->setObjectName("lanPeerCard");
    peerCard->setProperty("dialogPart", "card");
    auto *remote = new QVBoxLayout(peerCard);
    remote->setContentsMargins(16, 14, 16, 14);
    remote->setSpacing(8);
    auto *peerTitle = UnifiedDialog::makeLabel(peerCard, tr("检测其他设备"), UnifiedDialog::TextRole::Primary);
    auto peerTitleFont = peerTitle->font();
    peerTitleFont.setPixelSize(13);
    peerTitleFont.setWeight(QFont::DemiBold);
    peerTitle->setFont(peerTitleFont);
    remote->addWidget(peerTitle);
    remote->addWidget(UnifiedDialog::makeDivider(peerCard));
    auto *peerRow = new QHBoxLayout;
    peerRow->setSpacing(8);
    peer_ = UnifiedDialog::makeInput(peerCard);
    peer_->setObjectName(QStringLiteral("peerAddress"));
    peer_->setAccessibleName(tr("对方的局域网地址"));
    peer_->setPlaceholderText(tr("输入或粘贴对方的地址和端口"));
    peer_->setMaxLength(160);
    peerRow->addWidget(peer_, 1);
    check_ = UnifiedDialog::makeRoleButton(peerCard, tr("检测连接"), UnifiedDialog::ButtonRole::Primary, 13);
    check_->setObjectName(QStringLiteral("checkButton"));
    check_->setFixedHeight(34);
    check_->setMinimumWidth(96);
    check_->setEnabled(false);
    peerRow->addWidget(check_);
    remote->addLayout(peerRow);
    status_ = UnifiedDialog::makeLabel(peerCard, tr("在对方电脑上复制本机地址，粘贴到这里。"),
                                       UnifiedDialog::TextRole::Secondary);
    status_->setObjectName(QStringLiteral("status"));
    status_->setWordWrap(true);
    status_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    remote->addWidget(status_);
    layout->addWidget(peerCard);
    layout->addStretch();

    connect(receive_, &QCheckBox::toggled, &probe_, &LanProbe::setReceiving);
    connect(&probe_, &LanProbe::receivingChanged, this, &MainWindow::updateLocalAddresses);
    connect(refresh, &QPushButton::clicked, &probe_, &LanProbe::refresh);
    connect(copy_, &QPushButton::clicked, this, [this] {
        QApplication::clipboard()->setText(addresses_->currentData().toString());
        localStatus_->setText(tr("地址已复制。"));
    });
    connect(&probe_, &LanProbe::endpointsChanged, this, &MainWindow::updateLocalAddresses);
    connect(&probe_, &LanProbe::scopeChanged, this, &MainWindow::updateLocalAddresses);
    connect(&probe_, &LanProbe::received, this, [this](const QHostAddress &peer) {
        localStatus_->setText(tr("已响应来自 %1 的检测。").arg(peer.toString()));
    });
    connect(peer_, &QLineEdit::textChanged, this, [this](const QString &s) {
        check_->setEnabled(probe_.busy() || !s.trimmed().isEmpty());
    });
    connect(peer_, &QLineEdit::returnPressed, check_, &QPushButton::click);
    connect(check_, &QPushButton::clicked, this, [this] {
        if (probe_.busy())
            probe_.cancel();
        else
            probe_.check(peer_->text());
    });
    connect(&probe_, &LanProbe::busyChanged, this, [this](bool busy) {
        peer_->setReadOnly(busy);
        check_->setText(busy ? tr("取消检测") : tr("检测连接"));
        check_->setEnabled(busy || !peer_->text().trimmed().isEmpty());
        if (busy)
            status_->setText(tr("正在等待对方响应…"));
    });
    connect(&probe_, &LanProbe::checkFailed, status_, &QLabel::setText);
    connect(&probe_, &LanProbe::checkSucceeded, this, [this](DesktopOS os, qint64 ms) {
        const auto elapsed = ms == 0 ? tr("不足 1 ms") : tr("%1 ms").arg(ms);
        status_->setText(tr("已收到 %1 的响应。建连及应答用时 %2。").arg(osName(os), elapsed));
    });
    refreshTheme();
    updateLocalAddresses();
    resize(480, sizeHint().height());
    peer_->setFocus();
}

void MainWindow::changeEvent(QEvent *event)
{
    QWidget::changeEvent(event);
    if (darkTheme_.has_value() &&
        (event->type() == QEvent::PaletteChange || event->type() == QEvent::ApplicationPaletteChange))
        refreshTheme();
}

void MainWindow::paintEvent(QPaintEvent *)
{
    QPainter(this).fillRect(rect(), QColor(uiTheme(darkPalette(palette())).window));
}

void MainWindow::refreshTheme()
{
    const bool dark = darkPalette(palette());
    if (darkTheme_ == dark)
        return;
    darkTheme_ = dark;
    // 复用统一弹窗样式表，让卡片、输入框与 4 级按钮在两个平台保持相同观感。
    setStyleSheet(UnifiedDialog::themeStyleSheet(dark));
    update();
}

void MainWindow::updateLocalAddresses()
{
    const auto selected = addresses_->currentText();
    addresses_->clear();
    for (const auto &endpoint : probe_.endpoints()) {
        const auto address = formatEndpoint({endpoint.link.address, endpoint.port});
        addresses_->addItem(tr("%1  (%2)").arg(address, endpoint.link.interfaceName), address);
    }
    const int index = addresses_->findText(selected);
    if (index >= 0)
        addresses_->setCurrentIndex(index);
    const bool available = addresses_->count() > 0;
    addresses_->setEnabled(available);
    copy_->setEnabled(available);
    receive_->setChecked(probe_.receiving());
    if (!probe_.receiving())
        localStatus_->setText(tr("本机已关闭接收，仍可主动检测其他设备。"));
    else if (!probe_.listenIssue().isEmpty())
        localStatus_->setText(probe_.listenIssue());
    else
        localStatus_->setText(tr("在另一台电脑上输入此地址，即可检测到本机。"));
}

} // namespace wwmm
