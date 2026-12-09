// SPDX-FileCopyrightText: Copyright 2025 Vector Informatik GmbH
// SPDX-License-Identifier: MIT

#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "Parsing.hpp"
#include "StringUtils.hpp"

namespace adapters {
namespace util_socket {

/// Parses a port number "0".."65535" (0 lets the operating system choose). Throws InvalidCli otherwise.
inline uint16_t parsePortNumber(const std::string& s)
{
    throwInvalidCliIf(s.empty() || s.size() > 5 || s.find_first_not_of("0123456789") != std::string::npos);
    const unsigned long value = std::stoul(s);
    throwInvalidCliIf(value > 65535);
    return static_cast<uint16_t>(value);
}

/// Parses "<host>:<port>[@<local port>]" and advances arg_iter. localPort is the port the socket binds to before
/// connecting, if given.
inline void extractTcpSocket(std::string& address, std::string& port, std::optional<uint16_t>& localPort,
                             std::vector<std::string>::iterator& arg_iter)
{
    const std::string& token = *arg_iter++;
    const auto at = token.find('@');

    auto hostPort = util::split(token.substr(0, at), ":");
    throwInvalidCliIf(hostPort.size() != 2);
    address = hostPort[0];
    port = hostPort[1];

    if (at == std::string::npos)
        localPort.reset();
    else
        localPort = parsePortNumber(token.substr(at + 1));
}

/// Parses "<host>:<port>" and advances arg_iter. A local port ("@<local port>") is rejected.
inline void extractTcpSocket(std::string& address, std::string& port, std::vector<std::string>::iterator& arg_iter)
{
    std::optional<uint16_t> localPort;
    extractTcpSocket(address, port, localPort, arg_iter);
    throwInvalidCliIf(localPort.has_value());
}

/// Parses a Unix domain socket path and advances arg_iter.
/// Unix domain sockets have no source port to bind, so a local port ("@<local port>") is rejected:
/// any '@' in the path is a usage error rather than part of the file name.
inline void extractUnixSocket(std::string& address, std::string& port, std::vector<std::string>::iterator& arg_iter)
{
    throwInvalidCliIf(arg_iter->find('@') != std::string::npos);
    address = *arg_iter++;
    port = "-1"; // sentinel for UDS
}

} // namespace util_socket
} // namespace adapters
