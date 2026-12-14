// Copyright 2026 bitHeads, Inc. All Rights Reserved.
#include "braincloud/internal/DirectMeshTransport.h"

#include <algorithm>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <utility>

namespace BrainCloud
{
namespace
{
    constexpr uint8_t RELAY = 2, ACK = 3, PUNCH = 16, PUNCH_ACK = 17;
    constexpr uint8_t PING = 20, PONG = 21, DISCONNECT = 22, END_MATCH = 23, OWNER = 24, CONTROL_ACK = 25;
    constexpr uint16_t RELIABLE = 0x8000, ORDERED = 0x4000, PACKET_ID = 0x0fff;
    constexpr size_t RELAY_HEADER = 9;
    constexpr size_t HISTORY = 600;
    constexpr std::chrono::seconds RESUME_WINDOW(60);
    constexpr std::chrono::seconds KEEP_MAPPING_INTERVAL(5);
    constexpr std::chrono::seconds PEER_TIMEOUT(10);
    constexpr std::chrono::seconds PEER_QUIET_THRESHOLD(2);
    constexpr std::chrono::seconds RELIABLE_PACKET_TIMEOUT(10);
    constexpr std::chrono::seconds CONTROL_TIMEOUT(5);
    constexpr std::chrono::milliseconds CONTROL_RESEND_INTERVAL(200);
    constexpr std::chrono::seconds END_MATCH_RECEIVE_GRACE(1);
    constexpr std::chrono::seconds END_MATCH_SEND_GRACE(5);
    constexpr std::chrono::seconds SIMULTANEOUS_LEAVE_WINDOW(1);

    uint32_t readEpochCount(const DirectPacket::Header& header)
    {
        uint32_t count = 0;
        for (size_t i = 4; i < header.epoch.size(); ++i) count = (count << 8) | header.epoch[i];
        return count;
    }
    constexpr int RESEND_INTERVALS[] = {50, 50, 150, 250};

    uint64_t ackKey(const DirectPacket::Bytes& packet)
    {
        uint64_t value = 0;
        for (size_t i = 1; i < RELAY_HEADER; ++i) value = (value << 8) | packet[i];
        return value;
    }

    uint16_t controlId(const DirectPacket::Bytes& packet)
    {
        return static_cast<uint16_t>((packet[1] << 8) | packet[2]);
    }

    bool packetBeforeOrEqual(int a, int b)
    {
        if (a > 3071 && b <= 1023) return true;
        if (b > 3071 && a <= 1023) return false;
        return a <= b;
    }

    uint32_t milliseconds(DirectMeshTransport::Clock::time_point now)
    {
        return static_cast<uint32_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count());
    }

    bool validPacket(const DirectPacket::Bytes& packet)
    {
        if (packet.empty()) return false;
        switch (packet[0])
        {
            case PUNCH: case PUNCH_ACK: case PING: case PONG: return packet.size() == 5;
            case RELAY: return packet.size() >= RELAY_HEADER && packet.size() <= RELAY_HEADER + 1024;
            case ACK: return packet.size() == RELAY_HEADER;
            case DISCONNECT: return packet.size() == 1;
            case OWNER: return packet.size() == 4;
            case CONTROL_ACK: return packet.size() == 3;
            case END_MATCH: return packet.size() >= 3;
            default: return false;
        }
    }

    void profileField(Json::Value& message, const char* field, const std::string& cxId)
    {
        const auto first = cxId.find(':');
        if (first == std::string::npos) return;
        const auto last = cxId.find(':', first + 1);
        if (last != std::string::npos && last > first + 1 && cxId.find(':', last + 1) == std::string::npos)
            message[field] = cxId.substr(first + 1, last - first - 1);
    }
}

DirectMeshTransport::DirectMeshTransport(std::unique_ptr<DirectConnection> connection, std::string self,
    std::string version, Deliver deliver, System system, DirectConnector::Post post)
    : m_connection(std::move(connection)), m_self(std::move(self)), m_version(std::move(version)),
      m_owner(m_connection->ownerCxId), m_deliver(std::move(deliver)), m_system(std::move(system)),
      m_post(std::move(post))
{
    for (auto& peer : m_connection->peers)
    {
        m_peers.emplace_back(peer.get());
        if (m_connection->resumed)
        {
            m_peers.back().resumed = peer->restartSender();
            m_peers.back().lost = !m_peers.back().resumed;
        }
    }
    m_ownerElected = m_connection->resumed;
}

void DirectMeshTransport::start(Clock::time_point now)
{
    m_started = now;
    if (m_connection->resumed)
    {
        // Discard a bounded backlog of moves and acknowledgements queued while away.
        std::array<uint8_t, DirectPacket::MAX_DATAGRAM_LENGTH + 1> bytes{};
        StunClient::Address from;
        for (int i = 0; i < 4096 && m_connection->socket->receive(bytes.data(), bytes.size(), from); ++i) {}
    }
    m_nextKeepMapping = now + KEEP_MAPPING_INTERVAL;
    m_nextPing = now;
    m_nextKeepAlive = now;
    m_lastNote = m_connection->resumed ? "rejoined direct match" : "direct match started";
    emitConnect(m_self, m_connection->netId, true);
    update(now);
}

void DirectMeshTransport::emitConnect(const std::string& cxId, uint8_t netId, bool local)
{
    Json::Value event;
    event["op"] = "CONNECT";
    event["cxId"] = cxId;
    event["netId"] = netId;
    event["ownerCxId"] = m_owner;
    profileField(event, "profileId", cxId);
    profileField(event, "ownerId", m_owner);
    if (local && !m_version.empty()) event["version"] = m_version;
    m_system(event);
}

void DirectMeshTransport::setPingInterval(std::chrono::seconds interval)
{
    m_pingInterval = std::max(std::chrono::seconds(1), interval);
}

int DirectMeshTransport::ping() const
{
    int longest = -1;
    for (const auto& peer : m_peers)
        if (peer.connected && !peer.lost) longest = std::max(longest, peer.roundTrip);
    return longest;
}

DirectStatus DirectMeshTransport::status(Clock::time_point now) const
{
    DirectStatus result;
    result.stage = "Connected";
    result.lobbyId = m_connection->lobbyId;
    result.lastEvent = m_lastNote;
    for (const auto& peer : m_peers)
    {
        const char* state = "waiting";
        int silentMs = -1;
        if (peer.lost)
            state = peer.leftGracefully ? "left" : "lost";
        else if (peer.connected)
        {
            const auto silent = std::chrono::duration_cast<std::chrono::milliseconds>(now - peer.lastHeard);
            silentMs = static_cast<int>(std::max<int64_t>(0, std::min<int64_t>(silent.count(),
                std::numeric_limits<int>::max())));
            state = peer.health(now, m_started) == Health::Active ? "connected" : "quiet";
        }
        result.peers.push_back({peer.connection->cxId, peer.connection->netId, state,
                                peer.connected ? peer.roundTrip : -1, silentMs});
    }
    return result;
}

bool DirectMeshTransport::closed() const { return !m_connection || !m_connection->socket; }

DirectMeshTransport::Health DirectMeshTransport::Peer::health(Clock::time_point now, Clock::time_point started) const
{
    if (!connected)
        return now - started >= RESUME_WINDOW ? Health::TimedOut : Health::Waiting;
    const auto silent = now - lastHeard;
    if (silent >= PEER_TIMEOUT) return Health::TimedOut;
    return silent >= PEER_QUIET_THRESHOLD ? Health::Quiet : Health::Active;
}

void DirectMeshTransport::sendTo(Peer& peer, const Bytes& packet)
{
    if (closed()) return;
    try
    {
        const auto datagram = peer.connection->seal(packet.data(), packet.size());
        m_connection->socket->send(datagram.data(), datagram.size(), peer.connection->address);
    }
    catch (const std::runtime_error&)
    {
        // The retry and peer timeout paths handle a datagram the provider could not send.
    }
}

void DirectMeshTransport::send(const uint8_t* data, size_t size, uint64_t mask, bool reliable, bool ordered,
    unsigned channel, Clock::time_point now)
{
    if (m_closing || closed() || size > 1024 || (!data && size) || channel > 3) return;
    uint64_t encoded = 0;
    for (unsigned i = 0; i < 40; ++i)
        encoded |= ((mask >> i) & 1) << (47 - i);
    encoded |= m_connection->netId;

    const uint16_t flags = (reliable ? RELIABLE : 0) | (ordered ? ORDERED : 0) | (channel << 12);
    const uint64_t stream = (uint64_t(flags) << 48) | encoded;
    Bytes packet(RELAY_HEADER + size);
    packet[0] = RELAY;
    for (size_t i = 0; i < 6; ++i) packet[3 + i] = static_cast<uint8_t>(encoded >> (40 - 8 * i));
    if (size) std::copy_n(data, size, packet.begin() + RELAY_HEADER);

    for (auto& peer : m_peers)
    {
        if (!peer.connected || peer.lost || !(mask & (uint64_t(1) << peer.connection->netId))) continue;
        auto& next = peer.sendIds[stream];
        const auto header = static_cast<uint16_t>(flags | next);
        next = (next + 1) & PACKET_ID;
        packet[1] = static_cast<uint8_t>(header >> 8);
        packet[2] = static_cast<uint8_t>(header);
        sendTo(peer, packet);
        if (reliable)
        {
            const auto interval = RESEND_INTERVALS[channel];
            peer.pending[ackKey(packet)] = {packet, now, now + std::chrono::milliseconds(interval), interval};
        }
    }
    if (mask & (uint64_t(1) << m_connection->netId))
        m_deliver(m_connection->netId, data, static_cast<int>(size));
}

void DirectMeshTransport::pingPeers(Clock::time_point now)
{
    const uint32_t time = milliseconds(now);
    const Bytes packet{PING, static_cast<uint8_t>(time >> 24), static_cast<uint8_t>(time >> 16),
                       static_cast<uint8_t>(time >> 8), static_cast<uint8_t>(time)};
    for (auto& peer : m_peers)
        if (!peer.lost) sendTo(peer, packet);
}

void DirectMeshTransport::update(Clock::time_point now)
{
    if (closed()) return;
    if (m_holdingSeat && now >= m_closeAt)
    {
        m_holdingSeat = false;
        m_connection->socket.reset();
        return;
    }
    receive(now);
    if (closed()) return;
    updateControls(now);
    keepMappings(now);
    if (m_closing)
    {
        if (now >= m_closeAt) m_connection->socket.reset();
        return;
    }

    for (auto& peer : m_peers)
    {
        if (m_closing) break;
        if (peer.lost) continue;
        if (peer.health(now, m_started) == Health::TimedOut)
        {
            lose(peer, false, now);
            continue;
        }
        const bool expired = std::any_of(peer.pending.begin(), peer.pending.end(), [&](const std::pair<const uint64_t, Pending>& packet) {
            return now - packet.second.firstSent >= RELIABLE_PACKET_TIMEOUT;
        });
        if (expired)
        {
            lose(peer, false, now);
            continue;
        }
        for (auto& item : peer.pending)
        {
            auto& pending = item.second;
            if (now < pending.nextSend) continue;
            sendTo(peer, pending.packet);
            pending.interval = std::min(500, pending.interval * 5 / 4);
            pending.nextSend = now + std::chrono::milliseconds(pending.interval);
        }
    }
    if (m_closing) return;
    if (now >= m_nextPing)
    {
        pingPeers(now);
        m_nextPing = now + m_pingInterval;
    }
    if (!m_stopped && m_connection->keepAliveRateSecs > 0 && now >= m_nextKeepAlive &&
        (m_owner == m_self || *m_connection->lobbyOwnerCxId == m_self))
    {
        postLobby(ServiceOperation::RoomKeepAlive);
        m_nextKeepAlive = now + std::chrono::seconds(m_connection->keepAliveRateSecs);
    }
}

void DirectMeshTransport::receive(Clock::time_point now)
{
    std::array<uint8_t, DirectPacket::MAX_DATAGRAM_LENGTH + 1> datagram{};
    for (int i = 0; i < 256; ++i)
    {
        StunClient::Address from;
        const auto size = m_connection->socket->receive(datagram.data(), datagram.size(), from);
        if (!size) return;
        DirectPacket::Header header{};
        if (!DirectPacket::tryReadHeader(datagram.data(), size, header) || header.receiver != m_connection->netId)
            continue;
        auto peer = std::find_if(m_peers.begin(), m_peers.end(),
            [&](const Peer& p) { return p.connection->netId == header.sender; });
        if (peer == m_peers.end()) continue;
        const auto epoch = readEpochCount(header);
        const bool seatEndAck = m_closing && !m_holdingSeat && peer->lost && peer->leftGracefully &&
                                now - peer->lostAt < RESUME_WINDOW;
        if (peer->lost && !seatEndAck && ((m_closing && !m_holdingSeat) || epoch <= peer->epochAtLoss ||
            (peer->leftGracefully && now - peer->lostAt >= RESUME_WINDOW)))
            continue;
        Bytes packet;
        try
        {
            if (!peer->connection->open(datagram.data(), size, header, packet) || !validPacket(packet))
                continue;
        }
        catch (const std::runtime_error&)
        {
            continue;
        }
        if (seatEndAck)
        {
            if (packet[0] == CONTROL_ACK) handle(*peer, packet, now);
            continue;
        }
        const bool restarted = peer->connected && peer->connection->hasAddressEpoch() &&
                               epoch > peer->connection->addressEpoch();
        if (peer->lost || restarted)
        {
            if (packet[0] == DISCONNECT) continue;
            if (!m_closing) resumePeer(*peer);
            else if (peer->lost) continue;
        }
        peer->connection->moveAddress(from, header);
        peer->lastHeard = now;
        handle(*peer, packet, now);
        if (closed()) return;
    }
}

void DirectMeshTransport::handle(Peer& peer, Bytes& packet, Clock::time_point now)
{
    const auto type = packet[0];
    if (type == CONTROL_ACK)
    {
        auto control = m_controls.find(controlId(packet));
        if (control != m_controls.end()) control->second.awaiting.erase(peer.connection->netId);
    }
    if (m_closing)
    {
        if (type == END_MATCH)
        {
            acknowledgeControl(peer, packet);
            if (m_holdingSeat && peer.connection->cxId == m_owner)
            {
                m_holdingSeat = false;
                m_connection->socket.reset();
            }
        }
        else if (type == DISCONNECT && m_holdingSeat && now <= m_leftTogetherUntil)
            noteSimultaneousDeparture(peer, now);
        return;
    }
    if (type == PUNCH || type == PUNCH_ACK)
    {
        if (type == PUNCH)
        {
            packet[0] = PUNCH_ACK;
            sendTo(peer, packet);
        }
        return;
    }
    if (type == DISCONNECT)
    {
        lose(peer, true, now);
        return;
    }
    if (!peer.connected)
    {
        peer.connected = true;
        m_lastNote = "net id " + std::to_string(peer.connection->netId) + " connected";
        emitConnect(peer.connection->cxId, peer.connection->netId, false);
        if (peer.resumed)
        {
            if (m_owner == m_self) sendControl(OWNER, {m_connection->netId}, now);
        }
        else if (m_ownerElected && lowestConnected({}) != m_owner) elect(now);
    }

    switch (type)
    {
        case RELAY: onRelay(peer, packet); break;
        case ACK: peer.pending.erase(ackKey(packet)); break;
        case PING: packet[0] = PONG; sendTo(peer, packet); break;
        case PONG:
        {
            uint32_t sent = 0;
            for (size_t i = 1; i < packet.size(); ++i) sent = (sent << 8) | packet[i];
            const auto elapsed = milliseconds(now) - sent;
            if (elapsed <= 10000) peer.roundTrip = static_cast<int>(elapsed);
            break;
        }
        case OWNER:
        {
            if (!acknowledgeControl(peer, packet) || packet[3] != peer.connection->netId) break;
            const auto current = std::find_if(m_peers.begin(), m_peers.end(), [&](const Peer& item) {
                return item.connection->cxId == m_owner;
            });
            if (peer.resumed)
            {
                const bool wins = m_owner == m_self ? peer.connection->netId < m_connection->netId
                    : current == m_peers.end() || current->lost || !current->connected ||
                      peer.connection->netId <= current->connection->netId;
                if (wins)
                {
                    peer.resumed = false;
                    chooseOwner(peer.connection->cxId);
                    break;
                }
            }
            if (current != m_peers.end() && current->lost && lowestConnected({}) == peer.connection->cxId)
                chooseOwner(peer.connection->cxId);
            break;
        }
        case END_MATCH:
        {
            if (!acknowledgeControl(peer, packet)) break;
            Json::Value payload;
            Json::Reader reader;
            if (!reader.parse(std::string(packet.begin() + 3, packet.end()), payload))
                payload = Json::Value(Json::objectValue);
            const auto& from = peer.connection->cxId;
            if (from == m_owner) finishMatch(payload, now, true);
            else if (from == lowestConnected(m_owner))
            {
                m_pendingEndFrom = from;
                m_pendingEnd = std::move(payload);
            }
            break;
        }
        default: break;
    }
}

void DirectMeshTransport::onRelay(Peer& peer, const Bytes& packet)
{
    const auto key = ackKey(packet);
    if (packet[8] != peer.connection->netId || !(key & (uint64_t(1) << (47 - m_connection->netId))))
        return;

    const auto flags = static_cast<uint16_t>(key >> 48);
    const bool reliable = flags & RELIABLE;
    if (reliable)
    {
        Bytes ack(packet.begin(), packet.begin() + RELAY_HEADER);
        ack[0] = ACK;
        sendTo(peer, ack);
    }

    if (flags & ORDERED)
    {
        const auto streamId = key & 0xf000ffffffffffffULL;
        if (!peer.ordered.count(streamId) && peer.ordered.size() >= 4096)
        {
            lose(peer, false, peer.lastHeard);
            return;
        }
        auto& stream = peer.ordered[streamId];
        const int id = flags & PACKET_ID;
        if (packetBeforeOrEqual(id, stream.last)) return;
        if (reliable && id != ((stream.last + 1) & PACKET_ID))
        {
            if (stream.held.count(id)) return;
            if (stream.held.size() >= HISTORY || peer.heldCount >= 2 * HISTORY)
            {
                sendTo(peer, {DISCONNECT});
                lose(peer, false, peer.lastHeard);
                return;
            }
            stream.held.emplace(id, packet);
            ++peer.heldCount;
            return;
        }
        stream.last = id;
        deliver(peer, packet);
        for (auto next = stream.held.find((stream.last + 1) & PACKET_ID); next != stream.held.end();
             next = stream.held.find((stream.last + 1) & PACKET_ID))
        {
            deliver(peer, next->second);
            stream.last = next->first;
            stream.held.erase(next);
            --peer.heldCount;
        }
        return;
    }
    if (reliable)
    {
        if (!peer.unorderedSeen.insert(key).second) return;
        peer.unorderedHistory.push_back(key);
        if (peer.unorderedHistory.size() > HISTORY)
        {
            peer.unorderedSeen.erase(peer.unorderedHistory.front());
            peer.unorderedHistory.pop_front();
        }
    }
    deliver(peer, packet);
}

void DirectMeshTransport::deliver(Peer& peer, const Bytes& packet)
{
    m_deliver(peer.connection->netId, packet.data() + RELAY_HEADER, static_cast<int>(packet.size() - RELAY_HEADER));
}

void DirectMeshTransport::lose(Peer& peer, bool graceful, Clock::time_point now)
{
    if (peer.lost) return;
    peer.lost = true;
    peer.leftGracefully = graceful;
    peer.lostAt = now;
    peer.epochAtLoss = peer.connection->addressEpoch();
    resetPeerChannel(peer);
    m_lastLossGraceful = graceful;
    m_lastNote = "net id " + std::to_string(peer.connection->netId) + (graceful ? " left" : " lost");
    if (peer.connected)
    {
        Json::Value event;
        event["op"] = "DISCONNECT";
        event["cxId"] = peer.connection->cxId;
        profileField(event, "profileId", peer.connection->cxId);
        m_system(event);
    }
    if (peer.connection->cxId == m_owner)
    {
        m_ownershipConfirmed = graceful;
        elect(now);
    }
}

std::string DirectMeshTransport::lowestConnected(const std::string& except) const
{
    int lowest = m_self == except ? 256 : m_connection->netId;
    std::string elected = m_self == except ? "" : m_self;
    for (const auto& peer : m_peers)
    {
        if (peer.connected && !peer.lost && peer.connection->netId < lowest && peer.connection->cxId != except)
        {
            elected = peer.connection->cxId;
            lowest = peer.connection->netId;
        }
    }
    return elected;
}

void DirectMeshTransport::chooseOwner(const std::string& owner)
{
    if (owner == m_owner) return;
    m_owner = owner;
    m_lastNote = "match owner changed";
    Json::Value event;
    event["op"] = "MIGRATE_OWNER";
    event["cxId"] = owner;
    profileField(event, "profileId", owner);
    m_system(event);
}

void DirectMeshTransport::elect(Clock::time_point now)
{
    m_ownerElected = true;
    chooseOwner(lowestConnected({}));
    if (!m_pendingEndFrom.empty())
    {
        if (m_pendingEndFrom == m_owner) finishMatch(m_pendingEnd, now, true);
        m_pendingEndFrom.clear();
        m_pendingEnd = Json::Value();
    }
    if (!m_closing && m_owner == m_self)
    {
        sendControl(OWNER, {m_connection->netId}, now);
        m_nextKeepAlive = now;
    }
}

void DirectMeshTransport::sendControl(uint8_t type, const Bytes& body, Clock::time_point now)
{
    const auto id = ++m_controlId;
    Control control{{{type, static_cast<uint8_t>(id >> 8), static_cast<uint8_t>(id)}, now,
                      now + CONTROL_RESEND_INTERVAL, static_cast<int>(CONTROL_RESEND_INTERVAL.count())}, {}};
    auto& packet = control.pending.packet;
    packet.insert(packet.end(), body.begin(), body.end());
    for (auto& peer : m_peers)
    {
        // Let a player holding a seat learn that the match ended while it was away.
        const bool heldSeat = type == END_MATCH && peer.leftGracefully && now - peer.lostAt < RESUME_WINDOW;
        if ((peer.lost && !heldSeat) || (!peer.connected && type != END_MATCH)) continue;
        control.awaiting.insert(peer.connection->netId);
        sendTo(peer, packet);
    }
    if (!control.awaiting.empty()) m_controls.emplace(id, std::move(control));
}

void DirectMeshTransport::updateControls(Clock::time_point now)
{
    for (auto it = m_controls.begin(); it != m_controls.end();)
    {
        auto& control = it->second;
        auto& pending = control.pending;
        for (const auto& peer : m_peers)
        {
            const bool heldSeat = pending.packet[0] == END_MATCH && peer.leftGracefully &&
                                  now - peer.lostAt < RESUME_WINDOW;
            if (peer.lost && !heldSeat) control.awaiting.erase(peer.connection->netId);
        }
        if (control.awaiting.empty() || now - pending.firstSent >= CONTROL_TIMEOUT)
        {
            it = m_controls.erase(it);
            continue;
        }
        if (now >= pending.nextSend)
        {
            for (auto& peer : m_peers)
                if (control.awaiting.count(peer.connection->netId)) sendTo(peer, pending.packet);
            pending.nextSend = now + CONTROL_RESEND_INTERVAL;
        }
        ++it;
    }
}

bool DirectMeshTransport::acknowledgeControl(Peer& peer, const Bytes& packet)
{
    sendTo(peer, {CONTROL_ACK, packet[1], packet[2]});
    const auto id = controlId(packet);
    if (std::find(peer.controlsSeen.begin(), peer.controlsSeen.end(), id) != peer.controlsSeen.end())
        return false;
    peer.controlsSeen.push_back(id);
    if (peer.controlsSeen.size() > 32) peer.controlsSeen.pop_front();
    return true;
}

void DirectMeshTransport::endMatch(const Json::Value& payload, Clock::time_point now)
{
    if (closed() || m_closing || m_owner != m_self) return;
    const auto serialized = Json::FastWriter().write(payload.isNull() ? Json::Value(Json::objectValue) : payload);
    if (serialized.size() + 3 > DirectPacket::MAX_DATAGRAM_LENGTH - DirectPacket::OVERHEAD) return;
    sendControl(END_MATCH, Bytes(serialized.begin(), serialized.end()), now);
    if (m_ownershipConfirmed && (m_lastLossGraceful ||
        std::any_of(m_peers.begin(), m_peers.end(), [](const Peer& peer) { return !peer.lost; })))
        roomStopped();
    finishMatch(payload, now, false);
}

void DirectMeshTransport::finishMatch(const Json::Value& payload, Clock::time_point now, bool received)
{
    if (m_closing) return;
    if (received && *m_connection->lobbyOwnerCxId == m_self) roomStopped();
    m_closing = true;
    m_closeAt = now + (received ? END_MATCH_RECEIVE_GRACE : END_MATCH_SEND_GRACE);
    Json::Value event;
    event["op"] = "END_MATCH";
    event["data"] = payload.isNull() ? Json::Value(Json::objectValue) : payload;
    m_system(event);
}

void DirectMeshTransport::resetPeerChannel(Peer& peer)
{
    peer.pending.clear();
    peer.sendIds.clear();
    peer.ordered.clear();
    peer.heldCount = 0;
    peer.unorderedHistory.clear();
    peer.unorderedSeen.clear();
    peer.controlsSeen.clear();
    for (auto& control : m_controls) control.second.awaiting.erase(peer.connection->netId);
}

void DirectMeshTransport::resumePeer(Peer& peer)
{
    resetPeerChannel(peer);
    peer.lost = false;
    peer.connected = false;
    peer.leftGracefully = false;
    peer.leftTogether = false;
    peer.resumed = true;
    peer.roundTrip = -1;
}

bool DirectMeshTransport::resume(Clock::time_point now)
{
    if (closed() || m_closing || m_started == Clock::time_point{}) return false;

    bool restarted = false;
    for (auto& peer : m_peers)
    {
        const auto health = peer.health(now, m_started);
        if (!peer.lost && peer.connected && (health == Health::Quiet || health == Health::TimedOut))
            lose(peer, false, now);
        if (m_closing) break;
        if (!peer.lost || peer.leftGracefully || !peer.connection->address.family) continue;
        try
        {
            if (!peer.connection->restartSender()) continue;
        }
        catch (const std::runtime_error&)
        {
            continue;
        }
        resumePeer(peer);
        restarted = true;
    }
    if (!restarted || m_closing) return false;
    m_started = now;
    m_ownerElected = true;
    m_lastNote = "retrying silent peers";
    pingPeers(now);
    m_nextPing = now + m_pingInterval;
    return true;
}

bool DirectMeshTransport::allPeersLost() const
{
    return std::all_of(m_peers.begin(), m_peers.end(), [](const Peer& peer) { return peer.lost; });
}

void DirectMeshTransport::keepMappings(Clock::time_point now)
{
    if ((m_closing && !m_holdingSeat) || now < m_nextKeepMapping || closed()) return;
    m_nextKeepMapping = now + KEEP_MAPPING_INTERVAL;
    const uint8_t keepMapping = 0;
    for (const auto& peer : m_peers)
    {
        if (peer.connection->address.family &&
            (m_holdingSeat || (peer.lost && peer.connected && now - peer.lostAt < RESUME_WINDOW)))
            m_connection->socket->send(&keepMapping, 1, peer.connection->address);
    }
}

void DirectMeshTransport::noteSimultaneousDeparture(Peer& peer, Clock::time_point now)
{
    peer.lost = true;
    peer.leftGracefully = true;
    peer.leftTogether = true;
    peer.lostAt = now;
    peer.epochAtLoss = peer.connection->addressEpoch();
    m_lastLossGraceful = true;
    if (!allPeersLost()) return;
    if (std::none_of(m_peers.begin(), m_peers.end(), [&](const Peer& other) {
        return other.leftTogether && other.connection->netId < m_connection->netId;
    }))
        roomStopped();
    // Even if another player will stop the room, nobody is left to return to.
    m_holdingSeat = false;
    m_connection->socket.reset();
}

void DirectMeshTransport::disconnect(Clock::time_point now)
{
    if (m_closing || closed()) return;
    for (auto& peer : m_peers)
    {
        if (peer.lost) continue;
        for (int copy = 0; copy < 3; ++copy) sendTo(peer, {DISCONNECT});
    }
    if (m_lastLossGraceful && allPeersLost()) roomStopped();

    m_controls.clear();
    m_closing = true;
    if (m_stopped || m_started == Clock::time_point{})
    {
        m_connection->socket.reset();
        return;
    }
    if (m_owner == m_self)
    {
        const auto successor = lowestConnected(m_self);
        if (!successor.empty()) m_owner = successor;
    }
    m_holdingSeat = true;
    m_closeAt = now + RESUME_WINDOW;
    m_leftTogetherUntil = now + SIMULTANEOUS_LEAVE_WINDOW;
    m_nextKeepMapping = now + KEEP_MAPPING_INTERVAL;
}

const std::string& DirectMeshTransport::lobbyId() const { return m_connection->lobbyId; }

std::unique_ptr<DirectConnection> DirectMeshTransport::takeResumeTicket(Clock::time_point now)
{
    if (!m_holdingSeat || !m_connection) return nullptr;
    update(now);
    if (!m_holdingSeat || closed()) return nullptr;
    m_holdingSeat = false;
    m_connection->resumed = true;
    m_connection->ownerCxId = m_owner;
    return std::move(m_connection);
}

void DirectMeshTransport::roomStopped()
{
    if (m_stopped || m_connection->keepAliveRateSecs <= 0) return;
    m_stopped = true;
    postLobby(ServiceOperation::RoomStopped);
}

void DirectMeshTransport::postLobby(const ServiceOperation& operation)
{
    if (!m_post || m_connection->lobbyId.empty()) return;
    Json::Value data;
    data["lobbyId"] = m_connection->lobbyId;
    m_post(operation, data);
}
}
