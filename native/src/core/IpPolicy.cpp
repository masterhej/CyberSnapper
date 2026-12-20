#include "core/IpPolicy.h"

#include <array>
#include <cstdint>
#include <cstring>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#endif

namespace CyberSnapper::IpPolicy {

namespace {

bool bytesZero(const std::uint8_t *bytes, std::size_t count) {
  for (std::size_t index = 0; index < count; ++index) {
    if (bytes[index] != 0) return false;
  }
  return true;
}

bool isGlobalIpv4Bytes(const std::uint8_t *ip) {
  const unsigned a = ip[0];
  const unsigned b = ip[1];
  const unsigned c = ip[2];

  if (a == 0) return false;                         // 0.0.0.0/8
  if (a == 10) return false;                        // 10.0.0.0/8
  if (a == 100 && b >= 64 && b <= 127) return false; // 100.64.0.0/10
  if (a == 127) return false;                       // 127.0.0.0/8
  if (a == 169 && b == 254) return false;           // 169.254.0.0/16
  if (a == 172 && b >= 16 && b <= 31) return false; // 172.16.0.0/12
  if (a == 192 && b == 0 && c == 0) return false;   // 192.0.0.0/24
  if (a == 192 && b == 0 && c == 2) return false;   // 192.0.2.0/24
  if (a == 192 && b == 168) return false;           // 192.168.0.0/16
  if (a == 198 && (b == 18 || b == 19)) return false; // 198.18.0.0/15
  if (a == 198 && b == 51 && c == 100) return false;  // 198.51.100.0/24
  if (a == 203 && b == 0 && c == 113) return false;   // 203.0.113.0/24
  if (a >= 224 && a <= 239) return false;           // 224.0.0.0/4
  if (a >= 240) return false;                       // 240.0.0.0/4
  return true;
}

bool isGlobalIpv4(const in_addr &address) {
  std::array<std::uint8_t, 4> bytes{};
  std::memcpy(bytes.data(), &address.s_addr, bytes.size());
  return isGlobalIpv4Bytes(bytes.data());
}

bool isIpv4Mapped(const std::uint8_t *ip) {
  return bytesZero(ip, 10) && ip[10] == 0xff && ip[11] == 0xff;
}

bool isGlobalIpv6Bytes(const std::uint8_t *ip) {
  if (isIpv4Mapped(ip)) return isGlobalIpv4Bytes(ip + 12);
  if (bytesZero(ip, 16)) return false;                         // ::
  if (bytesZero(ip, 15) && ip[15] == 1) return false;          // ::1
  if ((ip[0] & 0xfe) == 0xfc) return false;                    // fc00::/7
  if (ip[0] == 0xfe && (ip[1] & 0xc0) == 0x80) return false;   // fe80::/10
  if (ip[0] == 0xff) return false;                             // ff00::/8
  if (ip[0] == 0x20 && ip[1] == 0x01 && ip[2] == 0x0d && ip[3] == 0xb8) return false; // 2001:db8::/32
  if (ip[0] == 0x01 && bytesZero(ip + 1, 7)) return false;     // 100::/64
  if (ip[0] == 0x20 && ip[1] == 0x02) return false;            // 2002::/16
  if (ip[0] == 0x20 && ip[1] == 0x01 && ip[2] == 0 && ip[3] == 0) return false;       // 2001::/32
  if (ip[0] == 0x00 && ip[1] == 0x64 && ip[2] == 0xff && ip[3] == 0x9b
      && bytesZero(ip + 4, 8)) return false;                   // 64:ff9b::/96
  if (ip[0] == 0x00 && ip[1] == 0x64 && ip[2] == 0xff && ip[3] == 0x9b
      && ip[4] == 0x00 && ip[5] == 0x01) return false;         // 64:ff9b:1::/48
  return true;
}

} // namespace

bool isGlobalSockaddr(const sockaddr *addr) {
  if (!addr) return false;
  if (addr->sa_family == AF_INET) {
    const auto *ipv4 = reinterpret_cast<const sockaddr_in *>(addr);
    return isGlobalIpv4(ipv4->sin_addr);
  }
  if (addr->sa_family == AF_INET6) {
    const auto *ipv6 = reinterpret_cast<const sockaddr_in6 *>(addr);
    if (ipv6->sin6_scope_id != 0) return false;
    return isGlobalIpv6Bytes(ipv6->sin6_addr.s6_addr);
  }
  return false;
}

bool isGlobalIpLiteral(std::string_view ip) {
  if (ip.find('\0') != std::string_view::npos) return false;
  const std::string text(ip);
  in_addr ipv4{};
  if (inet_pton(AF_INET, text.c_str(), &ipv4) == 1) return isGlobalIpv4(ipv4);
  in6_addr ipv6{};
  if (inet_pton(AF_INET6, text.c_str(), &ipv6) == 1) return isGlobalIpv6Bytes(ipv6.s6_addr);
  return false;
}

std::string formatSockaddrIp(const sockaddr *addr) {
  if (!addr) return {};
  char buffer[INET6_ADDRSTRLEN] = {};
  if (addr->sa_family == AF_INET) {
    const auto *ipv4 = reinterpret_cast<const sockaddr_in *>(addr);
    if (inet_ntop(AF_INET, &ipv4->sin_addr, buffer, sizeof(buffer))) return buffer;
    return {};
  }
  if (addr->sa_family == AF_INET6) {
    const auto *ipv6 = reinterpret_cast<const sockaddr_in6 *>(addr);
    if (inet_ntop(AF_INET6, &ipv6->sin6_addr, buffer, sizeof(buffer))) return buffer;
  }
  return {};
}

} // namespace CyberSnapper::IpPolicy
