// SPDX-FileCopyrightText: Copyright 2025 Vector Informatik GmbH
// SPDX-License-Identifier: MIT

#include "SocketToPubSubAdapter.hpp"

#include "Parsing.hpp"
#include "StringUtils.hpp"
#include "common/util/SocketEndpointParsing.hpp"
#include "common/util/PubSubTopicParsing.hpp"
#include "silkit/util/serdes/Serialization.hpp"

#include "Cli.hpp"

#include "asio/connect.hpp"
#include "asio/post.hpp"
#include "asio/ip/tcp.hpp"

using namespace adapters;
using namespace SilKit::Services::PubSub;

SocketToPubSubAdapter::ParsedPubSubConfig SocketToPubSubAdapter::parseArgument(
    char* rawArg, std::set<std::string>& alreadyProvidedSockets, const std::string& participantName,
    SilKit::Services::Logging::ILogger* logger, bool isUnixSocket)
{
    auto args = util::split(rawArg, ",");
    auto it = args.begin();

    util::assertAdditionalIterator(it, args);
    throwInvalidCliIf(alreadyProvidedSockets.insert(*it).second == false);

    std::string address, port;
    std::optional<uint16_t> localPort;
    if (isUnixSocket)
    {
        util_socket::extractUnixSocket(address, port, it);
    }
    else
    {
        util_socket::extractTcpSocket(address, port, localPort, it);
        // each local port can be used by one socket only (0 lets the operating system choose, so it may repeat)
        if (localPort && *localPort != 0)
            throwInvalidCliIf(alreadyProvidedSockets.insert("@" + std::to_string(*localPort)).second == false);
    }

    // inbound topic & labels
    util::assertAdditionalIterator(it, args);
    std::string subscriberName;
    std::string subscriberNamespace;
    util_topic::extractAndEraseNamespaceAndDefaultnameFrom(*it, subscriberName, subscriberNamespace);
    PubSubSpec subSpec(*it++, SilKit::Util::SerDes::MediaTypeData());
    if (!subscriberNamespace.empty())
        subSpec.AddLabel("Namespace", subscriberNamespace, SilKit::Services::MatchingLabel::Kind::Mandatory);
    util_topic::extractTopicLabels(args, it, subSpec);

    // outbound topic & labels
    util::assertAdditionalIterator(it, args);
    std::string publisherName;
    std::string publisherNamespace;
    util_topic::extractAndEraseNamespaceAndDefaultnameFrom(*it, publisherName, publisherNamespace);
    PubSubSpec pubSpec(*it++, SilKit::Util::SerDes::MediaTypeData());
    if (!publisherNamespace.empty())
        pubSpec.AddLabel("Namespace", publisherNamespace, SilKit::Services::MatchingLabel::Kind::Optional);
    util_topic::extractTopicLabels(args, it, pubSpec);

    throwInvalidCliIf(it != args.end());

    if (subscriberName.empty())
        subscriberName = util_topic::generateSubscriberNameFrom(participantName);
    if (publisherName.empty())
        publisherName = util_topic::generatePublisherNameFrom(participantName);

    logger->Debug("Parsed pub/sub argument for address=" + address);
    return ParsedPubSubConfig{address, port, publisherName, subscriberName, pubSpec, subSpec, localPort};
}

namespace {

/// Connects a socket bound to `localPort`. asio::connect() closes and reopens the socket for each resolved endpoint,
/// which would drop the bind, so each candidate gets its own socket that is bound before connecting.
asio::ip::tcp::socket ConnectBound(asio::io_context& ioContext, const asio::ip::tcp::resolver::results_type& endpoints,
                                   uint16_t localPort)
{
    std::string errors; // one entry per resolved address that failed
    for (const auto& entry : endpoints)
    {
        const asio::ip::tcp::endpoint remote = entry.endpoint();
        asio::ip::tcp::socket candidate(ioContext);
        asio::error_code ec;
        const char* step = "open";
        candidate.open(remote.protocol(), ec);
#ifndef _WIN32
        // Lets a restarted adapter bind the same local port while the previous connection is in TIME_WAIT.
        // Not set on Windows, where SO_REUSEADDR would let the socket take a port another socket is bound to.
        if (!ec)
        {
            step = "set SO_REUSEADDR";
            candidate.set_option(asio::socket_base::reuse_address(true), ec);
        }
#endif
        if (!ec)
        {
            step = "bind";
            candidate.bind(asio::ip::tcp::endpoint(remote.protocol(), localPort), ec);
        }
        if (!ec)
        {
            step = "connect";
            candidate.connect(remote, ec);
            // Linux lets a socket bound to the target port connect to itself when nothing listens there
            if (!ec)
            {
                const auto local = candidate.local_endpoint(ec);
                if (!ec && local == candidate.remote_endpoint(ec))
                    ec = asio::error::connection_refused;
            }
        }
        if (!ec)
            return candidate;
        errors += (errors.empty() ? "" : "; ") + std::string(step) + " failed for " + remote.address().to_string() + ':'
                  + std::to_string(remote.port()) + ": " + ec.message();
    }
    throw std::runtime_error(errors.empty() ? "no address resolved" : errors);
}

} // namespace

void SocketToPubSubAdapter::ConnectTcpSocket(asio::io_context& ioContext, const ParsedPubSubConfig& cfg)
{
    asio::ip::tcp::socket socket(ioContext);
    try
    {
        asio::ip::tcp::resolver resolver(ioContext);
        const auto endpoints = resolver.resolve(cfg.address, cfg.port);

        if (cfg.localPort)
            socket = ConnectBound(ioContext, endpoints, *cfg.localPort);
        else
            asio::connect(socket, endpoints);
    }
    catch (const std::exception& e)
    {
        throw std::runtime_error(std::string(e.what()) + "\nError encountered while trying to connect to socket at \""
                                 + DescribeTcpTarget(cfg) + '"');
    }

    _peer = cfg.address + ':' + cfg.port;
    asio::error_code ec;
    const auto local = socket.local_endpoint(ec);
    if (!ec)
        _localPortInfo = " from local port " + std::to_string(local.port());
    if (cfg.localPort && *cfg.localPort != 0)
        _refusedHint = "Check that the server accepts connections from this local port.";
    else
        _refusedHint = "If the server tells its clients apart by source port, set the expected one with " + _peer
                       + "@<local port>.";
    _socket = std::move(socket);
}

std::string SocketToPubSubAdapter::DescribeSocketError(const std::error_code& ec, const std::string& what) const
{
    const std::string details = " (code=" + std::to_string(ec.value()) + ", msg=" + ec.message() + ")";
    // a peer that closes while data sent to it is still unread resets the connection instead of ending it
    const bool closedByPeer =
        ec == asio::error::eof || ec == asio::error::connection_reset || ec == asio::error::connection_aborted
        || ec == asio::error::broken_pipe;
    if (!closedByPeer)
        return "Socket " + what + " on " + _peer + _localPortInfo + details;

    std::string message = _peer + " closed the connection" + _localPortInfo;
    if (_dataReceived)
        return message + details;
    message += " before sending any data";
    if (!_refusedHint.empty())
        message += ". " + _refusedHint;
    return message + details;
}

std::string SocketToPubSubAdapter::DescribeTcpTarget(const ParsedPubSubConfig& cfg)
{
    std::string description = cfg.address + ':' + cfg.port;
    if (cfg.localPort && *cfg.localPort != 0)
        description += " from local port " + std::to_string(*cfg.localPort);
    return description;
}

void SocketToPubSubAdapter::CreatePublisher()
{
    if (_publisher)
        return;
    _publisher = _participant->CreateDataPublisher(_publisherName, _pubSpec);
}

void SocketToPubSubAdapter::CreateSubscriber()
{
    if (_subscriber)
        return;
    _subscriber = _participant->CreateDataSubscriber(
        _subscriberName, _subSpec,
        SilKit::Services::PubSub::DataMessageHandler{
            [this](SilKit::Services::PubSub::IDataSubscriber*, const SilKit::Services::PubSub::DataMessageEvent& evt) {
        OnInbound(evt);
    }});
}

void SocketToPubSubAdapter::OnSocketConnected()
{
    _logger->Info("Socket connection successfully established to " + _peer + _localPortInfo);
    MarkSocketConnected();
    CreatePublisher();
    CreateSubscriber();
    StartReceivingFromSocket();
}

void SocketToPubSubAdapter::SerializeAndPublish(uint8_t* bufferBegin, std::size_t payloadSize)
{
    _serializer.BeginArray(payloadSize);
    auto serBuf = _serializer.ReleaseBuffer(); // length prefix (SilKitHeaderSize bytes)
    assert(serBuf.size() == SilKitHeaderSize);
    std::memcpy(bufferBegin, serBuf.data(), serBuf.size());
    _publisher->Publish(SilKit::Util::Span<uint8_t>(bufferBegin, serBuf.size() + payloadSize));
}

void SocketToPubSubAdapter::OnWriteError(const std::error_code& ec)
{
    // the message is built on the io_context thread, which owns _dataReceived
    asio::post(*_ioContext, [this, ec] { ShutdownAdapter(DescribeSocketError(ec, "write error")); });
}

void SocketToPubSubAdapter::ShutdownAdapter(const std::string& logMessage)
{
    if (_shuttingDown.exchange(true))
        return;
    RequestErrorExit();
    if (_logger)
        _logger->Error(logMessage);
    _socket.close();
    if (_ioContext)
        _ioContext->stop();
#ifdef WIN32
    GenerateConsoleCtrlEvent(CTRL_C_EVENT, 0);
#else
    std::raise(SIGINT);
#endif
}