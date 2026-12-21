#pragma once

#include <string>
#include <string_view>

struct sockaddr;

namespace CyberSnapper::IpPolicy {

// Returns true iff the address is a globally routable unicast IPv4 or IPv6
// address (rejecting loopback, RFC1918/ULA, CGNAT 100.64/10, link-local,
// documentation, benchmark, multicast, unspecified, broadcast, 6to4, Teredo,
// NAT64, and IPv4-mapped IPv6 addresses wrapping non-global IPv4).
bool isGlobalSockaddr(const sockaddr *addr);
bool isGlobalIpLiteral(std::string_view ip);
std::string formatSockaddrIp(const sockaddr *addr);

} // namespace CyberSnapper::IpPolicy
