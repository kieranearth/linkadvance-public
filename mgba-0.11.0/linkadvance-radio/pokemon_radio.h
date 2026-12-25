/* SPDX-License-Identifier: MPL-2.0
 *
 * Online Wireless Adapter radio: each phone runs only its own game, with mGBA's RFU peripheral
 * (mgba-patches/10) plugged into its link port. The other players' adapters exist here only as
 * radio descriptors that their phones keep up to date; game packets travel as small binary
 * messages over the app's existing link transport. No partner ROM, save or lockstep is involved,
 * so FireRed, LeafGreen and Emerald can trade and battle with one ROM each.
 *
 * Ported from PokemonRadio in GamesExObscura/mGBAX (src/platform/qt/PokemonRadio.cpp, MPL-2.0),
 * without Qt and with a binary wire format. Like the original, this file is covered by the MPL.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

struct GBASIODriver;

namespace wireless {

/** Up to five adapters can share a radio room (one parent and four children). */
constexpr unsigned kMaxRadios = 5;

/** Counters for the HUD and tests. */
struct RadioStats {
  uint64_t commands = 0;
  uint64_t framesSent = 0;
  uint64_t framesReceived = 0;
  uint64_t returnsSent = 0;
  uint64_t returnsReceived = 0;
  uint64_t maxRoundTripMs = 0;
  unsigned linkedMask = 0;  // radios this one exchanges game data with right now
};

class PokemonRadio {
 public:
  /** slot: this phone's seat in the session, 0..4. Each seat gets a distinct radio id. */
  explicit PokemonRadio(unsigned slot);
  ~PokemonRadio();
  PokemonRadio(const PokemonRadio&) = delete;
  PokemonRadio& operator=(const PokemonRadio&) = delete;

  /** The adapter to plug into the core: core->setPeripheral(core, mPERIPH_GBA_LINK_PORT, driver()). */
  GBASIODriver* driver();

  /** A radio packet from seat `sender` (any thread). Packets addressed to another seat are ignored. */
  void receive(unsigned sender, const uint8_t* data, size_t size);

  /** Which seats are in the session right now (bit per seat, any thread). */
  void membership(unsigned mask);

  /**
   * Packets to send, oldest first (any thread). Each one is for every other seat; a seat that
   * isn't addressed drops it. Callers must send them in this order: drain and send under one lock.
   */
  std::vector<std::vector<uint8_t>> takeOutgoing();

  /** Stops all radio processing; the game then sees its partner time out. */
  void stop();

  /** Non-empty once the radio gave up (queue overflow, a protocol error, a 5 s silent partner). */
  std::string fault() const;

  RadioStats stats() const;

  /** Destination seat of an outgoing packet (0xFF = everyone), for relays. */
  static int destination(const std::vector<uint8_t>& packet);

 private:
  struct Impl;
  std::unique_ptr<Impl> m;
};

}  // namespace wireless
