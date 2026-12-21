// Host test for flap_core.h: the controller against a simulated car, on a virtual clock.
//   g++ -std=c++17 -Wall -Wextra -o /tmp/flap_test host_test.cpp && /tmp/flap_test
// The simulated DME follows what is documented for the real one: it answers 2F 60FD on 0x612,
// and it drops a tester's override 20 s after the last command.

#include <cstdio>
#include <cstdlib>
#include <vector>
#include "../flap_core.h"

using namespace flap;

struct SimCar : CanPort {
  struct Timed { uint32_t at; CanFrame f; };

  uint32_t now = 1000;
  std::vector<Timed> inbox;     // frames on their way to the controller
  std::vector<Timed> sent;      // everything the controller transmitted

  // the car
  bool     gatewayAwake = true; // false: nothing answers (car asleep or not connected)
  bool     dmeAnswersFlap = true;
  uint16_t rpm = 800;
  bool     negative = false;
  uint8_t  nrc = 0x22;
  bool     pendingFirst = false;
  bool     mhd = false;         // DME flashed with MHD: answers 2F 02 nn, refuses nothing else here
  uint32_t replyDelay = 12;
  bool     flapForced = false;
  uint32_t lastFlapCmd = 0;

  bool flapOpen() const { return flapForced && now - lastFlapCmd < 20000; }

  void inject(uint32_t at, uint32_t id, std::initializer_list<uint8_t> d) {
    Timed t{}; t.at = at; t.f.id = id; t.f.dlc = 8;
    uint8_t i = 0; for (uint8_t b : d) t.f.data[i++] = b;
    inbox.push_back(t);
  }

  bool send(const CanFrame& f) override {
    sent.push_back({now, f});
    if (!gatewayAwake) return true;                    // queued, never answered
    uint32_t at = now + replyDelay;
    if (f.id == ID_OBD_FUNC && f.data[1] == 0x01 && f.data[2] == 0x0C) {
      uint16_t raw = (uint16_t)(rpm * 4);
      inject(at, 0x7E8, {0x04, 0x41, 0x0C, (uint8_t)(raw >> 8), (uint8_t)raw});
    } else if (f.id == ID_TESTER && f.data[0] == 0x12 && f.data[2] == 0x2F) {
      if (!dmeAnswersFlap) return true;
      if (negative) { inject(at, 0x612, {0xF1, 0x03, 0x7F, 0x2F, nrc}); return true; }
      if (pendingFirst) { inject(at, 0x612, {0xF1, 0x03, 0x7F, 0x2F, 0x78}); at += 900; }
      uint8_t len = f.data[1];
      bool isMhd = len == 3 && f.data[3] == 0x02;
      if (isMhd != mhd) { inject(at, 0x612, {0xF1, 0x03, 0x7F, 0x2F, 0x31}); return true; }
      if (isMhd) {
        flapForced = f.data[4] == 0x01; lastFlapCmd = now;
        inject(at, 0x612, {0xF1, 0x03, 0x6F, 0x02, f.data[4]});
      } else if (f.data[5] == 0x03) {
        flapForced = true; lastFlapCmd = now;
        inject(at, 0x612, {0xF1, 0x06, 0x6F, 0x60, 0xFD, 0x03, f.data[6], f.data[7]});
      } else {
        flapForced = false;
        inject(at, 0x612, {0xF1, 0x04, 0x6F, 0x60, 0xFD, 0x00});
      }
    } else if (f.id == ID_TESTER && f.data[0] == 0x12 && f.data[2] == 0x22) {
      // 22 F190 (VIN): a 20-byte reply, to exercise first frame / flow control / consecutive frames
      if (f.data[3] == 0xF1 && f.data[4] == 0x90) {
        inject(at, 0x612, {0xF1, 0x10, 0x14, 0x62, 0xF1, 0x90, 'W', 'B'});
        multiPending = true;
      } else {
        inject(at, 0x612, {0xF1, 0x05, 0x62, f.data[3], f.data[4], 0x03, 0xE8});
      }
    } else if (f.id == ID_TESTER && f.data[0] == 0x12 && f.data[1] == 0x30 && multiPending) {
      multiPending = false;
      inject(at, 0x612, {0xF1, 0x21, 'A', '1', '2', '3', '4', '5'});
      inject(at + 2, 0x612, {0xF1, 0x22, '6', '7', '8', '9', 'A', 'B'});
      inject(at + 4, 0x612, {0xF1, 0x23, 'C', 'D', 'E', 0, 0, 0});
    }
    return true;
  }

  bool receive(CanFrame& f, uint32_t timeoutMs) override {
    int best = -1;
    for (size_t i = 0; i < inbox.size(); i++)
      if (inbox[i].at <= now + timeoutMs && (best < 0 || inbox[i].at < inbox[(size_t)best].at)) best = (int)i;
    if (best < 0) { now += timeoutMs; return false; }
    if (inbox[(size_t)best].at > now) now = inbox[(size_t)best].at;
    f = inbox[(size_t)best].f;
    inbox.erase(inbox.begin() + best);
    return true;
  }
  uint32_t nowMs() override { return now; }

  bool multiPending = false;

  size_t sentSince(uint32_t t) const { size_t n = 0; for (auto& s : sent) if (s.at >= t) n++; return n; }
  size_t flapCmdsSince(uint32_t t) const {
    size_t n = 0; for (auto& s : sent) if (s.at >= t && s.f.id == ID_TESTER && s.f.data[2] == 0x2F) n++; return n;
  }
};

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { printf("    FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)

static bool frameIs(const CanFrame& f, uint32_t id, std::initializer_list<uint8_t> d) {
  if (f.id != id || f.dlc != 8) return false;
  uint8_t i = 0; for (uint8_t b : d) if (f.data[i++] != b) return false;
  for (; i < 8; i++) if (f.data[i] != 0) return false;
  return true;
}

// advance the virtual clock, polling as the sketch's loop() does; returns the last non-NONE event
static Event run(SimCar& car, FlapController& c, uint32_t ms, bool checkOpen = false) {
  Event last = Event::NONE;
  uint32_t end = car.now + ms;
  while (car.now < end) {
    car.now += 10;
    Event e = c.poll();
    if (e != Event::NONE) last = e;
    if (checkOpen && c.state() == State::OPEN) CHECK(car.flapOpen());
  }
  return last;
}

int main() {
  Config cfg;

  printf("1. open, hold 10 minutes, hand back\n");
  {
    SimCar car; FlapController c(car, cfg);
    CHECK(c.buttonPressed() == Event::OPENED);
    CHECK(c.state() == State::OPEN && car.flapOpen());
    // exact bytes: rpm request, then the flap command
    CHECK(frameIs(car.sent[0].f, 0x7DF, {0x02, 0x01, 0x0C}));
    CHECK(frameIs(car.sent[1].f, 0x6F1, {0x12, 0x06, 0x2F, 0x60, 0xFD, 0x03, 0x03, 0xE8}));
    CHECK(car.sent[0].at >= 1000 + cfg.listenBeforeTalkMs);      // listened before talking
    run(car, c, 600000, true);                                    // the flap never falls back
    CHECK(c.state() == State::OPEN);
    size_t n = car.flapCmdsSince(0);
    CHECK(n >= 115 && n <= 125);                                  // one "open" per 5 s
    uint32_t t = car.now;
    CHECK(c.buttonPressed() == Event::RELEASED);
    CHECK(frameIs(car.sent.back().f, 0x6F1, {0x12, 0x04, 0x2F, 0x60, 0xFD, 0x00}));
    CHECK(c.state() == State::OEM && !car.flapOpen());
    run(car, c, 120000);
    CHECK(car.sentSince(t + 1000) == 0);                          // OEM: the bus is left alone
  }

  printf("2. press with the car asleep: two questions, then silence\n");
  {
    SimCar car; car.gatewayAwake = false; FlapController c(car, cfg);
    CHECK(c.buttonPressed() == Event::REFUSED_NO_REPLY);
    CHECK(c.state() == State::OEM);
    CHECK(car.sent.size() == 2 && car.flapCmdsSince(0) == 0);
    run(car, c, 60000);
    CHECK(car.sent.size() == 2);
  }

  printf("3. press with the engine off: refused, no flap command\n");
  {
    SimCar car; car.rpm = 0; FlapController c(car, cfg);
    CHECK(c.buttonPressed() == Event::REFUSED_ENGINE_OFF);
    CHECK(car.flapCmdsSince(0) == 0 && c.state() == State::OEM);
  }

  printf("4. auto start/stop: paused, resumed when the engine is back\n");
  {
    SimCar car; FlapController c(car, cfg);
    CHECK(c.buttonPressed() == Event::OPENED);
    run(car, c, 30000, true);
    car.rpm = 0;
    CHECK(run(car, c, 6000) == Event::ENGINE_STOPPED);
    uint32_t t = car.now;
    run(car, c, 40000);
    CHECK(c.state() == State::PAUSED && car.flapCmdsSince(t) == 0);
    car.rpm = 750;
    CHECK(run(car, c, 6000) == Event::RESUMED);
    CHECK(c.state() == State::OPEN && car.flapOpen());
  }

  printf("5. ignition off, DME still answering rpm 0: back to OEM after the grace time, then silence\n");
  {
    SimCar car; FlapController c(car, cfg);
    CHECK(c.buttonPressed() == Event::OPENED);
    run(car, c, 20000);
    car.rpm = 0;
    Event e = run(car, c, cfg.engineOffGraceMs + 15000);
    CHECK(e == Event::ENGINE_OFF_TIMEOUT && c.state() == State::OEM);
    uint32_t t = car.now;
    run(car, c, 300000);
    CHECK(car.sentSince(t) == 0);                                 // nothing keeps the car awake
  }

  printf("6. ignition off, nothing answers: dropped within 3 cycles, then silence\n");
  {
    SimCar car; FlapController c(car, cfg);
    CHECK(c.buttonPressed() == Event::OPENED);
    run(car, c, 20000);
    car.gatewayAwake = false;
    uint32_t t = car.now;
    CHECK(run(car, c, 20000) == Event::DROPPED);
    CHECK(c.state() == State::OEM);
    CHECK(car.sentSince(t) <= 3);
    t = car.now;
    run(car, c, 300000);
    CHECK(car.sentSince(t) == 0);
  }

  printf("7. another tester appears while holding: silent at once, button refused, lockout ends later\n");
  {
    SimCar car; FlapController c(car, cfg);
    CHECK(c.buttonPressed() == Event::OPENED);
    run(car, c, 12000);
    uint32_t t = car.now + 500;
    for (uint32_t i = 0; i < 30; i++) car.inject(t + i * 1000, 0x6F1, {0x12, 0x02, 0x3E, 0x80});  // 30 s of TesterPresent
    CHECK(run(car, c, 1000) == Event::TESTER_DETECTED);
    CHECK(c.state() == State::LOCKOUT);
    size_t before = car.sent.size();
    CHECK(c.buttonPressed() == Event::REFUSED_LOCKOUT);
    run(car, c, 80000);                                           // 30 s tester + < 60 s lockout
    CHECK(c.state() == State::LOCKOUT && car.sent.size() == before);
    CHECK(run(car, c, 15000) == Event::LOCKOUT_ENDED);
    CHECK(c.state() == State::OEM && car.sent.size() == before);  // not one frame during the lockout
  }

  printf("8. another tester already talking at the press: nothing is transmitted\n");
  {
    SimCar car; FlapController c(car, cfg);
    car.inject(car.now + 100, 0x612, {0xF1, 0x03, 0x7F, 0x34, 0x78});   // a DME reply to somebody else
    CHECK(c.buttonPressed() == Event::TESTER_DETECTED);
    CHECK(car.sent.empty() && c.state() == State::LOCKOUT);
  }

  printf("9. DME refuses / answers 'pending' first\n");
  {
    SimCar car; car.negative = true; FlapController c(car, cfg);
    CHECK(c.buttonPressed() == Event::REFUSED_NEGATIVE);
    CHECK(c.diag().lastNrc() == 0x22 && c.state() == State::OEM);
    CHECK(car.flapCmdsSince(0) == 1);                             // a refusal is not retried
    SimCar car2; car2.pendingFirst = true; FlapController c2(car2, cfg);
    CHECK(c2.buttonPressed() == Event::OPENED);
  }

  printf("10. DME starts refusing while holding: dropped, then silence\n");
  {
    SimCar car; FlapController c(car, cfg);
    CHECK(c.buttonPressed() == Event::OPENED);
    run(car, c, 12000);
    car.negative = true;
    CHECK(run(car, c, 20000) == Event::DROPPED);
    uint32_t t = car.now;
    run(car, c, 60000);
    CHECK(car.sentSince(t) == 0);
  }

  printf("11. MHD protocol\n");
  {
    Config m = cfg; m.protocol = Protocol::MHD_2F02;
    SimCar car; car.mhd = true; FlapController c(car, m);
    CHECK(c.buttonPressed() == Event::OPENED);
    CHECK(frameIs(car.sent[1].f, 0x6F1, {0x12, 0x03, 0x2F, 0x02, 0x01}));
    run(car, c, 60000, true);
    CHECK(c.buttonPressed() == Event::RELEASED);
    CHECK(frameIs(car.sent.back().f, 0x6F1, {0x12, 0x03, 0x2F, 0x02, 0x00}));
    // the BMW job against a DME that only knows the MHD one, and the other way round: refused
    SimCar car2; car2.mhd = true; FlapController c2(car2, cfg);
    CHECK(c2.buttonPressed() == Event::REFUSED_NEGATIVE);
  }

  printf("12. reads: single frame and multi-frame reply\n");
  {
    SimCar car; Diag d(car, cfg);
    uint8_t buf[32]; uint8_t n = 0;
    CHECK(d.readDid(0x62FD, buf, sizeof(buf), &n) == Result::OK);
    CHECK(n == 5 && buf[0] == 0x62 && buf[1] == 0x62 && buf[2] == 0xFD && buf[3] == 0x03 && buf[4] == 0xE8);
    CHECK(d.readDid(0xF190, buf, sizeof(buf), &n) == Result::OK);
    CHECK(n == 20 && buf[3] == 'W' && buf[19] == 'E');
    CHECK(frameIs(car.sent.back().f, 0x6F1, {0x12, 0x30}));       // the flow control frame
    uint16_t rpm = 0;
    car.rpm = 2450;
    CHECK(d.engineRpm(rpm) == Result::OK && rpm == 2450);
  }

  printf("13. clock wrap-around (49.7 days of uptime)\n");
  {
    SimCar car; car.now = 0xFFFFFFFFu - 20000; FlapController c(car, cfg);
    CHECK(c.buttonPressed() == Event::OPENED);
    for (int i = 0; i < 6000; i++) { car.now += 10; c.poll(); if (c.state() == State::OPEN) CHECK(car.flapOpen()); }
    CHECK(c.state() == State::OPEN && car.now < 100000);
  }

  printf(failures ? "\n%d check(s) FAILED\n" : "\nall checks passed\n", failures);
  return failures ? 1 : 0;
}
