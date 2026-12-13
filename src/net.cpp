// Copyright (c) 2009-2027 Satoshi Nakamoto
// Copyright (c) 2009-2027 The Bitcoin developers
// Distributed under the MIT/X11 software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include "chainparams.h"
#include "db.h"
#include "net.h"
#include "main.h"
#include "addrman.h"
#include "ui_interface.h"
#include "init.h"

#include <algorithm>
#include <limits>

#include <boost/thread/condition_variable.hpp>
#include <boost/thread/mutex.hpp>
#include <boost/chrono/duration.hpp>

// Defined further down, next to the message handler it wakes
static void WakeMessageHandler();

#ifdef WIN32
#include <string.h>
#endif

#ifdef USE_UPNP
#include <miniupnpc/miniwget.h>
#include <miniupnpc/miniupnpc.h>
#include <miniupnpc/upnpcommands.h>
#include <miniupnpc/upnperrors.h>
#endif

// Dump addresses to peers.dat every 15 minutes (900s)
#define DUMP_ADDRESSES_INTERVAL 900

using namespace std;
using namespace boost;

static const int MAX_OUTBOUND_CONNECTIONS = 8;
// Most inbound connections accepted from one IP address (local ones excepted)
static const int MAX_INBOUND_PER_IP = 2;

bool OpenNetworkConnection(const CAddress& addrConnect, CSemaphoreGrant *grantOutbound = NULL, const char *strDest = NULL, bool fOneShot = false);


struct LocalServiceInfo {
    int nScore;
    int nPort;
};

//
// Global state variables
//
bool fDiscover = true;
uint64_t nLocalServices = NODE_NETWORK;
static CCriticalSection cs_mapLocalHost;
static map<CNetAddr, LocalServiceInfo> mapLocalHost;
static bool vfReachable[NET_MAX] = {};
static bool vfLimited[NET_MAX] = {};
static CNode* pnodeLocalHost = NULL;
static CNode* pnodeSync = NULL;
uint64_t nLocalHostNonce = 0;
static std::vector<SOCKET> vhListenSocket;
CAddrMan addrman;

vector<CNode*> vNodes;
CCriticalSection cs_vNodes;
map<CInv, CDataStream> mapRelay;
deque<pair<int64_t, CInv> > vRelayExpiration;
CCriticalSection cs_mapRelay;
map<CInv, int64_t> mapAlreadyAskedFor;

static deque<string> vOneShots;
CCriticalSection cs_vOneShots;

set<CNetAddr> setservAddNodeAddresses;
CCriticalSection cs_setservAddNodeAddresses;

vector<std::string> vAddedNodes;
CCriticalSection cs_vAddedNodes;

static CSemaphore *semOutbound = NULL;

// Signals for message handling
static CNodeSignals g_signals;
CNodeSignals& GetNodeSignals() { return g_signals; }

void AddOneShot(string strDest)
{
    LOCK(cs_vOneShots);
    vOneShots.push_back(strDest);
}

unsigned short GetListenPort()
{
    return (unsigned short)(GetArg("-port", Params().GetDefaultPort()));
}

// find 'best' local address for a particular peer
bool GetLocal(CService& addr, const CNetAddr *paddrPeer)
{
    if (fNoListen)
        return false;

    int nBestScore = -1;
    int nBestReachability = -1;
    {
        LOCK(cs_mapLocalHost);
        for (map<CNetAddr, LocalServiceInfo>::iterator it = mapLocalHost.begin(); it != mapLocalHost.end(); it++)
        {
            int nScore = (*it).second.nScore;
            int nReachability = (*it).first.GetReachabilityFrom(paddrPeer);
            if (nReachability > nBestReachability || (nReachability == nBestReachability && nScore > nBestScore))
            {
                addr = CService((*it).first, (*it).second.nPort);
                nBestReachability = nReachability;
                nBestScore = nScore;
            }
        }
    }
    return nBestScore >= 0;
}

// get best local address for a particular peer as a CAddress
// Otherwise, return the unroutable 0.0.0.0 but filled in with
// the normal parameters, since the IP may be changed to a useful
// one by discovery.
CAddress GetLocalAddress(const CNetAddr *paddrPeer)
{
    CAddress ret(CService("0.0.0.0",GetListenPort()),0);
    CService addr;
    if (GetLocal(addr, paddrPeer))
    {
        ret = CAddress(addr);
    }
    ret.nServices = nLocalServices;
    ret.nTime = GetAdjustedTime();
    return ret;
}

bool RecvLine(SOCKET hSocket, string& strLine)
{
    strLine = "";
    while (true)
    {
        char c;
        int nBytes = recv(hSocket, &c, 1, 0);
        if (nBytes > 0)
        {
            if (c == '\n')
                continue;
            if (c == '\r')
                return true;
            strLine += c;
            if (strLine.size() >= 9000)
                return true;
        }
        else if (nBytes <= 0)
        {
            boost::this_thread::interruption_point();
            if (nBytes < 0)
            {
                int nErr = WSAGetLastError();
                if (nErr == WSAEMSGSIZE)
                    continue;
                if (nErr == WSAEWOULDBLOCK || nErr == WSAEINTR || nErr == WSAEINPROGRESS)
                {
                    MilliSleep(10);
                    continue;
                }
            }
            if (!strLine.empty())
                return true;
            if (nBytes == 0)
            {
                // socket closed
                LogPrint("net", "socket closed\n");
                return false;
            }
            else
            {
                // socket error
                int nErr = WSAGetLastError();
                LogPrint("net", "recv failed: %d\n", nErr);
                return false;
            }
        }
    }
}

int GetnScore(const CService& addr)
{
    LOCK(cs_mapLocalHost);
    if (mapLocalHost.count(addr) == LOCAL_NONE)
        return 0;
    return mapLocalHost[addr].nScore;
}

// Is our peer's addrLocal potentially useful as an external IP source?
bool IsPeerAddrLocalGood(CNode *pnode)
{
    return fDiscover && pnode->addr.IsRoutable() && pnode->addrLocal.IsRoutable() &&
           !IsLimited(pnode->addrLocal.GetNetwork());
}

// pushes our own address to a peer
void AdvertizeLocal(CNode *pnode)
{
    if (!fNoListen && pnode->fSuccessfullyConnected)
    {
        CAddress addrLocal = GetLocalAddress(&pnode->addr);
        // If discovery is enabled, sometimes give our peer the address it
        // tells us that it sees us as in case it has a better idea of our
        // address than we do.
        if (IsPeerAddrLocalGood(pnode) && (!addrLocal.IsRoutable() ||
             GetRand((GetnScore(addrLocal) > LOCAL_MANUAL) ? 8:2) == 0))
        {
            addrLocal.SetIP(pnode->addrLocal);
        }
        if (addrLocal.IsRoutable())
        {
            pnode->PushAddress(addrLocal);
        }
    }
}

// Learning our public address from our peers
//
// Every peer tells us, in its version message, the address it sees us at
// (pnode->addrLocal). Behind a home router no local interface has the public
// address, so without UPnP or -externalip we would never know it: getinfo
// shows "ip" : "0.0.0.0", our version messages say we are at 0.0.0.0, and we
// rarely advertise ourselves, so other wallets can't find us. (Old Bitcoin
// code asked checkip.dyndns.org; this does the same job without a website.)
//
// One peer could lie, so an address is only taken once outbound peers in at
// least PEER_LOCAL_MIN_VOTES different network groups (/16s) report it. It is
// stored with our listen port, not the outgoing port the peer saw. If our
// public IP changes later, the new one replaces it the same way.
static const unsigned int PEER_LOCAL_MIN_VOTES = 2;
static const unsigned int PEER_LOCAL_MAX_CANDIDATES = 64;
static CCriticalSection cs_peerLocal;
static map<CNetAddr, set<vector<unsigned char> > > mapPeerLocalVotes;
static CNetAddr addrPeerLocal;          // address currently learned from peers
static bool fPeerLocalOwned = false;    // true if we added it to mapLocalHost
static bool fLocalAddressChanged = false;

bool LearnLocalFromPeer(CNode *pnode)
{
    if (!fDiscover || pnode->fInbound)
        return false;
    if (!pnode->addr.IsRoutable() || !pnode->addrLocal.IsRoutable() || IsLimited(pnode->addrLocal))
        return false;

    CNetAddr ip(pnode->addrLocal);
    CNetAddr addrOld;
    bool fRemoveOld = false;
    {
        LOCK(cs_peerLocal);
        if (addrPeerLocal.IsValid() && ip == addrPeerLocal)
            return false;
        if (mapPeerLocalVotes.size() >= PEER_LOCAL_MAX_CANDIDATES && !mapPeerLocalVotes.count(ip))
            mapPeerLocalVotes.clear();
        set<vector<unsigned char> >& setVoters = mapPeerLocalVotes[ip];
        setVoters.insert(pnode->addr.GetGroup());
        if (setVoters.size() < PEER_LOCAL_MIN_VOTES)
            return false;

        addrOld = addrPeerLocal;
        fRemoveOld = fPeerLocalOwned && addrOld.IsValid();
        addrPeerLocal = ip;
        mapPeerLocalVotes.clear();
    }

    CService addrNew(ip, GetListenPort());
    bool fOwned;
    {
        LOCK(cs_mapLocalHost);
        if (fRemoveOld)
            mapLocalHost.erase(addrOld);
        // Leave an address that UPnP, -externalip or an interface already
        // gave us alone; only one we add here is ours to remove later
        fOwned = mapLocalHost.count(ip) == 0;
    }
    AddLocal(addrNew, LOCAL_PEER);
    {
        LOCK(cs_peerLocal);
        fPeerLocalOwned = fOwned;
        fLocalAddressChanged = true;
    }
    if (fRemoveOld)
        LogPrintf("Public address changed from %s to %s (reported by peers)\n", addrOld.ToString(), addrNew.ToString());
    else
        LogPrintf("Public address %s learned from peers\n", addrNew.ToString());
    return true;
}

// True once after our public address was learned or changed, so it can be
// advertised to all peers right away instead of at the next daily rebroadcast
bool TakeLocalAddressChanged()
{
    LOCK(cs_peerLocal);
    bool fChanged = fLocalAddressChanged;
    fLocalAddressChanged = false;
    return fChanged;
}

void SetReachable(enum Network net, bool fFlag)
{
    LOCK(cs_mapLocalHost);
    vfReachable[net] = fFlag;
    if (net == NET_IPV6 && fFlag)
        vfReachable[NET_IPV4] = true;
}

// learn a new local address
bool AddLocal(const CService& addr, int nScore)
{
    if (!addr.IsRoutable())
        return false;

    if (!fDiscover && nScore < LOCAL_MANUAL)
        return false;

    if (IsLimited(addr))
        return false;

    LogPrintf("AddLocal(%s,%i)\n", addr.ToString(), nScore);

    {
        LOCK(cs_mapLocalHost);
        bool fAlready = mapLocalHost.count(addr) > 0;
        LocalServiceInfo &info = mapLocalHost[addr];
        if (!fAlready || nScore >= info.nScore) {
            info.nScore = nScore + (fAlready ? 1 : 0);
            info.nPort = addr.GetPort();
        }
        SetReachable(addr.GetNetwork());
    }

    return true;
}

bool AddLocal(const CNetAddr &addr, int nScore)
{
    return AddLocal(CService(addr, GetListenPort()), nScore);
}

/** Make a particular network entirely off-limits (no automatic connects to it) */
void SetLimited(enum Network net, bool fLimited)
{
    if (net == NET_UNROUTABLE)
        return;
    LOCK(cs_mapLocalHost);
    vfLimited[net] = fLimited;
}

bool IsLimited(enum Network net)
{
    LOCK(cs_mapLocalHost);
    return vfLimited[net];
}

bool IsLimited(const CNetAddr &addr)
{
    return IsLimited(addr.GetNetwork());
}

/** vote for a local address */
bool SeenLocal(const CService& addr)
{
    {
        LOCK(cs_mapLocalHost);
        if (mapLocalHost.count(addr) == 0)
            return false;
        mapLocalHost[addr].nScore++;
    }
    return true;
}


/** check whether a given address is potentially local */
bool IsLocal(const CService& addr)
{
    LOCK(cs_mapLocalHost);
    return mapLocalHost.count(addr) > 0;
}

/** check whether a given address is in a network we can probably connect to */
bool IsReachable(const CNetAddr& addr)
{
    LOCK(cs_mapLocalHost);
    enum Network net = addr.GetNetwork();
    return vfReachable[net] && !vfLimited[net];
}

void AddressCurrentlyConnected(const CService& addr)
{
    addrman.Connected(addr);
}


uint64_t CNode::nTotalBytesRecv = 0;
uint64_t CNode::nTotalBytesSent = 0;
CCriticalSection CNode::cs_totalBytesRecv;
CCriticalSection CNode::cs_totalBytesSent;

CNode* FindNode(const CNetAddr& ip)
{
    {
        LOCK(cs_vNodes);
        BOOST_FOREACH(CNode* pnode, vNodes)
            if ((CNetAddr)pnode->addr == ip)
                return (pnode);
    }
    return NULL;
}

CNode* FindNode(const std::string& addrName)
{
    LOCK(cs_vNodes);
    BOOST_FOREACH(CNode* pnode, vNodes)
        if (pnode->addrName == addrName)
            return (pnode);
    return NULL;
}

CNode* FindNode(const CService& addr)
{
    {
        LOCK(cs_vNodes);
        BOOST_FOREACH(CNode* pnode, vNodes)
            if ((CService)pnode->addr == addr)
                return (pnode);
    }
    return NULL;
}

CNode* ConnectNode(CAddress addrConnect, const char *pszDest)
{
    if (pszDest == NULL) {
        if (IsLocal(addrConnect))
            return NULL;

        // Look for an existing connection
        CNode* pnode = FindNode((CService)addrConnect);
        if (pnode)
        {
            pnode->AddRef();
            return pnode;
        }
    }


    /// debug print
    LogPrint("net", "trying connection %s lastseen=%.1fhrs\n",
        pszDest ? pszDest : addrConnect.ToString(),
        pszDest ? 0 : (double)(GetAdjustedTime() - addrConnect.nTime)/3600.0);

    // Connect
    SOCKET hSocket;
    if (pszDest ? ConnectSocketByName(addrConnect, hSocket, pszDest, Params().GetDefaultPort()) : ConnectSocket(addrConnect, hSocket))
    {
        addrman.Attempt(addrConnect);

        LogPrint("net", "connected %s\n", pszDest ? pszDest : addrConnect.ToString());

        // Set to non-blocking
#ifdef WIN32
        u_long nOne = 1;
        if (ioctlsocket(hSocket, FIONBIO, &nOne) == SOCKET_ERROR)
            LogPrintf("ConnectSocket() : ioctlsocket non-blocking setting failed, error %d\n", WSAGetLastError());
#else
        if (fcntl(hSocket, F_SETFL, O_NONBLOCK) == SOCKET_ERROR)
            LogPrintf("ConnectSocket() : fcntl non-blocking setting failed, error %d\n", errno);
#endif

        // Add node
        CNode* pnode = new CNode(hSocket, addrConnect, pszDest ? pszDest : "", false);
        pnode->AddRef();

        {
            LOCK(cs_vNodes);
            vNodes.push_back(pnode);
        }

        pnode->nTimeConnected = GetTime();
        return pnode;
    }
    else
    {
        return NULL;
    }
}

void CNode::CloseSocketDisconnect()
{
    fDisconnect = true;
    if (hSocket != INVALID_SOCKET)
    {
        LogPrint("net", "disconnecting node %s\n", addrName);
        closesocket(hSocket);
        hSocket = INVALID_SOCKET;
    }

    // in case this fails, we'll empty the recv buffer when the CNode is deleted
    TRY_LOCK(cs_vRecvMsg, lockRecv);
    if (lockRecv)
        vRecvMsg.clear();

    // if this was the sync node, we'll need a new one
    if (this == pnodeSync)
        pnodeSync = NULL;
}

void CNode::PushVersion()
{
    /// when NTP implemented, change to just nTime = GetAdjustedTime()
    int64_t nTime = (fInbound ? GetAdjustedTime() : GetTime());
    CAddress addrYou = (addr.IsRoutable() && !IsProxy(addr) ? addr : CAddress(CService("0.0.0.0",0)));
    CAddress addrMe = GetLocalAddress(&addr);
    RAND_bytes((unsigned char*)&nLocalHostNonce, sizeof(nLocalHostNonce));
    LogPrint("net", "send version message: version %d, blocks=%d, us=%s, them=%s, peer=%s\n", PROTOCOL_VERSION, nBestHeight, addrMe.ToString(), addrYou.ToString(), addr.ToString());
    PushMessage("version", PROTOCOL_VERSION, nLocalServices, nTime, addrYou, addrMe,
                nLocalHostNonce, FormatSubVersion(CLIENT_NAME, CLIENT_VERSION, std::vector<string>()), nBestHeight);
}





std::map<CNetAddr, int64_t> CNode::setBanned;
CCriticalSection CNode::cs_setBanned;

void CNode::ClearBanned()
{
    setBanned.clear();
}

bool CNode::IsBanned(CNetAddr ip)
{
    bool fResult = false;
    {
        LOCK(cs_setBanned);
        std::map<CNetAddr, int64_t>::iterator i = setBanned.find(ip);
        if (i != setBanned.end())
        {
            int64_t t = (*i).second;
            if (GetTime() < t)
                fResult = true;
        }
    }
    return fResult;
}

bool CNode::Misbehaving(int howmuch)
{
    if (addr.IsLocal())
    {
        LogPrintf("Warning: Local node %s misbehaving (delta: %d)!\n", addrName, howmuch);
        return false;
    }

    nMisbehavior += howmuch;
    if (nMisbehavior >= GetArg("-banscore", 100))
    {
        int64_t banTime = GetTime()+GetArg("-bantime", 60*60*24);  // Default 24-hour ban
        LogPrintf("Misbehaving: %s (%d -> %d) DISCONNECTING\n", addr.ToString(), nMisbehavior-howmuch, nMisbehavior);
        {
            LOCK(cs_setBanned);
            if (setBanned[addr] < banTime)
                setBanned[addr] = banTime;
        }
        CloseSocketDisconnect();
        return true;
    } else
        LogPrintf("Misbehaving: %s (%d -> %d)\n", addr.ToString(), nMisbehavior-howmuch, nMisbehavior);
    return false;
}

#undef X
#define X(name) stats.name = name
void CNode::copyStats(CNodeStats &stats)
{
    X(nServices);
    X(nLastSend);
    X(nLastRecv);
    X(nTimeConnected);
    X(addrName);
    X(nVersion);
    X(strSubVer);
    X(fInbound);
    X(nStartingHeight);
    X(nKnownHeight);
    X(nMisbehavior);
    X(nSendBytes);
    X(nRecvBytes);
    stats.fSyncNode = (this == pnodeSync);

    // It is common for nodes with good ping times to suddenly become lagged,
    // due to a new block arriving or other large transfer.
    // Merely reporting pingtime might fool the caller into thinking the node was still responsive,
    // since pingtime does not update until the ping is complete, which might take a while.
    // So, if a ping is taking an unusually long time in flight,
    // the caller can immediately detect that this is happening.
    int64_t nPingUsecWait = 0;
    if ((0 != nPingNonceSent) && (0 != nPingUsecStart)) {
        nPingUsecWait = GetTimeMicros() - nPingUsecStart;
    }

    // Raw ping time is in microseconds, but show it to user as whole seconds (Bitcoin users should be well used to small numbers with many decimal places by now :)
    stats.dPingTime = (((double)nPingUsecTime) / 1e6);
    stats.dMinPing = (((double)nMinPingUsecTime) / 1e6);
    stats.dPingWait = (((double)nPingUsecWait) / 1e6);

    // Leave string empty if addrLocal invalid (not filled in yet)
    stats.addrLocal = addrLocal.IsValid() ? addrLocal.ToString() : "";
}
#undef X

// requires LOCK(cs_vRecvMsg)
bool CNode::ReceiveMsgBytes(const char *pch, unsigned int nBytes)
{
    while (nBytes > 0) {

        // get current incomplete message, or create a new one
        if (vRecvMsg.empty() ||
            vRecvMsg.back().complete())
            vRecvMsg.push_back(CNetMessage(SER_NETWORK, nRecvVersion));

        CNetMessage& msg = vRecvMsg.back();

        // absorb network data
        int handled;
        if (!msg.in_data)
            handled = msg.readHeader(pch, nBytes);
        else
            handled = msg.readData(pch, nBytes);

        if (handled < 0)
                return false;

        pch += handled;
        nBytes -= handled;

        if (msg.complete())
            msg.nTime = GetTimeMicros();
    }

    return true;
}

int CNetMessage::readHeader(const char *pch, unsigned int nBytes)
{
    // copy data to temporary parsing buffer
    unsigned int nRemaining = 24 - nHdrPos;
    unsigned int nCopy = std::min(nRemaining, nBytes);

    memcpy(&hdrbuf[nHdrPos], pch, nCopy);
    nHdrPos += nCopy;

    // if header incomplete, exit
    if (nHdrPos < 24)
        return nCopy;

    // deserialize to CMessageHeader
    try {
        hdrbuf >> hdr;
    }
    catch (std::exception &e) {
        return -1;
    }

    // reject messages larger than MAX_SIZE
    if (hdr.nMessageSize > MAX_SIZE)
            return -1;

    // switch state to reading message data
    in_data = true;

    return nCopy;
}

int CNetMessage::readData(const char *pch, unsigned int nBytes)
{
    unsigned int nRemaining = hdr.nMessageSize - nDataPos;
    unsigned int nCopy = std::min(nRemaining, nBytes);

    if (vRecv.size() < nDataPos + nCopy) {
        // Allocate up to 256 KiB ahead, but never more than the total message size.
        vRecv.resize(std::min(hdr.nMessageSize, nDataPos + nCopy + 256 * 1024));
    }

    memcpy(&vRecv[nDataPos], pch, nCopy);
    nDataPos += nCopy;

    return nCopy;
}









// requires LOCK(cs_vSend)
void SocketSendData(CNode *pnode)
{
    std::deque<CSerializeData>::iterator it = pnode->vSendMsg.begin();

    while (it != pnode->vSendMsg.end()) {
        const CSerializeData &data = *it;
        assert(data.size() > pnode->nSendOffset);
        int nBytes = send(pnode->hSocket, &data[pnode->nSendOffset], data.size() - pnode->nSendOffset, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (nBytes > 0) {
            pnode->nLastSend = GetTime();
            pnode->nSendBytes += nBytes;
            pnode->nSendOffset += nBytes;
            pnode->RecordBytesSent(nBytes);
            if (pnode->nSendOffset == data.size()) {
                pnode->nSendOffset = 0;
                pnode->nSendSize -= data.size();
                it++;
            } else {
                // could not send full message; stop sending more
                break;
            }
        } else {
            if (nBytes < 0) {
                // error
                int nErr = WSAGetLastError();
                if (nErr != WSAEWOULDBLOCK && nErr != WSAEMSGSIZE && nErr != WSAEINTR && nErr != WSAEINPROGRESS)
                {
                    LogPrintf("socket send error %d\n", nErr);
                    pnode->CloseSocketDisconnect();
                }
            }
            // couldn't send anything at all
            break;
        }
    }

    if (it == pnode->vSendMsg.end()) {
        assert(pnode->nSendOffset == 0);
        assert(pnode->nSendSize == 0);
    }
    pnode->vSendMsg.erase(pnode->vSendMsg.begin(), it);
}

static list<CNode*> vNodesDisconnected;

void ThreadSocketHandler()
{
    unsigned int nPrevNodeCount = 0;

    while (true)
    {
        //
        // Disconnect nodes
        //
        {
            LOCK(cs_vNodes);
            // Disconnect unused nodes
            vector<CNode*> vNodesCopy = vNodes;
            BOOST_FOREACH(CNode* pnode, vNodesCopy)
            {
                if (pnode->fDisconnect ||
                    (pnode->GetRefCount() <= 0 && pnode->vRecvMsg.empty() && pnode->nSendSize == 0 && pnode->ssSend.empty()))
                {
                    // remove from vNodes
                    vNodes.erase(remove(vNodes.begin(), vNodes.end(), pnode), vNodes.end());

                    // release outbound grant (if any)
                    pnode->grantOutbound.Release();

                    // close socket and cleanup
                    pnode->CloseSocketDisconnect();

                    // hold in disconnected pool until all refs are released
                    if (pnode->fNetworkNode || pnode->fInbound)
                        pnode->Release();
                    vNodesDisconnected.push_back(pnode);
                }
            }
        }
        {
            // Delete disconnected nodes
            list<CNode*> vNodesDisconnectedCopy = vNodesDisconnected;
            BOOST_FOREACH(CNode* pnode, vNodesDisconnectedCopy)
            {
                // wait until threads are done using it
                if (pnode->GetRefCount() <= 0)
                {
                    bool fDelete = false;
                    {
                        TRY_LOCK(pnode->cs_vSend, lockSend);
                        if (lockSend)
                        {
                            TRY_LOCK(pnode->cs_vRecvMsg, lockRecv);
                            if (lockRecv)
                            {
                                TRY_LOCK(pnode->cs_inventory, lockInv);
                                if (lockInv)
                                    fDelete = true;
                            }
                        }
                    }
                    if (fDelete)
                    {
                        vNodesDisconnected.remove(pnode);
                        delete pnode;
                    }
                }
            }
        }
        if(vNodes.size() != nPrevNodeCount) {
            nPrevNodeCount = vNodes.size();
            uiInterface.NotifyNumConnectionsChanged(nPrevNodeCount);
        }


        //
        // Find which sockets have data to receive
        //
        struct timeval timeout;
        timeout.tv_sec  = 0;
        timeout.tv_usec = 50000; // frequency to poll pnode->vSend

        fd_set fdsetRecv;
        fd_set fdsetSend;
        fd_set fdsetError;
        FD_ZERO(&fdsetRecv);
        FD_ZERO(&fdsetSend);
        FD_ZERO(&fdsetError);
        SOCKET hSocketMax = 0;
        bool have_fds = false;

        BOOST_FOREACH(SOCKET hListenSocket, vhListenSocket) {
            FD_SET(hListenSocket, &fdsetRecv);
            hSocketMax = max(hSocketMax, hListenSocket);
            have_fds = true;
        }
        {
            LOCK(cs_vNodes);
            BOOST_FOREACH(CNode* pnode, vNodes)
            {
                if (pnode->hSocket == INVALID_SOCKET)
                    continue;
                {
                    TRY_LOCK(pnode->cs_vSend, lockSend);
                    if (lockSend) {
                        // do not read, if draining write queue
                        if (!pnode->vSendMsg.empty())
                            FD_SET(pnode->hSocket, &fdsetSend);
                        else
                            FD_SET(pnode->hSocket, &fdsetRecv);
                        FD_SET(pnode->hSocket, &fdsetError);
                        hSocketMax = max(hSocketMax, pnode->hSocket);
                        have_fds = true;
                    }
                }
            }
        }

        int nSelect = select(have_fds ? hSocketMax + 1 : 0,
                             &fdsetRecv, &fdsetSend, &fdsetError, &timeout);
        boost::this_thread::interruption_point();

        if (nSelect == SOCKET_ERROR)
        {
            if (have_fds)
            {
                int nErr = WSAGetLastError();
                LogPrintf("socket select error %d\n", nErr);
                for (unsigned int i = 0; i <= hSocketMax; i++)
                    FD_SET(i, &fdsetRecv);
            }
            FD_ZERO(&fdsetSend);
            FD_ZERO(&fdsetError);
            MilliSleep(timeout.tv_usec/1000);
        }


        //
        // Accept new connections
        //
        BOOST_FOREACH(SOCKET hListenSocket, vhListenSocket)
        if (hListenSocket != INVALID_SOCKET && FD_ISSET(hListenSocket, &fdsetRecv))
        {
            struct sockaddr_storage sockaddr;
            socklen_t len = sizeof(sockaddr);
            SOCKET hSocket = accept(hListenSocket, (struct sockaddr*)&sockaddr, &len);
            CAddress addr;
            int nInbound = 0;
            int nInboundSameIP = 0;

            if (hSocket != INVALID_SOCKET)
                if (!addr.SetSockAddr((const struct sockaddr*)&sockaddr))
                    LogPrintf("Warning: Unknown socket family\n");

            {
                LOCK(cs_vNodes);
                BOOST_FOREACH(CNode* pnode, vNodes)
                    if (pnode->fInbound)
                    {
                        nInbound++;
                        if ((CNetAddr)pnode->addr == (CNetAddr)addr)
                            nInboundSameIP++;
                    }
            }

            if (hSocket == INVALID_SOCKET)
            {
                int nErr = WSAGetLastError();
                if (nErr != WSAEWOULDBLOCK)
                    LogPrintf("socket error accept failed: %d\n", nErr);
            }
            else if (nInbound >= GetArg("-maxconnections", 125) - MAX_OUTBOUND_CONNECTIONS)
            {
                closesocket(hSocket);
            }
            else if (CNode::IsBanned(addr))
            {
                LogPrintf("connection from %s dropped (banned)\n", addr.ToString());
                closesocket(hSocket);
            }
            else if (nInboundSameIP >= MAX_INBOUND_PER_IP && !addr.IsLocal())
            {
                // One address could otherwise take every inbound slot. Two
                // wallets behind one internet connection still both fit.
                LogPrintf("connection from %s dropped (already %d from this address)\n", addr.ToString(), nInboundSameIP);
                closesocket(hSocket);
            }
            else
            {
                LogPrint("net", "accepted connection %s\n", addr.ToString());
                CNode* pnode = new CNode(hSocket, addr, "", true);
                pnode->AddRef();
                {
                    LOCK(cs_vNodes);
                    vNodes.push_back(pnode);
                }
            }
        }


        //
        // Service each socket
        //
        vector<CNode*> vNodesCopy;
        {
            LOCK(cs_vNodes);
            vNodesCopy = vNodes;
            BOOST_FOREACH(CNode* pnode, vNodesCopy)
                pnode->AddRef();
        }
        BOOST_FOREACH(CNode* pnode, vNodesCopy)
        {
            boost::this_thread::interruption_point();

            //
            // Receive
            //
            if (pnode->hSocket == INVALID_SOCKET)
                continue;
            if (FD_ISSET(pnode->hSocket, &fdsetRecv) || FD_ISSET(pnode->hSocket, &fdsetError))
            {
                TRY_LOCK(pnode->cs_vRecvMsg, lockRecv);
                if (lockRecv)
                {
                    if (pnode->GetTotalRecvSize() > ReceiveFloodSize()) {
                        if (!pnode->fDisconnect)
                            LogPrintf("socket recv flood control disconnect (%u bytes)\n", pnode->GetTotalRecvSize());
                        pnode->CloseSocketDisconnect();
                    }
                    else {
                        // typical socket buffer is 8K-64K
                        char pchBuf[0x10000];
                        int nBytes = recv(pnode->hSocket, pchBuf, sizeof(pchBuf), MSG_DONTWAIT);
                        if (nBytes > 0)
                        {
                            if (!pnode->ReceiveMsgBytes(pchBuf, nBytes))
                                pnode->CloseSocketDisconnect();
                            else if (!pnode->vRecvMsg.empty() && pnode->vRecvMsg.front().complete())
                                WakeMessageHandler();   // a whole message is waiting
                            pnode->nLastRecv = GetTime();
                            pnode->nRecvBytes += nBytes;
                            pnode->RecordBytesRecv(nBytes);
                        }
                        else if (nBytes == 0)
                        {
                            // socket closed gracefully
                            if (!pnode->fDisconnect)
                                LogPrint("net", "socket closed\n");
                            pnode->CloseSocketDisconnect();
                        }
                        else if (nBytes < 0)
                        {
                            // error
                            int nErr = WSAGetLastError();
                            if (nErr != WSAEWOULDBLOCK && nErr != WSAEMSGSIZE && nErr != WSAEINTR && nErr != WSAEINPROGRESS)
                            {
                                if (!pnode->fDisconnect)
                                    LogPrintf("socket recv error %d\n", nErr);
                                pnode->CloseSocketDisconnect();
                            }
                        }
                    }
                }
            }

            //
            // Send
            //
            if (pnode->hSocket == INVALID_SOCKET)
                continue;
            if (FD_ISSET(pnode->hSocket, &fdsetSend))
            {
                TRY_LOCK(pnode->cs_vSend, lockSend);
                if (lockSend)
                    SocketSendData(pnode);
            }

            //
            // Inactivity checking
            //
            int64_t nTime = GetTime();
            if (nTime - pnode->nTimeConnected > 60)
            {
                if (pnode->nLastRecv == 0 || pnode->nLastSend == 0)
                {
                    LogPrint("net", "socket no message in first 60 seconds, %d %d\n", pnode->nLastRecv != 0, pnode->nLastSend != 0);
                    pnode->fDisconnect = true;
                }
                else if (nTime - pnode->nLastSend > TIMEOUT_INTERVAL)
                {
                    LogPrintf("socket sending timeout: %ds\n", nTime - pnode->nLastSend);
                    pnode->fDisconnect = true;
                }
                else if (nTime - pnode->nLastRecv > (pnode->nVersion > BIP0031_VERSION ? TIMEOUT_INTERVAL : 90*60))
                {
                    LogPrintf("socket receive timeout: %ds\n", nTime - pnode->nLastRecv);
                    pnode->fDisconnect = true;
                }
                else if (pnode->nPingNonceSent && pnode->nPingUsecStart + TIMEOUT_INTERVAL * 1000000 < GetTimeMicros())
                {
                    LogPrintf("ping timeout: %fs\n", 0.000001 * (GetTimeMicros() - pnode->nPingUsecStart));
                    pnode->fDisconnect = true;
                }
            }
        }
        {
            LOCK(cs_vNodes);
            BOOST_FOREACH(CNode* pnode, vNodesCopy)
                pnode->Release();
        }
    }
}









#ifdef USE_UPNP
void ThreadMapPort()
{
    std::string port = strprintf("%u", GetListenPort());
    const char * multicastif = 0;
    const char * minissdpdpath = 0;
    struct UPNPDev * devlist = 0;
    char lanaddr[64];

#ifndef UPNPDISCOVER_SUCCESS
    /* miniupnpc 1.5 */
    devlist = upnpDiscover(2000, multicastif, minissdpdpath, 0);
#elif MINIUPNPC_API_VERSION < 14
    /* miniupnpc 1.6 */
    int error = 0;
    devlist = upnpDiscover(2000, multicastif, minissdpdpath, 0, 0, &error);
#else
    /* miniupnpc 1.9.20150730 */
    int error = 0;
    // TTL 4 (was 2): how many router hops the search for the router may
    // cross; 4 also finds a router behind an extra router
    devlist = upnpDiscover(2000, multicastif, minissdpdpath, 0, 0, 4, &error);
#endif

    struct UPNPUrls urls;
    struct IGDdatas data;
    int r;

#if MINIUPNPC_API_VERSION >= 18
    /* miniupnpc 2.2.8 added a WAN address out-parameter */
    char wanaddr[64];
    r = UPNP_GetValidIGD(devlist, &urls, &data, lanaddr, sizeof(lanaddr), wanaddr, sizeof(wanaddr));
#else
    r = UPNP_GetValidIGD(devlist, &urls, &data, lanaddr, sizeof(lanaddr));
#endif
    if (r == 1)
    {
        if (fDiscover) {
            char externalIPAddress[40];
            r = UPNP_GetExternalIPAddress(urls.controlURL, data.first.servicetype, externalIPAddress);
            if(r != UPNPCOMMAND_SUCCESS)
                LogPrintf("UPnP: GetExternalIPAddress() returned %d\n", r);
            else
            {
                if(externalIPAddress[0])
                {
                    LogPrintf("UPnP: ExternalIPAddress = %s\n", externalIPAddress);
                    AddLocal(CNetAddr(externalIPAddress), LOCAL_UPNP);
                }
                else
                    LogPrintf("UPnP: GetExternalIPAddress failed.\n");
            }
        }

        string strDesc = "LiteDoge " + FormatFullVersion();

        try {
          while (true) {
#ifndef UPNPDISCOVER_SUCCESS
                /* miniupnpc 1.5 */
                r = UPNP_AddPortMapping(urls.controlURL, data.first.servicetype,
                                    port.c_str(), port.c_str(), lanaddr, strDesc.c_str(), "TCP", 0);
#else
                /* miniupnpc 1.6 */
                r = UPNP_AddPortMapping(urls.controlURL, data.first.servicetype,
                                    port.c_str(), port.c_str(), lanaddr, strDesc.c_str(), "TCP", 0, "0");
#endif

                if(r!=UPNPCOMMAND_SUCCESS)
                    LogPrintf("AddPortMapping(%s, %s, %s) failed with code %d (%s)\n",
                        port, port, lanaddr, r, strupnperror(r));
                else
                    LogPrintf("UPnP Port Mapping successful.\n");;

                MilliSleep(20*60*1000); // Refresh every 20 minutes
            }
        }
        catch (boost::thread_interrupted)
        {
            r = UPNP_DeletePortMapping(urls.controlURL, data.first.servicetype, port.c_str(), "TCP", 0);
            LogPrintf("UPNP_DeletePortMapping() returned : %d\n", r);
            freeUPNPDevlist(devlist); devlist = 0;
            FreeUPNPUrls(&urls);
            throw;
        }
    } else {
        LogPrintf("No valid UPnP IGDs found\n");
        freeUPNPDevlist(devlist); devlist = 0;
        if (r != 0)
            FreeUPNPUrls(&urls);
    }
}

void MapPort(bool fUseUPnP)
{
    static boost::thread* upnp_thread = NULL;

    if (fUseUPnP)
    {
        if (upnp_thread) {
            upnp_thread->interrupt();
            upnp_thread->join();
            delete upnp_thread;
        }
        upnp_thread = new boost::thread(boost::bind(&TraceThread<void (*)()>, "upnp", &ThreadMapPort));
    }
    else if (upnp_thread) {
        upnp_thread->interrupt();
        upnp_thread->join();
        delete upnp_thread;
        upnp_thread = NULL;
    }
}

#else
void MapPort(bool)
{
    // Intentionally left blank.
}
#endif

// DNS seeds
// Each pair gives a source name and a seed name.
// The first name is used as information source for addrman.
// The second name should resolve to a list of seed addresses.
static const char *strMainNetDNSSeed[][2] = {
    {"cloud.litedoge.info", "node.litedoge.info"},
    {"seed01", "seed01.litedogeofficial.org"},
    {"seed01", "seed01.litedogeofficial.org"},
    {"seed02", "seed02.litedogeofficial.org"},
    {"seed03", "seed03.litedogeofficial.org"},
    {"seed04", "seed04.litedogeofficial.org"},
    {"seed05", "seed05.litedogeofficial.org"},
    {"seed06", "seed06.litedogeofficial.org"},
    {"seed07", "seed07.litedogeofficial.org"},
    {"seed08", "seed08.litedogeofficial.org"},
    {"lab-node0", "ldoge0..nerdlabs.dev"},
    {"lab-node1", "ldoge1.nerdlabs.dev"},
    {"lab-node2", "ldoge2.nerdlabs.dev"}


};


static int QueryDNSSeeds(vector<CAddress> *pvFound = NULL);

void ThreadDNSAddressSeed()
{
    // goal: only query DNS seeds if address need is acute
    if ((addrman.size() > 0) &&
        (!GetBoolArg("-forcednsseed", false))) {
        MilliSleep(11 * 1000);

        LOCK(cs_vNodes);
        if (vNodes.size() >= 2) {
            LogPrintf("P2P peers available. Skipped DNS seeding.\n");
            return;
        }
    }

    int found = QueryDNSSeeds();
    LogPrintf("%d addresses found from DNS seeds\n", found);
}

// Look the DNS seed names up and add what they return to the address book.
// Returns how many addresses were found.
static int QueryDNSSeeds(vector<CAddress> *pvFound)
{
    const vector<CDNSSeedData> &vSeeds = Params().DNSSeeds();
    int found = 0;

    LogPrintf("Loading addresses from DNS seeds (could take a while)\n");

    BOOST_FOREACH(const CDNSSeedData &seed, vSeeds) {
        if (HaveNameProxy()) {
            AddOneShot(seed.host);
        } else {
            vector<CNetAddr> vIPs;
            vector<CAddress> vAdd;
            if (LookupHost(seed.host.c_str(), vIPs))
            {
                BOOST_FOREACH(CNetAddr& ip, vIPs)
                {
                    int nOneDay = 24*3600;
                    CAddress addr = CAddress(CService(ip, Params().GetDefaultPort()));
                    addr.nTime = GetTime() - 3*nOneDay - GetRand(4*nOneDay); // use a random age between 3 and 7 days old
                    vAdd.push_back(addr);
                    found++;
                }
            }
            addrman.Add(vAdd, CNetAddr(seed.name, true));
            if (pvFound)
                pvFound->insert(pvFound->end(), vAdd.begin(), vAdd.end());
        }
    }
    return found;
}

void DumpAddresses()
{
    int64_t nStart = GetTimeMillis();

    CAddrDB adb;
    adb.Write(addrman);

    LogPrint("net", "Flushed %d addresses to peers.dat  %dms\n",
           addrman.size(), GetTimeMillis() - nStart);
}

void static ProcessOneShot()
{
    string strDest;
    {
        LOCK(cs_vOneShots);
        if (vOneShots.empty())
            return;
        strDest = vOneShots.front();
        vOneShots.pop_front();
    }
    CAddress addr;
    CSemaphoreGrant grant(*semOutbound, true);
    if (grant) {
        if (!OpenNetworkConnection(addr, &grant, strDest.c_str(), true))
            AddOneShot(strDest);
    }
}

void ThreadOpenConnections()
{
    // Connect to specific addresses
    if (mapArgs.count("-connect") && mapMultiArgs["-connect"].size() > 0)
    {
        for (int64_t nLoop = 0;; nLoop++)
        {
            ProcessOneShot();
            BOOST_FOREACH(string strAddr, mapMultiArgs["-connect"])
            {
                CAddress addr;
                OpenNetworkConnection(addr, NULL, strAddr.c_str());
                for (int i = 0; i < 10 && i < nLoop; i++)
                {
                    MilliSleep(500);
                }
            }
            MilliSleep(500);
        }
    }

    // Initiate network connections
    int64_t nStart = GetTime();
    while (true)
    {
        ProcessOneShot();

        MilliSleep(500);

        CSemaphoreGrant grant(*semOutbound);
        boost::this_thread::interruption_point();

        // Add seed nodes if DNS seeds are all down (an infrastructure attack?).
        if (addrman.size() == 0 && (GetTime() - nStart > 5)) {
            static bool done = false;
            if (!done) {
                LogPrintf("Adding fixed seed nodes as DNS doesn't seem to be available.\n");
                addrman.Add(Params().FixedSeeds(), CNetAddr("127.0.0.1"));
                done = true;
            }
        }

        //
        // Choose an address to connect to based on most recently seen
        //
        CAddress addrConnect;

        // Only connect out to one peer per network group (/16 for IPv4).
        // Do this here so we don't have to critsect vNodes inside mapAddresses critsect.
        int nOutbound = 0;
        set<vector<unsigned char> > setConnected;
        {
            LOCK(cs_vNodes);
            BOOST_FOREACH(CNode* pnode, vNodes) {
                if (!pnode->fInbound) {
                    setConnected.insert(pnode->addr.GetGroup());
                    nOutbound++;
                }
            }
        }

        int64_t nANow = GetAdjustedTime();

        int nTries = 0;
        while (true)
        {
            // use an nUnkBias between 10 (no outgoing connections) and 90 (8 outgoing connections)
            CAddress addr = addrman.Select(10 + min(nOutbound,8)*10);

            // if we selected an invalid address, restart
            if (!addr.IsValid() || setConnected.count(addr.GetGroup()) || IsLocal(addr))
                break;

            // If we didn't find an appropriate destination after trying 100 addresses fetched from addrman,
            // stop this loop, and let the outer loop run again (which sleeps, adds seed nodes, recalculates
            // already-connected network ranges, ...) before trying new addrman addresses.
            nTries++;
            if (nTries > 100)
                break;

            if (IsLimited(addr))
                continue;

            // only consider very recently tried nodes after 30 failed attempts
            if (nANow - addr.nLastTry < 600 && nTries < 30)
                continue;

            // do not allow non-default ports, unless after 50 invalid addresses selected already
            if (addr.GetPort() != Params().GetDefaultPort() && nTries < 50)
                continue;

            addrConnect = addr;
            break;
        }

        if (addrConnect.IsValid())
            OpenNetworkConnection(addrConnect, &grant);
    }
}

// "Find more peers" (two buttons on the Peers tab, and the findpeers RPC).
// Instead of the normal pace of one address every few seconds, try a list of
// addresses many at a time, ignoring the usual "tried in the last 10 minutes"
// wait:
//   FIND_PEERS_SEEDS: the DNS seeds (looked up again) and the built-in seed nodes
//   FIND_PEERS_ALL:   every address in the address book (peers.dat), ones we
//                     have connected to before first
// Uses the same outbound slots and rules as normal connections (one peer per
// network group, bans), and stops when the slots are full, the list runs out
// or the time limit passes.
static CCriticalSection cs_findPeers;
static bool fFindingPeers = false;
static int nFindPeersWorkers = 0;
static int64_t nFindPeersStarted = 0, nFindPeersMaxSeconds = 0;
static vector<CAddress> vFindPeersQueue;
static int nFindPeersTried = 0, nFindPeersConnected = 0;
static const int FIND_PEERS_WORKERS = 16;

static bool FindPeersNext(CAddress &addrRet)
{
    LOCK(cs_findPeers);
    if (vFindPeersQueue.empty() || GetTime() - nFindPeersStarted > nFindPeersMaxSeconds)
        return false;
    addrRet = vFindPeersQueue.back();
    vFindPeersQueue.pop_back();
    nFindPeersTried++;
    return true;
}

static void ThreadFindPeersWorker()
{
    RenameThread("litedoge-findpeers");
    CAddress addr;
    while (!ShutdownRequested() && semOutbound && FindPeersNext(addr))
    {
        // skip groups we already have a peer in (checked here, as another
        // worker may have just connected to one)
        bool fHaveGroup = false;
        {
            LOCK(cs_vNodes);
            BOOST_FOREACH(CNode* pnode, vNodes)
                if (!pnode->fInbound && pnode->addr.GetGroup() == addr.GetGroup())
                    fHaveGroup = true;
        }
        if (fHaveGroup)
            continue;
        CSemaphoreGrant grant(*semOutbound, true);
        if (!grant)
            break; // outbound slots are full: nothing more to do
        if (OpenNetworkConnection(addr, &grant)) {
            LOCK(cs_findPeers);
            nFindPeersConnected++;
        }
    }
    LOCK(cs_findPeers);
    if (--nFindPeersWorkers == 0) {
        LogPrintf("Find more peers: tried %d addresses, connected to %d\n", nFindPeersTried, nFindPeersConnected);
        vFindPeersQueue.clear();
        fFindingPeers = false;
    }
}

static void ThreadFindPeers(int nMode)
{
    RenameThread("litedoge-findpeers");
    vector<CAddress> vList;
    if (nMode == FIND_PEERS_SEEDS) {
        LogPrintf("Find more peers: trying the seed nodes\n");
        QueryDNSSeeds(&vList);
        const vector<CAddress> &vFixed = Params().FixedSeeds();
        vList.insert(vList.end(), vFixed.begin(), vFixed.end());
        addrman.Add(vFixed, CNetAddr("127.0.0.1"));
    } else {
        LogPrintf("Find more peers: trying every known address\n");
        vList = addrman.GetAll();
    }

    // drop duplicates and ones we can't use, keeping the order
    set<CService> setSeen;
    vector<CAddress> vQueue;
    BOOST_FOREACH(const CAddress &addr, vList) {
        if (!addr.IsValid() || !addr.IsRoutable() || IsLocal(addr) || IsLimited(addr) || !setSeen.insert(addr).second)
            continue;
        vQueue.push_back(addr);
    }
    reverse(vQueue.begin(), vQueue.end()); // workers take from the back

    LOCK(cs_findPeers);
    vFindPeersQueue.swap(vQueue);
    LogPrintf("Find more peers: %u addresses to try\n", (unsigned)vFindPeersQueue.size());
    nFindPeersWorkers = 0;
    for (int i = 0; i < FIND_PEERS_WORKERS; i++) {
        try {
            boost::thread(&ThreadFindPeersWorker).detach();
            nFindPeersWorkers++;
        } catch (...) {
            break; // couldn't start another thread: go with the ones we have
        }
    }
    if (nFindPeersWorkers == 0) {
        vFindPeersQueue.clear();
        fFindingPeers = false;
    }
}

bool FindMorePeersNow(int nMode)
{
    // not before networking has started, and not with -connect (only those peers)
    if (semOutbound == NULL || (mapArgs.count("-connect") && mapMultiArgs["-connect"].size() > 0))
        return false;
    {
        LOCK(cs_findPeers);
        if (fFindingPeers)
            return false;
        fFindingPeers = true;
        nFindPeersStarted = GetTime();
        nFindPeersMaxSeconds = (nMode == FIND_PEERS_SEEDS) ? 60 : 300;
        nFindPeersTried = nFindPeersConnected = 0;
        nFindPeersWorkers = 0;
    }
    try {
        boost::thread(boost::bind(&ThreadFindPeers, nMode)).detach();
    } catch (...) {
        LOCK(cs_findPeers);
        fFindingPeers = false;
        return false;
    }
    return true;
}

bool IsFindingPeers()
{
    LOCK(cs_findPeers);
    return fFindingPeers;
}

// Wait (up to ~7 s, longer than one connect attempt) for "Find more peers"
// workers to finish, so none is still connecting while the node shuts down
static void WaitForFindPeers()
{
    {
        LOCK(cs_findPeers);
        vFindPeersQueue.clear();
    }
    for (int i = 0; i < 70 && IsFindingPeers(); i++)
        MilliSleep(100);
}

void ThreadOpenAddedConnections()
{
    {
        LOCK(cs_vAddedNodes);
        vAddedNodes = mapMultiArgs["-addnode"];
    }

    if (HaveNameProxy()) {
        while(true) {
            list<string> lAddresses(0);
            {
                LOCK(cs_vAddedNodes);
                BOOST_FOREACH(string& strAddNode, vAddedNodes)
                    lAddresses.push_back(strAddNode);
            }
            BOOST_FOREACH(string& strAddNode, lAddresses) {
                CAddress addr;
                CSemaphoreGrant grant(*semOutbound);
                OpenNetworkConnection(addr, &grant, strAddNode.c_str());
                MilliSleep(500);
            }
            MilliSleep(120000); // Retry every 2 minutes
        }
    }

    for (unsigned int i = 0; true; i++)
    {
        list<string> lAddresses(0);
        {
            LOCK(cs_vAddedNodes);
            BOOST_FOREACH(string& strAddNode, vAddedNodes)
                lAddresses.push_back(strAddNode);
        }

        list<vector<CService> > lservAddressesToAdd(0);
        BOOST_FOREACH(string& strAddNode, lAddresses)
        {
            vector<CService> vservNode(0);
            if(Lookup(strAddNode.c_str(), vservNode, Params().GetDefaultPort(), fNameLookup, 0))
            {
                lservAddressesToAdd.push_back(vservNode);
                {
                    LOCK(cs_setservAddNodeAddresses);
                    BOOST_FOREACH(CService& serv, vservNode)
                        setservAddNodeAddresses.insert(serv);
                }
            }
        }
        // Attempt to connect to each IP for each addnode entry until at least one is successful per addnode entry
        // (keeping in mind that addnode entries can have many IPs if fNameLookup)
        {
            LOCK(cs_vNodes);
            BOOST_FOREACH(CNode* pnode, vNodes)
                for (list<vector<CService> >::iterator it = lservAddressesToAdd.begin(); it != lservAddressesToAdd.end(); it++)
                    BOOST_FOREACH(CService& addrNode, *(it))
                        if (pnode->addr == addrNode)
                        {
                            it = lservAddressesToAdd.erase(it);
                            it--;
                            break;
                        }
        }
        BOOST_FOREACH(vector<CService>& vserv, lservAddressesToAdd)
        {
            CSemaphoreGrant grant(*semOutbound);
            OpenNetworkConnection(CAddress(vserv[i % vserv.size()]), &grant);
            MilliSleep(500);
        }
        MilliSleep(120000); // Retry every 2 minutes
    }
}

// if successful, this moves the passed grant to the constructed node
bool OpenNetworkConnection(const CAddress& addrConnect, CSemaphoreGrant *grantOutbound, const char *strDest, bool fOneShot)
{
    //
    // Initiate outbound network connection
    //
    boost::this_thread::interruption_point();
    if (!strDest)
        if (IsLocal(addrConnect) ||
            FindNode((CNetAddr)addrConnect) || CNode::IsBanned(addrConnect) ||
            FindNode(addrConnect.ToStringIPPort().c_str()))
            return false;
    if (strDest && FindNode(strDest))
        return false;

    CNode* pnode = ConnectNode(addrConnect, strDest);
    boost::this_thread::interruption_point();

    if (!pnode)
        return false;
    if (grantOutbound)
        grantOutbound->MoveTo(pnode->grantOutbound);
    pnode->fNetworkNode = true;
    if (fOneShot)
        pnode->fOneShot = true;

    return true;
}


// Client version a peer announced in its sub-version, e.g. "/LiteDoge:3.6.1.1/"
// gives 3060101 (major*1000000 + minor*10000 + revision*100 + build); 0 if it
// can't be read
static int PeerClientVersion(const CNode *pnode) {
    const std::string& s = pnode->strSubVer;
    size_t pos = s.rfind(':');
    if (pos == std::string::npos)
        return 0;
    int nMajor = 0, nMinor = 0, nRevision = 0, nBuild = 0;
    if (sscanf(s.c_str() + pos + 1, "%d.%d.%d.%d", &nMajor, &nMinor, &nRevision, &nBuild) < 2)
        return 0;
    return nMajor * 1000000 + nMinor * 10000 + nRevision * 100 + nBuild;
}

// Is this peer new enough that we prefer to download from it? 3.6.1.1+ send
// 500 blocks per request (3.6.1.0 sent 50). A threshold, not "highest wins":
// every peer at or above MIN_SYNC_PEER_VERSION counts the same, so claiming a
// made-up higher version gains nothing.
static bool IsPreferredSyncVersion(const CNode *pnode) {
    return PeerClientVersion(pnode) >= MIN_SYNC_PEER_VERSION;
}

// A peer's network distance in microseconds: the best (lowest) ping we've
// measured to it. Not the latest ping: a pong waits behind every block queued
// ahead of it, so while we're busy checking a batch of blocks the latest ping
// to the peer we download from can read a minute or more, however close it is.
// Not measured yet: UNKNOWN_PING_USEC, so a peer we know is close beats one we
// know nothing about.
static const int64_t UNKNOWN_PING_USEC = 2 * 1000000;
static int64_t PeerPingUsec(const CNode *pnode) {
    if (pnode->nMinPingUsecTime > 0)
        return pnode->nMinPingUsecTime;
    if (pnode->nPingUsecTime > 0)
        return pnode->nPingUsecTime;
    return UNKNOWN_PING_USEC;
}

// Among peers of the same version tier, the lowest ping wins; equal pings
// (rare), the one we heard from most recently
static bool BetterSyncPeer(const CNode *a, const CNode *b) {
    int64_t pa = PeerPingUsec(a), pb = PeerPingUsec(b);
    if (pa != pb)
        return pa < pb;
    return a->nLastRecv > b->nLastRecv;
}

bool fCatchingUp = false;

// Wakes the message handler as soon as new data arrives, instead of letting
// it finish a 100 ms nap: during sync, blocks arrive one by one and each one
// used to wait up to 100 ms before being processed.
static boost::mutex mutexMsgProc;
static boost::condition_variable condMsgProc;
static bool fMsgProcWake = false;

static void WakeMessageHandler()
{
    {
        boost::lock_guard<boost::mutex> lock(mutexMsgProc);
        fMsgProcWake = true;
    }
    condMsgProc.notify_one();
}

bool IsSyncNode(const CNode* pnode) {
    return pnode == pnodeSync;
}

// The highest height a peer could honestly have right now. A peer's height
// starts as the number it sends when it connects and nothing proves it, so a
// peer could claim any height. Blocks can't be made much faster than the target
// spacing, so a claim is capped at our tip plus the blocks that could have been
// made since our tip's time (at a quarter of the 64 s target spacing), plus a
// little slack. Once we're synced (tip a few minutes old) the cap sits just
// above our own height, so made-up heights can't make us think we're behind.
static const int64_t PLAUSIBLE_BLOCK_SECONDS = 16;
static const int PLAUSIBLE_HEIGHT_SLACK = 100;

static int MaxPlausibleHeight() {
    int nHeight = nBestHeightUI;          // atomics: safe from any thread
    int64_t nTipTime = nBestTimeUI;
    if (nHeight < 0)
        return std::numeric_limits<int>::max();
    int64_t nElapsed = std::max((int64_t)0, GetAdjustedTime() - nTipTime);
    int64_t nMax = (int64_t)nHeight + nElapsed / PLAUSIBLE_BLOCK_SECONDS + PLAUSIBLE_HEIGHT_SLACK;
    return (int)std::min(nMax, (int64_t)std::numeric_limits<int>::max());
}

// A peer's height as far as we believe it
static int PeerHeight(const CNode *pnode) {
    return std::min(pnode->nKnownHeight, MaxPlausibleHeight());
}

static int AgreedPeerHeight(const vector<CNode*> &vNodes, bool fUseAvoided, int64_t nNow);

// The chain height our peers agree on (see AgreedPeerHeight), for the GUI
int GetBestPeerHeight() {
    LOCK(cs_vNodes);
    int nAgreed = AgreedPeerHeight(vNodes, false, GetTime());
    if (nAgreed < 0)
        nAgreed = AgreedPeerHeight(vNodes, true, GetTime());
    return nAgreed;
}

void ReleaseSyncNode(CNode* pnode, int64_t nSeconds) {
    pnode->nSyncAvoidUntil = GetTime() + nSeconds;
    pnode->nSyncReleases++;
    pnode->ResetBlockPrefetch();
    if (pnode == pnodeSync)
        pnodeSync = NULL;   // ThreadMessageHandler picks a new one
}

// Can we download blocks from this peer at all?
static bool CanSyncFrom(const CNode *pnode) {
    return !pnode->fClient && !pnode->fOneShot &&
           !pnode->fDisconnect && pnode->fSuccessfullyConnected &&
           (pnode->nVersion < NOBLKS_VERSION_START || pnode->nVersion >= NOBLKS_VERSION_END);
}

// The chain height our peers agree on: the tallest height that at least two
// usable peers in different network groups (/16s) report, within
// SYNC_HEIGHT_SLACK of each other. A lone peer far above everyone else is
// usually on its own fork, and several connections from one network are
// probably one operator, so neither counts on its own. With one usable peer,
// that peer's height. Heights are capped at what's plausible (PeerHeight).
static bool HeightGreater(const std::pair<int, std::vector<unsigned char> >& a,
                          const std::pair<int, std::vector<unsigned char> >& b) {
    return a.first > b.first;
}

static int AgreedPeerHeight(const vector<CNode*> &vNodes, bool fUseAvoided, int64_t nNow) {
    std::vector<std::pair<int, std::vector<unsigned char> > > vHeights;
    BOOST_FOREACH(CNode* pnode, vNodes) {
        if (!CanSyncFrom(pnode) || (pnode->nSyncAvoidUntil > nNow) != fUseAvoided)
            continue;
        vHeights.push_back(std::make_pair(PeerHeight(pnode), pnode->addr.GetGroup()));
    }
    if (vHeights.empty())
        return -1;
    std::sort(vHeights.begin(), vHeights.end(), HeightGreater);
    if (vHeights.size() == 1)
        return vHeights[0].first;
    for (size_t i = 0; i < vHeights.size(); i++)
        for (size_t j = i + 1; j < vHeights.size() && vHeights[i].first - vHeights[j].first <= SYNC_HEIGHT_SLACK; j++)
            if (vHeights[j].second != vHeights[i].second)
                return vHeights[i].first;
    return vHeights[1].first;   // no two networks agree: don't trust the tallest alone
}

// Is this peer's height believable next to the others (not a lone outlier)?
static bool HeightAgreed(const CNode *pnode, int nAgreed) {
    return PeerHeight(pnode) <= nAgreed + SYNC_HEIGHT_SLACK;
}

// Pick the peer to download blocks from. Height comes first: only peers within
// SYNC_HEIGHT_SLACK blocks of the height peers agree on are considered, so a new
// node neither latches onto a node that is itself still syncing nor follows a
// lone peer on a much taller fork.
// Then version: a 3.6.1.1+ peer (MIN_SYNC_PEER_VERSION) is always used if there
// is one, even one we gave up on a little while ago; an older wallet only when
// no 3.6.1.1+ peer can serve us at all. Within a tier, the lowest best ping wins.
static const int MAX_PREFERRED_RETRIES = 3;
static int64_t nSyncNodeSince = 0;   // when the current sync peer was picked
void static StartSync(const vector<CNode*> &vNodes) {
    // fImporting and fReindex are accessed out of cs_main here, but only
    // as an optimization - they are checked again in SendMessages.
    if (fImporting || fReindex)
        return;

    // Passes, best first: preferred peers, then preferred peers we recently
    // gave up on (see ReleaseSyncNode) unless they've failed us
    // MAX_PREFERRED_RETRIES times, then older peers, then any peer we gave up on.
    int64_t nNow = GetTime();
    for (int nPass = 0; nPass < 4; nPass++) {
        bool fPreferredOnly = (nPass < 2);
        bool fUseAvoided = (nPass % 2 == 1);

        int nMaxHeight = AgreedPeerHeight(vNodes, fUseAvoided, nNow);
        if (nMaxHeight < 0 && fUseAvoided)
            nMaxHeight = AgreedPeerHeight(vNodes, false, nNow);
        if (nMaxHeight <= nBestHeight - 144)
            continue;

        CNode *pnodeNewSync = NULL;
        BOOST_FOREACH(CNode* pnode, vNodes) {
            if (!CanSyncFrom(pnode) || (pnode->nSyncAvoidUntil > nNow) != fUseAvoided)
                continue;
            if (fPreferredOnly && (!IsPreferredSyncVersion(pnode) ||
                                   (fUseAvoided && pnode->nSyncReleases >= MAX_PREFERRED_RETRIES)))
                continue;
            if (!fPreferredOnly && nPass == 2 && IsPreferredSyncVersion(pnode))
                continue;
            if (PeerHeight(pnode) <= nBestHeight - 144 ||
                PeerHeight(pnode) < nMaxHeight - SYNC_HEIGHT_SLACK ||
                !HeightAgreed(pnode, nMaxHeight))
                continue;
            if (pnodeNewSync == NULL || BetterSyncPeer(pnode, pnodeNewSync))
                pnodeNewSync = pnode;
        }
        if (pnodeNewSync) {
            LogPrintf("sync: downloading from %s (%s) height %d, ping %d ms, agreed peer height %d, us %d\n",
                      pnodeNewSync->addrName, pnodeNewSync->strSubVer, pnodeNewSync->nKnownHeight,
                      (int)(PeerPingUsec(pnodeNewSync) / 1000), nMaxHeight, nBestHeight);
            pnodeNewSync->fStartSync = true;
            pnodeSync = pnodeNewSync;
            nSyncNodeSince = nNow;
            return;
        }
    }
}

// The sync peer is older than MIN_SYNC_PEER_VERSION but a preferred peer that
// can serve us is connected (even one we gave up on earlier, unless it has
// failed us MAX_PREFERRED_RETRIES times): switch to it.
// Only ever from old to new, so it can't flip back and forth.
void static UpgradeSyncNodeIfOld(const vector<CNode*> &vNodes) {
    if (fImporting || fReindex || pnodeSync == NULL || IsPreferredSyncVersion(pnodeSync))
        return;
    int64_t nNow = GetTime();
    int nAgreed = AgreedPeerHeight(vNodes, false, nNow);
    BOOST_FOREACH(CNode* pnode, vNodes) {
        if (pnode == pnodeSync || !CanSyncFrom(pnode) ||
            !IsPreferredSyncVersion(pnode) || !HeightAgreed(pnode, nAgreed) ||
            PeerHeight(pnode) <= nBestHeight ||
            (pnode->nSyncAvoidUntil > nNow && pnode->nSyncReleases >= MAX_PREFERRED_RETRIES))
            continue;
        LogPrintf("sync: %s (%s) is older than the preferred version, switching to %s (%s)\n",
                  pnodeSync->addrName, pnodeSync->strSubVer, pnode->addrName, pnode->strSubVer);
        pnode->nSyncAvoidUntil = 0;
        ReleaseSyncNode(pnodeSync, 10 * 60);
        StartSync(vNodes);
        return;
    }
}

// Another peer of the same or a newer version tier is much closer than the
// sync peer (best pings: at most half, and at least PING_SWITCH_MARGIN_USEC
// less): move to it. Only after the sync peer has had SYNC_PING_SETTLE seconds,
// so pings have been measured, and the peer left is avoided for 10 minutes, so
// this can't flip back and forth.
static const int64_t PING_SWITCH_MARGIN_USEC = 250 * 1000;
static const int64_t SYNC_PING_SETTLE = 2 * 60;
void static SwitchIfSyncNodeSlow(const vector<CNode*> &vNodes) {
    if (fImporting || fReindex || pnodeSync == NULL)
        return;
    int64_t nNow = GetTime();
    if (nNow - nSyncNodeSince < SYNC_PING_SETTLE)
        return;
    int64_t nSyncPing = PeerPingUsec(pnodeSync);
    bool fSyncPreferred = IsPreferredSyncVersion(pnodeSync);
    int nAgreed = AgreedPeerHeight(vNodes, false, nNow);
    CNode *pnodeBest = NULL;
    BOOST_FOREACH(CNode* pnode, vNodes) {
        if (pnode == pnodeSync || !CanSyncFrom(pnode) || pnode->nSyncAvoidUntil > nNow ||
            (fSyncPreferred && !IsPreferredSyncVersion(pnode)) ||
            !HeightAgreed(pnode, nAgreed) || PeerHeight(pnode) <= nBestHeight ||
            pnode->nMinPingUsecTime <= 0)
            continue;
        int64_t nPing = PeerPingUsec(pnode);
        if (nPing * 2 <= nSyncPing && nSyncPing - nPing >= PING_SWITCH_MARGIN_USEC &&
            (pnodeBest == NULL || nPing < PeerPingUsec(pnodeBest)))
            pnodeBest = pnode;
    }
    if (pnodeBest == NULL)
        return;
    LogPrintf("sync: %s best ping %d ms, %s (%s) is closer at %d ms, switching\n",
              pnodeSync->addrName, (int)(nSyncPing / 1000),
              pnodeBest->addrName, pnodeBest->strSubVer, (int)(PeerPingUsec(pnodeBest) / 1000));
    ReleaseSyncNode(pnodeSync, 10 * 60);
    StartSync(vNodes);
}

// Catching up from an older wallet because no 3.6.1.1+ peer is connected:
// every couple of minutes, drop one older outbound peer that we aren't
// downloading from, so the connection thread dials a fresh address and may find
// a newer node. The newest older peer goes, so one slot keeps cycling while the
// long-standing peers stay. Inbound peers, the sync peer and preferred peers
// are never dropped, and at least 4 outbound connections stay up.
static const int64_t SEEK_PREFERRED_INTERVAL = 2 * 60;
void static SeekPreferredSyncPeer(const vector<CNode*> &vNodes) {
    static int64_t nLastSeek = 0;
    if (fImporting || fReindex || !fCatchingUp || pnodeSync == NULL || IsPreferredSyncVersion(pnodeSync))
        return;
    int64_t nNow = GetTime();
    if (nNow - nLastSeek < SEEK_PREFERRED_INTERVAL)
        return;
    int nOutbound = 0;
    CNode *pnodeDrop = NULL;
    BOOST_FOREACH(CNode* pnode, vNodes) {
        if (pnode->fDisconnect || !pnode->fSuccessfullyConnected)
            continue;
        if (IsPreferredSyncVersion(pnode))
            return;                 // UpgradeSyncNodeIfOld will move to it
        if (pnode->fInbound)
            continue;
        nOutbound++;
        // the newest connection, so the long-standing peers stay
        if (pnode != pnodeSync && !pnode->fOneShot && (pnodeDrop == NULL || pnode->nTimeConnected > pnodeDrop->nTimeConnected))
            pnodeDrop = pnode;
    }
    nLastSeek = nNow;
    if (pnodeDrop == NULL || nOutbound <= 4)
        return;
    LogPrintf("sync: no 3.6.1.1+ peer connected, dropping %s (%s) to look for one\n",
              pnodeDrop->addrName, pnodeDrop->strSubVer);
    pnodeDrop->fDisconnect = true;
}

// The sync peer has sent every block it is known to have. If another usable
// peer is clearly further ahead, move to it now rather than waiting for the
// stall watchdog (which takes a couple of minutes to give up).
void static SwitchIfSyncNodeExhausted(const vector<CNode*> &vNodes) {
    if (fImporting || fReindex || pnodeSync == NULL || PeerHeight(pnodeSync) > nBestHeight)
        return;
    int64_t nNow = GetTime();
    int nAgreed = AgreedPeerHeight(vNodes, false, nNow);
    BOOST_FOREACH(CNode* pnode, vNodes) {
        if (pnode == pnodeSync || !CanSyncFrom(pnode) || pnode->nSyncAvoidUntil > nNow ||
            !HeightAgreed(pnode, nAgreed))
            continue;
        if (PeerHeight(pnode) >= nBestHeight + SYNC_SWITCH_MARGIN) {
            LogPrintf("sync: %s has no more blocks for us (height %d), %s is at %d, switching\n",
                      pnodeSync->addrName, nBestHeight, pnode->addrName, pnode->nKnownHeight);
            ReleaseSyncNode(pnodeSync, 10 * 60);
            StartSync(vNodes);
            return;
        }
    }
}

void ThreadMessageHandler()
{
    SetThreadPriority(THREAD_PRIORITY_BELOW_NORMAL);
    while (true)
    {
        bool fHaveSyncNode = false;

        vector<CNode*> vNodesCopy;
        {
            LOCK(cs_vNodes);
            vNodesCopy = vNodes;
            BOOST_FOREACH(CNode* pnode, vNodesCopy) {
                pnode->AddRef();
                if (pnode == pnodeSync)
                    fHaveSyncNode = true;
            }
        }

        if (!fHaveSyncNode)
            StartSync(vNodesCopy);
        else
        {
            SwitchIfSyncNodeExhausted(vNodesCopy);
            UpgradeSyncNodeIfOld(vNodesCopy);
            SwitchIfSyncNodeSlow(vNodesCopy);
            SeekPreferredSyncPeer(vNodesCopy);
        }

        // Catching up: well behind the height our peers agree on. If every
        // peer is at about our height (or we have none), we're not. A node
        // whose newest block is under an hour old is never far behind, so it
        // always keeps handing out blocks, whatever heights peers claim.
        {
            int nAgreed = AgreedPeerHeight(vNodesCopy, false, GetTime());
            bool fTipOld = nBestTimeUI < GetAdjustedTime() - 60 * 60;
            bool fNow = fTipOld && nAgreed >= 0 && nBestHeight < nAgreed - CATCHING_UP_BLOCKS;
            if (fNow != fCatchingUp)
                LogPrintf(fNow ? "Catching up: not handing out blocks until we're synced (us %d, peers %d)\n"
                               : "Caught up: handing out blocks again (us %d, peers %d)\n",
                          nBestHeight, nAgreed);
            // Sync buffers, queued blocks and database write buffers are freed
            // once caught up, but the process keeps the memory reserved unless
            // it's handed back: do that when sync finishes, then every 30 minutes
            static int64_t nLastRelease = 0;
            if ((fCatchingUp && !fNow) || (!fNow && GetTime() - nLastRelease > 30 * 60)) {
                ReleaseFreeMemory();
                nLastRelease = GetTime();
            }
            fCatchingUp = fNow;
        }

        // Poll the connected nodes for messages
        CNode* pnodeTrickle = NULL;
        if (!vNodesCopy.empty())
            pnodeTrickle = vNodesCopy[GetRand(vNodesCopy.size())];

        bool fSleep = true;

        BOOST_FOREACH(CNode* pnode, vNodesCopy)
        {
            if (pnode->fDisconnect)
                continue;

            // Receive messages
            {
                TRY_LOCK(pnode->cs_vRecvMsg, lockRecv);
                if (lockRecv)
                {
                    if (!g_signals.ProcessMessages(pnode))
                        pnode->CloseSocketDisconnect();

                    if (pnode->nSendSize < SendBufferSize())
                    {
                        if (!pnode->vRecvGetData.empty() || (!pnode->vRecvMsg.empty() && pnode->vRecvMsg[0].complete()))
                        {
                            fSleep = false;
                        }
                    }
                }
            }
            boost::this_thread::interruption_point();

            // Send messages
            {
                TRY_LOCK(pnode->cs_vSend, lockSend);
                if (lockSend)
                    g_signals.SendMessages(pnode, pnode == pnodeTrickle);
            }
            boost::this_thread::interruption_point();
        }

        {
            LOCK(cs_vNodes);
            BOOST_FOREACH(CNode* pnode, vNodesCopy)
                pnode->Release();
        }

        // Nothing to do: wait up to 100 ms, but wake as soon as a complete
        // message arrives (WakeMessageHandler). The wait is an interruption
        // point, so shutdown still stops this thread promptly.
        if (fSleep)
        {
            boost::unique_lock<boost::mutex> lock(mutexMsgProc);
            if (!fMsgProcWake)
                condMsgProc.wait_for(lock, boost::chrono::milliseconds(100));
            fMsgProcWake = false;
        }
    }
}






bool BindListenPort(const CService &addrBind, string& strError)
{
    strError = "";
    int nOne = 1;

#ifdef WIN32
    // Initialize Windows Sockets
    WSADATA wsadata;
    int ret = WSAStartup(MAKEWORD(2,2), &wsadata);
    if (ret != NO_ERROR)
    {
        strError = strprintf("Error: TCP/IP socket library failed to start (WSAStartup returned error %d)", ret);
        LogPrintf("%s\n", strError);
        return false;
    }
#endif

    // Create socket for listening for incoming connections
    struct sockaddr_storage sockaddr;
    socklen_t len = sizeof(sockaddr);
    if (!addrBind.GetSockAddr((struct sockaddr*)&sockaddr, &len))
    {
        strError = strprintf("Error: bind address family for %s not supported", addrBind.ToString());
        LogPrintf("%s\n", strError);
        return false;
    }

    SOCKET hListenSocket = socket(((struct sockaddr*)&sockaddr)->sa_family, SOCK_STREAM, IPPROTO_TCP);
    if (hListenSocket == INVALID_SOCKET)
    {
        strError = strprintf("Error: Couldn't open socket for incoming connections (socket returned error %d)", WSAGetLastError());
        LogPrintf("%s\n", strError);
        return false;
    }

#ifdef SO_NOSIGPIPE
    // Different way of disabling SIGPIPE on BSD
    setsockopt(hListenSocket, SOL_SOCKET, SO_NOSIGPIPE, (void*)&nOne, sizeof(int));
#endif

#ifndef WIN32
    // Allow binding if the port is still in TIME_WAIT state after
    // the program was closed and restarted.  Not an issue on windows.
    setsockopt(hListenSocket, SOL_SOCKET, SO_REUSEADDR, (void*)&nOne, sizeof(int));
#endif


#ifdef WIN32
    // Set to non-blocking, incoming connections will also inherit this
    if (ioctlsocket(hListenSocket, FIONBIO, (u_long*)&nOne) == SOCKET_ERROR)
#else
    if (fcntl(hListenSocket, F_SETFL, O_NONBLOCK) == SOCKET_ERROR)
#endif
    {
        strError = strprintf("Error: Couldn't set properties on socket for incoming connections (error %d)", WSAGetLastError());
        LogPrintf("%s\n", strError);
        return false;
    }

    // some systems don't have IPV6_V6ONLY but are always v6only; others do have the option
    // and enable it by default or not. Try to enable it, if possible.
    if (addrBind.IsIPv6()) {
#ifdef IPV6_V6ONLY
#ifdef WIN32
        setsockopt(hListenSocket, IPPROTO_IPV6, IPV6_V6ONLY, (const char*)&nOne, sizeof(int));
#else
        setsockopt(hListenSocket, IPPROTO_IPV6, IPV6_V6ONLY, (void*)&nOne, sizeof(int));
#endif
#endif
#ifdef WIN32
        int nProtLevel = 10 /* PROTECTION_LEVEL_UNRESTRICTED */;
        int nParameterId = 23 /* IPV6_PROTECTION_LEVEl */;
        // this call is allowed to fail
        setsockopt(hListenSocket, IPPROTO_IPV6, nParameterId, (const char*)&nProtLevel, sizeof(int));
#endif
    }

    if (::bind(hListenSocket, (struct sockaddr*)&sockaddr, len) == SOCKET_ERROR)
    {
        int nErr = WSAGetLastError();
        if (nErr == WSAEADDRINUSE)
            strError = strprintf(_("Unable to bind to %s on this computer. LiteDoge is probably already running."), addrBind.ToString());
        else
            strError = strprintf(_("Unable to bind to %s on this computer (bind returned error %d, %s)"), addrBind.ToString(), nErr, strerror(nErr));
        LogPrintf("%s\n", strError);
        return false;
    }
    LogPrintf("Bound to %s\n", addrBind.ToString());

    // Listen for incoming connections
    if (listen(hListenSocket, SOMAXCONN) == SOCKET_ERROR)
    {
        strError = strprintf("Error: Listening for incoming connections failed (listen returned error %d)", WSAGetLastError());
        LogPrintf("%s\n", strError);
        return false;
    }

    vhListenSocket.push_back(hListenSocket);

    if (addrBind.IsRoutable() && fDiscover)
        AddLocal(addrBind, LOCAL_BIND);

    return true;
}

void static Discover(boost::thread_group& threadGroup)
{
    if (!fDiscover)
        return;

#ifdef WIN32
    // Get local host IP
    char pszHostName[1000] = "";
    if (gethostname(pszHostName, sizeof(pszHostName)) != SOCKET_ERROR)
    {
        vector<CNetAddr> vaddr;
        if (LookupHost(pszHostName, vaddr))
        {
            BOOST_FOREACH (const CNetAddr &addr, vaddr)
            {
                AddLocal(addr, LOCAL_IF);
            }
        }
    }
#else
    // Get local host ip
    struct ifaddrs* myaddrs;
    if (getifaddrs(&myaddrs) == 0)
    {
        for (struct ifaddrs* ifa = myaddrs; ifa != NULL; ifa = ifa->ifa_next)
        {
            if (ifa->ifa_addr == NULL) continue;
            if ((ifa->ifa_flags & IFF_UP) == 0) continue;
            if (strcmp(ifa->ifa_name, "lo") == 0) continue;
            if (strcmp(ifa->ifa_name, "lo0") == 0) continue;
            if (ifa->ifa_addr->sa_family == AF_INET)
            {
                struct sockaddr_in* s4 = (struct sockaddr_in*)(ifa->ifa_addr);
                CNetAddr addr(s4->sin_addr);
                if (AddLocal(addr, LOCAL_IF))
                    LogPrintf("IPv4 %s: %s\n", ifa->ifa_name, addr.ToString());
            }
            else if (ifa->ifa_addr->sa_family == AF_INET6)
            {
                struct sockaddr_in6* s6 = (struct sockaddr_in6*)(ifa->ifa_addr);
                CNetAddr addr(s6->sin6_addr);
                if (AddLocal(addr, LOCAL_IF))
                    LogPrintf("IPv6 %s: %s\n", ifa->ifa_name, addr.ToString());
            }
        }
        freeifaddrs(myaddrs);
    }
#endif

}

void StartNode(boost::thread_group& threadGroup)
{
    if (semOutbound == NULL) {
        // initialize semaphore
        int nMaxOutbound = min(MAX_OUTBOUND_CONNECTIONS, (int)GetArg("-maxconnections", 125));
        semOutbound = new CSemaphore(nMaxOutbound);
    }

    if (pnodeLocalHost == NULL)
        pnodeLocalHost = new CNode(INVALID_SOCKET, CAddress(CService("127.0.0.1", 0), nLocalServices));

    Discover(threadGroup);

    //
    // Start threads
    //

    if (!GetBoolArg("-dnsseed", true))
        LogPrintf("DNS seeding disabled\n");
    else
        threadGroup.create_thread(boost::bind(&TraceThread<void (*)()>, "dnsseed", &ThreadDNSAddressSeed));

#ifdef USE_UPNP
    // Map ports with UPnP
    MapPort(GetBoolArg("-upnp", USE_UPNP));
#endif

    // Send and receive from sockets, accept connections
    threadGroup.create_thread(boost::bind(&TraceThread<void (*)()>, "net", &ThreadSocketHandler));

    // Initiate outbound connections from -addnode
    threadGroup.create_thread(boost::bind(&TraceThread<void (*)()>, "addcon", &ThreadOpenAddedConnections));

    // Initiate outbound connections
    threadGroup.create_thread(boost::bind(&TraceThread<void (*)()>, "opencon", &ThreadOpenConnections));

    // Process messages
    threadGroup.create_thread(boost::bind(&TraceThread<void (*)()>, "msghand", &ThreadMessageHandler));

    // Dump network addresses
    threadGroup.create_thread(boost::bind(&LoopForever<void (*)()>, "dumpaddr", &DumpAddresses, DUMP_ADDRESSES_INTERVAL * 1000));
}

bool StopNode()
{
    LogPrintf("StopNode()\n");
    MapPort(false);
    mempool.AddTransactionsUpdated(1);
    if (semOutbound)
        for (int i=0; i<MAX_OUTBOUND_CONNECTIONS; i++)
            semOutbound->post();
    WaitForFindPeers();
    DumpAddresses();
    return true;
}

class CNetCleanup
{
public:
    CNetCleanup()
    {
    }
    ~CNetCleanup()
    {
        // Close sockets
        BOOST_FOREACH(CNode* pnode, vNodes)
            if (pnode->hSocket != INVALID_SOCKET)
                closesocket(pnode->hSocket);
        BOOST_FOREACH(SOCKET hListenSocket, vhListenSocket)
            if (hListenSocket != INVALID_SOCKET)
                if (closesocket(hListenSocket) == SOCKET_ERROR)
                    LogPrintf("closesocket(hListenSocket) failed with error %d\n", WSAGetLastError());

#ifdef WIN32
        // Shutdown Windows Sockets
        WSACleanup();
#endif
    }
}
instance_of_cnetcleanup;

void RelayTransaction(const CTransaction& tx, const uint256& hash)
{
    CDataStream ss(SER_NETWORK, PROTOCOL_VERSION);
    ss.reserve(10000);
    ss << tx;
    RelayTransaction(tx, hash, ss);
}

void RelayTransaction(const CTransaction& tx, const uint256& hash, const CDataStream& ss)
{
    CInv inv(MSG_TX, hash);
    {
        LOCK(cs_mapRelay);
        // Expire old relay messages
        while (!vRelayExpiration.empty() && vRelayExpiration.front().first < GetTime())
        {
            mapRelay.erase(vRelayExpiration.front().second);
            vRelayExpiration.pop_front();
        }

        // Save original serialized message so newer versions are preserved
        mapRelay.insert(std::make_pair(inv, ss));
        vRelayExpiration.push_back(std::make_pair(GetTime() + 15 * 60, inv));
    }

    RelayInventory(inv);
}

void CNode::RecordBytesRecv(uint64_t bytes)
{
    LOCK(cs_totalBytesRecv);
    nTotalBytesRecv += bytes;
}

void CNode::RecordBytesSent(uint64_t bytes)
{
    LOCK(cs_totalBytesSent);
    nTotalBytesSent += bytes;
}

uint64_t CNode::GetTotalBytesRecv()
{
    LOCK(cs_totalBytesRecv);
    return nTotalBytesRecv;
}

uint64_t CNode::GetTotalBytesSent()
{
    LOCK(cs_totalBytesSent);
    return nTotalBytesSent;
}

//
// CAddrDB
//

CAddrDB::CAddrDB()
{
    pathAddr = GetDataDir() / "peers.dat";
}

bool CAddrDB::Write(const CAddrMan& addr)
{
    // Generate random temporary filename
    unsigned short randv = 0;
    RAND_bytes((unsigned char *)&randv, sizeof(randv));
    std::string tmpfn = strprintf("peers.dat.%04x", randv);

    // serialize addresses, checksum data up to that point, then append csum
    CDataStream ssPeers(SER_DISK, CLIENT_VERSION);
    ssPeers << FLATDATA(Params().MessageStart());
    ssPeers << addr;
    uint256 hash = Hash(ssPeers.begin(), ssPeers.end());
    ssPeers << hash;

    // open temp output file, and associate with CAutoFile
    boost::filesystem::path pathTmp = GetDataDir() / tmpfn;
    FILE *file = fopen(pathTmp.string().c_str(), "wb");
    CAutoFile fileout = CAutoFile(file, SER_DISK, CLIENT_VERSION);
    if (!fileout)
        return error("CAddrman::Write() : open failed");

    // Write and commit header, data
    try {
        fileout << ssPeers;
    }
    catch (std::exception &e) {
        fileout.fclose();
        boost::system::error_code ec;
        boost::filesystem::remove(pathTmp, ec);   // don't leave the temp file behind
        return error("CAddrman::Write() : I/O error");
    }
    FileCommit(fileout);
    fileout.fclose();

    // replace existing peers.dat, if any, with new peers.dat.XXXX
    if (!RenameOver(pathTmp, pathAddr))
    {
        boost::system::error_code ec;
        boost::filesystem::remove(pathTmp, ec);
        return error("CAddrman::Write() : Rename-into-place failed");
    }

    return true;
}

void CAddrDB::RemoveLeftoverTempFiles()
{
    // Only names Write() creates: "peers.dat." followed by 4 hex digits. An
    // interrupted save (crash, forced kill, power cut) left them behind.
    try {
        boost::filesystem::directory_iterator end;
        for (boost::filesystem::directory_iterator it(GetDataDir()); it != end; ++it)
        {
            const std::string name = it->path().filename().string();
            if (name.size() != 14 || name.compare(0, 10, "peers.dat.") != 0)
                continue;
            if (name.find_first_not_of("0123456789abcdef", 10) != std::string::npos)
                continue;
            boost::system::error_code ec;
            if (boost::filesystem::is_regular_file(it->path(), ec) && boost::filesystem::remove(it->path(), ec))
                LogPrintf("Removed leftover %s\n", name);
        }
    } catch (const boost::filesystem::filesystem_error& e) {
        LogPrintf("RemoveLeftoverTempFiles: %s\n", e.what());
    }
}

bool CAddrDB::Read(CAddrMan& addr)
{
    // open input file, and associate with CAutoFile
    FILE *file = fopen(pathAddr.string().c_str(), "rb");
    CAutoFile filein = CAutoFile(file, SER_DISK, CLIENT_VERSION);
    if (!filein)
        return error("CAddrman::Read() : open failed");

    // use file size to size memory buffer
    int fileSize = boost::filesystem::file_size(pathAddr);
    int dataSize = fileSize - sizeof(uint256);
    // Don't try to resize to a negative number if file is small
    if ( dataSize < 0 ) dataSize = 0;
    vector<unsigned char> vchData;
    vchData.resize(dataSize);
    uint256 hashIn;

    // read data and checksum from file
    try {
        filein.read((char *)&vchData[0], dataSize);
        filein >> hashIn;
    }
    catch (std::exception &e) {
        return error("CAddrman::Read() 2 : I/O error or stream data corrupted");
    }
    filein.fclose();

    CDataStream ssPeers(vchData, SER_DISK, CLIENT_VERSION);

    // verify stored checksum matches input data
    uint256 hashTmp = Hash(ssPeers.begin(), ssPeers.end());
    if (hashIn != hashTmp)
        return error("CAddrman::Read() : checksum mismatch; data corrupted");

    unsigned char pchMsgTmp[4];
    try {
        // de-serialize file header (network specific magic number) and ..
        ssPeers >> FLATDATA(pchMsgTmp);

        // ... verify the network matches ours
        if (memcmp(pchMsgTmp, Params().MessageStart(), sizeof(pchMsgTmp)))
            return error("CAddrman::Read() : invalid network magic number");

        // de-serialize address data into one CAddrMan object
        ssPeers >> addr;
    }
    catch (std::exception &e) {
        return error("CAddrman::Read() : I/O error or stream data corrupted");
    }

    return true;
}
