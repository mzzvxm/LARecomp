// The system's name look-up for server_alias.h, and the host every connection is made to. For the files that
// open sockets: include it after their socket headers.
#pragma once

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#endif

#include <chrono>
#if defined(LARECOMP_TEST_BUILD)
#include <cstdio>
#include <cstdlib>
#endif
#include <string>
#include <vector>

#include "server_alias.h"

namespace larecomp::server_alias {

inline std::vector<std::string> SystemLookup(const std::string& name) {
    std::vector<std::string> out;
#ifdef _WIN32
    WSADATA data;
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) return out;
#endif
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    addrinfo* res = nullptr;
    if (getaddrinfo(name.c_str(), nullptr, &hints, &res) == 0 && res) {
        for (const addrinfo* it = res; it; it = it->ai_next) {
            char text[INET_ADDRSTRLEN] = {};
            const auto* in = reinterpret_cast<const sockaddr_in*>(it->ai_addr);
            if (inet_ntop(AF_INET, &in->sin_addr, text, sizeof(text))) out.emplace_back(text);
        }
        freeaddrinfo(res);
    }
#ifdef _WIN32
    WSACleanup();
#endif
    return out;
}

// How long a program that did not look the name up at its start waits for it: well inside the time it gives a
// server to answer.
inline constexpr std::chrono::milliseconds kLookupLimit{1000};

// The host to open a connection to. The request keeps the name wherever it carries the host inside it.
inline std::string ConnectHost(const std::string& host) {
#if defined(LARECOMP_TEST_BUILD)
    // No test build reaches the official server: a test that gets here has not put its own in its place.
    if (detail::SameText(host, kName) || detail::SameText(host, kEuropeName) || host == kBuiltInAddress ||
        host == kFormerAddress) {
        std::fprintf(stderr, "a test tried to connect to the official server (%s)\n", host.c_str());
        std::abort();
    }
#endif
    const std::string to = ConnectHost(host, SystemLookup, kLookupLimit);
#if defined(LARECOMP_TEST_BUILD)
    if (detail::SameText(to, kName) || to == kBuiltInAddress || to == kFormerAddress) {
        std::fprintf(stderr, "a test tried to connect to the official server (%s)\n", to.c_str());
        std::abort();
    }
#endif
    return to;
}

}  // namespace larecomp::server_alias
