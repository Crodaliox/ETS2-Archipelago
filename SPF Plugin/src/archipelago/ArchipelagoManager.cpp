#include "archipelago/ArchipelagoManager.h"

#include "archipelago/CheckManager.h"
#include "archipelago/ItemManager.h"
#include "core/PluginState.h"
#include "utils/Config.h"
#include "utils/Json.h"
#include "utils/Logger.h"
#include <cctype>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <exception>
#include <mutex>
#include <string>
#include <thread>

#pragma comment(lib, "Ws2_32.lib")

std::atomic<bool> g_bridgeStop{ false };
std::atomic<bool> g_bridgeConnected{ false };

static std::thread g_bridgeThread;

static std::mutex g_bridgeWaitMutex;
static std::condition_variable g_bridgeWaitCv;

// ------------------------------------------------------------
// WAIT
// ------------------------------------------------------------

static void WaitForBridgeRetry()
{
    std::unique_lock<std::mutex> lock(g_bridgeWaitMutex);

    g_bridgeWaitCv.wait_for(
        lock,
        std::chrono::seconds(2),
        []()
        {
            return g_bridgeStop.load();
        }
    );
}

// ------------------------------------------------------------
// TCP SEND
// ------------------------------------------------------------

bool BridgeSendAll(
    SOCKET socketHandle,
    const char* data,
    int length
)
{
    int sent = 0;

    while (sent < length && !g_bridgeStop.load())
    {
        const int result = send(
            socketHandle,
            data + sent,
            length - sent,
            0
        );

        if (result == SOCKET_ERROR || result == 0)
            return false;

        sent += result;
    }

    return sent == length;
}

// Called only by ArchipelagoBridgeWorker, which owns the connected socket.
// A failed send puts the current log back at the front for the next connection.
static bool SendPendingBridgeLogs(SOCKET socketHandle)
{
    constexpr size_t MAX_LOGS_PER_PUMP = 64;

    for (size_t sentCount = 0; sentCount < MAX_LOGS_PER_PUMP; ++sentCount)
    {
        PendingBridgeLog pending;
        bool haveMessage = false;

        {
            std::lock_guard<std::mutex> lock(g_bridgeLogMutex);
            if (!g_pendingBridgeLogs.empty())
            {
                pending = std::move(g_pendingBridgeLogs.front());
                g_pendingBridgeLogs.pop_front();
                haveMessage = true;
            }
            else if (g_droppedBridgeLogCount > 0)
            {
                pending.level = "warning";
                pending.message =
                    "[SPF LOG] Some messages were omitted because the forwarding queue was full (count=" +
                    std::to_string(g_droppedBridgeLogCount) + ")";
                g_droppedBridgeLogCount = 0;
                haveMessage = true;
            }
        }

        if (!haveMessage)
            return true;

        const std::string jsonLine =
            std::string("{\"type\":\"log\",\"level\":\"") +
            pending.level +
            "\",\"message\":\"" +
            EscapeJsonString(pending.message) +
            "\"}\n";

        if (!BridgeSendAll(
            socketHandle,
            jsonLine.c_str(),
            static_cast<int>(jsonLine.size())
        ))
        {
            std::lock_guard<std::mutex> lock(g_bridgeLogMutex);
            g_pendingBridgeLogs.push_front(std::move(pending));
            while (g_pendingBridgeLogs.size() > MAX_PENDING_BRIDGE_LOGS)
            {
                g_pendingBridgeLogs.pop_back();
                ++g_droppedBridgeLogCount;
            }
            return false;
        }
    }

    return true;
}

// ------------------------------------------------------------
// TCP CONNECTION WORKER
// ------------------------------------------------------------

static void ArchipelagoBridgeWorker()
{
    WSADATA wsaData{};

    const int startupResult =
        WSAStartup(MAKEWORD(2, 2), &wsaData);

    if (startupResult != 0)
    {
        QueueBridgeLog(
            SPF_LOG_ERROR,
            "[AP TCP] WSAStartup failed"
        );
        return;
    }

    QueueBridgeLog(
        SPF_LOG_INFO,
        "[AP TCP] Bridge worker started"
    );

    bool waitingMessageSent = false;

    while (!g_bridgeStop.load())
    {
        SOCKET socketHandle = socket(
            AF_INET,
            SOCK_STREAM,
            IPPROTO_TCP
        );

        if (socketHandle == INVALID_SOCKET)
        {
            if (!waitingMessageSent)
            {
                QueueBridgeLog(
                    SPF_LOG_ERROR,
                    "[AP TCP] Unable to create socket"
                );

                waitingMessageSent = true;
            }

            WaitForBridgeRetry();
            continue;
        }

        sockaddr_in serverAddress{};

        serverAddress.sin_family = AF_INET;
        serverAddress.sin_port = htons(AP_BRIDGE_PORT);

        if (InetPtonA(
            AF_INET,
            AP_BRIDGE_HOST,
            &serverAddress.sin_addr
        ) != 1)
        {
            QueueBridgeLog(
                SPF_LOG_ERROR,
                "[AP TCP] Invalid server address"
            );

            closesocket(socketHandle);
            WaitForBridgeRetry();
            continue;
        }

        const int connectionResult = connect(
            socketHandle,
            reinterpret_cast<sockaddr*>(&serverAddress),
            sizeof(serverAddress)
        );

        if (connectionResult == SOCKET_ERROR)
        {
            if (!waitingMessageSent)
            {
                const int error = WSAGetLastError();

                char buffer[256];

                std::snprintf(
                    buffer,
                    sizeof(buffer),
                    "[AP TCP] Python server unavailable | WSA error=%d | retrying",
                    error
                );

                QueueBridgeLog(SPF_LOG_WARN, buffer);

                waitingMessageSent = true;
            }

            closesocket(socketHandle);
            WaitForBridgeRetry();
            continue;
        }

        waitingMessageSent = false;

        // Receive timeout: permet un arrêt propre du thread.
        DWORD timeoutMs = 1000;

        setsockopt(
            socketHandle,
            SOL_SOCKET,
            SO_RCVTIMEO,
            reinterpret_cast<const char*>(&timeoutMs),
            sizeof(timeoutMs)
        );

        QueueBridgeLog(
            SPF_LOG_INFO,
            "[AP TCP] Connected to Python server"
        );

        // ----------------------------------------------------
        // HANDSHAKE
        // ----------------------------------------------------

        char helloMessage[128];

        std::snprintf(
            helloMessage,
            sizeof(helloMessage),
            "{\"type\":\"hello\",\"protocol\":%d}\n",
            AP_BRIDGE_PROTOCOL
        );

        if (!BridgeSendAll(
            socketHandle,
            helloMessage,
            static_cast<int>(std::strlen(helloMessage))
        ))
        {
            QueueBridgeLog(
                SPF_LOG_WARN,
                "[AP TCP] Failed to send hello"
            );

            closesocket(socketHandle);
            WaitForBridgeRetry();
            continue;
        }

        QueueBridgeLog(
            SPF_LOG_INFO,
            "[AP TCP] Hello sent; waiting for welcome"
        );

        // ----------------------------------------------------
        // RECEIVE LOOP
        // ----------------------------------------------------

        std::string receiveBuffer;

        bool handshakeCompleted = false;
        bool protocolRejected = false;
        bool stopConnection = false;

        char temporaryBuffer[4096];

        while (!g_bridgeStop.load())
        {
            const int received = recv(
                socketHandle,
                temporaryBuffer,
                sizeof(temporaryBuffer),
                0
            );

            if (received == SOCKET_ERROR)
            {
                const int error = WSAGetLastError();

                if (error == WSAETIMEDOUT ||
                    error == WSAEWOULDBLOCK)
                {
                    if (handshakeCompleted &&
                        (!SendPendingBridgeLogs(socketHandle) ||
                            !SendPendingLocationChecks(socketHandle)))
                    {
                        break;
                    }

                    continue;
                }

                break;
            }

            if (received == 0)
                break;

            receiveBuffer.append(
                temporaryBuffer,
                received
            );

            // Limite identique au protocole Python.
            if (receiveBuffer.size() > 64 * 1024)
            {
                QueueBridgeLog(
                    SPF_LOG_ERROR,
                    "[AP TCP] Incoming message exceeds 64 KiB"
                );

                break;
            }

            // JSON Lines : un message par ligne.
            size_t newlinePosition = 0;

            while ((newlinePosition = receiveBuffer.find('\n'))
                != std::string::npos)
            {
                std::string line =
                    receiveBuffer.substr(0, newlinePosition);

                receiveBuffer.erase(
                    0,
                    newlinePosition + 1
                );

                if (line.empty())
                    continue;

                const std::string messageType =
                    GetJsonStringField(line, "type");

                if (messageType == "welcome")
                {
                    uint64_t protocolVersion = 0;

                    if (!GetJsonUInt64Field(line, "protocol", protocolVersion) ||
                        protocolVersion != AP_BRIDGE_PROTOCOL)
                    {
                        QueueBridgeLog(
                            SPF_LOG_ERROR,
                            "[AP TCP] Invalid welcome protocol version"
                        );

                        protocolRejected = true;
                        break;
                    }

                    handshakeCompleted = true;
                    g_bridgeConnected.store(true);

                    ApplyCityDiscoveryRadiusFromMessage(line);
                    ApplyDeliveryLocationCountFromMessage(line);
                    ApplyLevelLocationCountFromMessage(line);
                    ApplyDeliveryCitiesGoalFromMessage(line);
                    ApplyDeliveryCitiesGoalCitiesFromMessage(line);
                    ApplyDeliveryCityCountingFromMessage(line);
                    ApplyPlayerNameFromMessage(line);

                    const std::string sessionId =
                        GetJsonStringField(line, "session_id");

                    if (!sessionId.empty())
                    {
                        if (!LoadPluginStateForSession(sessionId))
                        {
                            g_apSlotReady.store(false);
                            QueueBridgeLog(
                                SPF_LOG_ERROR,
                                "[AP STATE] Could not restore Archipelago session state"
                            );
                            QueueBridgeLog(
                                SPF_LOG_ERROR,
                                "[AP SESSION] Slot is connected, but local session state could not be restored"
                            );
                        }
                        else
                        {
                            g_apSlotEverConnected.store(true, std::memory_order_release);
                            g_apServerDisconnectedAfterConnection.store(false, std::memory_order_release);
                            const bool wasReady = g_apSlotReady.exchange(true);
                            if (!wasReady)
                            {
                                QueueBridgeLog(
                                    SPF_LOG_INFO,
                                    "[AP SESSION] Connected to Archipelago slot"
                                );
                            }
                        }
                    }
                    else
                    {
                        const bool wasReady = g_apSlotReady.exchange(false);
                        const bool hadConnectedSlot =
                            g_apSlotEverConnected.load(std::memory_order_acquire);
                        if (hadConnectedSlot)
                        {
                            g_apServerDisconnectedAfterConnection.store(true, std::memory_order_release);
                        }
                        QueueBridgeLog(
                            SPF_LOG_WARN,
                            (wasReady || hadConnectedSlot)
                            ? "[AP SESSION] Archipelago slot disconnected"
                            : "[AP SESSION] Local bridge connected; waiting for an Archipelago slot"
                        );
                    }

                    QueueBridgeLog(
                        SPF_LOG_INFO,
                        "[AP TCP] Handshake accepted by Python"
                    );

                    continue;
                }

                if (messageType == "bridge_error")
                {
                    QueueBridgeLog(
                        SPF_LOG_ERROR,
                        "[AP TCP] Python rejected bridge handshake"
                    );

                    protocolRejected = true;
                    break;
                }

                if (messageType == "settings")
                {
                    ApplyCityDiscoveryRadiusFromMessage(line);
                    ApplyDeliveryLocationCountFromMessage(line);
                    ApplyLevelLocationCountFromMessage(line);
                    ApplyDeliveryCitiesGoalFromMessage(line);
                    ApplyDeliveryCitiesGoalCitiesFromMessage(line);
                    ApplyDeliveryCityCountingFromMessage(line);
                    ApplyPlayerNameFromMessage(line);
                    const std::string settingsSessionId = GetJsonStringField(line, "session_id");
                    if (!settingsSessionId.empty())
                    {
                        if (LoadPluginStateForSession(settingsSessionId))
                        {
                            g_apSlotEverConnected.store(true, std::memory_order_release);
                            g_apServerDisconnectedAfterConnection.store(false, std::memory_order_release);
                            const bool wasReady = g_apSlotReady.exchange(true);
                            if (!wasReady)
                            {
                                QueueBridgeLog(
                                    SPF_LOG_INFO,
                                    "[AP SESSION] Connected to Archipelago slot"
                                );
                            }
                        }
                        else
                        {
                            g_apSlotReady.store(false);
                            QueueBridgeLog(
                                SPF_LOG_ERROR,
                                "[AP SESSION] Slot settings received, but local session state could not be restored"
                            );
                        }
                    }
                    else
                    {
                        const bool wasReady = g_apSlotReady.exchange(false);
                        const bool hadConnectedSlot =
                            g_apSlotEverConnected.load(std::memory_order_acquire);
                        if (hadConnectedSlot)
                        {
                            g_apServerDisconnectedAfterConnection.store(true, std::memory_order_release);
                        }
                        if (wasReady || hadConnectedSlot)
                        {
                            QueueBridgeLog(
                                SPF_LOG_WARN,
                                "[AP SESSION] Disconnected from Archipelago slot"
                            );
                        }
                    }
                    continue;
                }

                if (messageType == "location_ack")
                {
                    HandleLocationAck(line);
                    continue;
                }

                if (messageType == "received_item")
                {
                    if (!HandleReceivedItem(line, socketHandle))
                    {
                        stopConnection = true;
                        break;
                    }

                    continue;
                }

                if (messageType == "pong")
                {
                    continue;
                }

                if (messageType == "goal_ack")
                {
                    const std::string eventId = GetJsonStringField(line, "event_id");
                    bool accepted = false;
                    if (eventId == DELIVERY_CITY_GOAL_EVENT_ID &&
                        GetJsonBoolField(line, "accepted", accepted) && accepted)
                    {
                        g_deliveryCityGoalCompletionPending.store(false, std::memory_order_release);
                        QueueBridgeLog(
                            SPF_LOG_INFO,
                            "[AP GOAL] Python acknowledged delivery-city goal completion"
                        );
                    }
                    else
                    {
                        QueueBridgeLog(
                            SPF_LOG_WARN,
                            "[AP GOAL] Goal acknowledgement was invalid or rejected; retry remains pending"
                        );
                    }
                    continue;
                }

                // Les messages inconnus sont ignorés afin de conserver
                // la compatibilité avec les extensions futures du protocole.
            }

            if (protocolRejected || stopConnection)
                break;

            if (handshakeCompleted &&
                (!SendPendingBridgeLogs(socketHandle) ||
                    !SendPendingLocationChecks(socketHandle)))
            {
                break;
            }
        }

        g_bridgeConnected.store(false);
        g_apSlotReady.store(false, std::memory_order_release);

        closesocket(socketHandle);

        if (!g_bridgeStop.load())
        {
            QueueBridgeLog(
                SPF_LOG_WARN,
                handshakeCompleted
                ? "[AP TCP] Python connection lost; reconnecting"
                : "[AP TCP] Connection closed before handshake; reconnecting"
            );

            WaitForBridgeRetry();
        }
    }

    g_bridgeConnected.store(false);
    g_apSlotReady.store(false, std::memory_order_release);

    WSACleanup();

    QueueBridgeLog(
        SPF_LOG_INFO,
        "[AP TCP] Bridge worker stopped"
    );
}

// ------------------------------------------------------------
// START
// ------------------------------------------------------------

void StartArchipelagoBridge()
{
    if (g_bridgeThread.joinable())
        return;

    g_bridgeStop.store(false);

    try
    {
        g_bridgeThread = std::thread(
            ArchipelagoBridgeWorker
        );
    }
    catch (const std::exception&)
    {
        LogMessage(
            SPF_LOG_ERROR,
            "[AP TCP] Failed to start bridge thread"
        );
    }
}

// ------------------------------------------------------------
// STOP
// ------------------------------------------------------------

void StopArchipelagoBridge()
{
    g_bridgeStop.store(true);

    g_bridgeWaitCv.notify_all();

    if (g_bridgeThread.joinable())
        g_bridgeThread.join();

    g_bridgeConnected.store(false);
    g_apSlotReady.store(false, std::memory_order_release);
}
