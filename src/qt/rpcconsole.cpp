#include "rpcconsole.h"
#include "ui_rpcconsole.h"

#include "clientmodel.h"
#include "guiutil.h"

#include "main.h"
#include "util.h"

#include "rpcserver.h"
#include "rpcclient.h"
#include "net.h"

#include <QTime>
#include <QThread>
#include <QKeyEvent>
#include <QUrl>
#include <QScrollBar>
#include <QTimer>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTextBrowser>
#include <QHeaderView>
#include <QSplitter>
#include <QVBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QAction>
#include <QPushButton>
#include <QHBoxLayout>

#include <openssl/crypto.h>
#include <db_cxx.h>
#include <boost/version.hpp>
#ifdef USE_QRCODE
#include <qrencode.h>
#endif

#ifdef USE_UPNP
#include <miniupnpc/miniupnpc.h>
#endif


// TODO: add a scrollback limit, as there is currently none
// TODO: make it possible to filter out categories (esp debug messages when implemented)
// TODO: receive errors and debug messages through ClientModel

const int CONSOLE_HISTORY = 50;
const QSize ICON_SIZE(24, 24);

const int INITIAL_TRAFFIC_GRAPH_MINS = 30;

// Peers tab refresh interval (only while the tab is shown)
static const int PEER_REFRESH_MS = 2000;

enum PeerColumn { PC_ADDRESS, PC_DIRECTION, PC_VERSION, PC_HEIGHT, PC_PING, PC_SENT, PC_RECV, PC_COUNT };

/** Table cell that sorts by a number stored in Qt::UserRole when there is one,
 * so "1.2 MB" sorts after "900 KB" */
class PeerItem : public QTableWidgetItem
{
public:
    explicit PeerItem(const QString &text) : QTableWidgetItem(text) {}
    PeerItem(const QString &text, double sortKey) : QTableWidgetItem(text) { setData(Qt::UserRole, sortKey); }
    bool operator<(const QTableWidgetItem &other) const
    {
        QVariant a = data(Qt::UserRole), b = other.data(Qt::UserRole);
        if (a.isValid() && b.isValid())
            return a.toDouble() < b.toDouble();
        return QTableWidgetItem::operator<(other);
    }
};

static QString MutedColor()
{
    return QApplication::palette().color(QPalette::Disabled, QPalette::Text).name();
}

const struct {
    const char *url;
    const char *source;
} ICON_MAPPING[] = {
    {"cmd-request", ":/icons/tx_input"},
    {"cmd-reply", ":/icons/tx_output"},
    {"cmd-error", ":/icons/tx_output"},
    {"misc", ":/icons/tx_inout"},
    {NULL, NULL}
};

/* Object for executing console RPC commands in a separate thread.
*/
class RPCExecutor : public QObject
{
    Q_OBJECT

public slots:
    void start();
    void request(const QString &command);

signals:
    void reply(int category, const QString &command);
};

#include "rpcconsole.moc"

void RPCExecutor::start()
{
   // Nothing to do
}

/**
 * Split shell command line into a list of arguments. Aims to emulate \c bash and friends.
 *
 * - Arguments are delimited with whitespace
 * - Extra whitespace at the beginning and end and between arguments will be ignored
 * - Text can be "double" or 'single' quoted
 * - The backslash \c \ is used as escape character
 *   - Outside quotes, any character can be escaped
 *   - Within double quotes, only escape \c " and backslashes before a \c " or another backslash
 *   - Within single quotes, no escaping is possible and no special interpretation takes place
 *
 * @param[out]   args        Parsed arguments will be appended to this list
 * @param[in]    strCommand  Command line to split
 */
bool parseCommandLine(std::vector<std::string> &args, const std::string &strCommand)
{
    enum CmdParseState
    {
        STATE_EATING_SPACES,
        STATE_ARGUMENT,
        STATE_SINGLEQUOTED,
        STATE_DOUBLEQUOTED,
        STATE_ESCAPE_OUTER,
        STATE_ESCAPE_DOUBLEQUOTED
    } state = STATE_EATING_SPACES;
    std::string curarg;
    foreach(char ch, strCommand)
    {
        switch(state)
        {
        case STATE_ARGUMENT: // In or after argument
        case STATE_EATING_SPACES: // Handle runs of whitespace
            switch(ch)
            {
            case '"': state = STATE_DOUBLEQUOTED; break;
            case '\'': state = STATE_SINGLEQUOTED; break;
            case '\\': state = STATE_ESCAPE_OUTER; break;
            case ' ': case '\n': case '\t':
                if(state == STATE_ARGUMENT) // Space ends argument
                {
                    args.push_back(curarg);
                    curarg.clear();
                }
                state = STATE_EATING_SPACES;
                break;
            default: curarg += ch; state = STATE_ARGUMENT;
            }
            break;
        case STATE_SINGLEQUOTED: // Single-quoted string
            switch(ch)
            {
            case '\'': state = STATE_ARGUMENT; break;
            default: curarg += ch;
            }
            break;
        case STATE_DOUBLEQUOTED: // Double-quoted string
            switch(ch)
            {
            case '"': state = STATE_ARGUMENT; break;
            case '\\': state = STATE_ESCAPE_DOUBLEQUOTED; break;
            default: curarg += ch;
            }
            break;
        case STATE_ESCAPE_OUTER: // '\' outside quotes
            curarg += ch; state = STATE_ARGUMENT;
            break;
        case STATE_ESCAPE_DOUBLEQUOTED: // '\' in double-quoted text
            if(ch != '"' && ch != '\\') curarg += '\\'; // keep '\' for everything but the quote and '\' itself
            curarg += ch; state = STATE_DOUBLEQUOTED;
            break;
        }
    }
    switch(state) // final state
    {
    case STATE_EATING_SPACES:
        return true;
    case STATE_ARGUMENT:
        args.push_back(curarg);
        return true;
    default: // ERROR to end in one of the other states
        return false;
    }
}

void RPCExecutor::request(const QString &command)
{
    std::vector<std::string> args;
    if(!parseCommandLine(args, command.toStdString()))
    {
        emit reply(RPCConsole::CMD_ERROR, QString("Parse error: unbalanced ' or \""));
        return;
    }
    if(args.empty())
        return; // Nothing to do
    try
    {
        std::string strPrint;
        // Convert argument list to JSON objects in method-dependent way,
        // and pass it along with the method name to the dispatcher.
        json_spirit::Value result = tableRPC.execute(
            args[0],
            RPCConvertValues(args[0], std::vector<std::string>(args.begin() + 1, args.end())));

        // Format result reply
        if (result.type() == json_spirit::null_type)
            strPrint = "";
        else if (result.type() == json_spirit::str_type)
            strPrint = result.get_str();
        else
            strPrint = write_string(result, true);

        emit reply(RPCConsole::CMD_REPLY, QString::fromStdString(strPrint));
    }
    catch (json_spirit::Object& objError)
    {
        try // Nice formatting for standard-format error
        {
            int code = find_value(objError, "code").get_int();
            std::string message = find_value(objError, "message").get_str();
            emit reply(RPCConsole::CMD_ERROR, QString::fromStdString(message) + " (code " + QString::number(code) + ")");
        }
        catch(std::runtime_error &) // raised when converting to invalid type, i.e. missing code or message
        {   // Show raw JSON object
            emit reply(RPCConsole::CMD_ERROR, QString::fromStdString(write_string(json_spirit::Value(objError), false)));
        }
    }
    catch (std::exception& e)
    {
        emit reply(RPCConsole::CMD_ERROR, QString("Error: ") + QString::fromStdString(e.what()));
    }
}

RPCConsole::RPCConsole(QWidget *parent) :
    QDialog(parent),
    ui(new Ui::RPCConsole),
    clientModel(0),
    historyPtr(0),
    peersTab(0),
    peerTable(0),
    peerDetails(0),
    peerSummary(0),
    peerStats(new std::vector<CNodeStats>())
{
    ui->setupUi(this);
    int major = 0;
    int minor = 0;
    int patch = 0;
#ifndef Q_OS_MAC
    ui->openDebugLogfileButton->setIcon(QIcon(":/icons/export"));
    ui->showCLOptionsButton->setIcon(QIcon(":/icons/options"));
#endif

    // Install event filter for up and down arrow
    ui->lineEdit->installEventFilter(this);
    ui->messagesWidget->installEventFilter(this);

    connect(ui->clearButton, SIGNAL(clicked()), this, SLOT(clear()));

    // set OpenSSL version label
    ui->label_bdb_version->setText(DbEnv::version(&major, &minor, &patch));
    ui->label_boost_version->setText(BOOST_LIB_VERSION);
    ui->label_miniupnp_version->setText("unused");
#ifdef USE_UPNP
    ui->label_miniupnp_version->setText(MINIUPNPC_VERSION);
#endif
    ui->lable_openssl_version->setText(SSLeay_version(SSLEAY_VERSION));
    ui->lable_qrencode_version->setText("unused");
#ifdef USE_QRCODE
     ui->lable_qrencode_version->setText(QRcode_APIVersionString());
#endif
    startExecutor();
    setTrafficGraphRange(INITIAL_TRAFFIC_GRAPH_MINS);

    setupPeersTab();
    QTimer *peerTimer = new QTimer(this);
    connect(peerTimer, SIGNAL(timeout()), this, SLOT(refreshPeers()));
    peerTimer->start(PEER_REFRESH_MS);

    clear();
}

RPCConsole::~RPCConsole()
{
    emit stopExecutor();
    delete peerStats;
    delete ui;
}

bool RPCConsole::eventFilter(QObject* obj, QEvent *event)
{
    if(event->type() == QEvent::KeyPress) // Special key handling
    {
        QKeyEvent *keyevt = static_cast<QKeyEvent*>(event);
        int key = keyevt->key();
        Qt::KeyboardModifiers mod = keyevt->modifiers();
        switch(key)
        {
        case Qt::Key_Up: if(obj == ui->lineEdit) { browseHistory(-1); return true; } break;
        case Qt::Key_Down: if(obj == ui->lineEdit) { browseHistory(1); return true; } break;
        case Qt::Key_PageUp: /* pass paging keys to messages widget */
        case Qt::Key_PageDown:
            if(obj == ui->lineEdit)
            {
                QApplication::postEvent(ui->messagesWidget, new QKeyEvent(*keyevt));
                return true;
            }
            break;
        default:
            // Typing in messages widget brings focus to line edit, and redirects key there
            // Exclude most combinations and keys that emit no text, except paste shortcuts
            if(obj == ui->messagesWidget && (
                  (!mod && !keyevt->text().isEmpty() && key != Qt::Key_Tab) ||
                  ((mod & Qt::ControlModifier) && key == Qt::Key_V) ||
                  ((mod & Qt::ShiftModifier) && key == Qt::Key_Insert)))
            {
                ui->lineEdit->setFocus();
                QApplication::postEvent(ui->lineEdit, new QKeyEvent(*keyevt));
                return true;
            }
        }
    }
    return QDialog::eventFilter(obj, event);
}

void RPCConsole::setClientModel(ClientModel *model)
{
    clientModel = model;
    ui->trafficGraph->setClientModel(model);
    if(model)
    {
        // Subscribe to information, replies, messages, errors
        connect(model, SIGNAL(numConnectionsChanged(int)), this, SLOT(setNumConnections(int)));

        setNumBlocks(model->getNumBlocks());
        connect(model, SIGNAL(numBlocksChanged(int)), this, SLOT(setNumBlocks(int)));

        updateTrafficStats(model->getTotalBytesRecv(), model->getTotalBytesSent());
        connect(model, SIGNAL(bytesChanged(quint64,quint64)), this, SLOT(updateTrafficStats(quint64, quint64)));

        // Provide initial values
        ui->clientVersion->setText(model->formatFullVersion());
        ui->clientName->setText(model->clientName());
        ui->buildDate->setText(model->formatBuildDate());
        ui->startupTime->setText(model->formatClientStartupTime());

        setNumConnections(model->getNumConnections());
        ui->isTestNet->setChecked(model->isTestNet());
    }
}

static QString categoryClass(int category)
{
    switch(category)
    {
    case RPCConsole::CMD_REQUEST:  return "cmd-request"; break;
    case RPCConsole::CMD_REPLY:    return "cmd-reply"; break;
    case RPCConsole::CMD_ERROR:    return "cmd-error"; break;
    default:                       return "misc";
    }
}

void RPCConsole::clear()
{
    ui->messagesWidget->clear();
    history.clear();
    historyPtr = 0;
    ui->lineEdit->clear();
    ui->lineEdit->setFocus();

    // Add smoothly scaled icon images.
    // (when using width/height on an img, Qt uses nearest instead of linear interpolation)
    for(int i=0; ICON_MAPPING[i].url; ++i)
    {
        ui->messagesWidget->document()->addResource(
                    QTextDocument::ImageResource,
                    QUrl(ICON_MAPPING[i].url),
                    QImage(ICON_MAPPING[i].source).scaled(ICON_SIZE, Qt::IgnoreAspectRatio, Qt::SmoothTransformation));
    }

    // Set default style sheet
    ui->messagesWidget->document()->setDefaultStyleSheet(
                "table { }"
                "td.time { color: #808080; padding-top: 3px; } "
                "td.message { font-family: Monospace; font-size: 12px; } "
                "td.cmd-request { color: #00C0C0; } "
                "td.cmd-error { color: red; } "
                "b { color: #00C0C0; } "
                );

    message(CMD_REPLY, (tr("Welcome to the LiteDoge RPC console.") + "<br>" +
                        tr("Use up and down arrows to navigate history, and <b>Ctrl-L</b> to clear screen.") + "<br>" +
                        tr("Type <b>help</b> for an overview of available commands.")), true);
}

void RPCConsole::message(int category, const QString &message, bool html)
{
    QTime time = QTime::currentTime();
    QString timeString = time.toString();
    QString out;
    out += "<table><tr><td class=\"time\" width=\"65\">" + timeString + "</td>";
    out += "<td class=\"icon\" width=\"32\"><img src=\"" + categoryClass(category) + "\"></td>";
    out += "<td class=\"message " + categoryClass(category) + "\" valign=\"middle\">";
    if(html)
        out += message;
    else
        out += GUIUtil::HtmlEscape(message, true);
    out += "</td></tr></table>";
    ui->messagesWidget->append(out);
}

void RPCConsole::setNumConnections(int count)
{
    ui->numberOfConnections->setText(QString::number(count));
}

void RPCConsole::setNumBlocks(int count)
{
    ui->numberOfBlocks->setText(QString::number(count));
    if(clientModel)
        ui->lastBlockTime->setText(clientModel->getLastBlockDate().toString());
}

void RPCConsole::on_lineEdit_returnPressed()
{
    QString cmd = ui->lineEdit->text();
    ui->lineEdit->clear();

    if(!cmd.isEmpty())
    {
        message(CMD_REQUEST, cmd);
        emit cmdRequest(cmd);
        // Remove command, if already in history
        history.removeOne(cmd);
        // Append command to history
        history.append(cmd);
        // Enforce maximum history size
        while(history.size() > CONSOLE_HISTORY)
            history.removeFirst();
        // Set pointer to end of history
        historyPtr = history.size();
        // Scroll console view to end
        scrollToEnd();
    }
}

void RPCConsole::browseHistory(int offset)
{
    historyPtr += offset;
    if(historyPtr < 0)
        historyPtr = 0;
    if(historyPtr > history.size())
        historyPtr = history.size();
    QString cmd;
    if(historyPtr < history.size())
        cmd = history.at(historyPtr);
    ui->lineEdit->setText(cmd);
}

void RPCConsole::startExecutor()
{
    QThread* thread = new QThread;
    RPCExecutor *executor = new RPCExecutor();
    executor->moveToThread(thread);

    // Notify executor when thread started (in executor thread)
    connect(thread, SIGNAL(started()), executor, SLOT(start()));
    // Replies from executor object must go to this object
    connect(executor, SIGNAL(reply(int,QString)), this, SLOT(message(int,QString)));
    // Requests from this object must go to executor
    connect(this, SIGNAL(cmdRequest(QString)), executor, SLOT(request(QString)));
    // On stopExecutor signal
    // - queue executor for deletion (in execution thread)
    // - quit the Qt event loop in the execution thread
    connect(this, SIGNAL(stopExecutor()), executor, SLOT(deleteLater()));
    connect(this, SIGNAL(stopExecutor()), thread, SLOT(quit()));
    // Queue the thread for deletion (in this thread) when it is finished
    connect(thread, SIGNAL(finished()), thread, SLOT(deleteLater()));

    // Default implementation of QThread::run() simply spins up an event loop in the thread,
    // which is what we want.
    thread->start();
}

void RPCConsole::on_tabWidget_currentChanged(int index)
{
    if(ui->tabWidget->widget(index) == ui->tab_console)
    {
        ui->lineEdit->setFocus();
    }
    else if(peersTab && ui->tabWidget->widget(index) == peersTab)
    {
        refreshPeers();
    }
}

void RPCConsole::on_openDebugLogfileButton_clicked()
{
    GUIUtil::openDebugLogfile();
}

void RPCConsole::scrollToEnd()
{
    QScrollBar *scrollbar = ui->messagesWidget->verticalScrollBar();
    scrollbar->setValue(scrollbar->maximum());
}

void RPCConsole::on_showCLOptionsButton_clicked()
{
    GUIUtil::HelpMessageBox help;
    help.exec();
}

void RPCConsole::on_sldGraphRange_valueChanged(int value)
{
    const int multiplier = 5; // each position on the slider represents 5 min
    int mins = value * multiplier;
    setTrafficGraphRange(mins);
}

QString RPCConsole::FormatBytes(quint64 bytes)
{
    if(bytes < 1024)
        return QString(tr("%1 B")).arg(bytes);
    if(bytes < 1024 * 1024)
        return QString(tr("%1 KB")).arg(bytes / 1024);
    if(bytes < 1024 * 1024 * 1024)
        return QString(tr("%1 MB")).arg(bytes / 1024 / 1024);

    return QString(tr("%1 GB")).arg(bytes / 1024 / 1024 / 1024);
}

void RPCConsole::setTrafficGraphRange(int mins)
{
    ui->trafficGraph->setGraphRangeMins(mins);
    ui->lblGraphRange->setText(GUIUtil::formatDurationStr(mins * 60));
}

void RPCConsole::updateTrafficStats(quint64 totalBytesIn, quint64 totalBytesOut)
{
    ui->lblBytesIn->setText(FormatBytes(totalBytesIn));
    ui->lblBytesOut->setText(FormatBytes(totalBytesOut));
}

void RPCConsole::setupPeersTab()
{
    peersTab = new QWidget();
    QVBoxLayout *layout = new QVBoxLayout(peersTab);

    QHBoxLayout *topRow = new QHBoxLayout();
    peerSummary = new QLabel();
    topRow->addWidget(peerSummary, 1);
    seedPeersButton = new QPushButton(tr("Try seed nodes"));
    seedPeersButton->setToolTip(tr("Connect to the LiteDoge seed nodes now instead of waiting: looks the seed servers up again and tries all of them at once (up to 1 minute)."));
    connect(seedPeersButton, SIGNAL(clicked()), this, SLOT(trySeedNodes()));
    topRow->addWidget(seedPeersButton);
    allPeersButton = new QPushButton(tr("Try all known peers"));
    allPeersButton->setToolTip(tr("Try every peer address this wallet knows (its peers file) now instead of waiting, many at a time, peers it has connected to before first, until the connection slots are full (up to 5 minutes)."));
    connect(allPeersButton, SIGNAL(clicked()), this, SLOT(tryAllKnownPeers()));
    topRow->addWidget(allPeersButton);
    layout->addLayout(topRow);

    QSplitter *splitter = new QSplitter(Qt::Vertical);
    peerTable = new QTableWidget(0, PC_COUNT);
    peerTable->setHorizontalHeaderLabels(QStringList() << tr("Address") << tr("Direction") << tr("Version")
                                         << tr("Height") << tr("Ping") << tr("Sent") << tr("Received"));
    peerTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    peerTable->setSelectionMode(QAbstractItemView::SingleSelection);
    peerTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    peerTable->setAlternatingRowColors(false);
    peerTable->setShowGrid(false);
    peerTable->verticalHeader()->hide();
    peerTable->setSortingEnabled(true);
    peerTable->sortByColumn(PC_DIRECTION, Qt::AscendingOrder);
#if QT_VERSION >= 0x050000
    peerTable->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    peerTable->horizontalHeader()->setSectionResizeMode(PC_ADDRESS, QHeaderView::Stretch);
#else
    peerTable->horizontalHeader()->setResizeMode(QHeaderView::ResizeToContents);
    peerTable->horizontalHeader()->setResizeMode(PC_ADDRESS, QHeaderView::Stretch);
#endif
    connect(peerTable, SIGNAL(itemSelectionChanged()), this, SLOT(showPeerDetails()));
    peerTable->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(peerTable, SIGNAL(customContextMenuRequested(QPoint)), this, SLOT(showPeerMenu(QPoint)));
    splitter->addWidget(peerTable);

    peerDetails = new QTextBrowser();
    peerDetails->setOpenLinks(false);
    peerDetails->setHtml("<p style='color:" + MutedColor() + "'>" + tr("Select a peer to see its details. Right-click a peer to disconnect it.") + "</p>");
    splitter->addWidget(peerDetails);
    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 2);
    layout->addWidget(splitter);

    ui->tabWidget->addTab(peersTab, tr("&Peers"));
}

void RPCConsole::trySeedNodes()
{
    FindMorePeersNow(FIND_PEERS_SEEDS);
    updateFindPeersButton();
}

void RPCConsole::tryAllKnownPeers()
{
    FindMorePeersNow(FIND_PEERS_ALL);
    updateFindPeersButton();
}

// While a search runs the buttons are greyed out; checked again each second
// until it ends, and the peer list is refreshed meanwhile
void RPCConsole::updateFindPeersButton()
{
    bool fBusy = IsFindingPeers();
    seedPeersButton->setEnabled(!fBusy);
    allPeersButton->setEnabled(!fBusy);
    if (fBusy)
        QTimer::singleShot(1000, this, SLOT(updateFindPeersButton()));
    if (ui->tabWidget->currentWidget() == peersTab)
        refreshPeers();
}

void RPCConsole::refreshPeers()
{
    if (!isVisible() || ui->tabWidget->currentWidget() != peersTab)
        return;

    std::vector<CNodeStats> vstats;
    {
        // Don't make the GUI wait for the network thread; try again next time
        TRY_LOCK(cs_vNodes, lockNodes);
        if (!lockNodes)
            return;
        vstats.reserve(vNodes.size());
        BOOST_FOREACH(CNode* pnode, vNodes)
        {
            CNodeStats stats;
            pnode->copyStats(stats);
            vstats.push_back(stats);
        }
    }
    peerStats->swap(vstats);

    int nInbound = 0;
    BOOST_FOREACH(const CNodeStats& stats, *peerStats)
        if (stats.fInbound) nInbound++;
    peerSummary->setText(tr("%n peer(s): ", "", (int)peerStats->size()) +
                         tr("%1 outbound, %2 inbound").arg(peerStats->size() - nInbound).arg(nInbound) +
                         (IsFindingPeers() ? QString(" - ") + tr("looking for peers...") : QString()));

    QString keep = selectedPeer;
    peerTable->blockSignals(true);
    peerTable->setSortingEnabled(false);
    peerTable->clearContents();
    peerTable->setRowCount(peerStats->size());
    int nRow = 0;
    BOOST_FOREACH(const CNodeStats& stats, *peerStats)
    {
        QString subver = QString::fromStdString(stats.strSubVer);
        subver.remove('/');
        QString direction = stats.fInbound ? tr("Inbound") : tr("Outbound");
        if (stats.fSyncNode)
            direction += tr(" (sync)");
        // The best ping measured: the peer's real distance. The latest ping can
        // read a minute or more while blocks queued ahead of it are processed.
        double fPing = stats.dMinPing > 0 ? stats.dMinPing : (stats.dPingTime > 0 ? stats.dPingTime : stats.dPingWait);

        peerTable->setItem(nRow, PC_ADDRESS, new PeerItem(QString::fromStdString(stats.addrName)));
        peerTable->setItem(nRow, PC_DIRECTION, new PeerItem(direction, stats.fInbound ? 1 : 0));
        peerTable->setItem(nRow, PC_VERSION, new PeerItem(subver.isEmpty() ? QString::number(stats.nVersion) : subver));
        peerTable->setItem(nRow, PC_HEIGHT, new PeerItem(stats.nKnownHeight >= 0 ? QString::number(stats.nKnownHeight) : tr("unknown"), stats.nKnownHeight));
        peerTable->setItem(nRow, PC_PING, new PeerItem(fPing > 0 ? tr("%1 ms").arg((int)(fPing * 1000)) : QString("-"), fPing > 0 ? fPing : 1e9));
        peerTable->setItem(nRow, PC_SENT, new PeerItem(FormatBytes(stats.nSendBytes), (double)stats.nSendBytes));
        peerTable->setItem(nRow, PC_RECV, new PeerItem(FormatBytes(stats.nRecvBytes), (double)stats.nRecvBytes));
        for (int c = PC_DIRECTION; c < PC_COUNT; c++)
            if (c != PC_VERSION && peerTable->item(nRow, c))
                peerTable->item(nRow, c)->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
        nRow++;
    }
    peerTable->setSortingEnabled(true);

    // Keep the same peer selected across refreshes
    for (int r = 0; r < peerTable->rowCount(); r++)
        if (peerTable->item(r, PC_ADDRESS) && peerTable->item(r, PC_ADDRESS)->text() == keep)
            peerTable->selectRow(r);
    peerTable->blockSignals(false);
    showPeerDetails();
}

void RPCConsole::showPeerDetails()
{
    QList<QTableWidgetItem*> sel = peerTable->selectedItems();
    QString addr;
    foreach (QTableWidgetItem *item, sel)
        if (item->column() == PC_ADDRESS)
            addr = item->text();
    const QString muted = MutedColor();
    if (addr.isEmpty())
    {
        selectedPeer.clear();
        peerDetails->setHtml("<p style='color:" + muted + "'>" + tr("Select a peer to see its details. Right-click a peer to disconnect it.") + "</p>");
        return;
    }
    selectedPeer = addr;

    const CNodeStats *p = NULL;
    BOOST_FOREACH(const CNodeStats& stats, *peerStats)
        if (QString::fromStdString(stats.addrName) == addr)
            p = &stats;
    if (!p)
    {
        peerDetails->setHtml("<p style='color:" + muted + "'>" + tr("This peer has disconnected.") + "</p>");
        return;
    }

    int64_t nNow = GetTime();
    int nOurHeight = nBestHeightUI;
    QStringList rows;
#define ROW(label, value) rows << QString("<tr><td style='color:%3; padding-right:18px'>%1</td><td>%2</td></tr>").arg(label, value, muted)
    ROW(tr("Address"), GUIUtil::HtmlEscape(addr));
    ROW(tr("Direction"), p->fInbound ? tr("Inbound (they connected to us)") : tr("Outbound (we connected to them)"));
    if (p->fSyncNode)
        ROW(tr("Sync"), tr("Blocks are being downloaded from this peer"));
    ROW(tr("Version"), GUIUtil::HtmlEscape(p->strSubVer) + tr(" &nbsp;(protocol %1)").arg(p->nVersion));
    ROW(tr("Services"), GUIUtil::formatServicesStr(p->nServices));
    ROW(tr("Starting height"), p->nStartingHeight >= 0 ? QString::number(p->nStartingHeight) : tr("unknown"));
    QString height = p->nKnownHeight >= 0 ? QString::number(p->nKnownHeight) : tr("unknown");
    if (p->nKnownHeight >= 0 && nOurHeight > p->nKnownHeight)
        height += tr(" &nbsp;(%1 blocks behind us)").arg(nOurHeight - p->nKnownHeight);
    else if (p->nKnownHeight > nOurHeight && nOurHeight >= 0)
        height += tr(" &nbsp;(%1 blocks ahead of us)").arg(p->nKnownHeight - nOurHeight);
    ROW(tr("Current height"), height);
    ROW(tr("Connected for"), GUIUtil::formatDurationStr(nNow - p->nTimeConnected));
    ROW(tr("Last send"), p->nLastSend ? tr("%1 ago").arg(GUIUtil::formatDurationStr(nNow - p->nLastSend)) : tr("never"));
    ROW(tr("Last receive"), p->nLastRecv ? tr("%1 ago").arg(GUIUtil::formatDurationStr(nNow - p->nLastRecv)) : tr("never"));
    ROW(tr("Sent"), FormatBytes(p->nSendBytes));
    ROW(tr("Received"), FormatBytes(p->nRecvBytes));
    ROW(tr("Best ping"), p->dMinPing > 0 ? tr("%1 ms").arg((int)(p->dMinPing * 1000)) : tr("not measured yet"));
    if (p->dPingTime > 0)
        ROW(tr("Last ping"), tr("%1 ms").arg((int)(p->dPingTime * 1000)));
    if (p->dPingWait > 0)
        ROW(tr("Ping waiting"), tr("%1 ms").arg((int)(p->dPingWait * 1000)));
    ROW(tr("Sees us at"), p->addrLocal.empty() ? tr("unknown") : GUIUtil::HtmlEscape(p->addrLocal));
    ROW(tr("Ban score"), QString::number(p->nMisbehavior));
#undef ROW
    peerDetails->setHtml("<table cellspacing='3'>" + rows.join("") + "</table>");
}

void RPCConsole::showPeerMenu(const QPoint &pos)
{
    QTableWidgetItem *item = peerTable->itemAt(pos);
    if (!item)
        return;
    QTableWidgetItem *addrItem = peerTable->item(item->row(), PC_ADDRESS);
    if (!addrItem)
        return;
    std::string strAddr = addrItem->text().toStdString();

    QMenu menu(this);
    QAction *disconnectAction = menu.addAction(tr("Disconnect"));
    if (menu.exec(peerTable->viewport()->mapToGlobal(pos)) != disconnectAction)
        return;

    {
        LOCK(cs_vNodes);
        BOOST_FOREACH(CNode* pnode, vNodes)
            if (pnode->addrName == strAddr)
                pnode->fDisconnect = true;
    }
    refreshPeers();
}

void RPCConsole::on_btnClearTrafficGraph_clicked()
{
    ui->trafficGraph->clear();
}
