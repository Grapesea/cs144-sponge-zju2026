#include "network_interface.hh"

#include "arp_message.hh"
#include "ethernet_frame.hh"

#include <iostream>

// Translates from {IP datagram, next hop address} to link-layer frame, and from link-layer frame to IP datagram

using namespace std;

//! \param[in] ethernet_address Ethernet (what ARP calls "hardware") address of the interface
//! \param[in] ip_address IP (what ARP calls "protocol") address of the interface
NetworkInterface::NetworkInterface(const EthernetAddress &ethernet_address, const Address &ip_address)
    : _ethernet_address(ethernet_address), _ip_address(ip_address) {
    cerr << "DEBUG: Network interface has Ethernet address " << to_string(_ethernet_address) << " and IP address "
         << ip_address.ip() << "\n";
}

//! \param[in] dgram the IPv4 datagram to be sent
//! \param[in] next_hop the IP address of the interface to send it to (typically a router or default gateway, but may also be another host if directly connected to the same network as the destination)
//! (Note: the Address type can be converted to a uint32_t (raw 32-bit IP address) with the Address::ipv4_numeric() method.)
void NetworkInterface::send_datagram(const InternetDatagram &dgram, const Address &next_hop) {
    // convert IP address of next hop to raw 32-bit representation (used in ARP header)
    const uint32_t next_hop_ip = next_hop.ipv4_numeric();
    const auto it = _arp_cache.find(next_hop_ip);
    if (it != _arp_cache.end()) {
        EthernetFrame frame;
        frame.header().src = _ethernet_address;
        frame.header().dst = it->second.mac;
        frame.header().type = EthernetHeader::TYPE_IPv4;
        frame.payload() = dgram.serialize();
        _frames_out.push(frame);
        return;
    }
    _pending[next_hop_ip].push(dgram);

    if (_arp_elapsed_time.find(next_hop_ip) != _arp_elapsed_time.end()) {
        return;
    }

    ARPMessage arp;
    arp.opcode = ARPMessage::OPCODE_REQUEST;
    arp.sender_ethernet_address = _ethernet_address;
    arp.sender_ip_address = _ip_address.ipv4_numeric();
    arp.target_ethernet_address = {};  // 还不知道对方的 MAC
    arp.target_ip_address = next_hop_ip;

    EthernetFrame frame;
    frame.header().src = _ethernet_address;
    frame.header().dst = ETHERNET_BROADCAST;
    frame.header().type = EthernetHeader::TYPE_ARP;
    frame.payload() = arp.serialize();

    _frames_out.push(frame);
    _arp_elapsed_time[next_hop_ip] = 0;
}

//! \param[in] frame the incoming Ethernet frame
optional<InternetDatagram> NetworkInterface::recv_frame(const EthernetFrame &frame) {
    if (frame.header().dst != ETHERNET_BROADCAST && frame.header().dst != _ethernet_address) {
        return {};
    }

    if (frame.header().type == EthernetHeader::TYPE_IPv4) {
        InternetDatagram dgram;
        if (dgram.parse(Buffer{frame.payload().concatenate()}) == ParseResult::NoError) {
            return dgram;
        }
        return {};
    }

    if (frame.header().type != EthernetHeader::TYPE_ARP) {
        return {};
    }

    ARPMessage arp;
    if (arp.parse(Buffer{frame.payload().concatenate()}) != ParseResult::NoError) {
        return {};
    }

    _arp_cache[arp.sender_ip_address] = ARPEntry{arp.sender_ethernet_address, 0};
    _arp_elapsed_time.erase(arp.sender_ip_address);

    if (arp.opcode == ARPMessage::OPCODE_REQUEST && arp.target_ip_address == _ip_address.ipv4_numeric()) {
        ARPMessage reply;
        reply.opcode = ARPMessage::OPCODE_REPLY;
        reply.sender_ethernet_address = _ethernet_address;
        reply.sender_ip_address = _ip_address.ipv4_numeric();
        reply.target_ethernet_address = arp.sender_ethernet_address;
        reply.target_ip_address = arp.sender_ip_address;

        EthernetFrame reply_frame;
        reply_frame.header().src = _ethernet_address;
        reply_frame.header().dst = arp.sender_ethernet_address;
        reply_frame.header().type = EthernetHeader::TYPE_ARP;
        reply_frame.payload() = reply.serialize();
        _frames_out.push(reply_frame);
    }

    auto pending = _pending.find(arp.sender_ip_address);
    if (pending != _pending.end()) {
        auto &datagrams = pending->second;
        while (!datagrams.empty()) {
            send_datagram(datagrams.front(), Address::from_ipv4_numeric(arp.sender_ip_address));
            datagrams.pop();
        }
        _pending.erase(pending);
    }
    return {};
}

//! \param[in] ms_since_last_tick the number of milliseconds since the last call to this method
void NetworkInterface::tick(const size_t ms_since_last_tick) {
    for (auto it = _arp_cache.begin(); it != _arp_cache.end();) {
        it->second.age_ms += ms_since_last_tick;

        if (it->second.age_ms >= 30000) {
            it = _arp_cache.erase(it);
        } else {
            ++it;
        }
    }

    for (auto it = _arp_elapsed_time.begin(); it != _arp_elapsed_time.end();) {
        it->second += ms_since_last_tick;

        if (it->second >= 5000) {
            it = _arp_elapsed_time.erase(it);
        } else {
            ++it;
        }
    }
}
