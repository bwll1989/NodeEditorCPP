/**
 * @file WakeOnLanNet.hpp
 * @brief Network interface enumeration and subnet-directed broadcast helper
 *
 * Subnet-directed broadcast (e.g. 192.168.1.255 for 192.168.1.100/255.255.255.0)
 * is preferred over limited broadcast (255.255.255.255): it carries the correct
 * subnet information, works reliably on multi-homed hosts once the socket is
 * bound to the chosen interface, and is accepted by more NIC/switch combinations.
 */
#pragma once

#include <QHostAddress>
#include <QNetworkInterface>
#include <QString>
#include <QVector>

namespace Nodes::WakeOnLan
{
    /** @brief One selectable IPv4 network interface */
    struct NetInterface
    {
        QString name;          ///< QNetworkInterface::name() (stable key, persisted)
        QString label;         ///< human-readable label shown in the combo box
        QHostAddress ip;       ///< local IPv4 address
        QHostAddress broadcast; ///< subnet-directed broadcast address
    };

    /**
     * @brief Compute the subnet-directed broadcast address for an IPv4 address + netmask
     *
     * Falls back to 255.255.255.255 when the mask is missing (0) or /32.
     */
    inline QHostAddress subnetBroadcast(const QHostAddress &ip, const QHostAddress &netmask)
    {
        if (ip.protocol() != QHostAddress::IPv4Protocol) {
            return {};
        }
        const quint32 ipv4 = ip.toIPv4Address();
        const quint32 mask = (netmask.protocol() == QHostAddress::IPv4Protocol)
                                 ? netmask.toIPv4Address()
                                 : 0u;
        if (mask == 0u || mask == 0xFFFFFFFFu) {
            return QHostAddress(QHostAddress::Broadcast);
        }
        return QHostAddress((ipv4 & mask) | ~mask);
    }

    /**
     * @brief Enumerate up/running non-loopback interfaces that carry an IPv4 address
     *
     * Each interface contributes one entry (first non-loopback IPv4 address).
     */
    inline QVector<NetInterface> listActiveIpv4Interfaces()
    {
        QVector<NetInterface> result;
        const QList<QNetworkInterface> interfaces = QNetworkInterface::allInterfaces();
        for (const QNetworkInterface &iface : interfaces) {
            const QNetworkInterface::InterfaceFlags flags = iface.flags();
            if (!(flags & QNetworkInterface::IsUp) || !(flags & QNetworkInterface::IsRunning) ||
                (flags & QNetworkInterface::IsLoopBack)) {
                continue;
            }
            for (const QNetworkAddressEntry &entry : iface.addressEntries()) {
                const QHostAddress ip = entry.ip();
                if (ip.protocol() != QHostAddress::IPv4Protocol || ip.isLoopback()) {
                    continue;
                }
                const QString pretty = iface.humanReadableName().isEmpty() ? iface.name()
                                                                           : iface.humanReadableName();
                NetInterface item;
                item.name = iface.name();
                item.ip = ip;
                item.broadcast = subnetBroadcast(ip, entry.netmask());
                item.label = QStringLiteral("%1: %2 → %3")
                                 .arg(pretty, ip.toString(), item.broadcast.toString());
                result.append(item);
                break;
            }
        }
        return result;
    }
} // namespace Nodes::WakeOnLan
