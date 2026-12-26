// SPDX-License-Identifier: MIT
#pragma once
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <sys/stat.h>

#include <QSet>
#include <QString>
#include <QStringList>

#include "kc705/Transport.hpp"

namespace tcfg {

// Which of the board's host interfaces are there right now (host side only, nothing is written to the board):
//  PCIe: the XDMA character devices exist (the card enumerated after a boot with the board powered)
//  SFP+ / 1GbE: a KC705 answers the UDP discovery request on a host network. The request goes to the broadcast
//  address of every running IPv4 port (a plain 255.255.255.255 leaves through the default route only); an answer
//  from 192.168.10.x is the SFP+ link, an answer from another subnet is the 1GbE RJ45 port.
struct InterfaceState {
    bool pcie = false, sfp = false, eth1g = false;
    QString sfpAddr, eth1gAddr;
};

inline bool pcieThere()
{
    struct stat st;
    return ::stat("/dev/xdma0_user", &st) == 0 || ::stat("/dev/xdma0_control", &st) == 0;
}

// running IPv4 ports with a broadcast address, as "name/address" strings (cheap: used to notice cable changes)
inline QStringList runningPorts(QStringList *broadcasts = nullptr)
{
    QStringList ports;
    ifaddrs *list = nullptr;
    if (getifaddrs(&list)) return ports;
    for (ifaddrs *a = list; a; a = a->ifa_next) {
        if (!a->ifa_addr || a->ifa_addr->sa_family != AF_INET || (a->ifa_flags & IFF_LOOPBACK)) continue;
        if ((a->ifa_flags & (IFF_UP | IFF_RUNNING)) != (IFF_UP | IFF_RUNNING) || !(a->ifa_flags & IFF_BROADCAST) || !a->ifa_broadaddr) continue;
        char ip[INET_ADDRSTRLEN], bc[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, &reinterpret_cast<sockaddr_in *>(a->ifa_addr)->sin_addr, ip, sizeof ip);
        inet_ntop(AF_INET, &reinterpret_cast<sockaddr_in *>(a->ifa_broadaddr)->sin_addr, bc, sizeof bc);
        ports << QString("%1/%2").arg(a->ifa_name, ip);
        if (broadcasts) *broadcasts << QString::fromLatin1(bc);
    }
    freeifaddrs(list);
    return ports;
}

inline void probeUdp(InterfaceState &s)
{
    QStringList bcs;
    runningPorts(&bcs);
    bcs.removeDuplicates();
    for (const QString &bc : bcs) {
        kc705::Args hint{{"addr", bc.toStdString()}, {"discover_ms", "250"}};
        for (const auto &r : kc705::discoverUdp(hint)) {
            const QString ip = QString::fromStdString(r.at("addr"));
            if (ip.startsWith("192.168.10.")) { s.sfp = true; s.sfpAddr = ip; }
            else { s.eth1g = true; s.eth1gAddr = ip; }
        }
    }
}

} // namespace tcfg
