#include <winsock2.h>
#include <ws2tcpip.h>

#include <SPF_Plugin.h>
#include <SPF_Manifest_API.h>
#include <SPF_Telemetry_API.h>
#include <SPF_Logger_API.h>
#include <SPF_Formatting_API.h>
#include <SPF_Hooks_API.h>

#include <cstring>
#include <cstdint>
#include <cstdio>
#include <atomic>
#include <mutex>
#include <unordered_set>
#include <type_traits>
#include <thread>
#include <chrono>
#include <condition_variable>
#include <string>
#include <vector>
#include <utility>
#include <deque>
#include <algorithm>

#include <cctype>

#pragma comment(lib, "Ws2_32.lib")

// ============================================================
// CONFIGURATION
// ============================================================

static constexpr const char* QUICK_JOBS_ROW_SIGNATURE =
"48 89 74 24 10 57 "
"48 81 EC 60 08 00 00 "
"4C 8D 54 24 58 "
"48 8B F2";

using QuickJobsRowUpdate_t = void(*)(void*, uint64_t);

static constexpr int64_t MAX_QUICK_JOBS = 1024;

// ============================================================
// ARCHIPELAGO CHECK TYPES
// ============================================================

enum class ArchipelagoCheckType
{
    Temporary,
    Permanent
};

// ============================================================
// GLOBAL STATE
// ============================================================

static const SPF_Core_API* g_coreAPI = nullptr;

static SPF_Logger_API* g_loggerAPI = nullptr;
static SPF_Formatting_API* g_formattingAPI = nullptr;
static SPF_Logger_Handle* g_loggerHandle = nullptr;

static SPF_Telemetry_Handle* g_telemetryHandle = nullptr;

static SPF_Telemetry_Callback_Handle* g_truckCallback = nullptr;
static SPF_Telemetry_Callback_Handle* g_jobDataCallback = nullptr;
static SPF_Telemetry_Callback_Handle* g_gameplayCallback = nullptr;

static QuickJobsRowUpdate_t o_QuickJobsRowUpdate = nullptr;
static SPF_Hook_Handle* g_quickJobsRowHook = nullptr;

// ============================================================
// PENDING ARCHIPELAGO LOCATION CHECKS
// ============================================================

struct PendingLocationCheck
{
    std::string eventId;
    std::string jsonLine;

    std::chrono::steady_clock::time_point nextAttempt;
};

static std::mutex g_locationCheckMutex;

static std::deque<PendingLocationCheck> g_pendingLocationChecks;

// Compteur provisoire pour les deux Locations de test.
static std::atomic<uint64_t> g_deliveryCheckCounter{ 0 };

static constexpr uint64_t MAX_TEST_DELIVERY_CHECKS = 2;


// ============================================================
// ARCHIPELAGO TCP BRIDGE
// ============================================================

static constexpr const char* AP_BRIDGE_HOST = "127.0.0.1";
static constexpr unsigned short AP_BRIDGE_PORT = 39821;
static constexpr int AP_BRIDGE_PROTOCOL = 1;

static std::atomic<bool> g_bridgeStop{ false };
static std::atomic<bool> g_bridgeConnected{ false };

static std::thread g_bridgeThread;

static std::mutex g_bridgeWaitMutex;
static std::condition_variable g_bridgeWaitCv;

static std::mutex g_spfLogMutex;

// ------------------------------------------------------------
// LOG QUEUE
// ------------------------------------------------------------

static void LogMessage(SPF_LogLevel level, const char* message)
{
    if (!message)
        return;

    std::lock_guard<std::mutex> lock(g_spfLogMutex);

    if (!g_loggerAPI || !g_loggerHandle)
        return;

    g_loggerAPI->Log(g_loggerHandle, level, message);
}

static void QueueBridgeLog(
    SPF_LogLevel level,
    const char* message
)
{
    LogMessage(level, message);
}

// ============================================================
// QUEUE DELIVERY LOCATION CHECK
// ============================================================

static void QueueDeliveryLocationCheck()
{
    const uint64_t deliveryNumber =
        g_deliveryCheckCounter.fetch_add(1) + 1;

    // Notre World minimal ne contient que deux Locations de test.
    if (deliveryNumber > MAX_TEST_DELIVERY_CHECKS)
    {
        LogMessage(
            SPF_LOG_WARN,
            "[AP CHECK] Test locations exhausted. No more delivery checks available."
        );
        return;
    }

    const char* locationName =
        deliveryNumber == 1
        ? "Test Delivery 1"
        : "Test Delivery 2";

    // Identifiant unique pour cet événement.
    const auto timestamp =
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()
        ).count();

    const std::string eventId =
        "ets2-delivery-" +
        std::to_string(timestamp) + "-" +
        std::to_string(deliveryNumber);

    // Construction du message JSON Lines.
    const std::string jsonLine =
        "{\"type\":\"location_check\","
        "\"event_id\":\"" + eventId + "\","
        "\"location_name\":\"" + locationName + "\"}\n";

    {
        std::lock_guard<std::mutex> lock(g_locationCheckMutex);

        g_pendingLocationChecks.push_back({
            eventId,
            jsonLine,
            std::chrono::steady_clock::now()
            });
    }

    char buffer[320];

    std::snprintf(
        buffer,
        sizeof(buffer),
        "[AP CHECK] Delivery check queued | Number=%llu | Location=%s | EventID=%s",
        static_cast<unsigned long long>(deliveryNumber),
        locationName,
        eventId.c_str()
    );

    LogMessage(SPF_LOG_INFO, buffer);
}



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

static bool BridgeSendAll(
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

// ============================================================
// SEND PENDING LOCATION CHECKS
// ============================================================

static bool SendPendingLocationChecks(SOCKET socketHandle)
{
    std::vector<std::string> messages;

    const auto now = std::chrono::steady_clock::now();

    {
        std::lock_guard<std::mutex> lock(g_locationCheckMutex);

        for (auto& check : g_pendingLocationChecks)
        {
            if (now >= check.nextAttempt)
            {
                // Éviter les renvois trop fréquents si Python
                // n'a pas encore répondu.
                check.nextAttempt =
                    now + std::chrono::seconds(5);

                messages.push_back(check.jsonLine);
            }
        }
    }

    for (const auto& message : messages)
    {
        if (!BridgeSendAll(
            socketHandle,
            message.c_str(),
            static_cast<int>(message.size())
        ))
        {
            LogMessage(
                SPF_LOG_WARN,
                "[AP CHECK] Failed to send location check"
            );

            return false;
        }

        LogMessage(
            SPF_LOG_INFO,
            "[AP CHECK] Location check sent to Python"
        );
    }

    return true;
}

// ------------------------------------------------------------
// JSON TYPE EXTRACTION
// ------------------------------------------------------------

// Le handshake utilise uniquement le champ "type".
// Il n'est pas nécessaire d'introduire une bibliothèque JSON
// externe pour cette première étape.

static std::string GetJsonStringField(
    const std::string& json,
    const char* field
)
{
    const std::string key =
        std::string("\"") + field + "\"";

    const size_t keyPosition = json.find(key);

    if (keyPosition == std::string::npos)
        return {};

    const size_t colonPosition =
        json.find(':', keyPosition + key.length());

    if (colonPosition == std::string::npos)
        return {};

    const size_t firstQuote =
        json.find('"', colonPosition + 1);

    if (firstQuote == std::string::npos)
        return {};

    const size_t secondQuote =
        json.find('"', firstQuote + 1);

    if (secondQuote == std::string::npos)
        return {};

    return json.substr(
        firstQuote + 1,
        secondQuote - firstQuote - 1
    );
}

static bool GetJsonBoolField(
    const std::string& json,
    const char* field,
    bool& value
)
{
    const std::string key =
        std::string("\"") + field + "\"";

    const size_t keyPosition = json.find(key);

    if (keyPosition == std::string::npos)
        return false;

    const size_t colonPosition =
        json.find(':', keyPosition + key.length());

    if (colonPosition == std::string::npos)
        return false;

    size_t position = colonPosition + 1;

    while (position < json.length() &&
        std::isspace(static_cast<unsigned char>(json[position])))
    {
        ++position;
    }

    if (json.compare(position, 4, "true") == 0)
    {
        value = true;
        return true;
    }

    if (json.compare(position, 5, "false") == 0)
    {
        value = false;
        return true;
    }

    return false;
}


// ============================================================
// LOCATION ACK HANDLING
// ============================================================

static void HandleLocationAck(const std::string& message)
{
    const std::string eventId =
        GetJsonStringField(message, "event_id");

    bool accepted = false;

    if (eventId.empty() ||
        !GetJsonBoolField(message, "accepted", accepted))
    {
        LogMessage(
            SPF_LOG_WARN,
            "[AP CHECK] Invalid location acknowledgement"
        );
        return;
    }

    bool found = false;

    {
        std::lock_guard<std::mutex> lock(g_locationCheckMutex);

        auto it = std::find_if(
            g_pendingLocationChecks.begin(),
            g_pendingLocationChecks.end(),
            [&eventId](const PendingLocationCheck& check)
            {
                return check.eventId == eventId;
            }
        );

        if (it == g_pendingLocationChecks.end())
            return;

        found = true;

        if (accepted)
        {
            g_pendingLocationChecks.erase(it);
        }
        else
        {
            it->nextAttempt =
                std::chrono::steady_clock::now() +
                std::chrono::seconds(3);
        }
    }

    if (found && accepted)
    {
        LogMessage(
            SPF_LOG_INFO,
            "[AP CHECK] Location accepted by Python"
        );
    }
    else if (found)
    {
        LogMessage(
            SPF_LOG_WARN,
            "[AP CHECK] Location rejected by Python; retry scheduled"
        );
    }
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

        const char helloMessage[] =
            "{\"type\":\"hello\",\"protocol\":1}\n";

        if (!BridgeSendAll(
            socketHandle,
            helloMessage,
            static_cast<int>(sizeof(helloMessage) - 1)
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
        bool receivedItemWarningSent = false;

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
                        !SendPendingLocationChecks(socketHandle))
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
                    handshakeCompleted = true;
                    g_bridgeConnected.store(true);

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

                if (messageType == "location_ack")
                {
                    HandleLocationAck(line);
                    continue;
                }

               

                if (messageType == "received_item" &&
                    !receivedItemWarningSent)
                {
                    QueueBridgeLog(
                        SPF_LOG_WARN,
                        "[AP TCP] received_item received, but item handling is not implemented yet"
                    );

                    receivedItemWarningSent = true;
                    continue;
                }

                // Les autres messages seront traités dans
                // l'étape suivante du protocole.
            }

            if (protocolRejected)
                break;

            if (handshakeCompleted &&
                !SendPendingLocationChecks(socketHandle))
            {
                break;
            }
        }

        g_bridgeConnected.store(false);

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

    WSACleanup();

    QueueBridgeLog(
        SPF_LOG_INFO,
        "[AP TCP] Bridge worker stopped"
    );
}

// ------------------------------------------------------------
// START
// ------------------------------------------------------------

static void StartArchipelagoBridge()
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

static void StopArchipelagoBridge()
{
    g_bridgeStop.store(true);

    g_bridgeWaitCv.notify_all();

    if (g_bridgeThread.joinable())
        g_bridgeThread.join();

    g_bridgeConnected.store(false);
}

// ============================================================
// QUICK JOBS PROGRESSION
// ============================================================

// Nombre de déblocages permanents reçus.
// Ces déblocages ne sont jamais consommés lors d'une sélection.
static int64_t g_permanentQuickJobs = 0;

// Nombre de déblocages temporaires encore disponibles.
// Un déblocage temporaire est retiré au démarrage de la prochaine
// mission détectée par le passage de on_job=false à on_job=true.
static int64_t g_temporaryQuickJobsAvailable = 0;

// État précédent de SPF_JobData.on_job.
// Le déblocage temporaire est consommé sur le front false -> true.
static bool g_jobStateInitialized = false;
static bool g_previousOnJob = false;

// Synchronisation des accès à la progression et à l'état de mission.
static std::mutex g_progressMutex;

// Identifiants des checks déjà reçus.
// Empêche de compter plusieurs fois le même check.
static std::unordered_set<int64_t> g_processedLocationChecks;

// Nombre maximum de Quick Jobs actuellement affichables.
static std::atomic<int64_t> g_quickJobsDisplayLimit{ 0 };


// ============================================================
// QUICK JOBS DISPLAY LIMIT
// ============================================================

static void SetQuickJobsDisplayLimit(int64_t newLimit)
{
    if (newLimit < 0)
        newLimit = 0;

    if (newLimit > MAX_QUICK_JOBS)
        newLimit = MAX_QUICK_JOBS;

    const int64_t previousLimit =
        g_quickJobsDisplayLimit.exchange(newLimit);

    if (previousLimit != newLimit)
    {
        char buffer[256];

        std::snprintf(
            buffer,
            sizeof(buffer),
            "[QJ LIMIT] Display limit changed: %lld -> %lld",
            static_cast<long long>(previousLimit),
            static_cast<long long>(newLimit)
        );

        LogMessage(SPF_LOG_INFO, buffer);
    }
}

// ============================================================
// PROGRESSION CALCULATION
// ============================================================

// À appeler avec g_progressMutex verrouillé.
//
// IMPORTANT : la mission temporaire en cours n'est PAS comptée.
// Le total représente uniquement les déblocages encore utilisables :
//   - tous les déblocages permanents ;
//   - les déblocages temporaires pas encore utilisés au démarrage d'une mission.
//
// Exemple : 1 permanent + 1 temporaire disponible = limite 2.
// Après sélection de la mission temporaire : 1 permanent + 0 temporaire = 1.

static int64_t CalculateQuickJobsLimitLocked()
{
    int64_t total =
        g_permanentQuickJobs +
        g_temporaryQuickJobsAvailable;

    if (total < 0)
        total = 0;

    if (total > MAX_QUICK_JOBS)
        total = MAX_QUICK_JOBS;

    return total;
}

// ============================================================
// ARCHIPELAGO - CHECK RECEIVED
// ============================================================

// Point d'entrée à appeler lorsqu'un check Archipelago est reçu.
//
// locationId : identifiant unique de la location Archipelago.
// type       : Temporary ou Permanent.
//
// Exemple :
// OnArchipelagoCheckReceived(123456, ArchipelagoCheckType::Temporary);
// OnArchipelagoCheckReceived(123457, ArchipelagoCheckType::Permanent);

static bool OnArchipelagoCheckReceived(
    int64_t locationId,
    ArchipelagoCheckType type
)
{
    if (locationId <= 0)
    {
        LogMessage(SPF_LOG_ERROR, "[AP CHECK] Invalid location ID");
        return false;
    }

    if (type != ArchipelagoCheckType::Temporary &&
        type != ArchipelagoCheckType::Permanent)
    {
        LogMessage(SPF_LOG_ERROR, "[AP CHECK] Invalid check type");
        return false;
    }

    int64_t newLimit = 0;
    int64_t permanentCount = 0;
    int64_t temporaryCount = 0;

    {
        std::lock_guard<std::mutex> lock(g_progressMutex);

        // Un même check ne doit être appliqué qu'une seule fois.
        const auto result = g_processedLocationChecks.insert(locationId);

        if (!result.second)
        {
            LogMessage(SPF_LOG_INFO, "[AP CHECK] Duplicate check ignored");
            return false;
        }

        if (type == ArchipelagoCheckType::Temporary)
        {
            if (g_temporaryQuickJobsAvailable < MAX_QUICK_JOBS)
                ++g_temporaryQuickJobsAvailable;
        }
        else
        {
            if (g_permanentQuickJobs < MAX_QUICK_JOBS)
                ++g_permanentQuickJobs;
        }

        newLimit = CalculateQuickJobsLimitLocked();
        permanentCount = g_permanentQuickJobs;
        temporaryCount = g_temporaryQuickJobsAvailable;
    }

    SetQuickJobsDisplayLimit(newLimit);

    char buffer[320];

    std::snprintf(
        buffer,
        sizeof(buffer),
        "[AP CHECK] Received | ID=%lld | Type=%s | "
        "Permanent=%lld | TemporaryAvailable=%lld | DisplayLimit=%lld",
        static_cast<long long>(locationId),
        type == ArchipelagoCheckType::Temporary ? "TEMPORARY" : "PERMANENT",
        static_cast<long long>(permanentCount),
        static_cast<long long>(temporaryCount),
        static_cast<long long>(newLimit)
    );

    LogMessage(SPF_LOG_INFO, buffer);
    return true;
}

// ============================================================
// TELEMETRY - JOB STATE DETECTION
// ============================================================

// Cette fonction est appelée lorsqu'on reçoit un nouvel état on_job.
// Seul le passage false -> true représente le début d'une mission.
// À ce moment-là, un déblocage temporaire est consommé en priorité,
// quel que soit le Quick Job sélectionné.
//
// Un déblocage permanent n'est jamais diminué par cette fonction.
static void HandleJobStateChange(bool currentOnJob, const char* source)
{
    bool firstState = false;
    bool jobStarted = false;
    bool jobEnded = false;
    bool temporaryConsumed = false;

    int64_t newLimit = 0;
    int64_t permanentCount = 0;
    int64_t temporaryCount = 0;

    {
        std::lock_guard<std::mutex> lock(g_progressMutex);

        // Le tout premier état sert uniquement de référence.
        // Cela évite de consommer un temporaire si le plugin est chargé
        // alors qu'une mission est déjà en cours.
        if (!g_jobStateInitialized)
        {
            g_jobStateInitialized = true;
            g_previousOnJob = currentOnJob;
            firstState = true;
        }
        else if (currentOnJob != g_previousOnJob)
        {
            jobStarted = (!g_previousOnJob && currentOnJob);
            jobEnded = (g_previousOnJob && !currentOnJob);
            g_previousOnJob = currentOnJob;

            // Toute nouvelle mission consomme un temporaire disponible
            // avant de laisser les accès permanents intacts.
            if (jobStarted && g_temporaryQuickJobsAvailable > 0)
            {
                --g_temporaryQuickJobsAvailable;
                temporaryConsumed = true;
            }
        }

        newLimit = CalculateQuickJobsLimitLocked();
        permanentCount = g_permanentQuickJobs;
        temporaryCount = g_temporaryQuickJobsAvailable;
    }

    if (firstState)
    {
        char buffer[192];
        std::snprintf(
            buffer,
            sizeof(buffer),
            "[QJ JOB] Initial job state | on_job=%s | source=%s",
            currentOnJob ? "true" : "false",
            source ? source : "unknown"
        );
        LogMessage(SPF_LOG_INFO, buffer);
        return;
    }

    if (!jobStarted && !jobEnded)
        return;

    // Re-appliquer la limite au début d'une mission. Si aucun temporaire
    // n'est disponible, la valeur reste identique.
    if (jobStarted)
        SetQuickJobsDisplayLimit(newLimit);

    char buffer[320];

    if (jobStarted)
    {
        std::snprintf(
            buffer,
            sizeof(buffer),
            "[QJ JOB] Mission started | TemporaryConsumed=%s | "
            "Permanent=%lld | TemporaryAvailable=%lld | DisplayLimit=%lld | Source=%s",
            temporaryConsumed ? "yes" : "no",
            static_cast<long long>(permanentCount),
            static_cast<long long>(temporaryCount),
            static_cast<long long>(newLimit),
            source ? source : "unknown"
        );
    }
    else
    {
        std::snprintf(
            buffer,
            sizeof(buffer),
            "[QJ JOB] Mission ended | Permanent=%lld | "
            "TemporaryAvailable=%lld | DisplayLimit=%lld | Source=%s",
            static_cast<long long>(permanentCount),
            static_cast<long long>(temporaryCount),
            static_cast<long long>(newLimit),
            source ? source : "unknown"
        );
    }

    LogMessage(SPF_LOG_INFO, buffer);
}

// Callback event-driven : SPF appelle cette fonction lorsque les données
// de mission changent. On ne réagit qu'au changement de on_job.
static void OnJobData(
    const SPF_JobData* data,
    void* user_data
)
{

    if (!data)
        return;

    HandleJobStateChange(data->on_job, "telemetry.job_data");
}

// Petit adaptateur compatible avec un getter Tel_GetJobData qui retourne
// soit void, soit un statut booléen (selon la version de l'API SPF).
template <typename Getter>
static bool ReadInitialJobData(
    Getter getter,
    SPF_Telemetry_Handle* telemetryHandle,
    SPF_JobData& jobData
)
{
    if constexpr (std::is_void_v<decltype(
        getter(telemetryHandle, &jobData, sizeof(jobData))
        )>)
    {
        getter(telemetryHandle, &jobData, sizeof(jobData));
        return true;
    }
    else
    {
        return static_cast<bool>(
            getter(telemetryHandle, &jobData, sizeof(jobData))
            );
    }
}

// Initialise le précédent état avec un snapshot avant d'écouter les
// changements. Ainsi, si le plugin démarre pendant une mission déjà active,
// cette mission ne consomme pas un check reçu après coup.
static bool InitializeJobStateFromTelemetry()
{
    if (!g_coreAPI ||
        !g_coreAPI->telemetry ||
        !g_telemetryHandle ||
        !g_coreAPI->telemetry->Tel_GetJobData)
    {
        LogMessage(
            SPF_LOG_WARN,
            "[QJ JOB] Tel_GetJobData unavailable; first callback will initialize the job state"
        );
        return false;
    }

    SPF_JobData initialJobData{};

    if (!ReadInitialJobData(
        g_coreAPI->telemetry->Tel_GetJobData,
        g_telemetryHandle,
        initialJobData
    ))
    {
        LogMessage(
            SPF_LOG_WARN,
            "[QJ JOB] Initial job data snapshot failed; first callback will initialize the job state"
        );
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(g_progressMutex);
        g_previousOnJob = initialJobData.on_job;
        g_jobStateInitialized = true;
    }

    char buffer[192];
    std::snprintf(
        buffer,
        sizeof(buffer),
        "[QJ JOB] Initial telemetry snapshot | on_job=%s",
        initialJobData.on_job ? "true" : "false"
    );
    LogMessage(SPF_LOG_INFO, buffer);

    return true;
}

// ============================================================
// MEMORY READING
// ============================================================

static bool ReadMemoryInt64(
    const SPF_Hooks_API* hooks,
    uintptr_t address,
    int64_t& value
)
{
    if (!hooks ||
        !hooks->Memory_IsValidAddress ||
        !hooks->Memory_ReadInt64)
    {
        return false;
    }

    if (!hooks->Memory_IsValidAddress(address))
        return false;

    value = hooks->Memory_ReadInt64(address);
    return true;
}

// ============================================================
// QUICK JOBS - ROW UPDATE DETOUR
//
// Hook positionné sur FUN_140fc3a90.
//
// Objectif :
// - Lire le nombre réel d'entrées disponibles.
// - Appliquer temporairement la limite calculée.
// - Appeler la fonction originale.
// - Restaurer le compteur original.
// ============================================================

static void Detour_QuickJobsRowUpdate(
    void* param1,
    uint64_t param2
)
{
    if (!o_QuickJobsRowUpdate)
        return;

    if (!param1)
    {
        o_QuickJobsRowUpdate(param1, param2);
        return;
    }

    const SPF_Hooks_API* hooks =
        g_coreAPI ? g_coreAPI->hooks : nullptr;

    const uintptr_t base = reinterpret_cast<uintptr_t>(param1);

    // Compteur d'entrées : param1 + 0x2B0.
    const uintptr_t countAddress = base + 0x2B0;

    int64_t originalCount = -1;

    if (!ReadMemoryInt64(hooks, countAddress, originalCount))
    {
        o_QuickJobsRowUpdate(param1, param2);
        return;
    }

    // Vérification de cohérence.
    if (originalCount < 0 || originalCount > MAX_QUICK_JOBS)
    {
        o_QuickJobsRowUpdate(param1, param2);
        return;
    }

    // Récupération de la limite dynamique.
    int64_t requestedLimit = g_quickJobsDisplayLimit.load();

    if (requestedLimit < 0)
        requestedLimit = 0;

    if (requestedLimit > MAX_QUICK_JOBS)
        requestedLimit = MAX_QUICK_JOBS;

    // Ne jamais afficher plus d'offres que celles générées par le jeu.
    const int64_t effectiveCount =
        (originalCount < requestedLimit) ? originalCount : requestedLimit;

    // Aucune modification nécessaire.
    if (effectiveCount >= originalCount)
    {
        o_QuickJobsRowUpdate(param1, param2);
        return;
    }

    auto* countPointer =
        reinterpret_cast<volatile int64_t*>(countAddress);

    // Application temporaire de la limite.
    *countPointer = effectiveCount;

    // Appel de la fonction originale.
    o_QuickJobsRowUpdate(param1, param2);

    // Restauration du compteur original.
    *countPointer = originalCount;

    char buffer[320];

    std::snprintf(
        buffer,
        sizeof(buffer),
        "[QJ ROW] index=%llu | originalCount=%lld | "
        "displayLimit=%lld | effectiveCount=%lld | restored",
        static_cast<unsigned long long>(param2),
        static_cast<long long>(originalCount),
        static_cast<long long>(requestedLimit),
        static_cast<long long>(effectiveCount)
    );

    LogMessage(SPF_LOG_INFO, buffer);
}

// ============================================================
// QUICK JOBS - HOOK REGISTRATION
// ============================================================

static void RegisterQuickJobsRowHook(const SPF_Core_API* coreAPI)
{
    if (g_quickJobsRowHook)
        return;

    if (!coreAPI || !coreAPI->hooks)
    {
        LogMessage(SPF_LOG_ERROR, "[QJ ROW HOOK] Hooks API unavailable");
        return;
    }

    const SPF_Hooks_API* hooks = coreAPI->hooks;

    if (!hooks->Hook_FindPattern || !hooks->Hook_Register)
    {
        LogMessage(SPF_LOG_ERROR, "[QJ ROW HOOK] Missing API functions");
        return;
    }

    const uintptr_t match = hooks->Hook_FindPattern(QUICK_JOBS_ROW_SIGNATURE);

    if (match == 0)
    {
        LogMessage(SPF_LOG_ERROR, "[QJ ROW HOOK] Signature not found");
        return;
    }

    if (hooks->Hook_GetFunctionStart)
    {
        const uintptr_t functionStart = hooks->Hook_GetFunctionStart(match);

        if (functionStart != match)
        {
            LogMessage(SPF_LOG_ERROR, "[QJ ROW HOOK] Invalid function start");
            return;
        }
    }

    g_quickJobsRowHook = hooks->Hook_Register(
        PLUGIN_NAME,
        "QuickJobs_RowUpdate",
        "Quick Jobs - Row Update",
        reinterpret_cast<void*>(&Detour_QuickJobsRowUpdate),
        reinterpret_cast<void**>(&o_QuickJobsRowUpdate),
        QUICK_JOBS_ROW_SIGNATURE,
        true
    );

    LogMessage(
        SPF_LOG_INFO,
        g_quickJobsRowHook
        ? "[QJ ROW HOOK] Registration successful"
        : "[QJ ROW HOOK] Registration failed"
    );
}

// ============================================================
// TELEMETRY CALLBACK: TRUCK DATA
// ============================================================

static void OnTruckData(
    const SPF_TruckData* data,
    void* user_data
)
{
    //FlushBridgeLogs();
    if (!data || !g_loggerAPI || !g_formattingAPI || !g_loggerHandle)
        return;

    char buffer[256];

    const double speedKmh = static_cast<double>(data->speed * 3.6f);
    const double rpm = static_cast<double>(data->engine_rpm);

    g_formattingAPI->Fmt_Format(
        buffer,
        sizeof(buffer),
        "Truck | Speed: %.1f km/h | RPM: %.0f",
        speedKmh,
        rpm
    );

    g_loggerAPI->LogThrottled(
        g_loggerHandle,
        SPF_LOG_INFO,
        "truck.telemetry",
        1000,
        buffer
    );
}

// ============================================================
// TELEMETRY CALLBACK: GAMEPLAY EVENTS
// ============================================================

static void OnGameplayEvent(
    const char* event_id,
    const SPF_GameplayEvents* data,
    void* user_data
)
{
    //FlushBridgeLogs();
    if (!event_id || !data)
        return;

    if (std::strcmp(event_id, "job.delivered") != 0)
        return;

    // Une livraison terminée déclenche une LocationCheck.
    QueueDeliveryLocationCheck();

    if (!g_formattingAPI)
        return;

    const auto& delivery = data->job_delivered;
    char buffer[512];

    g_formattingAPI->Fmt_Format(
        buffer,
        sizeof(buffer),
        "========== DELIVERY DETECTED ==========\n"
        "Revenue: %lld EUR\n"
        "XP earned: %d\n"
        "Cargo damage: %.1f%%\n"
        "Distance: %.1f km\n"
        "Delivery time: %u in-game minutes\n"
        "Auto parking: %s\n"
        "Auto loading: %s\n"
        "=======================================",
        static_cast<long long>(delivery.revenue),
        static_cast<int>(delivery.earned_xp),
        static_cast<double>(delivery.cargo_damage * 100.0f),
        static_cast<double>(delivery.distance_km),
        static_cast<unsigned int>(delivery.delivery_time),
        delivery.auto_park_used ? "Yes" : "No",
        delivery.auto_load_used ? "Yes" : "No"
    );

    LogMessage(SPF_LOG_INFO, buffer);
}

// ============================================================
// PROGRESSION RESET
// ============================================================

static void ResetArchipelagoProgress()
{
    {
        std::lock_guard<std::mutex> lock(g_progressMutex);

        g_permanentQuickJobs = 0;
        g_temporaryQuickJobsAvailable = 0;
        g_jobStateInitialized = false;
        g_previousOnJob = false;
        g_processedLocationChecks.clear();
    }

    SetQuickJobsDisplayLimit(0);
    LogMessage(SPF_LOG_INFO, "[AP] Progression state reset");
}

// ============================================================
// PLUGIN MANIFEST
// ============================================================

static void BuildManifest(
    SPF_Manifest_Builder_Handle* handle,
    const SPF_Manifest_Builder_API* api
)
{
    api->Info_SetName(handle, PLUGIN_NAME);
    api->Info_SetVersion(handle, PLUGIN_VERSION);
    api->Info_SetMinFrameworkVersion(handle, "1.2.8");

    api->Info_SetAuthor(handle, "ETS2 Archipelago");

    api->Info_SetDescriptionLiteral(
        handle,
        "ETS2 Archipelago telemetry and Quick Jobs integration."
    );

    api->Defaults_SetLogging(handle, "info", true);
    api->Policy_AddRequiredHook(handle, "GameConsole");
}

// ============================================================
// PLUGIN LIFECYCLE
// ============================================================

static void OnLoad(const SPF_Load_API* loadAPI)
{
    if (!loadAPI || !loadAPI->logger || !loadAPI->formatting)
        return;

    g_loggerAPI = loadAPI->logger;
    g_formattingAPI = loadAPI->formatting;
    g_loggerHandle = g_loggerAPI->Log_GetContext(PLUGIN_NAME);

    LogMessage(SPF_LOG_INFO, "ETS2 Archipelago Telemetry loaded.");

    // Démarrage TCP dès le chargement du plugin SPF.
    LogMessage(SPF_LOG_INFO, "[AP TCP] Starting bridge at plugin load.");
    // Démarrage de la communication Archipelago.
    StartArchipelagoBridge();

    LogMessage(
        SPF_LOG_INFO,
        "[AP TCP] OnLoad reached: starting bridge."
    );

    // Affiche les messages produits par le thread TCP.
    //FlushBridgeLogs();
}

static void OnActivated(const SPF_Core_API* coreAPI)
{
    if (!coreAPI)
    {
        LogMessage(SPF_LOG_ERROR, "SPF Core API unavailable.");
        return;
    }

    g_coreAPI = coreAPI;

   

    // TEST ARCHIPELAGO :
    // 1 déblocage temporaire + 1 déblocage permanent = limite 2.
    // À retirer lorsque les vrais checks Archipelago seront connectés.
    OnArchipelagoCheckReceived(1001, ArchipelagoCheckType::Temporary);
    OnArchipelagoCheckReceived(1002, ArchipelagoCheckType::Permanent);

    LogMessage(
        SPF_LOG_INFO,
        "[AP] Waiting for Archipelago check callbacks."
    );

    // Hook d'affichage Quick Jobs.
    RegisterQuickJobsRowHook(coreAPI);

    // ========================================================
    // INITIALISATION DE LA TELEMETRIE
    // ========================================================

    if (!coreAPI->telemetry)
    {
        LogMessage(SPF_LOG_ERROR, "SPF Telemetry API unavailable.");
        return;
    }

    g_telemetryHandle =
        coreAPI->telemetry->Tel_GetContext(PLUGIN_NAME);

    if (!g_telemetryHandle)
    {
        LogMessage(SPF_LOG_ERROR, "Unable to initialize telemetry context.");
        return;
    }

    // Lire l'état initial avant l'inscription aux mises à jour.
    InitializeJobStateFromTelemetry();

    //g_truckCallback =
    //    coreAPI->telemetry->Tel_RegisterForTruckData(
    //        g_telemetryHandle,
    //        OnTruckData,
    //        nullptr
    //    );

    g_jobDataCallback =
        coreAPI->telemetry->Tel_RegisterForJobData(
            g_telemetryHandle,
            OnJobData,
            nullptr
        );

    g_gameplayCallback =
        coreAPI->telemetry->Tel_RegisterForGameplayEvents(
            g_telemetryHandle,
            OnGameplayEvent,
            nullptr
        );

    //if (!g_truckCallback)
    //    LogMessage(SPF_LOG_ERROR, "Truck telemetry callback registration failed.");

    if (!g_jobDataCallback)
        LogMessage(SPF_LOG_ERROR, "Job data telemetry callback registration failed.");

    if (!g_gameplayCallback)
        LogMessage(SPF_LOG_ERROR, "Gameplay telemetry callback registration failed.");

    if (g_jobDataCallback && g_gameplayCallback)
    {
        LogMessage(
            SPF_LOG_INFO,
            "Telemetry callbacks successfully registered."
        );
    }
}

// ============================================================
// PLUGIN UPDATE
// ============================================================

static void OnUpdate()
{
    
}

// ============================================================
// PLUGIN UNLOAD
// ============================================================

static void OnUnload()
{
    // Arrêter et attendre le thread réseau.
    StopArchipelagoBridge();

    // Récupérer les derniers logs.
    //FlushBridgeLogs();

    LogMessage(
        SPF_LOG_INFO,
        "ETS2 Archipelago Telemetry unloaded."
    );

    g_truckCallback = nullptr;
    g_jobDataCallback = nullptr;
    g_gameplayCallback = nullptr;
    g_telemetryHandle = nullptr;


    g_quickJobsRowHook = nullptr;
    o_QuickJobsRowUpdate = nullptr;

    g_coreAPI = nullptr;
    g_loggerAPI = nullptr;
    g_formattingAPI = nullptr;
    g_loggerHandle = nullptr;
}

// ============================================================
// SPF EXPORTS
// ============================================================

extern "C"
{
    SPF_PLUGIN_EXPORT bool SPF_GetManifestAPI(SPF_Manifest_API* out_api)
    {
        if (!out_api)
            return false;

        out_api->BuildManifest = BuildManifest;
        return true;
    }

    SPF_PLUGIN_EXPORT bool SPF_GetPlugin(SPF_Plugin_Exports* exports)
    {
        if (!exports)
            return false;

        exports->OnLoad = OnLoad;
        exports->OnActivated = OnActivated;
        exports->OnUnload = OnUnload;

        exports->OnUpdate = nullptr;
        exports->OnRegisterUI = nullptr;
        exports->OnSettingChanged = nullptr;
        exports->OnGameWorldReady = nullptr;
        exports->OnLanguageChanged = nullptr;
        exports->OnWorldUnloaded = nullptr;
        exports->OnUpdate = nullptr;

        return true;
    }
}
