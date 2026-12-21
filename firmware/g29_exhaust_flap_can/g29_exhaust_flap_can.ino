/*
  BMW Z4 G29 M40i - exhaust flap controller over the diagnostic bus (board v4, CAN/UDS)

  A wired push button asks the engine computer (DME) to open the flap, with the DME's own
  diagnostic job. Nothing is connected to the actuator: no relay, no PWM, no cut wire.

    press            OEM  -> OPEN   (only with the engine running)
    press again      OPEN -> OEM    (the flap is handed back to the DME)

  Fail-safe: the DME drops a tester's command by itself after about 20 s. If this board loses
  power, crashes or is unplugged, the car is back in control within that time.

  The board is silent unless OPEN is being held:
    - in OEM it sleeps (deep sleep, transceiver in standby) and wakes on the button;
    - it never transmits at power-up;
    - it stops when the engine stays off, when the car stops answering, or when another tester
      (coding app, flashing tool, workshop) is seen on the bus.
  The rules are in flap_core.h and tested in test/host_test.cpp.

  !!! NOT YET TRIED ON A CAR. Do the bench sequence in docs/can-uds.md first (BENCH_MODE). !!!

  Board: XIAO_ESP32C3. No library to install (TWAI is in the core). Compiled against Arduino-ESP32
  2.0.9; core 3.x is expected to work (same TWAI and sleep calls) but was not compiled.
  "USB CDC On Boot: Enabled" for the serial console in BENCH_MODE.
*/

#include <Arduino.h>
#include <WiFi.h>
#include "driver/twai.h"
#include "esp_sleep.h"
#include "flap_core.h"

// ===================== Pins (Seeed XIAO ESP32-C3; strapping pins 2/8/9 not used) =====================
constexpr int PIN_VSENSE  = 3;    // D1  <- +12 V through 1M / 100k
constexpr int PIN_BTN     = 4;    // D2  <- push button to GND (10k pull-up on the board). Wakes the board.
constexpr int PIN_CAN_RX  = 5;    // D3  <- SN65HVD230 R
constexpr int PIN_CAN_TX  = 6;    // D4  -> SN65HVD230 D
constexpr int PIN_CAN_STB = 7;    // D5  -> SN65HVD230 Rs: HIGH = standby (10k pull-up on the board), LOW = on
constexpr int PIN_LED     = 10;   // D10 -> button indicator LED (through Q1). HIGH = lit

// ===================== Configuration =====================
// BENCH_MODE true: never sleeps, logs on USB serial, console commands (see printHelp). For the
// first tests on the car with a laptop. It draws about 25 mA all the time: back to false before
// the board is left in the car.
constexpr bool BENCH_MODE = false;

// Which command the DME understands:
//   flap::Protocol::BMW_60FD  BMW's own job (2F 60FD), stock or tuned DME
//   flap::Protocol::MHD_2F02  the MHD tune's own command (2F 02 nn)
constexpr flap::Protocol FLAP_PROTOCOL = flap::Protocol::BMW_60FD;

constexpr uint32_t VBAT_MIN_MV      = 11300;  // below this at the board, a press is refused (0 = no check)
constexpr float    VSENSE_RATIO     = 11.0f;  // (1M + 100k) / 100k
constexpr uint32_t IDLE_BEFORE_SLEEP_MS = 3000;
constexpr uint32_t POWER_UP_AWAKE_MS = 15000;  // after power-up only: time to start an upload over USB
constexpr uint32_t BTN_DEBOUNCE_MS  = 30;
constexpr uint32_t BTN_STUCK_MS     = 10000;  // held this long: treated as stuck, see goToSleep()

// ===================== CAN port (ESP32 TWAI) =====================
class TwaiPort : public flap::CanPort {
 public:
  bool begin(bool listenOnly = false) {
    if (running_ && listenOnly == listenOnly_) return true;
    end();
    twai_general_config_t g = TWAI_GENERAL_CONFIG_DEFAULT((gpio_num_t)PIN_CAN_TX, (gpio_num_t)PIN_CAN_RX,
                                                          listenOnly ? TWAI_MODE_LISTEN_ONLY : TWAI_MODE_NORMAL);
    g.rx_queue_len = 32;
    g.tx_queue_len = 4;
    twai_timing_config_t t = TWAI_TIMING_CONFIG_500KBITS();
    twai_filter_config_t f = TWAI_FILTER_CONFIG_ACCEPT_ALL();
    if (twai_driver_install(&g, &t, &f) != ESP_OK) return false;
    if (twai_start() != ESP_OK) { twai_driver_uninstall(); return false; }
    digitalWrite(PIN_CAN_STB, LOW);          // transceiver on
    running_ = true;
    listenOnly_ = listenOnly;
    return true;
  }

  void end() {
    digitalWrite(PIN_CAN_STB, HIGH);         // transceiver in standby: the driver is off the bus
    if (!running_) return;
    twai_stop();
    twai_driver_uninstall();
    running_ = false;
  }

  bool running() const { return running_; }

  bool send(const flap::CanFrame& f) override {
    if (!running_ || listenOnly_) return false;
    twai_status_info_t st;
    if (twai_get_status_info(&st) == ESP_OK && st.state != TWAI_STATE_RUNNING) {
      bool lo = listenOnly_;                 // bus-off or stopped: restart the controller, report the failure
      end();
      begin(lo);
      return false;
    }
    twai_message_t m = {};
    m.identifier = f.id;
    m.data_length_code = f.dlc;
    memcpy(m.data, f.data, f.dlc);
    return twai_transmit(&m, pdMS_TO_TICKS(20)) == ESP_OK;
  }

  bool receive(flap::CanFrame& f, uint32_t timeoutMs) override {
    if (!running_) { if (timeoutMs) delay(timeoutMs); return false; }
    uint32_t start = millis();
    for (;;) {
      uint32_t elapsed = millis() - start;
      uint32_t left = elapsed >= timeoutMs ? 0 : timeoutMs - elapsed;
      twai_message_t m;
      if (twai_receive(&m, pdMS_TO_TICKS(left)) != ESP_OK) return false;
      if (m.extd || m.rtr) continue;         // only 11-bit data frames matter here
      f.id = m.identifier;
      f.dlc = m.data_length_code > 8 ? 8 : m.data_length_code;
      memset(f.data, 0, sizeof(f.data));
      memcpy(f.data, m.data, f.dlc);
      return true;
    }
  }

  uint32_t nowMs() override { return millis(); }

 private:
  bool running_ = false;
  bool listenOnly_ = false;
};

// ===================== State =====================
flap::Config         cfg;
TwaiPort             can;
flap::FlapController controller(can, cfg);

RTC_DATA_ATTR bool wokeForRelease = false;   // last sleep was armed on "button released" (stuck button)

bool     btnStable = false;                  // debounced: true = pressed
bool     btnRaw = false;
uint32_t btnChangedAt = 0;
uint32_t btnPressedAt = 0;
bool     pressPending = false;
uint32_t idleSince = 0;
uint32_t noSleepBefore = 0;

#define LOG(...) do { if (BENCH_MODE) Serial.printf(__VA_ARGS__); } while (0)

// ===================== LED =====================
void ledSet(bool on) { digitalWrite(PIN_LED, on ? HIGH : LOW); }

void ledBlink(uint8_t times, uint16_t ms) {
  for (uint8_t i = 0; i < times; i++) {
    ledSet(true);  delay(ms);
    ledSet(false); delay(ms);
  }
}

// lit while the DME holds the flap open, slow blink while waiting for the engine, off otherwise
void ledUpdate() {
  switch (controller.state()) {
    case flap::State::OPEN:   ledSet(true); break;
    case flap::State::PAUSED: ledSet((millis() / 500) % 2 == 0); break;
    default:                  ledSet(false); break;
  }
}

// ===================== Supply voltage =====================
uint32_t supplyMilliVolts() {
  uint32_t sum = 0;
  for (int i = 0; i < 8; i++) sum += analogReadMilliVolts(PIN_VSENSE);
  return (uint32_t)((sum / 8.0f) * VSENSE_RATIO);
}

// ===================== Events =====================
const char* eventName(flap::Event e) {
  switch (e) {
    case flap::Event::OPENED:             return "open: accepted by the DME";
    case flap::Event::RELEASED:           return "handed back to the DME";
    case flap::Event::REFUSED_ENGINE_OFF: return "refused: engine not running";
    case flap::Event::REFUSED_NO_REPLY:   return "refused: no answer from the car";
    case flap::Event::REFUSED_NEGATIVE:   return "refused: the DME said no";
    case flap::Event::REFUSED_LOCKOUT:    return "refused: another tester was on the bus";
    case flap::Event::TESTER_DETECTED:    return "another tester on the bus: silent";
    case flap::Event::LOCKOUT_ENDED:      return "bus free again";
    case flap::Event::ENGINE_STOPPED:     return "engine stopped: waiting";
    case flap::Event::RESUMED:            return "engine back: open again";
    case flap::Event::ENGINE_OFF_TIMEOUT: return "engine stayed off: back to OEM";
    case flap::Event::DROPPED:            return "car stopped answering: back to OEM";
    default:                              return "";
  }
}

void handleEvent(flap::Event e) {
  if (e == flap::Event::NONE) return;
  LOG("[flap] %s", eventName(e));
  if (e == flap::Event::REFUSED_NEGATIVE) LOG(" (NRC 0x%02X)", controller.diag().lastNrc());
  LOG("\n");
  switch (e) {
    case flap::Event::REFUSED_ENGINE_OFF:
    case flap::Event::REFUSED_NO_REPLY:
    case flap::Event::REFUSED_NEGATIVE:
    case flap::Event::REFUSED_LOCKOUT:
    case flap::Event::TESTER_DETECTED:
    case flap::Event::DROPPED:
      ledBlink(3, 120);                      // three quick blinks = not done / given up
      break;
    default:
      break;
  }
}

void onPress() {
  if (controller.idle()) {
    if (VBAT_MIN_MV && supplyMilliVolts() < VBAT_MIN_MV) {
      LOG("[flap] refused: supply %lu mV\n", (unsigned long)supplyMilliVolts());
      ledBlink(3, 120);
      return;
    }
    if (!can.begin()) {
      LOG("[can] driver did not start\n");
      ledBlink(3, 120);
      return;
    }
  }
  handleEvent(controller.buttonPressed());
}

// ===================== Button =====================
void buttonUpdate() {
  bool raw = digitalRead(PIN_BTN) == LOW;
  uint32_t now = millis();
  if (raw != btnRaw) { btnRaw = raw; btnChangedAt = now; }
  if (raw != btnStable && now - btnChangedAt >= BTN_DEBOUNCE_MS) {
    btnStable = raw;
    idleSince = now;                         // no sleep while the contact is still settling
    if (btnStable) { pressPending = true; btnPressedAt = now; }
  }
}

// ===================== Sleep =====================
void goToSleep() {
  can.end();
  ledSet(false);
  // A button that is still held (stuck, or a latching switch) would wake the board at once, and
  // every wake asks the car a question. Then sleep until it is released instead, and do nothing
  // on that wake.
  bool held = digitalRead(PIN_BTN) == LOW;
  wokeForRelease = held;
  LOG("[sleep] until the button is %s\n", held ? "released" : "pressed");
  if (BENCH_MODE) Serial.flush();
  esp_deep_sleep_enable_gpio_wakeup(1ULL << PIN_BTN, held ? ESP_GPIO_WAKEUP_GPIO_HIGH : ESP_GPIO_WAKEUP_GPIO_LOW);
  esp_deep_sleep_start();
}

// ===================== Bench console =====================
void printHelp() {
  Serial.println();
  Serial.println("G29 exhaust flap controller v4 (CAN/UDS) - bench console");
  Serial.println("  l  listen only: print every frame on the bus, transmit nothing");
  Serial.println("  n  normal mode (can transmit)");
  Serial.println("  p  engine speed (OBD 01 0C)");
  Serial.println("  r  read flap state from the DME (22 62FD commanded %, 22 64FD position). Read only.");
  Serial.println("  o  send 'open' once            x  send 'hand back' once");
  Serial.println("  b  same as a button press      v  supply voltage      s  state");
}

void printFrame(const flap::CanFrame& f) {
  Serial.printf("%8lu  %03lX  [%u] ", (unsigned long)millis(), (unsigned long)f.id, f.dlc);
  for (uint8_t i = 0; i < f.dlc; i++) Serial.printf(" %02X", f.data[i]);
  Serial.println();
}

const char* resultName(flap::Result r) {
  switch (r) {
    case flap::Result::OK:          return "OK";
    case flap::Result::NEGATIVE:    return "refused";
    case flap::Result::TIMEOUT:     return "no answer";
    case flap::Result::SEND_FAILED: return "not sent";
    case flap::Result::FOREIGN:     return "another tester on the bus";
  }
  return "?";
}

void reportResult(const char* what, flap::Result r) {
  Serial.printf("[bench] %s: %s", what, resultName(r));
  if (r == flap::Result::NEGATIVE) Serial.printf(" (NRC 0x%02X)", controller.diag().lastNrc());
  Serial.println();
}

bool sniffing = false;

void consoleUpdate() {
  if (sniffing) {
    flap::CanFrame f;
    while (can.receive(f, 0)) printFrame(f);
  }
  if (!Serial.available()) return;
  int ch = Serial.read();
  flap::Diag& d = controller.diag();
  uint8_t buf[16]; uint8_t n = 0; uint16_t rpm = 0;
  switch (ch) {
    case 'l':
      sniffing = can.begin(true);
      Serial.println(sniffing ? "[bench] listen only" : "[can] driver did not start");
      break;
    case 'n':
      sniffing = false;
      Serial.println(can.begin(false) ? "[bench] normal mode" : "[can] driver did not start");
      break;
    case 'p': {
      if (sniffing || !can.begin()) break;
      flap::Result r = d.engineRpm(rpm);
      reportResult("engine speed", r);
      if (r == flap::Result::OK) Serial.printf("        %u rpm\n", rpm);
      break;
    }
    case 'r':
      if (sniffing || !can.begin()) break;
      for (uint16_t did : {(uint16_t)0x62FD, (uint16_t)0x64FD}) {
        flap::Result r = d.readDid(did, buf, sizeof(buf), &n);
        Serial.printf("[bench] 22 %04X: %s", did, resultName(r));
        if (r == flap::Result::NEGATIVE) Serial.printf(" (NRC 0x%02X)", d.lastNrc());
        if (r == flap::Result::OK) for (uint8_t i = 0; i < n; i++) Serial.printf(" %02X", buf[i]);
        Serial.println();
      }
      break;
    case 'o': if (!sniffing && can.begin()) reportResult("open", d.sendOpen()); break;
    case 'x': if (!sniffing && can.begin()) reportResult("hand back", d.sendRelease()); break;
    case 'b': if (!sniffing) pressPending = true; break;
    case 'v': Serial.printf("[bench] supply %lu mV at the board\n", (unsigned long)supplyMilliVolts()); break;
    case 's': Serial.printf("[bench] state %u, frames sent %lu\n", (unsigned)controller.state(),
                            (unsigned long)d.framesSent()); break;
    case '?': case 'h': printHelp(); break;
    default: break;
  }
}

// ===================== Setup / loop =====================
void setup() {
  pinMode(PIN_CAN_STB, OUTPUT);
  digitalWrite(PIN_CAN_STB, HIGH);           // transceiver in standby before anything else
  pinMode(PIN_LED, OUTPUT);
  ledSet(false);
  pinMode(PIN_BTN, INPUT_PULLUP);
  WiFi.mode(WIFI_OFF);

  cfg.protocol = FLAP_PROTOCOL;

  if (BENCH_MODE) {
    Serial.begin(115200);
    delay(300);
    printHelp();
  }

  // Woken by the button: that press is the request, even if it was a short tap that is over by
  // now. Power-up, or a wake because a stuck button was released: nothing is sent.
  bool byButton = esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_GPIO;
  btnRaw = btnStable = digitalRead(PIN_BTN) == LOW;
  if (byButton && !wokeForRelease) pressPending = true;
  if (!byButton) noSleepBefore = POWER_UP_AWAKE_MS;
  wokeForRelease = false;
  btnChangedAt = btnPressedAt = idleSince = millis();
}

void loop() {
  buttonUpdate();
  if (BENCH_MODE) consoleUpdate();

  if (pressPending) {
    pressPending = false;
    onPress();
    idleSince = millis();
  }

  if (!sniffing) handleEvent(controller.poll());
  ledUpdate();

  if (!controller.idle()) {
    idleSince = millis();
  } else if (!BENCH_MODE) {
    bool stuck = btnStable && millis() - btnPressedAt >= BTN_STUCK_MS;
    if ((!btnStable || stuck) && millis() >= noSleepBefore && millis() - idleSince >= IDLE_BEFORE_SLEEP_MS) goToSleep();
  } else if (!sniffing && can.running() && millis() - idleSince >= IDLE_BEFORE_SLEEP_MS) {
    can.end();                               // bench: no sleep, but off the bus when idle, as in the car
  }
  delay(5);
}
