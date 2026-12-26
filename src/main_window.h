#pragma once

#include "lan_probe.h"
#include <QWidget>
#include <optional>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;

namespace wwmm {

class MainWindow final : public QWidget {
    Q_OBJECT
public:
    explicit MainWindow(LanProbe &probe, QWidget *parent = nullptr);

protected:
    void changeEvent(QEvent *event) override;
    void paintEvent(QPaintEvent *event) override;

private:
    void refreshTheme();
    void updateLocalAddresses();
    std::optional<bool> darkTheme_;
    LanProbe &probe_;
    QCheckBox *receive_;
    QComboBox *addresses_;
    QPushButton *copy_;
    QLabel *localStatus_;
    QLineEdit *peer_;
    QPushButton *check_;
    QLabel *status_;
};

} // namespace wwmm
