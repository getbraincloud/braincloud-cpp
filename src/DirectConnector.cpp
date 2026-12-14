// Copyright 2026 bitHeads, Inc. All Rights Reserved.
#include "braincloud/internal/DirectConnector.h"
#include "braincloud/internal/SecureRandom.h"

#include <algorithm>
#include <cctype>
#include <limits>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <utility>

namespace BrainCloud
{
namespace
{
    constexpr uint8_t PUNCH = 16;
    constexpr uint8_t PUNCH_ACK = 17;
    constexpr size_t PUNCH_LENGTH = 5;
    constexpr size_t MAX_PEERS = 40;
    constexpr size_t MAX_CANDIDATES = 16;
    constexpr size_t MAX_EARLY = 64;
    constexpr std::chrono::seconds RESUME_TIMEOUT(60);
    constexpr std::chrono::seconds KEEP_MAPPING_INTERVAL(5);
    constexpr std::chrono::seconds PUNCH_ACK_TIMEOUT(5);
    constexpr std::chrono::milliseconds PUNCH_INTERVAL(100);

    std::string operation(const Json::Value& event)
    {
        auto name = event["operation"].isString() ? event["operation"].asString() : std::string();
        std::transform(name.begin(), name.end(), name.begin(),
            [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
        return name;
    }

    std::string stringField(const Json::Value& object, const char* field)
    {
        return object.isObject() && object[field].isString() ? object[field].asString() : std::string();
    }

    int intField(const Json::Value& object, const char* field, int fallback)
    {
        return object.isObject() && object[field].isInt() ? object[field].asInt() : fallback;
    }

    void eraseSecret(uint8_t* bytes, size_t size)
    {
        volatile uint8_t* data = bytes;
        for (size_t i = 0; i < size; ++i) data[i] = 0;
    }

    struct PairSecrets
    {
        ~PairSecrets()
        {
            for (auto& key : keys) eraseSecret(key.data(), key.size());
        }
        std::vector<DirectPacket::PairKey> keys;
    };

    struct DecodedSecret
    {
        ~DecodedSecret() { eraseSecret(bytes.data(), bytes.size()); }
        StunClient::Bytes bytes;
    };

    uint32_t read32(const uint8_t* bytes)
    {
        uint32_t value = 0;
        for (size_t i = 0; i < 4; ++i) value = (value << 8) | bytes[i];
        return value;
    }

    uint32_t epochCount(const DirectPacket::Header& header)
    {
        return read32(header.epoch.data() + 4);
    }

    DirectPacket::Epoch makeEpoch(const std::array<uint8_t, 4>& prefix, uint32_t count)
    {
        DirectPacket::Epoch epoch{};
        std::copy(prefix.begin(), prefix.end(), epoch.begin());
        for (size_t i = 0; i < 4; ++i)
            epoch[4 + i] = static_cast<uint8_t>(count >> (24 - 8 * i));
        return epoch;
    }
}

struct DirectPeer::Crypto
{
    Crypto(uint8_t self, uint8_t peer, DirectPacket::Cipher cipher,
           const DirectPacket::PairKey& pairKey, const DirectPacket::Epoch& epoch)
        : cipher(cipher), sender{self, peer, epoch, 0}, extracted(DirectPacket::extractKey(pairKey)),
          sendKey(DirectPacket::deriveKeyFromExtracted(extracted, cipher, sender))
    {
    }

    ~Crypto()
    {
        eraseSecret(extracted.data(), extracted.size());
        eraseSecret(sendKey.data(), sendKey.size());
        eraseSecret(receiveKey.data(), receiveKey.size());
    }

    DirectPacket::Cipher cipher;
    DirectPacket::Header sender;
    DirectPacket::Key extracted;
    DirectPacket::Key sendKey;
    DirectPacket::Key receiveKey{};
    DirectPacket::Epoch receiveEpoch{};
    uint64_t highest = 0;
    uint64_t received = 0;
};

DirectPeer::DirectPeer(std::string id, uint8_t peer, uint8_t self, DirectPacket::Cipher cipher,
                       const DirectPacket::PairKey& key, const DirectPacket::Epoch& epoch)
    : cxId(std::move(id)), netId(peer), m_crypto(new Crypto(self, peer, cipher, key, epoch))
{
}

DirectPeer::~DirectPeer() = default;

DirectPacket::Bytes DirectPeer::seal(const uint8_t* packet, size_t length)
{
    auto& crypto = *m_crypto;
    if (crypto.sender.sequence == std::numeric_limits<uint64_t>::max())
        throw std::overflow_error("Direct Connect packet sequence exhausted");
    const auto header = crypto.sender;
    ++crypto.sender.sequence;
    return DirectPacket::seal(crypto.cipher, crypto.sendKey, header, packet, length);
}

bool DirectPeer::open(const uint8_t* datagram, size_t length, DirectPacket::Header& header,
                      DirectPacket::Bytes& packet)
{
    auto& crypto = *m_crypto;
    if (!DirectPacket::tryReadHeader(datagram, length, header) || header.sender != netId ||
        header.receiver != crypto.sender.sender)
        return false;

    const bool first = crypto.received == 0;
    const bool newEpoch = first || header.epoch != crypto.receiveEpoch;
    if (!first && newEpoch &&
        (!std::equal(header.epoch.begin(), header.epoch.begin() + 4, crypto.receiveEpoch.begin()) ||
         epochCount(header) <= read32(crypto.receiveEpoch.data() + 4)))
        return false;

    const bool older = !newEpoch && header.sequence <= crypto.highest;
    const uint64_t behind = older ? crypto.highest - header.sequence : 0;
    if (older && (behind >= 64 || (crypto.received & (uint64_t(1) << behind))))
        return false;

    if (newEpoch)
    {
        auto key = DirectPacket::deriveKeyFromExtracted(crypto.extracted, crypto.cipher, header);
        const bool accepted = DirectPacket::open(crypto.cipher, key, netId, crypto.sender.sender,
                                                 datagram, length, packet);
        if (accepted)
        {
            crypto.receiveKey = key;
            crypto.receiveEpoch = header.epoch;
            crypto.highest = header.sequence;
            crypto.received = 1;
        }
        eraseSecret(key.data(), key.size());
        return accepted;
    }

    if (!DirectPacket::open(crypto.cipher, crypto.receiveKey, netId, crypto.sender.sender,
                            datagram, length, packet))
        return false;

    if (older)
        crypto.received |= uint64_t(1) << behind;
    else
    {
        const uint64_t ahead = header.sequence - crypto.highest;
        crypto.received = (ahead >= 64 ? 0 : crypto.received << ahead) | 1;
        crypto.highest = header.sequence;
    }
    return true;
}

bool DirectPeer::restartSender()
{
    auto& crypto = *m_crypto;
    const auto count = epochCount(crypto.sender);
    if (count == std::numeric_limits<uint32_t>::max()) return false;

    auto next = crypto.sender;
    std::array<uint8_t, 4> prefix{};
    std::copy_n(next.epoch.begin(), prefix.size(), prefix.begin());
    next.epoch = makeEpoch(prefix, count + 1);
    next.sequence = 0;
    auto key = DirectPacket::deriveKeyFromExtracted(crypto.extracted, crypto.cipher, next);
    crypto.sendKey = key;
    eraseSecret(key.data(), key.size());
    crypto.sender = next;
    return true;
}

bool DirectPeer::hasAddressEpoch() const { return m_hasAddressEpoch; }
uint32_t DirectPeer::addressEpoch() const { return epochCount(m_addressHeader); }

void DirectPeer::moveAddress(const StunClient::Address& from, const DirectPacket::Header& header)
{
    const auto count = epochCount(header);
    const auto previousCount = addressEpoch();
    if (m_hasAddressEpoch && (count < previousCount ||
        (count == previousCount && header.sequence <= m_addressHeader.sequence)))
        return;

    address = from;
    m_addressHeader = header;
    m_hasAddressEpoch = true;
}

struct DirectConnector::GatherJob
{
    std::atomic<bool> cancelled{false};
    std::atomic<bool> finished{false};
    StunClient::Candidates candidates;
};

DirectConnector::DirectConnector(Post post) : m_post(std::move(post)) {}
DirectConnector::~DirectConnector() { clearAttempt(); }

bool DirectConnector::isPrivateEvent(const Json::Value& event)
{
    return stringField(event, "service") == "lobby" && operation(event).compare(0, 14, "DIRECT_CONNECT") == 0;
}

bool DirectConnector::filterEvent(Json::Value& event, bool enabled, const StunClient::Configuration& stun,
                                  bool includeLocal)
{
    if (stringField(event, "service") != "lobby") return false;
    const auto name = operation(event);
    if (name == "DIRECT_CONNECT_CANDIDATES")
    {
        if (enabled) candidates(event["data"]);
        return true;
    }
    if (name == "DIRECT_CONNECT")
    {
        auto& data = event["data"];
        begin(data, enabled, stun, includeLocal);
        if (data.isObject() && data["peers"].isArray())
        {
            for (auto& peer : data["peers"])
                if (peer.isObject()) peer.removeMember("pairKey");
        }
    }
    else if (name == "ROOM_READY")
        roomReady(event["data"]);
    else if (name == "DIRECT_CONNECT_FAILED")
    {
        const auto lobbyId = stringField(event["data"], "lobbyId");
        if (m_connection && lobbyId == m_connection->lobbyId) failAttempt("server fell back to the relay");
        m_early.erase(std::remove_if(m_early.begin(), m_early.end(), [&](const EarlyCandidates& item) {
            return item.lobbyId == lobbyId;
        }), m_early.end());
    }
    else
    {
        const auto& data = static_cast<const Json::Value&>(event)["data"];
        const auto lobbyId = stringField(data, "lobbyId");
        const auto owner = data.isObject() ? stringField(data["lobby"], "ownerCxId") : std::string();
        if (!owner.empty())
        {
            if (m_connection && lobbyId == m_connection->lobbyId)
                *m_connection->lobbyOwnerCxId = owner;
            if (lobbyId == m_handedOverLobbyId)
                if (auto handedOverOwner = m_handedOverOwner.lock()) *handedOverOwner = owner;
        }
    }
    return false;
}

void DirectConnector::begin(const Json::Value& data, bool enabled, const StunClient::Configuration& stun,
                            bool includeLocal)
{
    clearAttempt();
    m_failedStatus = {};
    m_connection.reset(new DirectConnection());
    m_connection->lobbyId = stringField(data, "lobbyId");
    m_connection->ownerCxId = stringField(data, "ownerCxId");
    *m_connection->lobbyOwnerCxId = m_connection->ownerCxId;
    m_results = Json::Value(Json::objectValue);

    const auto name = stringField(data, "cipher");
    const auto cipher = name == "chacha20-poly1305" ? DirectPacket::Cipher::ChaCha20Poly1305
                                                   : DirectPacket::Cipher::HmacSha256;
    const int self = intField(data, "netId", -1);
    const Json::Value empty;
    const auto& entries = data.isObject() ? data["peers"] : empty;
    bool valid = enabled && !m_connection->lobbyId.empty() && self >= 0 &&
        self < static_cast<int>(MAX_PEERS) && entries.isArray() && !entries.empty() &&
        entries.size() < MAX_PEERS && (name == "hmac-sha256" || name == "chacha20-poly1305") &&
        DirectPacket::isSupported(cipher);

    std::array<bool, MAX_PEERS> used{};
    std::array<uint8_t, 4> prefix{};
    if (valid) valid = secureRandomBytes(prefix.data(), prefix.size());
    PairSecrets secrets;
    secrets.keys.reserve(MAX_PEERS);
    m_connection->netId = static_cast<uint8_t>(self);
    if (entries.isArray())
    {
        for (const auto& entry : entries)
        {
            const auto cxId = stringField(entry, "cxId");
            const auto peer = intField(entry, "netId", -1);
            const bool duplicate = m_results.isMember(cxId);
            if (!cxId.empty()) m_results[cxId] = false;
            if (!valid || duplicate || cxId.empty() || peer < 0 || peer >= static_cast<int>(MAX_PEERS) ||
                peer == self || used[peer])
            {
                valid = false;
                continue;
            }

            DecodedSecret key;
            DirectPacket::PairKey candidate{};
            if (!StunClient::decodeBase64(stringField(entry, "pairKey"), key.bytes, candidate.size()) ||
                key.bytes.size() != candidate.size())
            {
                valid = false;
                continue;
            }
            std::copy(key.bytes.begin(), key.bytes.end(), candidate.begin());
            if (std::find(secrets.keys.begin(), secrets.keys.end(), candidate) != secrets.keys.end())
                valid = false;
            else
                secrets.keys.push_back(candidate);
            eraseSecret(candidate.data(), candidate.size());
            if (!valid) continue;

            used[peer] = true;
            try
            {
                const auto epoch = makeEpoch(prefix, static_cast<uint32_t>(m_connection->peers.size() + 1));
                m_connection->peers.emplace_back(new DirectPeer(cxId, static_cast<uint8_t>(peer),
                    m_connection->netId, cipher, secrets.keys.back(), epoch));
            }
            catch (const std::exception&)
            {
                valid = false;
            }
        }
    }

    if (valid)
    {
        m_connection->socket = std::make_shared<StunClient::UdpSocket>();
        valid = m_connection->socket->isValid();
    }
    if (!valid)
    {
        report();
        failAttempt("direct attempt could not start");
        return;
    }

    const int timeout = intField(data, "timeoutSecs", 0);
    const int64_t budget = std::max<int64_t>(1000, int64_t(timeout) * 1000 - 1000);
    m_deadline = Clock::now() + std::chrono::milliseconds(budget);
    m_state = State::Gathering;
    m_lastNote = "gathering candidates";
    m_job = std::make_shared<GatherJob>();
    auto job = m_job;
    auto socket = m_connection->socket;
    try
    {
        std::thread([job, socket, stun, includeLocal] {
            try
            {
                job->candidates = socket->gather(stun, includeLocal, job->cancelled);
            }
            catch (const std::exception&)
            {
                // An empty candidate set selects the relay.
            }
            job->finished = true;
        }).detach();
    }
    catch (const std::system_error&)
    {
        report();
        failAttempt("candidate gathering could not start");
    }
}

void DirectConnector::candidates(const Json::Value& data)
{
    const auto lobbyId = stringField(data, "lobbyId");
    const auto cxId = stringField(data, "cxId");
    if (lobbyId.empty() || cxId.empty() || !data["candidates"].isArray()) return;
    std::vector<StunClient::Address> addresses;
    for (const auto& entry : data["candidates"])
    {
        const auto port = intField(entry, "port", 0);
        if (port <= 0 || port > 65535) continue;
        const auto addr = StunClient::parseIPv4(stringField(entry, "ip"), static_cast<uint16_t>(port));
        if (addr.family) addresses.push_back(addr);
        if (addresses.size() == MAX_CANDIDATES) break;
    }
    if (m_connection && lobbyId == m_connection->lobbyId && m_state != State::Gathering)
    {
        if (m_state == State::Punching)
            if (auto* peer = findPeer(cxId)) addCandidates(*peer, addresses);
        return;
    }
    auto existing = std::find_if(m_early.begin(), m_early.end(), [&](const EarlyCandidates& item) {
        return item.lobbyId == lobbyId && item.cxId == cxId;
    });
    if (existing != m_early.end())
        existing->addresses = std::move(addresses);
    else if (m_early.size() < MAX_EARLY)
        m_early.push_back({lobbyId, cxId, std::move(addresses)});
}

DirectPeer* DirectConnector::findPeer(const std::string& cxId)
{
    for (auto& peer : m_connection->peers)
        if (peer->cxId == cxId) return peer.get();
    return nullptr;
}

void DirectConnector::addCandidates(DirectPeer& peer, const std::vector<StunClient::Address>& addresses)
{
    for (const auto& address : addresses)
    {
        if (peer.m_candidates.size() == MAX_CANDIDATES) break;
        if (std::find(peer.m_candidates.begin(), peer.m_candidates.end(), address) == peer.m_candidates.end())
            peer.m_candidates.push_back(address);
    }
}

void DirectConnector::finishGathering()
{
    if (!m_job->finished) return;
    const auto& candidates = m_job->candidates;
    Json::Value offered(Json::arrayValue);
    auto offer = [&](const StunClient::Address& addr, const char* type) {
        if (addr.family != 1 || !addr.port) return;
        Json::Value entry(Json::objectValue);
        entry["type"] = type;
        entry["ip"] = StunClient::formatIPv4(addr);
        entry["port"] = addr.port;
        offered.append(entry);
    };
    offer(candidates.mapped, "srflx");
    for (const auto& address : candidates.local)
    {
        if (offered.size() == MAX_CANDIDATES) break;
        if (!(address == candidates.mapped)) offer(address, "host");
    }
    m_job.reset();
    if (offered.empty())
    {
        report();
        failAttempt("no usable candidates");
        return;
    }

    Json::Value data(Json::objectValue);
    data["lobbyId"] = m_connection->lobbyId;
    data["candidates"] = std::move(offered);
    m_post(ServiceOperation::SendDirectConnectCandidates, data);
    for (const auto& item : m_early)
    {
        if (item.lobbyId == m_connection->lobbyId)
            if (auto* peer = findPeer(item.cxId)) addCandidates(*peer, item.addresses);
    }
    m_early.clear();
    m_state = State::Punching;
    m_lastNote = "candidates sent; punching peers";
    m_nextPunch = Clock::now();
}

void DirectConnector::roomReady(const Json::Value& data)
{
    if (!m_connection || stringField(data, "lobbyId") != m_connection->lobbyId) return;
    const auto& connect = data["connectData"];
    if (stringField(connect, "type") != "direct")
    {
        failAttempt("ROOM_READY selected a relay server");
        return;
    }
    if (m_state != State::Connected) return;
    m_roomReady = true;
    m_connection->keepAliveRateSecs = std::max(0, intField(connect, "keepAliveRateSecs", 0));
    m_deadline = Clock::now() + RESUME_TIMEOUT;
}

void DirectConnector::update(bool enabled)
{
    if (m_state == State::Idle) return;
    const auto now = Clock::now();
    if (!enabled || now >= m_deadline)
    {
        if (m_state != State::Connected) report();
        failAttempt(enabled ? "direct attempt timed out" : "direct connect was disabled");
        return;
    }
    if (m_state == State::Gathering)
    {
        finishGathering();
        return;
    }

    try
    {
        pumpPackets();
        if (now >= m_nextPunch) punch(now);
    }
    catch (const std::runtime_error&)
    {
        if (m_state != State::Connected) report();
        failAttempt("packet authentication could not complete");
        return;
    }
    if (m_state == State::Punching && std::all_of(m_connection->peers.begin(), m_connection->peers.end(),
            [](const std::unique_ptr<DirectPeer>& peer) { return peer->reached; }))
    {
        report();
        m_state = State::Connected;
        m_lastNote = "all peers reached";
        m_deadline = now + RESUME_TIMEOUT;
        m_nextPunch = now + KEEP_MAPPING_INTERVAL;
    }
}

void DirectConnector::pumpPackets()
{
    std::array<uint8_t, DirectPacket::MAX_DATAGRAM_LENGTH + 1> datagram{};
    for (int i = 0; i < 256; ++i)
    {
        StunClient::Address from;
        const size_t size = m_connection->socket->receive(datagram.data(), datagram.size(), from);
        if (size == 0) break;
        if (size == DirectPacket::OVERHEAD + PUNCH_LENGTH) handlePacket(datagram.data(), size, from);
    }
}

void DirectConnector::handlePacket(const uint8_t* datagram, size_t size, const StunClient::Address& from)
{
    DirectPacket::Header header{};
    if (!DirectPacket::tryReadHeader(datagram, size, header) || header.receiver != m_connection->netId) return;
    auto iter = std::find_if(m_connection->peers.begin(), m_connection->peers.end(),
        [&](const std::unique_ptr<DirectPeer>& peer) { return peer->netId == header.sender; });
    if (iter == m_connection->peers.end()) return;
    auto& peer = **iter;
    DirectPacket::Bytes packet;
    if (!peer.open(datagram, size, header, packet) || (packet[0] != PUNCH && packet[0] != PUNCH_ACK)) return;
    const auto id = read32(packet.data() + 1);
    const auto now = Clock::now();
    if (packet[0] == PUNCH_ACK)
    {
        const auto found = m_punches.find(id);
        if (found == m_punches.end() || found->second.peer != &peer ||
            now - found->second.sent > PUNCH_ACK_TIMEOUT) return;
        peer.moveAddress(from, header);
        if (!peer.reached)
        {
            peer.reached = true;
            peer.roundTripMs = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
                now - found->second.sent).count());
            m_results[peer.cxId] = true;
            m_lastNote = "reached net id " + std::to_string(peer.netId) +
                         ", round trip " + std::to_string(peer.roundTripMs) + " ms";
        }
        m_punches.erase(found);
        return;
    }

    peer.moveAddress(from, header);
    sendPacket(peer, from, PUNCH_ACK, id);
    if (peer.reached || std::find(peer.m_candidates.begin(), peer.m_candidates.end(), from) != peer.m_candidates.end())
        return;
    auto trigger = std::find_if(peer.m_triggered.begin(), peer.m_triggered.end(),
        [&](const std::pair<StunClient::Address, unsigned>& item) { return item.first == from; });
    if (trigger != peer.m_triggered.end())
        trigger->second = 4;
    else if (peer.m_triggered.size() < MAX_CANDIDATES)
    {
        peer.m_triggered.emplace_back(from, 4);
        sendPunch(peer, from, now);
    }
}

void DirectConnector::punch(Clock::time_point now)
{
    for (auto iter = m_punches.begin(); iter != m_punches.end();)
    {
        if (now - iter->second.sent > PUNCH_ACK_TIMEOUT) iter = m_punches.erase(iter);
        else ++iter;
    }

    const bool connected = m_state == State::Connected;
    m_nextPunch = now + (connected ? KEEP_MAPPING_INTERVAL : PUNCH_INTERVAL);
    for (auto& peer : m_connection->peers)
    {
        if (connected)
        {
            if (peer->address.family) sendPunch(*peer, peer->address, now);
            continue;
        }
        if (peer->reached) continue;
        for (const auto& address : peer->m_candidates) sendPunch(*peer, address, now);
        for (auto iter = peer->m_triggered.begin(); iter != peer->m_triggered.end();)
        {
            if (std::find(peer->m_candidates.begin(), peer->m_candidates.end(), iter->first) != peer->m_candidates.end())
            {
                iter = peer->m_triggered.erase(iter);
                continue;
            }
            sendPunch(*peer, iter->first, now);
            if (--iter->second == 0) iter = peer->m_triggered.erase(iter);
            else ++iter;
        }
    }
}

void DirectConnector::sendPunch(DirectPeer& peer, const StunClient::Address& address, Clock::time_point now)
{
    const auto id = ++m_nextPunchId;
    m_punches[id] = {&peer, now};
    sendPacket(peer, address, PUNCH, id);
}

void DirectConnector::sendPacket(DirectPeer& peer, const StunClient::Address& address, uint8_t type, uint32_t id)
{
    const uint8_t packet[PUNCH_LENGTH] = {type, static_cast<uint8_t>(id >> 24), static_cast<uint8_t>(id >> 16),
        static_cast<uint8_t>(id >> 8), static_cast<uint8_t>(id)};
    const auto datagram = peer.seal(packet, sizeof(packet));
    m_connection->socket->send(datagram.data(), datagram.size(), address);
}

void DirectConnector::report()
{
    if (!m_connection || m_connection->lobbyId.empty() || m_results.empty()) return;
    Json::Value data(Json::objectValue);
    data["lobbyId"] = m_connection->lobbyId;
    data["peers"] = std::move(m_results);
    m_results = Json::Value();
    m_post(ServiceOperation::DirectConnectResult, data);
}

DirectStatus DirectConnector::status(std::chrono::steady_clock::time_point now) const
{
    if (!m_connection) return m_failedStatus;
    DirectStatus status;
    switch (m_state)
    {
        case State::Gathering: status.stage = "Gathering"; break;
        case State::Punching: status.stage = "Punching"; break;
        case State::Connected: status.stage = "Reached"; break;
        case State::Idle: break;
    }
    status.lobbyId = m_connection->lobbyId;
    status.lastEvent = m_lastNote;
    if (m_state == State::Gathering || m_state == State::Punching)
    {
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(m_deadline - now);
        status.msLeft = static_cast<int>(std::max<int64_t>(0, std::min<int64_t>(remaining.count(),
            std::numeric_limits<int>::max())));
    }
    for (const auto& peer : m_connection->peers)
        status.peers.push_back({peer->cxId, peer->netId, peer->reached ? "reached" : "punching",
                                peer->reached ? peer->roundTripMs : -1, -1});
    return status;
}

void DirectConnector::failAttempt(const char* note)
{
    m_failedStatus = status(Clock::now());
    m_failedStatus.stage = "Failed";
    m_failedStatus.msLeft = -1;
    m_failedStatus.lastEvent = note;
    clearAttempt();
}

void DirectConnector::clearAttempt()
{
    if (m_job) m_job->cancelled = true;
    m_job.reset();
    m_connection.reset();
    m_results = Json::Value();
    m_punches.clear();
    m_lastNote.clear();
    m_roomReady = false;
    m_state = State::Idle;
}

void DirectConnector::disconnect()
{
    if (m_connection) failAttempt("RTT disconnected");
    else clearAttempt();
    m_early.clear();
}

std::unique_ptr<DirectConnection> DirectConnector::takeConnection(const std::string& lobbyId)
{
    if (m_state != State::Connected || !m_roomReady || lobbyId != m_connection->lobbyId) return nullptr;
    auto connection = std::move(m_connection);
    m_handedOverLobbyId = lobbyId;
    m_handedOverOwner = connection->lobbyOwnerCxId;
    clearAttempt();
    return connection;
}
}
