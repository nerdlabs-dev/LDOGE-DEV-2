#ifndef RPCCONSOLE_H
#define RPCCONSOLE_H

#include "guiutil.h"
#include "net.h"

#include <QDialog>
#include <vector>

namespace Ui {
    class RPCConsole;
}
class ClientModel;
class QTableWidget;
class QPushButton;
class QTextBrowser;
class QLabel;
class QWidget;
class QPoint;

/** Local Bitcoin RPC console. */
class RPCConsole: public QDialog
{
    Q_OBJECT

public:
    explicit RPCConsole(QWidget *parent = 0);
    ~RPCConsole();

    void setClientModel(ClientModel *model);

    enum MessageClass {
        MC_ERROR,
        MC_DEBUG,
        CMD_REQUEST,
        CMD_REPLY,
        CMD_ERROR
    };

protected:
    virtual bool eventFilter(QObject* obj, QEvent *event);

private slots:
    void on_lineEdit_returnPressed();
    void on_tabWidget_currentChanged(int index);
    /** open the debug.log from the current datadir */
    void on_openDebugLogfileButton_clicked();
    /** display messagebox with program parameters (same as bitcoin-qt --help) */
    void on_showCLOptionsButton_clicked();
    /** change the time range of the network traffic graph */
    void on_sldGraphRange_valueChanged(int value);
    /** update traffic statistics */
    void updateTrafficStats(quint64 totalBytesIn, quint64 totalBytesOut);
    /** clear traffic graph */
    void on_btnClearTrafficGraph_clicked();
    /** Peers tab: reload the peer list (only while the tab is shown) */
    void refreshPeers();
    /** Peers tab: show the details of the selected peer */
    void showPeerDetails();
    /** Peers tab: right-click menu (Disconnect) */
    void showPeerMenu(const QPoint &pos);
    /** Peers tab: "Try seed nodes" / "Try all known peers" */
    void trySeedNodes();
    void tryAllKnownPeers();
    void updateFindPeersButton();

public slots:
    void clear();
    void message(int category, const QString &message, bool html = false);
    /** Set number of connections shown in the UI */
    void setNumConnections(int count);
    /** Set number of blocks shown in the UI */
    void setNumBlocks(int count);
    /** Go forward or back in history */
    void browseHistory(int offset);
    /** Scroll console view to end */
    void scrollToEnd();
signals:
    // For RPC command executor
    void stopExecutor();
    void cmdRequest(const QString &command);

private:
    static QString FormatBytes(quint64 bytes);
    void setTrafficGraphRange(int mins);

    Ui::RPCConsole *ui;
    ClientModel *clientModel;
    QStringList history;
    int historyPtr;

    // Peers tab (built in code, like FlapX's: a sortable table on top, the
    // selected peer's details underneath, right-click to disconnect)
    QWidget *peersTab;
    QTableWidget *peerTable;
    QPushButton *seedPeersButton;
    QPushButton *allPeersButton;
    QTextBrowser *peerDetails;
    QLabel *peerSummary;
    std::vector<CNodeStats> *peerStats;
    QString selectedPeer;

    void startExecutor();
    void setupPeersTab();
};

#endif // RPCCONSOLE_H
