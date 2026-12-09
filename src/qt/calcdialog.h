// Copyright (c) 2026 The LiteDoge developers
// Distributed under the MIT/X11 software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.
//
// APR Tracking > Interest Estimate: what an amount of LDOGE can expect to earn
// from staking right now.
#ifndef CALCDIALOG_H
#define CALCDIALOG_H

#include <QDialog>

namespace Ui {
class calcDialog;
}
class WalletModel;

class calcDialog : public QDialog
{
    Q_OBJECT

public:
    explicit calcDialog(QWidget *parent = 0);
    ~calcDialog();

    void setModel(WalletModel *model);

private slots:
    void calculate();
    void useMyWallet();
    void amountEdited();

private:
    Ui::calcDialog *ui;
    WalletModel *model;
    // The amount is this wallet's stake weight while it is staking: that
    // weight is already part of the network weight, so don't add it again
    bool fAmountIsStakingWallet;
};

#endif // CALCDIALOG_H
