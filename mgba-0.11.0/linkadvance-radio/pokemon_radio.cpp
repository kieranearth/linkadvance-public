/* SPDX-License-Identifier: MPL-2.0
 * Ported from PokemonRadio in GamesExObscura/mGBAX (MPL-2.0); see pokemon_radio.h.
 *
 * Wire format (little-endian), one radio message per packet:
 *   header  op:u8  id:u16 (sender's radio id)  to:u8 (seat, 0xFF = everyone)  target:u16 (radio id at `to`)
 *   STATE   flags:u8 (1 hosting, 2 open)  config:u32  broadcast:u32[6]  children:i8[4]
 *   JOIN, DROP   (header only)
 *   ACCEPT  slot:u8
 *   FRAME   sequence:u32  slot:u8  length:u8 (<= 87)  data
 *   RETURN  sequence:u32  length:u8 (<= 16)  data
 */
#include "pokemon_radio.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <deque>
#include <mutex>

extern "C" {
#include <mgba/internal/gba/gba.h>
#include <mgba/internal/gba/io.h>
#include <mgba/internal/gba/sio.h>
#include <mgba/internal/gba/sio/rfu.h>
}

namespace wireless {
namespace {

constexpr unsigned Players = kMaxRadios;
constexpr size_t QueueLimit = 64;
constexpr size_t InboxLimit = 512;
constexpr uint64_t DrainCycles = 280896 * 2;
constexpr int64_t ExchangeTimeoutMs = 5000;
constexpr uint8_t Broadcast = 0xFF;

enum Op : uint8_t { OP_STATE = 1, OP_JOIN, OP_DROP, OP_ACCEPT, OP_FRAME, OP_RETURN };

using Bytes = std::vector<uint8_t>;

struct Message {
  uint8_t op = 0;
  uint16_t id = 0;
  uint8_t to = Broadcast;
  uint16_t target = 0;
  bool hosting = false, open = false;
  uint32_t config = 0;
  uint32_t broadcast[6]{};
  int children[4]{-1, -1, -1, -1};
  unsigned slot = 0;
  uint32_t sequence = 0;
  Bytes data;
};

void put16(Bytes& b, uint16_t v) { b.push_back(uint8_t(v)); b.push_back(uint8_t(v >> 8)); }
void put32(Bytes& b, uint32_t v) { for (int i = 0; i < 4; ++i) b.push_back(uint8_t(v >> (8 * i))); }
uint16_t get16(const uint8_t* p) { return uint16_t(p[0] | (p[1] << 8)); }
uint32_t get32(const uint8_t* p) { return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24); }

Bytes encode(const Message& m) {
  Bytes b;
  b.push_back(m.op);
  put16(b, m.id);
  b.push_back(m.to);
  put16(b, m.target);
  switch (m.op) {
    case OP_STATE:
      b.push_back(uint8_t((m.hosting ? 1 : 0) | (m.open ? 2 : 0)));
      put32(b, m.config);
      for (uint32_t w : m.broadcast) put32(b, w);
      for (int c : m.children) b.push_back(uint8_t(int8_t(c)));
      break;
    case OP_ACCEPT:
      b.push_back(uint8_t(m.slot));
      break;
    case OP_FRAME:
      put32(b, m.sequence);
      b.push_back(uint8_t(m.slot));
      b.push_back(uint8_t(m.data.size()));
      b.insert(b.end(), m.data.begin(), m.data.end());
      break;
    case OP_RETURN:
      put32(b, m.sequence);
      b.push_back(uint8_t(m.data.size()));
      b.insert(b.end(), m.data.begin(), m.data.end());
      break;
    default:
      break;
  }
  return b;
}

/** Same checks as mGBAX's PokemonRadio::validPacket, on the binary form. */
bool decode(const uint8_t* p, size_t n, Message& m) {
  if (n < 6) return false;
  m.op = p[0];
  m.id = get16(p + 1);
  m.to = p[3];
  m.target = get16(p + 4);
  if (!m.id) return false;
  const uint8_t* q = p + 6;
  const size_t rest = n - 6;
  if (m.op == OP_STATE) {
    if (m.to != Broadcast || rest != 1 + 4 + 24 + 4) return false;
    m.hosting = q[0] & 1;
    m.open = q[0] & 2;
    m.config = get32(q + 1);
    for (int i = 0; i < 6; ++i) m.broadcast[i] = get32(q + 5 + 4 * i);
    unsigned mask = 0;
    for (int i = 0; i < 4; ++i) {
      int c = int8_t(q[29 + i]);
      if (c < -1 || c >= int(Players)) return false;
      if (c >= 0) {
        if (mask & (1u << c)) return false;
        mask |= 1u << c;
      }
      m.children[i] = c;
    }
    return true;
  }
  if (m.to >= Players || !m.target) return false;
  switch (m.op) {
    case OP_JOIN:
    case OP_DROP:
      return rest == 0;
    case OP_ACCEPT:
      if (rest != 1 || q[0] > 3) return false;
      m.slot = q[0];
      return true;
    case OP_FRAME: {
      if (rest < 6) return false;
      m.sequence = get32(q);
      m.slot = q[4];
      const size_t len = q[5];
      if (!m.sequence || m.slot > 3 || len > 87 || rest != 6 + len) return false;
      m.data.assign(q + 6, q + 6 + len);
      return true;
    }
    case OP_RETURN: {
      if (rest < 5) return false;
      m.sequence = get32(q);
      const size_t len = q[4];
      if (!m.sequence || len > 16 || rest != 5 + len) return false;
      m.data.assign(q + 5, q + 5 + len);
      return true;
    }
    default:
      return false;
  }
}

int64_t nowMs() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

}  // namespace

struct PokemonRadio::Impl {
  struct Radio : GBASIORFU {
    Impl* owner = nullptr;
    uint16_t (*write)(GBASIODriver*, uint16_t) = nullptr;
    uint16_t (*rcnt)(GBASIODriver*, uint16_t) = nullptr;
    void (*reset)(GBASIODriver*) = nullptr;
    bool (*initialize)(GBASIODriver*) = nullptr;
    void (*deinitialize)(GBASIODriver*) = nullptr;
    void (*eventFn)(mTiming*, void*, uint32_t) = nullptr;
  };
  static Radio* radioOf(GBASIODriver* d) { return static_cast<Radio*>(reinterpret_cast<GBASIORFU*>(d)); }

  unsigned slot;
  GBARFURoom room{};
  Radio radios[Players]{};
  mTimingEvent service{};

  // Network side. Everything below the emulation-thread line is touched only from driver callbacks.
  struct Incoming {
    bool isMembership = false;
    unsigned sender = 0;
    unsigned mask = 0;
    Message msg;
    bool acknowledged = false;
  };
  std::mutex inboxMutex;
  std::deque<Incoming> inbox;
  bool haveMembership = false;
  unsigned lastMembership = 0;

  std::mutex outMutex;
  std::deque<Bytes> out;

  std::atomic<bool> stopped{false}, faulted{false};
  mutable std::mutex faultMutex;
  std::string faultText;

  std::atomic<uint64_t> commands{0}, framesSent{0}, framesReceived{0}, returnsSent{0}, returnsReceived{0}, maxRtt{0};
  std::atomic<unsigned> linkedMask{0};

  // Adapter-side air mailbox: up to four received parent frames are acknowledged on arrival,
  // without waiting for the game to poll the adapter. Shared with the network thread.
  std::mutex airMutex;
  unsigned airParent = Players, airChannel = 0, airOccupied = 0;
  uint32_t airLastSequence = 0;
  uint16_t airId = 0, airParentId = 0;
  struct ChildTx {
    Bytes data;
    bool nonWaiting;
  };
  std::deque<ChildTx> childTx;  // guarded by airMutex

  // ---- emulation thread only ----
  unsigned generation = 0;
  uint32_t nextFrame = 0;
  uint16_t ownId = 0;
  Bytes lastState;
  struct ParentFrame {
    uint32_t sequence = 0;
    unsigned mask = 0, acknowledged = 0;
    uint16_t ids[4]{};
    Bytes data, replies[4];
    bool sent = false, nonWaiting = false;
    int64_t opened = 0;
  };
  struct ChildFrame {
    unsigned source;
    uint32_t sequence;
    uint16_t id;
    Bytes data;
    bool acknowledged = false;
  };
  std::deque<ParentFrame> outgoing;
  std::deque<Bytes> parentReplies[4];
  std::deque<ChildFrame> incoming;
  bool childDelivered = false;
  uint32_t lastReceived[Players]{};
  bool hasDeferred[Players]{};
  Message deferred[Players];
  uint64_t drainAt[Players]{}, readAt[Players]{};
  bool hasRead[Players]{}, dropOnDrain[Players]{};
  bool joinPending = false;
  uint16_t joinId = 0;
  unsigned joinPeer = 0;

  GBARFURadio& own() { return room.peers[slot]; }
  Radio& radio() { return radios[slot]; }

  explicit Impl(unsigned s) : slot(s) {
    GBARFURoomInit(&room);
    for (unsigned i = 0; i < Players; ++i) {
      GBASIORFUCreate(&radios[i], &room);
      radios[i].owner = this;
    }
    for (unsigned i = 0; i < Players; ++i) {
      if (i != slot) room.peers[i].present = false;
    }
    Radio& r = radio();
    r.write = r.d.writeSIOCNT;
    r.rcnt = r.d.writeRCNT;
    r.reset = r.d.reset;
    r.eventFn = r.event.callback;
    r.initialize = r.d.init;
    r.deinitialize = r.d.deinit;

    r.d.writeSIOCNT = [](GBASIODriver* d, uint16_t value) -> uint16_t {
      Radio* r = radioOf(d);
      Impl* self = r->owner;
      self->pump();
      GBARFURadio before = self->own();
      const GBARFUPhase phase = r->phase;
      // The parent radio allocates slots: a child can't take one from a cached advertisement
      // while its join request is still in flight.
      bool hidden[Players]{};
      if (self->joinPending && !self->own().connected) {
        for (unsigned i = 0; i < Players; ++i) {
          if (i == self->slot) continue;
          hidden[i] = self->room.peers[i].hosting;
          self->room.peers[i].hosting = false;
        }
      }
      const uint16_t result = r->write(d, value);
      for (unsigned i = 0; i < Players; ++i) {
        if (hidden[i]) self->room.peers[i].hosting = true;
      }
      if ((phase == RFU_COMMAND || phase == RFU_ARGUMENTS) && r->phase == RFU_REPLY) self->completed(before);
      return result;
    };
    r.d.writeRCNT = [](GBASIODriver* d, uint16_t value) -> uint16_t {
      Radio* r = radioOf(d);
      r->owner->pump();
      const uint16_t result = r->rcnt(d, value);
      r->owner->normalize();
      return result;
    };
    r.d.reset = [](GBASIODriver* d) {
      Radio* r = radioOf(d);
      r->reset(d);
      r->owner->normalize();
      r->owner->scheduleService();
    };
    r.d.init = [](GBASIODriver* d) -> bool {
      Radio* r = radioOf(d);
      if (r->initialize && !r->initialize(d)) return false;
      r->owner->scheduleService();
      return true;
    };
    r.d.deinit = [](GBASIODriver* d) {
      Radio* r = radioOf(d);
      if (d->p) {
        mTimingDeschedule(&d->p->p->timing, &r->owner->service);
        mTimingDeschedule(&d->p->p->timing, &r->event);
      }
      if (r->deinitialize) r->deinitialize(d);
    };
    r.event.callback = [](mTiming* timing, void* context, uint32_t late) {
      Radio* r = static_cast<Radio*>(static_cast<GBASIORFU*>(context));
      Impl* self = r->owner;
      self->pump();
      // Only an exchange on the air extends the adapter's wait; idle polling keeps the
      // game's own timeout.
      if (!self->outgoing.empty()) r->waitStarted = r->cycles;
      r->eventFn(timing, context, late);
    };
    service.context = this;
    service.name = "Online RFU radio";
    service.priority = 0x70;
    service.callback = [](mTiming* timing, void* context, uint32_t) {
      Impl* self = static_cast<Impl*>(context);
      if (self->stopped || self->faulted) return;
      self->pump();
      mTimingSchedule(timing, &self->service, 4096);
    };
    normalize();
  }

  ~Impl() {
    // The radio must already be unplugged from its core (setPeripheral(nullptr)); the core
    // may be gone, so don't let GBASIORFUDestroy touch its timing.
    for (auto& r : radios) r.d.p = nullptr;
    for (auto& r : radios) GBASIORFUDestroy(&r);
    GBARFURoomDeinit(&room);
  }

  void scheduleService() {
    if (!radio().d.p) return;
    mTiming* timing = &radio().d.p->p->timing;
    mTimingDeschedule(timing, &service);
    mTimingSchedule(timing, &service, 4096);
  }

  void error(const char* text) {
    if (faulted.exchange(true)) return;
    std::lock_guard<std::mutex> l(faultMutex);
    faultText = text;
  }

  void emit(Bytes b) {
    std::lock_guard<std::mutex> l(outMutex);
    if (out.size() >= 4 * InboxLimit) {
      out.pop_front();
    }
    out.push_back(std::move(b));
  }

  void send(Message m, int to = -1, uint16_t targetId = 0) {
    if (stopped || faulted) return;
    m.id = own().id;
    m.to = to < 0 ? Broadcast : uint8_t(to);
    m.target = to < 0 ? 0 : targetId;
    emit(encode(m));
  }

  void state(bool force = false) {
    const GBARFURadio& p = own();
    Message m;
    m.op = OP_STATE;
    m.hosting = p.hosting;
    m.open = p.open;
    m.config = p.config;
    std::memcpy(m.broadcast, p.broadcast, sizeof(m.broadcast));
    for (int i = 0; i < 4; ++i) m.children[i] = p.children[i];
    m.id = p.id;
    Bytes encoded = encode(m);
    if (!force && encoded == lastState) return;
    lastState = encoded;
    send(m);
  }

  void clearAir() {
    std::lock_guard<std::mutex> l(airMutex);
    childTx.clear();
    airParent = Players;
    airOccupied = 0;
    airLastSequence = 0;
  }
  void connectAir() {
    std::lock_guard<std::mutex> l(airMutex);
    GBARFURadio& p = own();
    airParent = unsigned(p.host);
    airChannel = unsigned(p.slot);
    airId = p.id;
    airParentId = room.peers[p.host].id;
    airOccupied = 0;
    airLastSequence = 0;
  }
  void releaseAir() {
    std::lock_guard<std::mutex> l(airMutex);
    if (airOccupied) --airOccupied;
  }

  /** Builds the RETURN for a parent frame if the air mailbox can take it (caller holds no locks). */
  bool acknowledge(const ChildFrame& f, Message& ack) {
    std::lock_guard<std::mutex> l(airMutex);
    if (airOccupied >= 4 || f.source != airParent || f.id != airParentId || f.sequence <= airLastSequence) return false;
    ++airOccupied;
    airLastSequence = f.sequence;
    ack = Message{};
    ack.op = OP_RETURN;
    ack.id = airId;
    ack.to = uint8_t(f.source);
    ack.target = f.id;
    ack.sequence = f.sequence;
    if (!childTx.empty()) {
      ack.data = childTx.front().data;
      childTx.pop_front();
    }
    return true;
  }

  /** Network thread: acknowledges a parent frame the moment it arrives. */
  bool acknowledgeAir(unsigned sender, const Message& m) {
    {
      std::lock_guard<std::mutex> l(airMutex);
      if (m.target != airId || m.slot != airChannel) return false;
    }
    ChildFrame f{sender, m.sequence, m.id, {}};
    Message ack;
    if (!acknowledge(f, ack)) return false;
    ++returnsSent;
    if (!stopped && !faulted) emit(encode(ack));
    return true;
  }

  void normalize() {
    if (ownId == own().id) return;
    outgoing.clear();
    incoming.clear();
    childDelivered = false;
    joinPending = false;
    clearAir();
    for (auto& replies : parentReplies) replies.clear();
    for (unsigned i = 0; i < Players; ++i) {
      hasDeferred[i] = false;
      drainAt[i] = readAt[i] = 0;
      hasRead[i] = dropOnDrain[i] = false;
    }
    ownId = uint16_t(0x1000 | ((++generation & 511) << 3) | (slot + 1));
    own().id = ownId;
    lastState.clear();
    state(true);
  }

  void disconnected(unsigned peer) {
    hasDeferred[peer] = false;
    drainAt[peer] = 0;
    hasRead[peer] = dropOnDrain[peer] = false;
    GBARFURadio& p = own();
    bool affected = false;
    if (p.connected && p.host == int(peer)) {
      p.connected = p.connecting = false;
      p.host = p.slot = -1;
      p.rxSize[0] = 0;
      affected = true;
      incoming.clear();
      clearAir();
      childDelivered = false;
    }
    for (unsigned i = 0; i < 4; ++i) {
      if (p.children[i] == int(peer)) {
        p.children[i] = -1;
        p.rxSize[i] = 0;
        parentReplies[i].clear();
        affected = true;
      }
    }
    if (affected) {
      outgoing.clear();
      p.disconnected = true;
      state();
    }
    if (joinPending && joinPeer == peer) joinPending = false;
  }

  void startFrame() {
    if (outgoing.empty() || outgoing.front().sent) return;
    ParentFrame& f = outgoing.front();
    GBARFURadio& p = own();
    f.sent = true;
    f.opened = nowMs();
    for (unsigned i = 0; i < 4; ++i) {
      if (p.children[i] < 0) continue;
      const unsigned peer = unsigned(p.children[i]);
      if (!room.peers[peer].present) continue;
      f.mask |= 1u << i;
      f.ids[i] = room.peers[peer].id;
      Message m;
      m.op = OP_FRAME;
      m.sequence = f.sequence;
      m.slot = i;
      m.data = f.data;
      send(m, int(peer), f.ids[i]);
      ++framesSent;
    }
    if (!f.mask) finishFrame();
  }

  void finishFrame() {
    GBARFURadio& p = own();
    ParentFrame& f = outgoing.front();
    const uint64_t rtt = uint64_t(std::max<int64_t>(0, nowMs() - f.opened));
    if (rtt > maxRtt) maxRtt = rtt;
    for (unsigned i = 0; i < 4; ++i) {
      if (f.replies[i].empty()) continue;
      if (parentReplies[i].size() >= QueueLimit) {
        error("Wireless: the parent's receive queue overflowed");
        return;
      }
      parentReplies[i].push_back(f.replies[i]);
    }
    loadParentMailbox();
    outgoing.pop_front();
    // A waiting send completes only after its own transmission (and every earlier one):
    // signalling an older acknowledgement lets the game close before its last packet arrives.
    if (outgoing.empty()) {
      p.dataEvent = true;
    } else {
      startFrame();
    }
  }

  void loadParentMailbox() {
    GBARFURadio& p = own();
    for (unsigned i = 0; i < 4; ++i) {
      if (p.rxSize[i] || parentReplies[i].empty()) continue;
      Bytes data = std::move(parentReplies[i].front());
      parentReplies[i].pop_front();
      std::memcpy(p.rx[i], data.data(), data.size());
      p.rxSize[i] = uint8_t(data.size());
    }
  }

  void deliverChild() {
    if (childDelivered || incoming.empty()) return;
    ChildFrame& f = incoming.front();
    GBARFURadio& p = own();
    std::memcpy(p.rx[0], f.data.data(), f.data.size());
    p.rxSize[0] = uint8_t(f.data.size());
    p.dataEvent = true;
    childDelivered = true;
    // The adapter acknowledges reception on the air; the game's later 0x26 read is not a second
    // round trip. The mailbox stays until that read.
    if (!f.acknowledged) {
      Message ack;
      if (acknowledge(f, ack)) {
        ++returnsSent;
        send(ack, int(f.source), f.id);
      }
    }
  }

  void completed(const GBARFURadio& before) {
    ++commands;
    normalize();
    Radio& r = radio();
    GBARFURadio& p = own();
    if ((r.output[0] & 255) == 0xEE) {
      state();
      return;
    }
    switch (r.command) {
      case 0x1F:
        for (unsigned i = 0; i < Players; ++i) {
          if (i != slot && room.peers[i].present && room.peers[i].id == p.target) {
            joinPending = true;
            joinPeer = i;
            joinId = p.target;
            Message m;
            m.op = OP_JOIN;
            send(m, int(i), joinId);
            break;
          }
        }
        break;
      case 0x24:
      case 0x25:
      case 0x37:
        if (p.hosting) {
          // A non-waiting send replaces an unsent non-waiting one: a 60 Hz game must not queue
          // stale broadcasts behind a slower network. Never replace the frame on the air.
          if (r.command == 0x24 && outgoing.size() > 1 && !outgoing.back().sent && outgoing.back().nonWaiting) {
            outgoing.pop_back();
          }
          if (outgoing.size() >= QueueLimit) {
            error("Wireless: the send queue overflowed");
            break;
          }
          ParentFrame f;
          f.sequence = ++nextFrame;
          f.nonWaiting = r.command == 0x24;
          f.data.assign(p.tx, p.tx + p.txSize);
          outgoing.push_back(std::move(f));
          // The local _send already raised a data event; online, the exchange completes only
          // once the other radios acknowledge it.
          p.dataEvent = r.command == 0x24 && before.dataEvent;
          startFrame();
        } else if (p.connected && p.txSize) {
          std::lock_guard<std::mutex> l(airMutex);
          if (r.command == 0x24 && !childTx.empty() && childTx.back().nonWaiting) childTx.pop_back();
          if (childTx.size() >= QueueLimit) {
            error("Wireless: the child send queue overflowed");
            break;
          }
          childTx.push_back({Bytes(p.tx, p.tx + p.txSize), r.command == 0x24});
          p.txSize = 0;
        }
        break;
      case 0x26:
        if (p.hosting) loadParentMailbox();
        if (childDelivered && !incoming.empty()) {
          ChildFrame f = incoming.front();
          incoming.pop_front();
          childDelivered = false;
          releaseAir();
          readAt[f.source] = radio().cycles;
          hasRead[f.source] = true;
          if (hasDeferred[f.source]) drainAt[f.source] = radio().cycles + DrainCycles;
          deliverChild();
        }
        break;
      case 0x30: {
        Message drop;
        drop.op = OP_DROP;
        if (before.connected && !p.connected && before.host >= 0) send(drop, before.host, room.peers[before.host].id);
        for (unsigned i = 0; i < 4; ++i) {
          if (before.children[i] >= 0 && p.children[i] < 0) {
            send(drop, before.children[i], room.peers[before.children[i]].id);
          }
        }
        outgoing.clear();
        incoming.clear();
        childDelivered = false;
        joinPending = false;
        clearAir();
        for (auto& replies : parentReplies) replies.clear();
        break;
      }
      default:
        break;
    }
    state();
  }

  void apply(unsigned sender, const Message& m, bool drained = false, bool acknowledged = false) {
    GBARFURadio& p = own();
    GBARFURadio& other = room.peers[sender];
    // A final acknowledged frame must stay readable even if the parent disconnects or resets
    // right after: deliver the loss after the pending mailbox and two frames of game time.
    if (!drained && p.connected && p.host == int(sender) &&
        (m.op == OP_DROP || (m.op == OP_STATE && other.id != m.id) || hasDeferred[sender]) &&
        (m.op == OP_STATE || m.op == OP_DROP)) {
      const bool unread = !incoming.empty();
      const bool recent = hasRead[sender] && radio().cycles - readAt[sender] < DrainCycles;
      if (unread || recent || hasDeferred[sender]) {
        if (m.op == OP_DROP) dropOnDrain[sender] = true;
        deferred[sender] = m;
        hasDeferred[sender] = true;
        if (!unread && !drainAt[sender]) drainAt[sender] = readAt[sender] + DrainCycles;
        return;
      }
    }
    if (m.op == OP_STATE) {
      if (other.id != m.id) {
        disconnected(sender);
        lastReceived[sender] = 0;
      }
      other.present = true;
      other.id = m.id;
      other.hosting = m.hosting;
      other.open = m.open;
      other.config = m.config;
      std::memcpy(other.broadcast, m.broadcast, sizeof(other.broadcast));
      for (int i = 0; i < 4; ++i) other.children[i] = m.children[i];
      return;
    }
    if (m.id != other.id || !other.present || m.target != p.id) return;  // an old radio generation
    switch (m.op) {
      case OP_JOIN: {
        if (!p.hosting || !p.open) return;
        const unsigned capacity = 4 - ((p.config >> 16) & 3);
        int allocated = -1;
        for (unsigned i = 0; i < capacity; ++i) {
          if (p.children[i] == int(sender)) {
            allocated = int(i);
            break;
          }
        }
        if (allocated < 0) {
          for (unsigned i = 0; i < capacity; ++i) {
            if (p.children[i] < 0) {
              allocated = int(i);
              break;
            }
          }
        }
        if (allocated < 0) return;
        p.children[allocated] = int(sender);
        other.host = int(slot);
        other.slot = allocated;
        other.connected = true;
        Message accept;
        accept.op = OP_ACCEPT;
        accept.slot = unsigned(allocated);
        send(accept, int(sender), other.id);
        state();
        return;
      }
      case OP_ACCEPT:
        if (!joinPending || joinPeer != sender || joinId != m.id) return;
        p.host = int(sender);
        p.slot = int(m.slot);
        p.connected = true;
        other.children[p.slot] = int(slot);
        joinPending = false;
        connectAir();
        return;
      case OP_DROP:
        disconnected(sender);
        return;
      case OP_FRAME:
        if (!p.connected || p.host != int(sender) || p.slot != int(m.slot)) return;
        if (m.sequence <= lastReceived[sender]) {
          error("Wireless: a radio frame arrived twice");
          return;
        }
        if (incoming.size() >= QueueLimit) {
          error("Wireless: the receive queue overflowed");
          return;
        }
        lastReceived[sender] = m.sequence;
        incoming.push_back({sender, m.sequence, m.id, m.data, acknowledged});
        ++framesReceived;
        deliverChild();
        return;
      case OP_RETURN: {
        if (!p.hosting || outgoing.empty()) return;
        ParentFrame& f = outgoing.front();
        if (m.sequence != f.sequence) {
          error("Wireless: acknowledgements arrived out of order");
          return;
        }
        int channel = -1;
        for (unsigned i = 0; i < 4; ++i) {
          if (p.children[i] == int(sender) && f.ids[i] == m.id && (f.mask & (1u << i))) channel = int(i);
        }
        if (channel < 0 || (f.acknowledged & (1u << channel))) {
          error("Wireless: an unexpected acknowledgement arrived");
          return;
        }
        f.replies[channel] = m.data;
        f.acknowledged |= 1u << channel;
        ++returnsReceived;
        if (f.acknowledged == f.mask) finishFrame();
        return;
      }
      default:
        return;
    }
  }

  void pump() {
    if (stopped || faulted) return;
    std::deque<Incoming> pending;
    {
      std::lock_guard<std::mutex> l(inboxMutex);
      pending.swap(inbox);
    }
    for (const Incoming& in : pending) {
      if (in.isMembership) {
        for (unsigned i = 0; i < Players; ++i) {
          if (i != slot && !(in.mask & (1u << i))) {
            disconnected(i);
            room.peers[i].present = false;
            lastReceived[i] = 0;
          }
        }
        state(true);
      } else {
        apply(in.sender, in.msg, false, in.acknowledged);
      }
      if (faulted) return;
    }
    for (unsigned i = 0; i < Players; ++i) {
      if (hasDeferred[i] && drainAt[i] && radio().cycles >= drainAt[i] && incoming.empty()) {
        Message m = deferred[i];
        const bool dropped = dropOnDrain[i];
        hasDeferred[i] = false;
        drainAt[i] = 0;
        dropOnDrain[i] = false;
        if (dropped) disconnected(i);
        apply(i, m, true);
      }
    }
    unsigned linked = 0;
    GBARFURadio& p = own();
    if (p.connected && p.host >= 0) linked |= 1u << unsigned(p.host);
    if (p.hosting) {
      for (int child : p.children) {
        if (child >= 0) linked |= 1u << unsigned(child);
      }
    }
    linkedMask = linked;
    if (!outgoing.empty() && outgoing.front().sent && nowMs() - outgoing.front().opened > ExchangeTimeoutMs) {
      error("Wireless: the other game stopped answering");
    }
  }

  void receive(unsigned sender, const uint8_t* data, size_t size) {
    if (stopped || faulted || sender >= Players || sender == slot) return;
    Message m;
    if (!decode(data, size, m)) {
      error("Wireless: received an invalid radio packet");
      return;
    }
    if (m.op != OP_STATE && m.to != slot) return;  // relayed to everyone, meant for another seat
    bool acknowledged = m.op == OP_FRAME && acknowledgeAir(sender, m);
    std::lock_guard<std::mutex> l(inboxMutex);
    // Advertisements describe the radio now; keep only the newest per sender, but never move one
    // across a data packet from that sender.
    if (m.op == OP_STATE) {
      for (auto it = inbox.end(); it != inbox.begin();) {
        --it;
        if (it->isMembership || it->sender != sender) continue;
        if (it->msg.op == OP_STATE) inbox.erase(it);
        break;
      }
    }
    if (inbox.size() >= InboxLimit) {
      error("Wireless: the incoming queue overflowed");
      return;
    }
    Incoming in;
    in.sender = sender;
    in.msg = std::move(m);
    in.acknowledged = acknowledged;
    inbox.push_back(std::move(in));
  }

  void membership(unsigned mask) {
    std::lock_guard<std::mutex> l(inboxMutex);
    if (haveMembership && lastMembership == mask) return;
    haveMembership = true;
    lastMembership = mask;
    if (inbox.size() >= InboxLimit) {
      error("Wireless: the incoming queue overflowed");
      return;
    }
    Incoming in;
    in.isMembership = true;
    in.mask = mask;
    inbox.push_back(std::move(in));
  }
};

PokemonRadio::PokemonRadio(unsigned slot) : m(new Impl(slot < kMaxRadios ? slot : 0)) {}
PokemonRadio::~PokemonRadio() = default;

GBASIODriver* PokemonRadio::driver() { return &m->radio().d; }

void PokemonRadio::receive(unsigned sender, const uint8_t* data, size_t size) { m->receive(sender, data, size); }

void PokemonRadio::membership(unsigned mask) { m->membership(mask); }

std::vector<std::vector<uint8_t>> PokemonRadio::takeOutgoing() {
  std::lock_guard<std::mutex> l(m->outMutex);
  std::vector<std::vector<uint8_t>> result(std::make_move_iterator(m->out.begin()), std::make_move_iterator(m->out.end()));
  m->out.clear();
  return result;
}

void PokemonRadio::stop() { m->stopped = true; }

std::string PokemonRadio::fault() const {
  std::lock_guard<std::mutex> l(m->faultMutex);
  return m->faultText;
}

RadioStats PokemonRadio::stats() const {
  RadioStats s;
  s.commands = m->commands;
  s.framesSent = m->framesSent;
  s.framesReceived = m->framesReceived;
  s.returnsSent = m->returnsSent;
  s.returnsReceived = m->returnsReceived;
  s.maxRoundTripMs = m->maxRtt;
  s.linkedMask = m->linkedMask;
  return s;
}

int PokemonRadio::destination(const std::vector<uint8_t>& packet) {
  return packet.size() >= 4 ? packet[3] : 0xFF;
}

}  // namespace wireless
