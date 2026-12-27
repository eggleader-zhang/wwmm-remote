#pragma once
#include <QCheckBox>
#include <QDialog>
#include <QFrame>
#include <QMargins>
#include <QPushButton>
#include <optional>

class QLabel;
class QLineEdit;
class QTextEdit;
class QHBoxLayout;
class QVBoxLayout;
class QButtonGroup;

namespace wwmm {
class DialogHeaderIcon;
class DialogProgressBar;

// 整行可点击的 L3 Ghost 导航行：左侧标题、右侧摘要值与箭头，静态透明。
class NavRowButton final : public QPushButton {
    Q_OBJECT
public:
    enum class ValueTone { Secondary, Accent, Muted, Primary };

    explicit NavRowButton(QWidget *parent = nullptr, const QString &title = {});
    QLabel *valueLabel() const { return value_; }
    void setValueText(const QString &text);
    void setValueTone(ValueTone tone);
    void setChevronVisible(bool visible);

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

protected:
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void changeEvent(QEvent *event) override;
    bool event(QEvent *event) override;

private:
    void updateValueColor();
    void layoutValue();

    QLabel *value_ = nullptr;
    ValueTone tone_ = ValueTone::Secondary;
    bool chevronVisible_ = true;
};

// 统一圆角轨道的分段控制器，供视图切换、访问模式与连接策略共同使用。
class SegmentedControl final : public QFrame {
    Q_OBJECT
public:
    explicit SegmentedControl(QWidget *parent = nullptr);
    QPushButton *addSegment(const QString &text, const QString &objectName, int id,
                            const QString &accessibleName = {});
    QPushButton *button(int id) const;
    int currentId() const;
    void setCurrentId(int id);

signals:
    void currentChanged(int id);

private:
    QHBoxLayout *layout_ = nullptr;
    QButtonGroup *group_ = nullptr;
};

// 统一浅/深主题开关，保留 QCheckBox 的点击与 toggled 语义。
class ToggleSwitch : public QCheckBox {
    Q_OBJECT
public:
    explicit ToggleSwitch(QWidget *parent = nullptr, const QString &title = {},
                          const QString &name = {});

protected:
    bool hitButton(const QPoint &pos) const override;
    void paintEvent(QPaintEvent *event) override;
};

// 统一标题区、内容卡片和底栏，窗口沿用 Qt 的原生装饰与焦点行为。
class UnifiedDialog : public QDialog {
    Q_OBJECT
public:
    // 宽度依次对应 Penpot 的紧凑、标准和宽型弹窗。
    enum class Width { Compact = 400, Standard = 440, Wide = 480 };
    enum class Icon { None, App, Download, Info, Success, Warning, Error };
    enum class Tone { Info, Success, Warning, Error };
    enum class ButtonRole { Primary, Secondary, Ghost, Subtle, Danger, DangerSoft };
    enum class Side { Left, Right };
    enum class TextRole { Primary, Secondary, Accent, Muted };

    UnifiedDialog(QWidget *parent, Width width, const QString &windowTitle);
    void setHeader(Icon icon, const QString &title, const QString &subtitle = {},
                   const QString &badge = {}, int appIconSize = 40);
    Icon headerIcon() const;
    // 卡片返回其内容布局，底栏按钮按两侧分组插入。
    QVBoxLayout *addCard(const QMargins &padding = QMargins(16, 14, 16, 14), int spacing = 8);
    QPushButton *addFooterButton(const QString &text, ButtonRole role, Side side = Side::Right);
    // 在卡片下方、底部留白之前插入说明文字，沿用弹窗的间距与底边距。
    QLabel *addBodyNote(const QString &text, TextRole role = TextRole::Muted,
                        Qt::Alignment alignment = Qt::AlignCenter);

    static QLabel *makeLabel(QWidget *parent, const QString &text = {}, TextRole role = TextRole::Primary);
    static QLabel *makeBadge(QWidget *parent, const QString &text = {}, Tone tone = Tone::Info);
    static void setBadge(QLabel &badge, const QString &text, Tone tone);
    static QLineEdit *makeInput(QWidget *parent);
    static QCheckBox *makeCheckBox(QWidget *parent, const QString &text);
    static QPushButton *makeInlineButton(QWidget *parent, const QString &text);
    // 复用统一的 L1/L2/L3/L4 按钮、令牌样式表与分段控件。
    static QPushButton *makeRoleButton(QWidget *parent, const QString &text, ButtonRole role, int pixels = 12);
    static void setButtonRole(QPushButton &button, ButtonRole role);
    static QString themeStyleSheet(bool dark);
    static QFrame *makeDivider(QWidget *parent);
    static void setMonospaceFont(QWidget &widget);

signals:
    // 客户区令牌更新后，通知自绘控件用新主题重绘。
    void themeChanged();

protected:
    bool event(QEvent *event) override;
    void setHeaderTitle(const QString &title);
    void replaceHeader(QWidget *widget);

private:
    void refreshTheme();

    DialogHeaderIcon *icon_ = nullptr;
    QWidget *client_;
    QLabel *title_, *subtitle_, *badge_;
    QVBoxLayout *body_;
    QHBoxLayout *footerLeft_, *footerRight_;
    std::optional<bool> dark_;
};

// 提示和确认共用纯文本卡片，长详情可在卡片内滚动。
class MessageDialog final : public UnifiedDialog {
    Q_OBJECT
public:
    MessageDialog(QWidget *parent, const QString &title, const QString &text, Icon icon = Icon::Info,
                  Width width = Width::Compact, const QString &subtitle = {}, const QString &badge = {});
    QString text() const;
    void useMonospaceText();
    QPushButton *addAcceptButton(const QString &text);
    QPushButton *addCancelButton(const QString &text);

    static void information(QWidget *parent, const QString &title, const QString &text);
    static void warning(QWidget *parent, const QString &title, const QString &text);
    static bool question(QWidget *parent, const QString &title, const QString &text);

private:
    void sizeMessage();

    QTextEdit *message_;
};

// 更新进度使用固定的 400 × 226 客户区，并区分用户取消与流程结束。
class ProgressDialog final : public UnifiedDialog {
    Q_OBJECT
public:
    ProgressDialog(QWidget *parent, const QString &version);
    // 总大小未知时省略百分比，以不确定态显示传输进度。
    void setDownloadProgress(const QString &detail, std::optional<int> percent = {});
    int value() const;
    int maximum() const;
    QString detailText() const;
    QString statusText() const;

public slots:
    void reject() override;

signals:
    void canceled();

protected:
    void closeEvent(QCloseEvent *event) override;

private:
    QLabel *status_, *percent_, *detail_;
    DialogProgressBar *bar_;
};
} // wwmm 命名空间
