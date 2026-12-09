// Copyright (c) 2026 The LiteDoge developers
// Distributed under the MIT/X11 software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include "calcdialog.h"
#include "ui_calcdialog.h"

#include "walletmodel.h"
#include "optionsmodel.h"
#include "bitcoinunits.h"

#include "main.h"
#include "net.h"
#include "init.h"
#include "wallet.h"
#include "rpcserver.h"   // GetPoSKernelPS

#include <algorithm>
#include <QDialogButtonBox>
#include <QPushButton>

// LiteDoge pays a fixed reward per proof-of-stake block (GetProofOfStakeSubsidy),
// not interest on coin age. So what an amount earns is its share of all the
// coins staking on the network (the network stake weight, as getstakinginfo
// shows it), times the blocks found per day, times that reward:
//
//   stakes a day = blocks a day x amount / network weight
//   earned a day = stakes a day x reward per block
//
// It is an average: stakes come at random, and the network weight moves.
// Coins count once they are 8 hours old (nStakeMinAge).

// "3.2 days" / "5.0 hours" for a time given in days
static QString FormatDays(double dDays)
{
    if (dDays >= 1)
        return QObject::tr("%1 days").arg(QString::number(dDays, 'f', 1));
    return QObject::tr("%1 hours").arg(QString::number(dDays * 24, 'f', 1));
}

calcDialog::calcDialog(QWidget *parent) :
    QDialog(parent),
    ui(new Ui::calcDialog),
    model(0),
    fAmountIsStakingWallet(false)
{
    ui->setupUi(this);

    // Enter calculates; only clicking Close (or Esc) closes the window
    connect(ui->buttonCalculate, SIGNAL(clicked()), this, SLOT(calculate()));
    connect(ui->buttonMyWallet, SIGNAL(clicked()), this, SLOT(useMyWallet()));
    connect(ui->amountEdit, SIGNAL(returnPressed()), this, SLOT(calculate()));
    connect(ui->amountEdit, SIGNAL(textEdited(QString)), this, SLOT(amountEdited()));
    QPushButton *btnClose = ui->buttonBox->button(QDialogButtonBox::Close);
    if (btnClose)
    {
        btnClose->setAutoDefault(false);
        btnClose->setDefault(false);
    }
    ui->buttonCalculate->setDefault(true);
    ui->amountEdit->setFocus();
}

calcDialog::~calcDialog()
{
    delete ui;
}

void calcDialog::setModel(WalletModel *model)
{
    this->model = model;
    ui->buttonMyWallet->setEnabled(model != 0);
}

// Fill in the coins this wallet is staking with now (its stake weight)
void calcDialog::useMyWallet()
{
    if (!pwalletMain)
        return;
    uint64_t nWeight = 0;
    {
        TRY_LOCK(cs_main, lockMain);
        if (!lockMain)
        {
            ui->result->setText(tr("The wallet is busy, try again in a moment."));
            return;
        }
        TRY_LOCK(pwalletMain->cs_wallet, lockWallet);
        if (!lockWallet)
        {
            ui->result->setText(tr("The wallet is busy, try again in a moment."));
            return;
        }
        nWeight = pwalletMain->GetStakeWeight();
    }
    ui->amountEdit->setText(QString::number((double)nWeight / COIN, 'f', 0));
    fAmountIsStakingWallet = (nWeight > 0 && nLastCoinStakeSearchInterval > 0);
    calculate();
}

void calcDialog::amountEdited()
{
    fAmountIsStakingWallet = false;
}

void calcDialog::calculate()
{
    int unit = (model && model->getOptionsModel()) ? model->getOptionsModel()->getDisplayUnit() : BitcoinUnits::BTC;

    bool fOk = false;
    double dAmount = ui->amountEdit->text().trimmed().remove(',').toDouble(&fOk);
    if (!fOk || dAmount <= 0 || dAmount > 1e15)
    {
        ui->yearlyAPR->setText("-");
        ui->result->setText(tr("Enter an amount of LDOGE"));
        return;
    }

    // The network weight walks back over recent blocks: needs cs_main. Never
    // make the window wait for it.
    double dNetWeight = 0;
    int nHeight = -1;
    {
        TRY_LOCK(cs_main, lockMain);
        if (!lockMain || !pindexBest)
        {
            ui->result->setText(tr("The wallet is busy, try again in a moment."));
            return;
        }
        dNetWeight = GetPoSKernelPS();
        nHeight = pindexBest->nHeight;
    }
    // While syncing our own height is old: the reward step comes from the
    // height our peers agree on, if that is higher
    nHeight = std::max(nHeight, GetBestPeerHeight());
    if (dNetWeight <= 0)
    {
        ui->yearlyAPR->setText("-");
        ui->result->setText(tr("The network stake weight isn't known yet (wait for the wallet to sync)."));
        return;
    }

    double dReward = (double)GetProofOfStakeSubsidy(nHeight) / COIN;
    double dBlocksPerDay = 86400.0 / GetTargetSpacing(nHeight);
    double dAmountSat = dAmount * COIN;
    // A new amount joins the network weight; a wallet that is staking now is
    // already counted in it
    double dShare = fAmountIsStakingWallet ? std::min(1.0, dAmountSat / dNetWeight)
                                           : dAmountSat / (dNetWeight + dAmountSat);
    double dStakesPerDay = dBlocksPerDay * dShare;
    double dDaily = dStakesPerDay * dReward;
    double dRate = dDaily * 365.2425 / dAmount * 100.0;          // percent per year

    ui->yearlyAPR->setText(QString::number(dRate, 'f', 2) + " %");

    QString strWait;
    if (dStakesPerDay >= 1)
        strWait = tr("about %1 stakes a day").arg(QString::number(dStakesPerDay, 'f', 1));
    else
        strWait = tr("one stake about every %1").arg(FormatDays(1.0 / dStakesPerDay));

    ui->result->setText(
        tr("Earns about %1 a day, %2 a month and %3 a year (%4).")
            .arg(BitcoinUnits::formatWithUnit(unit, (qint64)(dDaily * COIN)))
            .arg(BitcoinUnits::formatWithUnit(unit, (qint64)(dDaily * 30.44 * COIN)))
            .arg(BitcoinUnits::formatWithUnit(unit, (qint64)(dDaily * 365.2425 * COIN)))
            .arg(strWait) + "<br><br>" +
        tr("Reward per stake: %1 at block %2. Network stake weight: %3 LDOGE. Coins stake once they are 8 hours old; stakes come at random, so this is an average.")
            .arg(BitcoinUnits::formatWithUnit(unit, GetProofOfStakeSubsidy(nHeight)))
            .arg(nHeight)
            .arg(QString::number(dNetWeight / COIN, 'f', 0)));
}
