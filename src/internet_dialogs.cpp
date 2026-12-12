#include "internet_dialogs.h"
#include "dialog_kit.h"
#include "internet_access.h"
#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QClipboard>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QProgressBar>
#include <QPushButton>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QStyleHints>
#include <QUrl>

namespace wwmm {
namespace {
using Dialog = UnifiedDialog;
using Role = Dialog::ButtonRole;
using Text = Dialog::TextRole;
bool dark(const QWidget *w)
{
    const auto scheme = QGuiApplication::styleHints()->colorScheme();
    return scheme == Qt::ColorScheme::Unknown ? qGray(w->palette().window().color().rgb()) < 128
                                               : scheme == Qt::ColorScheme::Dark;
}
class InternetSwitch final : public QCheckBox {
public:
    InternetSwitch(QWidget *parent, const QString &title, const char *name) : QCheckBox(title, parent)
    {
        setObjectName(QString::fromLatin1(name));
        setAccessibleName(title);
        setFixedHeight(26);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        setCursor(Qt::PointingHandCursor);
    }
    bool hitButton(const QPoint &p) const override { return rect().contains(p); }
    void paintEvent(QPaintEvent *) override
    {
        const auto night = dark(this);
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        auto font = this->font();
        font.setPixelSize(12);
        p.setFont(font);
        p.setPen(QColor(night ? "#E8EDF5" : "#263247"));
        p.drawText(rect().adjusted(0, 0, -40, 0), Qt::AlignLeft | Qt::AlignVCenter, text());
        const QRectF track(width() - 33, 5, 32, 16);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(isChecked() ? (night ? "#346AC4" : "#245DB7") : (night ? "#505E71" : "#A5B2C6")));
        p.drawRoundedRect(track, 8, 8);
        p.setBrush(QColor(night ? "#EDF3FC" : "#FFFFFF"));
        p.drawEllipse(track.left() + (isChecked() ? 18 : 2), 7, 12, 12);
        if (hasFocus()) {
            p.setBrush(Qt::NoBrush);
            p.setPen(palette().highlight().color());
            p.drawRoundedRect(rect().adjusted(0, 0, -1, -1), 5, 5);
        }
    }
};
QWidget *choices(Dialog *d, const QStringList &labels, const QString &name, int initial,
                 std::function<void(int)> choose)
{
    auto *frame = new QFrame(d);
    frame->setObjectName(name);
    frame->setFixedHeight(34);
    auto *layout = new QHBoxLayout(frame);
    layout->setContentsMargins(3, 3, 3, 3);
    layout->setSpacing(2);
    auto *group = new QButtonGroup(frame);
    for (int i = 0; i < labels.size(); ++i) {
        auto *b = new QPushButton(labels[i], frame);
        b->setObjectName(name + QString::number(i));
        b->setAutoDefault(false);
        b->setCheckable(true);
        b->setFixedHeight(28);
        b->setChecked(initial == i);
        group->addButton(b, i);
        layout->addWidget(b, 1);
    }
    QObject::connect(group, &QButtonGroup::idClicked, d, std::move(choose));
    auto theme = [frame, name] {
        const bool night = dark(frame);
        frame->setStyleSheet(QStringLiteral(
            "QFrame#%1{background:%2;border-radius:8px}"
            "QPushButton{background:transparent;border:1px solid transparent;border-radius:6px;color:%3;font-size:12px}"
            "QPushButton:checked{background:%4;color:%5;font-weight:600;border-color:%6}"
            "QPushButton:focus{border-color:%5}")
            .arg(name, night ? "#343B48" : "#E2E6ED", night ? "#9AA6B8" : "#4C596B",
                 night ? "#282D36" : "#FFFFFF", night ? "#8DB8FF" : "#245DB7", night ? "#454D5C" : "#D9DFE7"));
    };
    QObject::connect(d, &Dialog::themeChanged, frame, theme);
    theme();
    return frame;
}
QLabel *note(QVBoxLayout *layout, const QString &text, Text tone = Text::Secondary)
{
    auto *v = Dialog::makeLabel(layout->parentWidget(), text, tone);
    v->setWordWrap(true);
    layout->addWidget(v);
    return v;
}
QLineEdit *field(QVBoxLayout *layout, const QString &label, const char *name)
{
    auto *title = note(layout, label, Text::Primary);
    auto *input = Dialog::makeInput(layout->parentWidget());
    input->setObjectName(QString::fromLatin1(name));
    input->setAccessibleName(label);
    title->setBuddy(input);
    layout->addWidget(input);
    return input;
}
QLabel *idRow(QVBoxLayout *layout, const QString &title)
{
    auto *row = new QHBoxLayout;
    auto *w = layout->parentWidget();
    auto *label = Dialog::makeLabel(w);
    Dialog::setMonospaceFont(*label);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    auto *copy = Dialog::makeInlineButton(w, QObject::tr("复制 ID"));
    row->addWidget(Dialog::makeLabel(w, title, Text::Secondary));
    row->addStretch();
    row->addWidget(label);
    row->addStretch();
    row->addWidget(copy);
    layout->addLayout(row);
    QObject::connect(copy, &QPushButton::clicked, label, [label] {
        QApplication::clipboard()->setText(InternetAccess::digits(label->text()));
    });
    return label;
}
QVBoxLayout *page(QStackedWidget *stack)
{
    auto *w = new QWidget(stack);
    auto *v = new QVBoxLayout(w);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(8);
    stack->addWidget(w);
    return v;
}

class SettingsDialog final : public Dialog {
public:
    SettingsDialog(QWidget *owner, InternetAccess &a)
        : Dialog(owner, Width::Standard, tr("公网访问")), access_(a)
    {
        setObjectName("internetSettingsDialog");
        // 同一窗口在引导、接入和已登记三种不同高度间切换，避免外层布局保留上页尺寸。
        layout()->setSizeConstraint(QLayout::SetNoConstraint);
        setAttribute(Qt::WA_DeleteOnClose);
        auto *card = addCard({}, 0);
        stack_ = new QStackedWidget(this);
        card->addWidget(stack_);
        auto *off = page(stack_);
        const auto padding = QMargins(16, 14, 16, 14);
        off->setContentsMargins(padding);
        auto *enable = new InternetSwitch(this, tr("启用公网访问"), "internetEnable");
        off->addWidget(enable);
        note(off, tr("关闭时不会向公网服务注册设备，仍可使用局域网和虚拟组网。"));
        off->addStretch();
        auto *setup = page(stack_);
        setup->setContentsMargins(padding);
        setup->setSpacing(6);
        address_ = field(setup, tr("服务器地址"), "internetServer");
        address_->setPlaceholderText("https://remote.example.com");
        address_->setText(a.server());
        code_ = field(setup, tr("一次性接入码"), "internetEnrollment");
        code_->setEchoMode(QLineEdit::Password);
        code_->setMaxLength(64);
        setupNote_ = note(setup, tr("接入码由管理员提供，每台设备使用一个。接入后仍需与对方配对。"));
        setup->addStretch();
        auto *online = page(stack_);
        online->setContentsMargins(padding);
        online->setSpacing(10);
        id_ = idRow(online, tr("本机设备 ID"));
        online->addWidget(makeDivider(this));
        auto *receive = new InternetSwitch(this, tr("允许通过公网连接本机"), "internetReceive");
        receive->setChecked(a.receiving());
        online->addWidget(receive);
        receiveNote_ = note(online, {});
        online->addWidget(choices(this, {tr("优先直连"), tr("仅用中继")}, "internetRoute", a.relayOnly(),
            [this](int i) { access_.setPolicy(access_.receiving(), i == 1); }));
        routeNote_ = note(online, {});
        online->addStretch();
        auto *disable = addFooterButton(tr("关闭公网访问"), Role::Subtle, Side::Left);
        disable->setObjectName("internetDisable");
        auto *cancel = addFooterButton(tr("取消"), Role::Secondary);
        auto *ok = addFooterButton(tr("完成"), Role::Primary);
        ok->setObjectName("internetApply");
        auto update = [this, enable, receive, disable, ok, cancel] {
            const bool setup = editing_;
            const bool registered = access_.enabled() && !setup;
            const QSignalBlocker b(enable), c(receive);
            enable->setChecked(false);
            receive->setChecked(access_.receiving());
            if (registered) {
                auto *route = findChild<QPushButton *>(access_.relayOnly() ? "internetRoute1" : "internetRoute0");
                route->setChecked(true);
                setHeader(Icon::None, tr("公网访问"), QUrl(access_.server()).authority(),
                          access_.online() ? tr("公网在线") : access_.starting() ? tr("正在连接") : tr("连接失败"));
                auto *badge = findChild<QLabel *>("dialogHeaderBadge");
                setBadge(*badge, badge->text(), access_.online() ? Tone::Success : Tone::Warning);
                id_->setText(InternetAccess::formatId(access_.id()));
                receiveNote_->setText(access_.receiving() ? tr("每次连接都需要你在本机确认。")
                                                         : tr("目前只能连接其他设备，对方无法通过公网访问本机。"));
                routeNote_->setText(access_.relayOnly() ? tr("公网会话始终走中继，不向对方发送直连地址。")
                                                       : tr("优先尝试 P2P 直连，无法直连时自动使用加密中继。"));
            } else if (setup) {
                setHeader(Icon::None, tr("接入自建服务器"), tr("两台设备需要使用同一台服务器。"),
                          failed_ ? tr("连接失败") : QString());
                if (failed_)
                    setBadge(*findChild<QLabel *>("dialogHeaderBadge"), tr("连接失败"), Tone::Error);
            } else {
                setHeader(Icon::None, tr("公网访问"), tr("通过自建服务器连接不在同一网络的设备。"));
            }
            stack_->setCurrentIndex(registered ? 2 : setup ? 1 : 0);
            setFixedHeight(registered ? 370 : setup ? 362 : 260);
            disable->setVisible(registered);
            cancel->setVisible(setup);
            ok->setText(registered ? tr("完成") : !setup ? tr("关闭") : access_.starting() ? tr("正在连接")
                        : failed_ ? tr("重新连接") : tr("启用并连接"));
            ok->setEnabled(!setup || !access_.starting());
            code_->setEnabled(!access_.starting());
            address_->setEnabled(!access_.starting());
        };
        connect(enable, &QCheckBox::clicked, this, [this, update] {
            editing_ = true;
            failed_ = false;
            update();
            address_->setFocus();
        });
        connect(receive, &QCheckBox::clicked, this, [this, update](bool checked) {
            access_.setPolicy(checked, access_.relayOnly());
            update();
        });
        connect(disable, &QPushButton::clicked, this, [this] { access_.disable(); });
        connect(ok, &QPushButton::clicked, this, [this] {
            if (!editing_)
                return accept();
            const auto token = code_->text();
            code_->clear();
            access_.enroll(address_->text(), token);
        });
        connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
        connect(&a, &InternetAccess::changed, this, [this, update] {
            if (access_.online())
                editing_ = false;
            update();
        });
        connect(&a, &InternetAccess::notice, this, [this, update](const QString &text) {
            if (editing_) {
                failed_ = true;
                setupNote_->setText(text);
                update();
            }
        });
        connect(this, &QDialog::finished, &a, [this] {
            if (editing_ && access_.starting())
                access_.disable();
        });
        update();
    }
private:
    InternetAccess &access_;
    QStackedWidget *stack_;
    QLineEdit *address_, *code_;
    QLabel *id_, *setupNote_, *receiveNote_, *routeNote_;
    bool editing_ = false, failed_ = false;
};

class PairDialog final : public Dialog {
public:
    PairDialog(QWidget *owner, InternetAccess &a) : Dialog(owner, Width::Standard, tr("公网配对")), access_(a)
    {
        setObjectName("internetPairDialog");
        setAttribute(Qt::WA_DeleteOnClose);
        replaceHeader(choices(this, {tr("连接对方"), tr("让对方连接")}, "internetPairTab", 0, [this](int index) {
            if (giving_ != bool(index)) {
                giving_ = index;
                offered_ = false;
                access_.cancelPair();
                code_->clear();
                updatePage();
            }
        }));
        auto *card = addCard({}, 0);
        stack_ = new QStackedWidget(this);
        card->addWidget(stack_);
        stack_->setFixedHeight(231);
        auto *join = page(stack_);
        join->setContentsMargins(16, 14, 16, 14);
        join->setSpacing(6);
        id_ = field(join, tr("对方设备 ID"), "internetTarget");
        code_ = field(join, tr("8 位配对码"), "internetPairCode");
        for (auto *box : {id_, code_}) {
            setMonospaceFont(*box);
            box->setInputMethodHints(Qt::ImhDigitsOnly);
            box->setMaxLength(24);
        }
        joinNote_ = note(join, tr("请向对方索取临时配对码。配对成功后，仍需对方确认每次连接。"));
        join->addStretch();
        auto *give = page(stack_);
        give->setContentsMargins(16, 14, 16, 14);
        idRow(give, tr("本机设备 ID"))->setText(InternetAccess::formatId(a.id()));
        give->addWidget(makeDivider(this));
        auto *row = new QHBoxLayout;
        offeredCode_ = makeLabel(this);
        offeredCode_->setObjectName("internetOfferedCode");
        setMonospaceFont(*offeredCode_);
        auto font = offeredCode_->font();
        font.setPixelSize(24);
        font.setWeight(QFont::DemiBold);
        offeredCode_->setFont(font);
        row->addWidget(offeredCode_);
        row->addStretch();
        copy_ = makeInlineButton(this, tr("复制配对码"));
        row->addWidget(copy_);
        give->addLayout(row);
        details_ = note(give, {});
        progress_ = new QProgressBar(this);
        progress_->setRange(0, 120);
        progress_->setTextVisible(false);
        progress_->setFixedHeight(6);
        give->addWidget(progress_);
        publicHint_ = note(give, {});
        give->addStretch();
        auto *locked = page(stack_);
        locked->setContentsMargins(16, 14, 16, 14);
        auto *why = note(locked, tr("尚未开启公网接收"), Text::Primary);
        auto heading = why->font();
        heading.setWeight(QFont::DemiBold);
        heading.setPixelSize(14);
        why->setFont(heading);
        note(locked, tr("要让对方与你配对，请先到公网访问设置中开启「允许通过公网连接本机」，然后生成临时配对码。"));
        note(locked, tr("开启后，每次查看或控制仍需要你在本机确认。"));
        locked->addStretch();
        cancel_ = addFooterButton(tr("取消"), Role::Secondary);
        action_ = addFooterButton(tr("配对"), Role::Primary);
        action_->setObjectName("internetPairApply");
        connect(copy_, &QPushButton::clicked, this, [this] {
            if (access_.secondsLeft())
                QApplication::clipboard()->setText(access_.code());
        });
        connect(cancel_, &QPushButton::clicked, this, [this] {
            if (giving_ && access_.secondsLeft()) {
                offered_ = false;
                access_.cancelPair();
                updatePage();
            } else {
                reject();
            }
        });
        connect(action_, &QPushButton::clicked, this, [this] {
            if (!giving_) {
                access_.pair(id_->text(), code_->text());
            } else if (!access_.receiving()) {
                reject();
                openInternetSettings(parentWidget(), access_);
            } else {
                offered_ = true;
                access_.offer();
                updatePage();
            }
        });
        connect(&a, &InternetAccess::changed, this, &PairDialog::updatePage);
        connect(&a, &InternetAccess::pairFinished, this, [this](bool ok, const QString &msg) {
            if (ok)
                return accept();
            joinNote_->setText(msg);
            code_->clear();
            if (!giving_)
                code_->setFocus();
            updatePage();
        });
        connect(this, &QDialog::finished, this, [this] {
            // 离线关窗时取消配对也会发出 changed，先解除订阅，避免再次关闭本窗口。
            access_.disconnect(this);
            access_.cancelPair();
        });
        for (auto *box : {id_, code_})
            connect(box, &QLineEdit::textChanged, this, &PairDialog::updatePage);
        auto *timer = new QTimer(this);
        connect(timer, &QTimer::timeout, this, &PairDialog::updatePage);
        timer->start(1000);
        updatePage();
        id_->setFocus();
    }
private:
    void updatePage()
    {
        if (!access_.online())
            return reject();
        const auto valid = access_.secondsLeft() > 0;
        const auto disabled = !access_.receiving();
        stack_->setCurrentIndex(!giving_ ? 0 : disabled ? 2 : 1);
        const auto code = access_.code();
        offeredCode_->setText(valid ? code.left(4) + u' ' + code.mid(4) : QString());
        offeredCode_->setVisible(valid);
        progress_->setVisible(valid);
        copy_->setVisible(valid);
        progress_->setValue(access_.secondsLeft());
        details_->setText(valid ? tr("剩余 %1 秒　·　可尝试 %2 次").arg(access_.secondsLeft()).arg(access_.attemptsLeft())
                  : offered_ ? tr("配对码已失效。请生成新的配对码。") : tr("生成临时配对码"));
        publicHint_->setText(valid ? tr("仅与信任的人分享配对码。对方配对成功或你停止配对后，配对码立即失效。")
                             : tr("配对码有效期为 120 秒，最多可尝试 5 次。请将本机设备 ID 和临时配对码告诉对方。"));
        action_->setText(!giving_ ? (access_.pairing() ? tr("正在验证") : tr("配对")) :
                         disabled ? tr("前往设置") : valid ? tr("换一个码") : offered_ ? tr("生成新码") : tr("生成配对码"));
        cancel_->setText(!giving_ || disabled ? tr("取消") : valid ? tr("停止配对") : tr("关闭"));
        const auto target = InternetAccess::digits(id_->text());
        action_->setEnabled(!access_.pairing() && (giving_ ||
            (!InternetAccess::formatId(target).isEmpty() && validPairCode(InternetAccess::digits(code_->text())))));
    }
    InternetAccess &access_;
    QStackedWidget *stack_;
    QLineEdit *id_, *code_;
    QLabel *joinNote_, *offeredCode_, *publicHint_, *details_;
    QPushButton *action_, *cancel_, *copy_;
    QProgressBar *progress_;
    bool giving_ = false, offered_ = false;
};
} // namespace

QString networkBadgeStyle(bool dark, NetworkTone tone, bool button)
{
    const char *bg, *fg;
    switch (tone) {
    case NetworkTone::Online:
        bg = dark ? "#30463E" : "#DFEEE6"; fg = dark ? "#B9E7D0" : "#285840"; break;
    case NetworkTone::Pending:
        bg = dark ? "#473620" : "#FDF0DD"; fg = dark ? "#FFAF62" : "#995200"; break;
    case NetworkTone::Failed:
        bg = dark ? "#472C35" : "#FBE8EB"; fg = dark ? "#FFB6BD" : "#AC3540"; break;
    default:
        bg = dark ? "#263B59" : "#E3EEFC"; fg = dark ? "#8DB8FF" : "#245DB7"; break;
    }
    return QStringLiteral("background:%1; color:%2; border-radius:%3px; padding:0 8px; font-size:%4px; font-weight:500;")
        .arg(QLatin1StringView(bg), QLatin1StringView(fg)).arg(button ? 6 : 10).arg(button ? 12 : 11);
}

void openInternetSettings(QWidget *owner, InternetAccess &access)
{
    auto *d = new SettingsDialog(owner, access);
    d->open();
}
void openInternetPairing(QWidget *owner, InternetAccess &access)
{
    if (access.online())
        (new PairDialog(owner, access))->open();
    else
        openInternetSettings(owner, access);
}
void showInternetWaiting(QWidget *owner, DesktopSession &session)
{
    auto *d = new Dialog(owner, Dialog::Width::Standard, QObject::tr("连接到 %1").arg(session.peerName()));
    d->setAttribute(Qt::WA_DeleteOnClose);
    d->setObjectName("internetWaiting");
    d->setHeader(Dialog::Icon::None, session.interactive() ? QObject::tr("等待对方允许控制") : QObject::tr("等待对方允许查看"),
                 QObject::tr("已验证设备身份，正在等待对方确认本次请求。"),
                 session.route().route == ConnectionRoute::Direct ? QObject::tr("P2P 直连") : QObject::tr("加密中继"));
    auto *card = d->addCard();
    auto *row = new QHBoxLayout;
    auto *name = Dialog::makeLabel(d);
    name->setText(name->fontMetrics().elidedText(session.peerName(), Qt::ElideRight, 175));
    name->setToolTip(session.peerName());
    row->addWidget(name);
    row->addStretch();
    auto *id = Dialog::makeLabel(d, InternetAccess::formatId(session.route().peerId), Text::Secondary);
    Dialog::setMonospaceFont(*id);
    row->addWidget(id);
    card->addLayout(row);
    card->addWidget(Dialog::makeDivider(d));
    note(card, QObject::tr("对方有 45 秒确认。等待期间不会传输桌面画面或键鼠输入。"));
    auto *cancel = d->addFooterButton(QObject::tr("取消请求"), Role::Secondary);
    QObject::connect(cancel, &QPushButton::clicked, d, &QDialog::reject);
    QObject::connect(d, &QDialog::rejected, &session, [&session, sid = session.route().sessionId] {
        if (session.state() == DesktopSession::Waiting && session.route().sessionId == sid)
            session.stop();
    });
    QObject::connect(&session, &DesktopSession::changed, d, [d, &session] {
        if (session.state() != DesktopSession::Waiting)
            d->accept();
    });
    d->open();
}
} // namespace wwmm
