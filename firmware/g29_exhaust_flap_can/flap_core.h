/*
  flap_core.h - protocol and state machine of the CAN/UDS exhaust flap controller (board v4).

  No Arduino dependency: the sketch gives it a CanPort (ESP32 TWAI), the host test in
  test/host_test.cpp gives it a simulated car. Everything that decides WHEN a frame goes on
  the car's diagnostic bus is in this file, so it can be tested without a car.

  Bus: D-CAN (OBD pins 6/14), 500 kbit/s, 11-bit identifiers.
    - BMW diagnostics: ISO-TP with extended addressing. Tester request on 0x6F1, first data
      byte = target ECU (DME = 0x12). Reply on 0x600 + ECU address, first data byte = 0xF1.
    - Engine speed: legislated OBD-II, request 0x7DF "02 01 0C", reply 0x7E8 "04 41 0C A B".

  Flap command (source: cauliflowermossgrape/idrive7-apps, apps/live_adjustments, read Dec 2026):
    BMW job  : 2F 60 FD 03 <hi> <lo>   drive, raw = percent x 100 (1000 = open, 9000 = closed)
               2F 60 FD 00             hand the flap back to the DME
               The DME drops a tester's override by itself after ~20 s, so it is re-sent.
    MHD tune : 2F 02 01 open, 2F 02 00 back to the tune's own control.
*/
#pragma once
#include <stdint.h>
#include <string.h>

namespace flap {

struct CanFrame {
  uint32_t id;
  uint8_t  dlc;
  uint8_t  data[8];
};

class CanPort {
 public:
  virtual ~CanPort() {}
  virtual bool send(const CanFrame& f) = 0;                    // false: the frame was not queued
  virtual bool receive(CanFrame& f, uint32_t timeoutMs) = 0;   // false: nothing within the timeout
  virtual uint32_t nowMs() = 0;
};

enum class Protocol : uint8_t { BMW_60FD, MHD_2F02 };

struct Config {
  Protocol protocol           = Protocol::BMW_60FD;
  uint8_t  dmeAddr            = 0x12;
  uint16_t openRaw            = 1000;     // BMW job only: 10 % = "Auffahren" (open). Stay inside 8-12 %.
  uint32_t resendMs           = 5000;     // the DME lets go after ~20 s
  uint32_t responseTimeoutMs  = 300;
  uint32_t pendingTimeoutMs   = 3000;     // after a "response pending" (NRC 0x78)
  uint32_t listenBeforeTalkMs = 300;      // silence required on the bus before the first frame
  uint16_t rpmRunning         = 300;      // engine counts as running above this
  uint32_t engineOffGraceMs   = 120000;   // auto start/stop: keep waiting this long for the engine
  uint8_t  maxFailures        = 3;        // consecutive unanswered cycles before giving up
  uint32_t testerLockoutMs    = 60000;    // silence after another tester was seen on the bus
};

enum class Result : uint8_t { OK, NEGATIVE, TIMEOUT, SEND_FAILED, FOREIGN };

static const uint32_t ID_TESTER       = 0x6F1;
static const uint32_t ID_OBD_FUNC     = 0x7DF;
static const uint8_t  TESTER_ADDR     = 0xF1;
static const uint8_t  NRC_PENDING     = 0x78;

// A request that only another tester can have sent (the TWAI controller does not hear its own frames).
inline bool isTesterRequest(const CanFrame& f) {
  return f.id == ID_TESTER || f.id == ID_OBD_FUNC || (f.id >= 0x7E0 && f.id <= 0x7E7);
}
// Any diagnostic traffic at all, requests or replies.
inline bool isDiagTraffic(const CanFrame& f) {
  return isTesterRequest(f) || (f.id >= 0x600 && f.id <= 0x6FF) || (f.id >= 0x7E8 && f.id <= 0x7EF);
}

// ---------------------------------------------------------------------------------------------
// Diag: one request, one reply. Single-frame requests; replies may be multi-frame.
// ---------------------------------------------------------------------------------------------
class Diag {
 public:
  Diag(CanPort& port, const Config& cfg) : port_(port), cfg_(cfg) {}

  uint8_t  lastNrc() const { return lastNrc_; }
  uint32_t framesSent() const { return framesSent_; }

  // UDS request to one ECU. req = service id + data, at most 6 bytes.
  Result request(uint8_t target, const uint8_t* req, uint8_t len,
                 uint8_t* resp = nullptr, uint8_t respCap = 0, uint8_t* respLen = nullptr) {
    if (len == 0 || len > 6) return Result::SEND_FAILED;
    lastNrc_ = 0;
    CanFrame tx;
    buildSingle(tx, target, req, len);
    if (!transmit(tx)) return Result::SEND_FAILED;

    const uint32_t replyId = 0x600u + target;
    uint32_t start = port_.nowMs();
    uint32_t window = cfg_.responseTimeoutMs;
    uint8_t  buf[64];
    uint16_t total = 0, seen = 0;                              // message length, bytes of it received
    uint8_t  got = 0;                                          // bytes kept in buf
    bool     multi = false;

    for (;;) {
      uint32_t elapsed = port_.nowMs() - start;
      if (elapsed >= window) return Result::TIMEOUT;
      CanFrame f;
      if (!port_.receive(f, window - elapsed)) return Result::TIMEOUT;
      if (isTesterRequest(f)) return Result::FOREIGN;
      if (f.id != replyId || f.dlc < 3 || f.data[0] != TESTER_ADDR) continue;

      uint8_t pci = f.data[1];
      uint8_t type = pci >> 4;
      if (type == 0 && !multi) {                               // single frame
        uint8_t n = pci & 0x0F;
        if (n == 0 || n > 6 || f.dlc < 2 + n) continue;
        const uint8_t* p = &f.data[2];
        if (p[0] == 0x7F) {
          if (n < 3 || p[1] != req[0]) continue;               // refusal of another service
          if (p[2] == NRC_PENDING) { start = port_.nowMs(); window = cfg_.pendingTimeoutMs; continue; }
          lastNrc_ = p[2];
          return Result::NEGATIVE;
        }
        if (!matches(p, n, req, len)) continue;                // a late reply to an earlier request
        copyOut(p, n, resp, respCap, respLen);
        return Result::OK;
      }
      if (type == 1 && !multi) {                               // first frame
        total = (uint16_t)(((pci & 0x0F) << 8) | f.data[2]);
        if (total < 7 || f.dlc < 8) continue;
        if (!matches(&f.data[3], 5, req, len)) continue;
        for (uint8_t i = 3; i < 8; i++) { buf[got++] = f.data[i]; seen++; }
        multi = true;
        CanFrame fc;
        memset(&fc, 0, sizeof(fc));
        fc.id = ID_TESTER; fc.dlc = 8;
        fc.data[0] = target; fc.data[1] = 0x30;                // flow control: send everything, no delay
        if (!transmit(fc)) return Result::SEND_FAILED;
        start = port_.nowMs(); window = cfg_.responseTimeoutMs;
        continue;
      }
      if (type == 2 && multi) {                                // consecutive frame
        for (uint8_t i = 2; i < f.dlc && seen < total; i++) {
          if (got < sizeof(buf)) buf[got++] = f.data[i];
          seen++;
        }
        if (seen >= total) {
          copyOut(buf, got, resp, respCap, respLen);
          return Result::OK;
        }
        start = port_.nowMs();
        continue;
      }
    }
  }

  // Engine speed over legislated OBD-II (mode 01, PID 0C).
  Result engineRpm(uint16_t& rpm) {
    CanFrame tx;
    memset(&tx, 0, sizeof(tx));
    tx.id = ID_OBD_FUNC; tx.dlc = 8;
    tx.data[0] = 0x02; tx.data[1] = 0x01; tx.data[2] = 0x0C;
    if (!transmit(tx)) return Result::SEND_FAILED;
    uint32_t start = port_.nowMs();
    for (;;) {
      uint32_t elapsed = port_.nowMs() - start;
      if (elapsed >= cfg_.responseTimeoutMs) return Result::TIMEOUT;
      CanFrame f;
      if (!port_.receive(f, cfg_.responseTimeoutMs - elapsed)) return Result::TIMEOUT;
      if (isTesterRequest(f)) return Result::FOREIGN;
      if (f.id < 0x7E8 || f.id > 0x7EF || f.dlc < 5) continue;
      if (f.data[0] < 4 || f.data[1] != 0x41 || f.data[2] != 0x0C) continue;
      rpm = (uint16_t)(((uint16_t)f.data[3] << 8 | f.data[4]) / 4);
      return Result::OK;
    }
  }

  Result sendOpen() {
    if (cfg_.protocol == Protocol::MHD_2F02) {
      const uint8_t r[] = {0x2F, 0x02, 0x01};
      return request(cfg_.dmeAddr, r, sizeof(r));
    }
    const uint8_t r[] = {0x2F, 0x60, 0xFD, 0x03, (uint8_t)(cfg_.openRaw >> 8), (uint8_t)(cfg_.openRaw & 0xFF)};
    return request(cfg_.dmeAddr, r, sizeof(r));
  }

  Result sendRelease() {
    if (cfg_.protocol == Protocol::MHD_2F02) {
      const uint8_t r[] = {0x2F, 0x02, 0x00};
      return request(cfg_.dmeAddr, r, sizeof(r));
    }
    const uint8_t r[] = {0x2F, 0x60, 0xFD, 0x00};
    return request(cfg_.dmeAddr, r, sizeof(r));
  }

  // 22 <did>: read-only, used on the bench to check the link before anything is actuated.
  Result readDid(uint16_t did, uint8_t* resp, uint8_t respCap, uint8_t* respLen) {
    const uint8_t r[] = {0x22, (uint8_t)(did >> 8), (uint8_t)(did & 0xFF)};
    return request(cfg_.dmeAddr, r, sizeof(r), resp, respCap, respLen);
  }

 private:
  static void buildSingle(CanFrame& f, uint8_t target, const uint8_t* req, uint8_t len) {
    memset(&f, 0, sizeof(f));                                  // padded with 0x00 to 8 bytes
    f.id = ID_TESTER; f.dlc = 8;
    f.data[0] = target; f.data[1] = len;
    memcpy(&f.data[2], req, len);
  }
  // Positive reply = service id + 0x40, then an echo of the request: DID for 22, DID + control
  // parameter for 2F (so the reply to "open" is not taken for the reply to "hand back").
  static bool matches(const uint8_t* p, uint8_t n, const uint8_t* req, uint8_t len) {
    if (p[0] != (uint8_t)(req[0] + 0x40)) return false;
    uint8_t echo = (req[0] == 0x2F) ? 3 : (req[0] == 0x22) ? 2 : 0;
    if (echo > len - 1) echo = (uint8_t)(len - 1);
    if (echo > n - 1) return false;
    return memcmp(p + 1, req + 1, echo) == 0;
  }
  static void copyOut(const uint8_t* p, uint8_t n, uint8_t* resp, uint8_t cap, uint8_t* respLen) {
    uint8_t c = n < cap ? n : cap;
    if (resp && c) memcpy(resp, p, c);
    if (respLen) *respLen = c;
  }
  bool transmit(const CanFrame& f) {
    if (!port_.send(f)) return false;
    framesSent_++;
    return true;
  }

  CanPort&      port_;
  const Config& cfg_;
  uint8_t       lastNrc_ = 0;
  uint32_t      framesSent_ = 0;
};

// ---------------------------------------------------------------------------------------------
// FlapController: OEM <-> OPEN on a button press, and every rule about staying quiet.
//
//   OEM      nothing is sent. The sketch may sleep.
//   OPEN     engine running: "open" is re-sent every resendMs.
//   PAUSED   engine stopped (auto start/stop or ignition off): nothing is sent to the DME, the
//            engine speed is still asked for; after engineOffGraceMs -> OEM.
//   LOCKOUT  another tester was seen (coding, flashing, workshop): nothing is sent at all until the
//            bus has been free of it for testerLockoutMs.
// ---------------------------------------------------------------------------------------------
enum class State : uint8_t { OEM, OPEN, PAUSED, LOCKOUT };

enum class Event : uint8_t {
  NONE,
  OPENED,               // DME accepted "open"
  RELEASED,             // handed back on a button press
  REFUSED_ENGINE_OFF,   // press with the engine not running
  REFUSED_NO_REPLY,     // press, the car did not answer (asleep, not connected)
  REFUSED_NEGATIVE,     // press, the DME said no (see lastNrc)
  REFUSED_LOCKOUT,      // press during a lockout
  TESTER_DETECTED,      // another tester on the bus: went silent
  LOCKOUT_ENDED,
  ENGINE_STOPPED,       // OPEN -> PAUSED
  RESUMED,              // PAUSED -> OPEN
  ENGINE_OFF_TIMEOUT,   // PAUSED -> OEM
  DROPPED               // the car stopped answering, or the DME started refusing -> OEM
};

class FlapController {
 public:
  FlapController(CanPort& port, const Config& cfg) : port_(port), cfg_(cfg), diag_(port, cfg) {}

  State state() const { return state_; }
  Diag& diag() { return diag_; }
  bool  idle() const { return state_ == State::OEM; }
  bool  holding() const { return state_ == State::OPEN; }

  Event buttonPressed() {
    switch (state_) {
      case State::LOCKOUT: return Event::REFUSED_LOCKOUT;
      case State::OEM:     return tryOpen();
      default:             return release();
    }
  }

  // Call often. Does the periodic work when it is due and watches the bus for other testers.
  Event poll() {
    if (state_ == State::OEM) return Event::NONE;

    CanFrame f;
    while (port_.receive(f, 0)) {
      if (isTesterRequest(f)) {
        bool was = state_ == State::LOCKOUT;
        enterLockout();
        if (!was) return Event::TESTER_DETECTED;
      }
    }
    uint32_t now = port_.nowMs();

    if (state_ == State::LOCKOUT) {
      if (now - lastForeignMs_ >= cfg_.testerLockoutMs) { state_ = State::OEM; return Event::LOCKOUT_ENDED; }
      return Event::NONE;
    }
    if (now - lastCycleMs_ < cfg_.resendMs) return Event::NONE;
    lastCycleMs_ = now;

    uint16_t rpm = 0;
    Result r = diag_.engineRpm(rpm);
    if (r == Result::FOREIGN) { enterLockout(); return Event::TESTER_DETECTED; }
    if (r != Result::OK) return fail();

    bool running = rpm >= cfg_.rpmRunning;
    if (state_ == State::OPEN) {
      if (!running) { failures_ = 0; state_ = State::PAUSED; pausedSinceMs_ = now; return Event::ENGINE_STOPPED; }
      r = diag_.sendOpen();
      if (r == Result::FOREIGN) { enterLockout(); return Event::TESTER_DETECTED; }
      if (r != Result::OK) return fail();
      failures_ = 0;
      return Event::NONE;
    }
    // PAUSED
    failures_ = 0;
    if (running) {
      r = diag_.sendOpen();
      if (r == Result::FOREIGN) { enterLockout(); return Event::TESTER_DETECTED; }
      if (r != Result::OK) return fail();
      state_ = State::OPEN;
      return Event::RESUMED;
    }
    if (now - pausedSinceMs_ >= cfg_.engineOffGraceMs) { state_ = State::OEM; return Event::ENGINE_OFF_TIMEOUT; }
    return Event::NONE;
  }

 private:
  Event tryOpen() {
    // 1. the bus must be free of any other diagnostic conversation
    uint32_t start = port_.nowMs();
    for (;;) {
      uint32_t elapsed = port_.nowMs() - start;
      if (elapsed >= cfg_.listenBeforeTalkMs) break;
      CanFrame f;
      if (!port_.receive(f, cfg_.listenBeforeTalkMs - elapsed)) break;
      if (isDiagTraffic(f)) { enterLockout(); return Event::TESTER_DETECTED; }
    }
    // 2. only with the engine running: nothing is held, and the bus is not kept awake, on a parked car
    uint16_t rpm = 0;
    Result r = Result::TIMEOUT;
    for (uint8_t i = 0; i < 2 && r != Result::OK; i++) {
      r = diag_.engineRpm(rpm);
      if (r == Result::FOREIGN) { enterLockout(); return Event::TESTER_DETECTED; }
    }
    if (r != Result::OK) return Event::REFUSED_NO_REPLY;
    if (rpm < cfg_.rpmRunning) return Event::REFUSED_ENGINE_OFF;
    // 3. the command
    r = Result::TIMEOUT;
    for (uint8_t i = 0; i < 2 && r != Result::OK && r != Result::NEGATIVE; i++) {
      r = diag_.sendOpen();
      if (r == Result::FOREIGN) { enterLockout(); return Event::TESTER_DETECTED; }
    }
    if (r == Result::NEGATIVE) return Event::REFUSED_NEGATIVE;
    if (r != Result::OK) return Event::REFUSED_NO_REPLY;
    state_ = State::OPEN;
    failures_ = 0;
    lastCycleMs_ = port_.nowMs();
    return Event::OPENED;
  }

  Event release() {
    Result r = Result::TIMEOUT;
    for (uint8_t i = 0; i < 2 && r != Result::OK && r != Result::NEGATIVE; i++) {
      r = diag_.sendRelease();
      if (r == Result::FOREIGN) { enterLockout(); return Event::TESTER_DETECTED; }
    }
    state_ = State::OEM;                 // unanswered or not: nothing more is sent, the DME times out
    return Event::RELEASED;
  }

  Event fail() {
    if (++failures_ < cfg_.maxFailures) return Event::NONE;
    failures_ = 0;
    state_ = State::OEM;
    return Event::DROPPED;
  }

  void enterLockout() {
    state_ = State::LOCKOUT;
    lastForeignMs_ = port_.nowMs();
  }

  CanPort&      port_;
  const Config& cfg_;
  Diag          diag_;
  State         state_ = State::OEM;
  uint8_t       failures_ = 0;
  uint32_t      lastCycleMs_ = 0;
  uint32_t      pausedSinceMs_ = 0;
  uint32_t      lastForeignMs_ = 0;
};

}  // namespace flap
