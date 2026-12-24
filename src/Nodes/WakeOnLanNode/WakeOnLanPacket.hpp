/**
 * @file WakeOnLanPacket.hpp
 * @brief Wake-on-LAN magic packet builder and address parsers (header-only)
 *
 * Magic packet layout (102 bytes):
 *   6 x 0xFF followed by 16 repetitions of the target 6-byte MAC address.
 * Usually sent as a UDP datagram to port 9 (discard) or 7 (echo) using
 * limited broadcast (255.255.255.255) or a subnet-directed broadcast address.
 */
#pragma once

#include <QByteArray>
#include <QHostAddress>
#include <QString>
#include <array>
#include <cstdint>

namespace Nodes::WakeOnLan
{
    constexpr int kMacByteCount = 6;
    constexpr int kMagicPacketSize = 6 + 16 * kMacByteCount; // 102
    constexpr quint16 kDefaultPort = 9;

    using MacAddress = std::array<quint8, kMacByteCount>;

    /** @brief Parse AA:BB:CC:DD:EE:FF, AA-BB-CC-DD-EE-FF, AABB.CCDD.EEFF or AABBCCDDEEFF */
    inline bool parseMacAddress(const QString &text, MacAddress &out)
    {
        QString hex;
        hex.reserve(kMacByteCount * 2);
        for (const QChar ch : text.trimmed()) {
            if (ch == QLatin1Char(':') || ch == QLatin1Char('-') || ch == QLatin1Char('.') ||
                ch.isSpace()) {
                continue;
            }
            hex.append(ch);
        }
        if (hex.size() != kMacByteCount * 2) {
            return false;
        }

        auto hexValue = [](const QChar ch) -> int {
            if (ch >= QLatin1Char('0') && ch <= QLatin1Char('9')) {
                return ch.unicode() - QLatin1Char('0').unicode();
            }
            if (ch >= QLatin1Char('a') && ch <= QLatin1Char('f')) {
                return 10 + ch.unicode() - QLatin1Char('a').unicode();
            }
            if (ch >= QLatin1Char('A') && ch <= QLatin1Char('F')) {
                return 10 + ch.unicode() - QLatin1Char('A').unicode();
            }
            return -1;
        };

        MacAddress mac{};
        for (int i = 0; i < kMacByteCount; ++i) {
            const int hi = hexValue(hex.at(i * 2));
            const int lo = hexValue(hex.at(i * 2 + 1));
            if (hi < 0 || lo < 0) {
                return false;
            }
            mac[i] = static_cast<quint8>((hi << 4) | lo);
        }
        out = mac;
        return true;
    }

    /** @brief Format a MAC address as canonical AA:BB:CC:DD:EE:FF */
    inline QString formatMacAddress(const MacAddress &mac)
    {
        QString result;
        result.reserve(17);
        for (int i = 0; i < kMacByteCount; ++i) {
            if (i > 0) {
                result.append(QLatin1Char(':'));
            }
            result.append(QString::number(mac[i], 16).toUpper().rightJustified(2, QLatin1Char('0')));
        }
        return result;
    }

    /** @brief Build the 102-byte Wake-on-LAN magic packet */
    inline QByteArray buildMagicPacket(const MacAddress &mac)
    {
        QByteArray packet;
        packet.reserve(kMagicPacketSize);
        packet.append(6, static_cast<char>(0xFF));
        for (int repeat = 0; repeat < 16; ++repeat) {
            for (const quint8 byte : mac) {
                packet.append(static_cast<char>(byte));
            }
        }
        return packet;
    }

    /** @brief Parse an IPv4 literal (hostnames are intentionally not resolved) */
    inline bool parseIpv4Target(const QString &text, QHostAddress &out)
    {
        const QString trimmed = text.trimmed();
        if (trimmed.isEmpty()) {
            return false;
        }
        QHostAddress address;
        if (!address.setAddress(trimmed) || address.protocol() != QHostAddress::IPv4Protocol) {
            return false;
        }
        out = address;
        return true;
    }
} // namespace Nodes::WakeOnLan
