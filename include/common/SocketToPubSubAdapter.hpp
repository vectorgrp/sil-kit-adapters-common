// SPDX-FileCopyrightText: Copyright 2025 Vector Informatik GmbH
// SPDX-License-Identifier: MIT

#pragma once

#include <atomic>
#include <cstdint>
#include <optional>
#include <vector>
#include <string>
#include <set>
#include <system_error>
#include <type_traits>

#include "silkit/SilKit.hpp"
#include "silkit/services/pubsub/all.hpp"
#include "silkit/services/logging/all.hpp"
#include "silkit/util/serdes/Serializer.hpp"
#include "silkit/util/serdes/Deserializer.hpp"

#include "asio/io_context.hpp"
#include "asio/generic/stream_protocol.hpp"
#include <csignal>

namespace adapters {

class SocketToPubSubAdapter
{
protected:
    using PubSubSpec = SilKit::Services::PubSub::PubSubSpec;
    static constexpr std::size_t SilKitHeaderSize = sizeof(uint32_t);
    struct ParsedPubSubConfig
    {
        std::string address;
        std::string port;
        std::string publisherName;
        std::string subscriberName;
        PubSubSpec pubSpec;
        PubSubSpec subSpec;
        std::optional<uint16_t> localPort; // TCP only: bound before connecting when set
    };

    SocketToPubSubAdapter(asio::io_context& ioContext, SilKit::IParticipant* participant,
                          const std::string& publisherName, const PubSubSpec& pubSpec,
                          const std::string& subscriberName, const PubSubSpec& subSpec)
        : _ioContext{&ioContext}
        , _socket{ioContext}
        , _logger{participant->GetLogger()}
        , _participant{participant}
        , _publisherName{publisherName}
        , _pubSpec{pubSpec}
        , _subscriberName{subscriberName}
        , _subSpec{subSpec}
        , _publisher{nullptr}
        , _subscriber{nullptr}
        , _debugEnabled{_logger->GetLogLevel() <= SilKit::Services::Logging::Level::Debug}
    {
    }

    virtual ~SocketToPubSubAdapter() = default;

    virtual void StartReceivingFromSocket() = 0;
    virtual void WriteOutbound(const uint8_t* data, size_t size) = 0;
    virtual void OnInbound(const SilKit::Services::PubSub::DataMessageEvent& evt) = 0;

protected:
    void CreatePublisher();
    void CreateSubscriber();
    void OnSocketConnected();
    void SerializeAndPublish(uint8_t* bufferBegin, std::size_t payloadSize);
    void ShutdownAdapter(const std::string& logMessage);
    /// Resolves cfg.address:cfg.port and connects over TCP. When cfg.localPort is set, each attempt binds to it before
    /// connecting. Throws std::runtime_error naming the target (and local port) on failure.
    void ConnectTcpSocket(asio::io_context& ioContext, const ParsedPubSubConfig& cfg);
    /// Explains a failed socket operation, e.g. what = "read error while reading payload". If the peer closed the
    /// connection before sending any data, adds a hint.
    std::string DescribeSocketError(const std::error_code& ec, const std::string& what) const;
    /// For WriteOutbound, which runs on a SIL Kit thread: stops the adapter on the socket's io_context thread.
    void OnWriteError(const std::error_code& ec);
    static std::string DescribeTcpTarget(const ParsedPubSubConfig& cfg);
    static ParsedPubSubConfig parseArgument(char* rawArg, std::set<std::string>& alreadyProvidedSockets,
                                            const std::string& participantName,
                                            SilKit::Services::Logging::ILogger* logger, bool isUnixSocket);

    void HandleInboundImpl(std::vector<uint8_t>& buffer, const SilKit::Services::PubSub::DataMessageEvent& evt)
    {
        _deserializer.Reset(SilKit::Util::ToStdVector(evt.data));
        const auto payloadSize = _deserializer.BeginArray();

        buffer.resize(payloadSize);
        for (auto& b : buffer)
        {
            b = _deserializer.Deserialize<uint8_t>(8);
        }
        if (_debugEnabled)
        {
            _logger->Debug("SIL Kit >> Adapter payload size: " + std::to_string(buffer.size()) + " bytes");
        }
        WriteOutbound(buffer.data(), buffer.size());
    }

    template<size_t N>
    void HandleInboundImpl(std::array<uint8_t, N>& buffer, const SilKit::Services::PubSub::DataMessageEvent& evt)
    {
        _deserializer.Reset(SilKit::Util::ToStdVector(evt.data));
        const auto payloadSize = _deserializer.BeginArray();

        if (payloadSize > buffer.size())
        {
            _logger->Error("Inbound payload (" + std::to_string(payloadSize) + ") exceeds fixed buffer capacity ("
                            + std::to_string(buffer.size()) + ")");
            return;
        }
        for (size_t i = 0; i < payloadSize; ++i)
        {
            buffer[i] = _deserializer.Deserialize<uint8_t>(8);
        }
        if (_debugEnabled)
        {
            _logger->Debug("SIL Kit >> Adapter payload size: " + std::to_string(payloadSize) + " bytes");
        }
        WriteOutbound(buffer.data(), payloadSize);
    }

protected:
    asio::io_context* _ioContext;
    asio::generic::stream_protocol::socket _socket;
    SilKit::Services::Logging::ILogger* _logger;
    SilKit::IParticipant* _participant;
    std::string _publisherName;
    PubSubSpec _pubSpec;
    std::string _subscriberName;
    PubSubSpec _subSpec;
    SilKit::Services::PubSub::IDataPublisher* _publisher;
    SilKit::Services::PubSub::IDataSubscriber* _subscriber;
    SilKit::Util::SerDes::Serializer _serializer;
    SilKit::Util::SerDes::Deserializer _deserializer;
    std::string _peer; // "<host>:<port>" or Unix domain socket path
    std::string _localPortInfo; // " from local port <n>", empty for Unix domain sockets
    std::string _refusedHint; // what to check if the peer closes the connection before sending any data
    bool _dataReceived{false};
    std::atomic<bool> _shuttingDown{false};
    bool _socketConnected{false};
    void MarkSocketConnected()
    {
        _socketConnected = true;
    }
    bool IsSocketConnected() const
    {
        return _socketConnected;
    }
    bool _debugEnabled{false};
};

} // namespace adapters
