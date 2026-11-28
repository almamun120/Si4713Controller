// ============================================================
// IR-Controlled Si4713 FM Transmitter Console (with RDS/RDBS)
// ============================================================
// Ported from the KT0803L version to the Adafruit Si4713 module.
// IR remote mapping, LCD, EEPROM persistence pattern, and the
// line-based serial command protocol are all kept structurally
// the same as before - but the actual settings exposed had to
// change, because the Si4713 doesn't have PGA/RFGAIN/BASS/REGION
// registers the way the KT0803 did. It DOES have RDS, which the
// KT0803 didn't, so that's the major new feature area.
//
// Hardware assumptions (check/adjust before flashing):
//   - Si4713 RESET pin wired to Arduino pin 5 (SI4713_RESET_PIN).
//     The KT0803 never needed a reset pin, so this is new wiring
//     vs the old board. Change the #define if yours differs.
//   - !! IMPORTANT !! The Si4713 is a 3.3V-only part, and multiple
//     users (see CJMCU-4713 build reports / Adafruit forums) report
//     that driving its RST pin directly with a 5V-logic Arduino pin
//     causes unreliable operation and possibly long-term damage to
//     the chip. If your Arduino is a 5V board (Uno/Nano/etc.) and
//     your Si4713 breakout does NOT already level-shift RST itself,
//     add a simple 2-resistor divider between the Arduino pin and
//     RST: Arduino pin --[1k]-- RST --[2k]-- GND. That brings the
//     high level down to ~3.3V instead of 5V.
//   - Si4713 on I2C at the default address 0x63 (CS pin high/
//     floating). If you tied CS low, change SI4710_ADDR1 to
//     SI4710_ADDR0 in fm.begin() below.
//   - IR receiver, LCD, and LCD contrast PWM pin are unchanged
//     from the KT0803 version (pin 2 / pins 7,8,9,10,11,12 / pin 6).
//   - I2C_SDA_PIN / I2C_SCL_PIN below (default A4/A5, the Uno/Nano
//     hardware I2C pins) are used ONLY for the bus-recovery routine
//     that bit-bangs SCL before Wire.begin(). If your board uses
//     different I2C pins (e.g. Leonardo/Micro: D2/D3), update these.
//
// Feature mapping (old mode button -> new mode):
//   BTN_MODE_FREQ     -> MODE_FREQ         (unchanged: FM frequency)
//   BTN_MODE_PGA      -> MODE_POWER        (TX power, 88-120 dBuV)
//   BTN_MODE_RFGAIN   -> MODE_AUDIOLEVEL   (line input level, mV)
//   BTN_MODE_REGION   -> MODE_PREEMPHASIS  (75us USA / 50us Europe)
//   BTN_MODE_STEREO   -> MODE_STEREO       (unchanged: stereo pilot on/off)
//   BTN_MODE_BASS     -> MODE_RDS          (RDS on/off + PI, view only -
//                                            station name/text are set
//                                            over serial, not IR, since
//                                            the remote can't type text)
//   BTN_MODE_STATUS   -> MODE_STATUS       (live readouts: measured dBuV,
//                                            noise, ASQ, audio in level -
//                                            triggers a fresh chip query)
//   BTN_MODE_CONTRAST -> MODE_CONTRAST     (unchanged: LCD contrast)
//
// The Si4713 has no equivalent of KT0803's BASS/PGA audio shaping;
// TX_COMPONENT_ENABLE's PILOT+LMR+RDS bits, TX_PREEMPHASIS, and
// TX_LINE_LEVEL_INPUT_LEVEL are the properties actually exposed
// here. GPIO1/GPIO2 (setGPIO/setGPIOctrl in the Adafruit library,
// e.g. for an on-air LED) are supported by the chip but NOT wired
// up here since they weren't asked for - easy to add later if you
// want a physical "on air" indicator.
//
// Regulatory note: transmit power/antenna choices affect how far
// (and how legally) this radiates - that's on you to get right for
// your jurisdiction, same as it was with the KT0803 build.
//
// ------------------------------------------------------------
// POWER-ON FIX (added): on a raw power cycle (as opposed to a
// USB code upload, where the rail is already stable before your
// sketch runs), the LP2K regulator's 3.3V output takes some time
// to rise and settle. If fm.begin() runs before that rail is
// stable, the Si4713's own power-on/reset sequence hasn't
// completed and it won't answer on I2C - it'll intermittently
// "not be found" right after a cold power-up even though wiring
// is fine. Fix: wait briefly before the first attempt, and retry
// a few times with a short delay between attempts instead of
// giving up after a single failed begin().
// ------------------------------------------------------------
// ------------------------------------------------------------
// STUCK-BUS / "only recovers after pressing reset" FIX (added):
// Symptom this addresses: after a raw power-cycle the Si4713
// never comes online, even though the periodic reconnect logic
// keeps retrying every few seconds - but pressing the Arduino's
// own physical reset button fixes it immediately.
//
// Root cause: pressing the reset button doesn't power-cycle the
// 3.3V rail at all - it only restarts the ATmega. The reason that
// "fixes" things is almost always that the *I2C bus itself* got
// stuck (a slave, i.e. the Si4713, left SDA held low mid-
// transaction during the unstable power-up window) and a plain
// Wire.begin() retry can't un-stick a bus that's already wedged -
// only a full reset of the bus lines (or the slave device) clears
// it. A repeated fm.begin()/Wire.begin() retry loop looks like it
// "should" eventually work, but if the bus is wedged it never will
// on its own.
//
// Two additions fix this without requiring a manual button press:
//   1) i2cBusRecovery() - bit-bangs up to 9 SCL pulses (the
//      standard I2C bus-recovery procedure) to force a stuck slave
//      to release SDA, then issues a manual STOP condition. Run
//      once at boot before Wire.begin(), and again before every
//      reconnect attempt in the main loop.
//   2) A watchdog-triggered full MCU reset as a last resort: if
//      the Si4713 still hasn't reconnected after
//      FM_FORCE_RESET_MS of continuous trying, the sketch
//      deliberately lets the watchdog fire, which restarts the
//      whole board - i.e. it does in software exactly what
//      pressing the reset button was doing for you manually.
// ------------------------------------------------------------
// ============================================================

// RAW_BUFFER_LENGTH: sizes IRremote's internal capture buffer.
// 200 was oversized for a simple Sony-protocol remote (12-20 bit
// codes) and was eating RAM on an already-tight ATmega328P (Nano).
// 100 is still generous headroom for this protocol.
#define RAW_BUFFER_LENGTH 100
#define DECODE_SONY

#include <LiquidCrystal.h>
#include <IRremote.hpp>
#include <Wire.h>
#include <EEPROM.h>
#include <avr/wdt.h>
#include <Adafruit_Si4713.h>

LiquidCrystal lcd(7, 8, 9, 10, 11, 12);
#define IR_RECEIVE_PIN 2

// LCD contrast (V0) output via PWM + RC low-pass filter, same as
// the KT0803 version.
#define CONTRAST_PIN 6

// Si4713 needs a reset pin - the KT0803 build didn't wire one.
#define SI4713_RESET_PIN 5

// Hardware I2C pins used ONLY for the manual bus-recovery bit-bang
// below (before Wire.begin() takes the bus over). Uno/Nano: A4/A5.
// Leonardo/Micro: 2/3. Mega: 20/21. Change if your board differs.
#define I2C_SDA_PIN A4
#define I2C_SCL_PIN A5

Adafruit_Si4713 fm(SI4713_RESET_PIN);

// ------------------------------------------------------------
// Power-on stabilization settings (new)
// ------------------------------------------------------------
#define POWERON_SETTLE_MS   2000  // increased from 500ms - weak/marginal 5V
                                    // sources (phone OTG, cheap chargers) need
                                    // more time for the rail to settle under
                                    // load than a PC USB port does
#define FM_BEGIN_MAX_RETRIES 10    // number of attempts in one initSi4713WithRetries() pass
#define FM_BEGIN_RETRY_DELAY_MS 300 // delay between retry attempts within one pass

// Weak/marginal 5V sources (phone OTG, cheap USB chargers) can take
// far longer than a PC USB port for the board's own rail to truly
// settle under load - sometimes many seconds, especially once the
// Si4713's own current draw is added in. Rather than give up after
// one initSi4713WithRetries() pass (5 attempts, a few seconds) at
// boot, keep repeating whole passes for up to this long before
// falling through to the rest of setup(). loop()'s own periodic
// recovery (with the watchdog force-reset fallback) still runs
// forever after this if it's still not connected by then.
#define FM_BOOT_RETRY_WINDOW_MS 20000UL

// TX power to apply on the very first tune, regardless of the
// saved setting - kept at the chip's minimum so the initial power-
// up moment (LCD+IR+Si4713 all starting together, RAM/flags not
// yet settled) draws as little current as possible. Ramped up to
// the real saved setting a moment later in applyAllSettingsToChip(),
// once things have had a chance to stabilize.
#define FM_BOOT_SAFE_TXPOWER 88

// If the Si4713 still hasn't reconnected after this long of
// continuous trying (in loop()'s periodic recovery block), stop
// politely retrying and force a full MCU reset via the watchdog -
// software equivalent of pressing the reset button.
// Shortened from 30s to 8s: since a DTR-triggered reset always
// succeeds on the first attempt in testing, there's no reason to
// wait 30s of failed polite retries before doing the same thing
// ourselves - a faster threshold means faster self-recovery on a
// cold boot where the first attempt happened to lose the race
// against rail settling.
#define FM_FORCE_RESET_MS 8000UL

// ============================================================
// Remote codes (HUAYU) RM-191A-1 Sony - unchanged from before
// ============================================================
#define BTN_0             0x9
#define BTN_1             0x0
#define BTN_2             0x1
#define BTN_3             0x2
#define BTN_4             0x3
#define BTN_5             0x4
#define BTN_6             0x5
#define BTN_7             0x6
#define BTN_8             0x7
#define BTN_9             0x8
#define BTN_DOT           0x1D

#define BTN_INC           0x12  // increase current value (FREQ: +0.1MHz)
#define BTN_DEC           0x13  // decrease current value (FREQ: -0.1MHz)
#define BTN_NEXT          0x10  // cycle option forward (FREQ: +1.0MHz)
#define BTN_PREV          0x11  // cycle option backward (FREQ: -1.0MHz)
#define BTN_APPLY         0x65  // apply typed entry buffer
#define BTN_CLEAR_ENTRY   0x38  // (TV Button) clear entry buffer
#define BTN_BACKSPACE     0x3B  // backspace entry buffer

#define BTN_MODE_FREQ     0x4C  // Red Button    -> MODE_FREQ
#define BTN_MODE_PGA      0x4D  // Green Button  -> MODE_POWER
#define BTN_MODE_RFGAIN   0x4E  // Yellow Button -> MODE_AUDIOLEVEL
#define BTN_MODE_REGION   0x4F  // Light Green   -> MODE_PREEMPHASIS
#define BTN_MODE_STEREO   0x23  // Retrun Button -> MODE_STEREO
#define BTN_MODE_BASS     0x36  // Tools Button  -> MODE_RDS
#define BTN_MODE_STATUS   0x52  // Digital       -> MODE_STATUS
#define BTN_MODE_CONTRAST 0x60  // LCD contrast adjust mode

#define BTN_SAVE          0x3F  // save settings to EEPROM
#define BTN_LOAD          0x16  // (Reset Button) reload settings from EEPROM

#define BTN_MUTE          0x14  // Mute Button, toggle audio mute

// ============================================================
// Buffers
// ============================================================
#define MAX_DISPLAY 17   // 16 chars + null
#define MAX_ENTRY   9

char lastLine1[MAX_DISPLAY] = "";
char lastLine2[MAX_DISPLAY] = "";
char entryBuffer[MAX_ENTRY] = "";

// Bottom-line scrolling marquee. Sized with margin above the
// actual worst-case formatted output from buildMarquee() (~135
// chars with every field at max length) - still meaningfully
// smaller than the original 200, freeing RAM on the tight
// ATmega328P (Nano), without risking silent truncation.
#define MARQUEE_SIZE 150
char marquee[MARQUEE_SIZE] = "";
int marqueeLen = 0;
int scrollOffset = 0;
unsigned long lastScrollMs = 0;
#define SCROLL_INTERVAL_MS 400UL
#define SCROLL_GAP "    "

// ============================================================
// Serial command line buffer
// ============================================================
// Bumped from 32 to 72: "SET RDSTEXT " (12 chars) + up to 32
// chars of RDS text + null terminator needs more room than the
// KT0803 version's short numeric SET commands ever did.
#define SERIAL_LINE_MAX 72
char serialLineBuf[SERIAL_LINE_MAX];
uint8_t serialLineLen = 0;

// ============================================================
// Modes
// ============================================================
enum Mode : uint8_t {
  MODE_FREQ = 0,
  MODE_POWER,
  MODE_AUDIOLEVEL,
  MODE_PREEMPHASIS,
  MODE_STEREO,
  MODE_RDS,
  MODE_STATUS,
  MODE_CONTRAST
};
Mode currentMode = MODE_FREQ;

// ============================================================
// Persisted settings
// ============================================================
#define EEPROM_ADDR   0
#define EEPROM_MAGIC  0xC2   // fresh value: struct layout is entirely
                              // different from the KT0803 version, so
                              // any old saved data is safely discarded
                              // (magic+size guard) rather than misread.

struct Settings {
  uint8_t magic;
  uint8_t structSize;
  uint16_t freqUnits;      // Si4713 units: 10kHz steps, e.g. 10000 = 100.00MHz
  uint8_t txPower;         // dBuV, 88-120 (chip's documented TX_TUNE_POWER range)
  uint16_t audioLevelMv;   // TX_LINE_LEVEL_INPUT_LEVEL, mV, default 636
  uint8_t preemphasis;     // 0 = 75us (USA/other), 1 = 50us (Europe)
  bool stereo;             // enables PILOT + LMR components
  bool rdsEnabled;         // enables RDS component (broadcast on/off)
  bool muted;
  uint8_t contrast;        // 0..255 PWM duty on CONTRAST_PIN
  uint16_t rdsPI;          // RDS Program Identifier
  char rdsStation[9];      // RDS PS (station name), 8 chars + null
  char rdsText[33];        // RDS radiotext-style buffer, 32 chars + null
};

Settings settings;
bool dirty = false;
unsigned long lastChangeMs = 0;

#define AUTO_SAVE_ENABLED   1
// Kept short (not the original 3000ms) so a power-cycle shortly
// after a change can't beat the write to EEPROM - see the writeup
// on this from the KT0803 version; same reasoning applies here.
#define AUTO_SAVE_IDLE_MS   300UL

// ============================================================
// RDS text send queue - Adafruit's own docs warn against rewriting
// the RDS Group Buffer too often ("wait a few seconds before each
// data rewrite so the listener's radio has received all the data").
// Incoming SET RDSTEXT commands are queued here; the queue is
// serviced at most once per RDS_TEXT_MIN_INTERVAL_MS, always
// sending whatever the latest requested value is (last-write-wins),
// so a GUI can send updates as often as it wants without needing
// to self-throttle.
// ============================================================
#define RDS_TEXT_MIN_INTERVAL_MS 3000UL
char pendingRdsText[33] = "";
bool pendingRdsTextFlag = false;
unsigned long lastRdsTextSendMs = 0;

// ============================================================
// TX_COMPONENT_ENABLE bits (Si47xx AN332 programming guide):
//   bit0 = PILOT, bit1 = LMR (stereo), bit2 = RDS
// Default (chip power-up default) is PILOT+LMR enabled, RDS off.
// ============================================================
#define COMP_PILOT (1 << 0)
#define COMP_LMR   (1 << 1)
#define COMP_RDS   (1 << 2)

// Si4713 properties not exposed as named constants by the Adafruit
// library's public API (it only wraps a handful) - pulled from the
// AN332 programming guide / library header's #defines.
#define SI4713_PROP_TX_COMPONENT_ENABLE       0x2100
#define SI4713_PROP_TX_PREEMPHASIS            0x2106
#define SI4713_PROP_TX_LINE_LEVEL_INPUT_LEVEL 0x2104
#define SI4713_PROP_TX_LINE_INPUT_MUTE        0x2105

#define FM_MIN_FREQ 76.0
#define FM_MAX_FREQ 108.0

#define CONTRAST_STEP 5
#define TXPOWER_STEP  1
#define AUDIOLEVEL_STEP 20

// ============================================================
// IR watchdog
// ============================================================
#define IR_WATCHDOG_ENABLED     1
#define IR_WATCHDOG_TIMEOUT_MS  5000UL
unsigned long lastIrActivityMs = 0;

// ============================================================
// Si4713 connection health check (new). With Wire.setWireTimeout()
// in place, a bad I2C transaction now aborts instead of hanging -
// but that means checkConnection() can start returning false
// instead of the whole board freezing. Periodically check, and if
// it's dropped, try to bring the chip back without requiring a
// manual power cycle.
// ============================================================
#define CONN_CHECK_INTERVAL_MS 2000UL
unsigned long lastConnCheckMs = 0;

// Explicit connection-state flag (new). checkConnection() alone
// (fm.getRev() != 0) can be unreliable as a recovery trigger,
// especially before the chip has ever successfully initialized -
// this tracks known state directly from init/recovery attempts so
// the health check below doesn't depend on that heuristic alone.
bool fmConnected = false;

// Tracks how long the chip has been continuously disconnected, so
// the "force a full MCU reset" last-resort (see FM_FORCE_RESET_MS)
// knows when to give up on polite retries. Reset back to 0 the
// moment a connection attempt succeeds.
unsigned long fmDisconnectedSinceMs = 0;
bool fmDisconnectTimerRunning = false;

// ============================================================
// Prototypes
// ============================================================
void handleButton(uint8_t cmd);
void switchMode(Mode m);
void appendChar(char c);
void backspaceEntry();
void clearEntry();
void applyEntry();
void adjustValue(int8_t dir);
void cycleOption(int8_t dir);
void toggleMute();
void applyContrast();
void markDirty();
void saveSettings();
void loadSettingsAndApply();
void applyAllSettingsToChip();
void applyComponentFlags();
float getCurrentFreqMHz();
void trySetFrequency(float mhz);
void trySetPower(uint8_t dbuv);
void trySetAudioLevel(uint16_t mv);
void trySetPreemphasis(uint8_t v);
void trySetStereo(bool stereo);
void trySetRDS(bool enabled);
void trySetMute(bool m);
void trySetContrast(int16_t v);
void trySetRDSPI(uint16_t pi);
void trySetRDSStation(const char* s);
void queueRDSText(const char* s);
void sendRDSStationPadded(const char* s);
void sendRDSTextPadded(const char* s);
void serviceRDSTextQueue();
void refreshStatusReadout();
bool checkConnection();
void refreshDisplay();
void buildMarquee();
void updateScrollDisplay();
void smartPrintLCD(int row, const char* text);
void safeStrncpy(char* dest, const char* src, size_t destSize);
void formatFloat(float val, uint8_t decimals, char* buf, size_t bufSize);
void reinitReceiver(const __FlashStringHelper* reason);
void printIR(uint8_t cmd, uint32_t raw, bool isRepeat);
int freeRam();
void logSettings(const __FlashStringHelper* label);
void pollSerialCommands();
void handleSerialCommand(char* line);
void emitState();
bool initSi4713WithRetries();
void i2cBusRecovery();
void forceFullReset(const __FlashStringHelper* reason);
void bootConnectSi4713();
void logResetCause(uint8_t mcusr);
void manualResetSi4713();

// ============================================================
void safeStrncpy(char* dest, const char* src, size_t destSize) {
  if (destSize == 0) return;
  strncpy(dest, src, destSize-1);
  dest[destSize-1] = '\0';
}

void formatFloat(float val, uint8_t decimals, char* buf, size_t bufSize) {
  char tmp[16];
  dtostrf(val, 0, decimals, tmp);
  safeStrncpy(buf, tmp, bufSize);
}

// ============================================================
// I2C bus recovery (new).
//
// If a slave (the Si4713) gets interrupted mid-transaction - very
// possible during an unstable power-up - it can be left holding
// SDA low forever. A stuck-low SDA wedges the whole bus: every
// future Wire transaction (even to a healthy, fully powered chip)
// will fail, because the master can never see a HIGH on SDA to
// complete a byte. Simply calling Wire.begin() again does NOT fix
// this - the master side was never the problem.
//
// This is the standard I2C bus-recovery procedure: manually clock
// SCL (up to 9 pulses - enough to flush out any partial byte a
// slave might be mid-way through clocking out) while watching SDA.
// Once the slave releases SDA, issue a manual STOP condition so
// the bus is left in a known-idle state before Wire takes it over.
//
// Call this BEFORE Wire.begin() - both at boot and before each
// reconnect attempt in loop(), since the bus can wedge again later
// too (e.g. brief power glitch, noise, chip brownout).
// ============================================================
void i2cBusRecovery() {
  pinMode(I2C_SDA_PIN, INPUT_PULLUP);
  pinMode(I2C_SCL_PIN, OUTPUT);
  digitalWrite(I2C_SCL_PIN, HIGH);
  delayMicroseconds(5);

  for (uint8_t i = 0; i < 9; i++) {
    if (digitalRead(I2C_SDA_PIN) == HIGH) break; // bus already free
    digitalWrite(I2C_SCL_PIN, LOW);
    delayMicroseconds(5);
    digitalWrite(I2C_SCL_PIN, HIGH);
    delayMicroseconds(5);
  }

  // Manual STOP condition: SDA low->high while SCL is high.
  pinMode(I2C_SDA_PIN, OUTPUT);
  digitalWrite(I2C_SDA_PIN, LOW);
  delayMicroseconds(5);
  digitalWrite(I2C_SCL_PIN, HIGH);
  delayMicroseconds(5);
  digitalWrite(I2C_SDA_PIN, HIGH);
  delayMicroseconds(5);

  // Hand the pins back to the Wire library.
  pinMode(I2C_SDA_PIN, INPUT);
  pinMode(I2C_SCL_PIN, INPUT);
}

// ============================================================
// Last-resort recovery (new): deliberately let the watchdog fire
// to force a full MCU reset - the software equivalent of pressing
// the physical reset button. Used only after FM_FORCE_RESET_MS of
// continuous, unsuccessful reconnect attempts.
//
// NOTE: any *unsaved* (not-yet-auto-saved) setting changes are
// lost on this reset, same as they would be on a manual button
// press or power cycle. AUTO_SAVE_IDLE_MS (300ms) means this is
// rarely more than the last fraction of a second of changes.
// ============================================================
void forceFullReset(const __FlashStringHelper* reason) {
  Serial.print(F("  [RECOVERY] Forcing full reset: "));
  Serial.println(reason);
  Serial.flush();
  lcd.setCursor(0, 0);
  lcd.print(F(" Auto-recovery  "));
  lcd.setCursor(0, 1);
  lcd.print(F(" Restarting...  "));
  wdt_enable(WDTO_15MS);
  while (1) { /* wait for watchdog to reset the MCU */ }
}

// ============================================================
// Explicit manual Si4713 reset sequence (new, merged in from a
// stricter flowchart-style rewrite). fm.begin() does its own reset
// internally, but making it explicit here means: (a) it's easy to
// re-run between failed retry attempts, independent of begin()'s
// internal state, and (b) the timing (100ms LOW, then HIGH + 1s
// wait) matches the Si4713 datasheet's documented power-up timing
// more conservatively than relying on the library's defaults alone
// - useful headroom when the 3.3V rail itself is marginal.
// ============================================================
void manualResetSi4713() {
  pinMode(SI4713_RESET_PIN, OUTPUT);
  digitalWrite(SI4713_RESET_PIN, LOW);
  delay(100);
  digitalWrite(SI4713_RESET_PIN, HIGH);
  delay(1000);
}

// ============================================================
// Power-on-safe Si4713 init (new).
//
// On a raw power cycle (as opposed to a USB upload, where the
// supply rail is already stable before setup() runs), the LP2K
// regulator's 3.3V output takes a moment to rise and settle. If
// fm.begin() runs too early, the Si4713 hasn't finished its own
// power-on/reset sequence and won't answer on I2C - it looks like
// "chip not found" even though the wiring is fine. This waits for
// the rail to settle, then retries a few times before giving up.
//
// Also runs i2cBusRecovery() + a fresh Wire.begin() before every
// attempt, in case the bus itself got wedged (see i2cBusRecovery()
// above) rather than the chip simply not being ready yet. And an
// explicit manualResetSi4713() between failed attempts, in case the
// chip needs a fresh reset pulse rather than just another begin().
// ============================================================
bool initSi4713WithRetries() {
  wdt_reset();
  delay(POWERON_SETTLE_MS);
  wdt_reset();
  manualResetSi4713();
  wdt_reset();

  for (uint8_t attempt = 1; attempt <= FM_BEGIN_MAX_RETRIES; attempt++) {
    wdt_reset(); // pet right before the unbounded call below
    i2cBusRecovery();
    Wire.begin();
    Wire.setWireTimeout(25000, true);

    // fm.begin() goes through Adafruit_Si4713's sendCommand(), which
    // has NO internal timeout while waiting for the chip's CTS ack -
    // if the chip never responds, this call can hang indefinitely.
    // The wdt_reset() just above is the last safe point before that
    // risk; if this call doesn't return before the watchdog interval
    // elapses, the watchdog itself forces a real reset instead of the
    // board freezing forever.
    if (fm.begin()) {
      wdt_reset();
      Serial.print(F("  [OK] Si4713 connected (attempt "));
      Serial.print(attempt);
      Serial.println(F(")"));

      // Adafruit's own forum support confirms this: fm.begin() can
      // report success (chip acks on I2C, RST sequence completed)
      // while the chip still isn't fully settled enough to reliably
      // accept the property/tune/power commands that follow right
      // after. Their fix for exactly this "works from USB power,
      // fails on wall-adapter power until a manual reset" symptom
      // was one extra second of delay AFTER a successful begin(),
      // not just before it. https://forums.adafruit.com/viewtopic.php?t=199697
      delay(1000);
      wdt_reset();

      fmConnected = true;
      fmDisconnectTimerRunning = false;
      return true;
    }
    wdt_reset();
    Serial.print(F("  [RETRY] Si4713 not found, attempt "));
    Serial.print(attempt);
    Serial.print(F("/"));
    Serial.println(FM_BEGIN_MAX_RETRIES);
    delay(FM_BEGIN_RETRY_DELAY_MS);
    manualResetSi4713(); // fresh reset pulse before the next attempt
    wdt_reset();
  }

  Serial.println(F("  [ERROR] Si4713 not found after retries - check wiring/power"));
  fmConnected = false;
  return false;
}

// ============================================================
// Boot-time connect wrapper (new). A single initSi4713WithRetries()
// pass (5 attempts, a couple seconds) is enough for a PC USB port,
// but a weak/marginal 5V source (phone OTG, cheap charger) can take
// much longer to settle under load. This repeats whole passes back
// to back for up to FM_BOOT_RETRY_WINDOW_MS before giving up and
// letting the rest of setup() continue - loop()'s own periodic
// reconnect logic (including the watchdog force-reset fallback)
// keeps trying indefinitely after that regardless.
// ============================================================
void bootConnectSi4713() {
  unsigned long start = millis();
  uint8_t pass = 0;
  while (true) {
    wdt_reset();
    pass++;
    Serial.print(F("  [BOOT] Connect pass "));
    Serial.println(pass);
    if (initSi4713WithRetries()) return;
    wdt_reset();
    if (millis() - start > FM_BOOT_RETRY_WINDOW_MS) {
      Serial.println(F("  [BOOT] Giving up for now - loop() will keep retrying"));
      return;
    }
  }
}

// Reads and prints the MCU's last reset cause BEFORE it gets
// cleared (MCUSR must be cleared early for the bootloader/wdt to
// behave correctly, so this has to run first thing in setup()).
// This is the one reliable way to tell a genuine brown-out
// (WDRF/BORF bits) apart from a normal power-on or an intentional
// watchdog-triggered self-reset (forceFullReset()) - useful when
// diagnosing a marginal power supply, since repeated BORF reports
// are hard evidence of the rail sagging below the brown-out
// threshold rather than just "chip not found yet".
void logResetCause(uint8_t mcusr) {
  Serial.print(F("Reset cause: "));
  if (mcusr & (1 << 0)) Serial.print(F("POWER-ON "));
  if (mcusr & (1 << 1)) Serial.print(F("EXTERNAL/BUTTON "));
  if (mcusr & (1 << 2)) Serial.print(F("BROWN-OUT "));
  if (mcusr & (1 << 3)) Serial.print(F("WATCHDOG "));
  if (mcusr == 0) Serial.print(F("(none of the flags set)"));
  Serial.println();
}

// ============================================================
void setup() {
  uint8_t resetCause = MCUSR;
  MCUSR = 0;
  wdt_disable();

  // Enable the watchdog EARLY - before any I2C activity - not just at
  // the end of setup() like before. Reason: Adafruit_Si4713's internal
  // sendCommand() has an UNPROTECTED, unbounded wait for the chip's CTS
  // ack:
  //     while (!(status & SI4710_STATUS_CTS)) i2c_dev->read(&status, 1);
  // If the chip never raises CTS (truly not responding), this loops
  // forever - no timeout, ever. Every fm.* call (fm.begin(), getRev(),
  // etc.) goes through this. Previously the watchdog wasn't enabled
  // until the very end of setup(), so a hang during the boot-time
  // connect sequence (bootConnectSi4713() below) meant the board froze
  // completely - matching the "power-cycle leaves it dead, only the
  // physical reset button revives it" symptom, since only a real
  // external reset can break out of that loop.
  // WDTO_8S is the longest timeout AVR supports. It's enabled here so
  // ANY hang, even during boot, gets caught - but a single 8s window
  // isn't long enough to cover the whole multi-attempt boot sequence,
  // so initSi4713WithRetries()/bootConnectSi4713() call wdt_reset()
  // between attempts (see below) to keep it satisfied during ordinary,
  // non-hung retries. It's only left un-petted (and so only fires)
  // if a single fm.* call actually hangs.
  wdt_enable(WDTO_8S);

  // Bumped from 9600 to 115200: at 9600 baud, printing a STATE
  // line (plus other debug text) takes ~150-200ms, during which
  // incoming bytes pile up in the Nano's tiny 64-byte hardware RX
  // buffer. If the GUI sends a command during that window, it can
  // silently overflow and get dropped - "command sometimes doesn't
  // work" with no error on either side. 115200 cuts that window by
  // ~12x. IMPORTANT: update the baud rate in your GUI/serial
  // terminal to match, or you'll just get garbled text instead.
  // NOTE: kept at 9600 baud per user preference. The header comment
  // above (in the original file) mentioned bumping to 115200 for
  // headroom against RX buffer overflow on fast command bursts -
  // if you ever see commands "sometimes not working" over serial,
  // that's the first thing to revisit.
  Serial.begin(9600);
  logResetCause(resetCause);

  // Run I2C bus recovery BEFORE the first Wire.begin() too - a
  // power-cycle can leave the bus wedged from the very first boot,
  // not just on later reconnects. See i2cBusRecovery() for why.
  i2cBusRecovery();
  Wire.begin();

  // Without this, a glitched/stuck I2C bus (SDA or SCL held low by
  // a bad transaction, noise, or the Si4713 misbehaving mid-transfer)
  // makes the classic Wire library block FOREVER on the next I2C
  // call - freezing the whole sketch (LEDs "stuck", no serial
  // response) until power is physically removed. setWireTimeout()
  // makes any I2C transaction abort after 25ms instead of hanging,
  // and the "true" argument tells it to auto-reset the TWI hardware
  // on timeout, so a single bad transaction can't take the whole
  // device down. Requires a reasonably modern Arduino AVR core
  // (1.8.3+) - if this line fails to compile, update your board
  // package via Boards Manager.
  Wire.setWireTimeout(25000, true); // 25ms timeout, auto-reset on timeout

  pinMode(CONTRAST_PIN, OUTPUT);

  lcd.begin(16, 2);

  IrReceiver.begin(IR_RECEIVE_PIN, ENABLE_LED_FEEDBACK);

  lcd.setCursor(0, 0);
  lcd.print(F(" IR FM (Si4713) "));
  lcd.setCursor(0, 1);
  lcd.print(F(" Starting...    "));

  Serial.println(F("===================================="));
  Serial.println(F("  IR-Controlled Si4713 RDS Transmitter"));
  Serial.println(F("===================================="));
  Serial.print(F("Free RAM: "));
  Serial.println(freeRam());

  // Repeats whole connect passes for up to FM_BOOT_RETRY_WINDOW_MS
  // (not just one pass) - important on weak/marginal power sources
  // where the rail may take much longer than a PC USB port to
  // settle under load. If it still fails after this window, we
  // fall through anyway (never halt) - loop()'s periodic recovery,
  // including the watchdog force-reset fallback, keeps trying
  // indefinitely from here on regardless.
  bootConnectSi4713();

  loadSettingsAndApply();

  delay(1000);

  lcd.clear();
  lastLine1[0] = '\0';
  lastLine2[0] = '\0';

  currentMode = MODE_FREQ;
  refreshDisplay();

  lastIrActivityMs = millis();
  lastScrollMs = millis();
  lastRdsTextSendMs = millis() - RDS_TEXT_MIN_INTERVAL_MS; // allow immediate first send

  refreshStatusReadout();
  emitState();

  // Boot is done - tighten the watchdog from the generous WDTO_8S used
  // during the connect sequence down to WDTO_4S for normal runtime.
  // Safe because loop() reliably calls wdt_reset() every single
  // iteration (fast, no blocking calls of its own at the top level).
  wdt_reset();
  wdt_enable(WDTO_4S);
}

// ============================================================
void loop() {
  wdt_reset();

  if (IrReceiver.decode()) {
    lastIrActivityMs = millis();

    bool isOverflow = (IrReceiver.decodedIRData.flags & IRDATA_FLAGS_WAS_OVERFLOW);
    if (isOverflow) {
      Serial.println(F("--- IR ---"));
      Serial.println(F("  [WARNING] Buffer OVERFLOW - too many edges captured"));
      reinitReceiver(F("Buffer overflow"));
      return;
    }

    IrReceiver.resume();

    decode_type_t proto = IrReceiver.decodedIRData.protocol;
    if (proto != SONY) {
      Serial.println(F("  [NOISE] Non-Sony decode ignored"));
      return;
    }

    uint8_t cmd = IrReceiver.decodedIRData.command;
    uint32_t rawData = IrReceiver.decodedIRData.decodedRawData;
    bool isRepeat = (IrReceiver.decodedIRData.flags & IRDATA_FLAGS_IS_REPEAT);
    bool parityFailed = (IrReceiver.decodedIRData.flags & IRDATA_FLAGS_PARITY_FAILED);

    printIR(cmd, rawData, isRepeat);

    if (parityFailed) {
      Serial.println(F("  [REJECTED] Parity check failed"));
    } else if (!isRepeat) {
      handleButton(cmd);
    }
  }

  pollSerialCommands();
  serviceRDSTextQueue();

  #if IR_WATCHDOG_ENABLED
  if (millis()-lastIrActivityMs > IR_WATCHDOG_TIMEOUT_MS) {
    reinitReceiver(F("No IR activity"));
  }
  #endif

  #if AUTO_SAVE_ENABLED
  if (dirty && (millis()-lastChangeMs > AUTO_SAVE_IDLE_MS)) {
    saveSettings();
  }
  #endif

  if (millis() - lastConnCheckMs > CONN_CHECK_INTERVAL_MS) {
    lastConnCheckMs = millis();
    if (!checkConnection()) fmConnected = false;

    if (!fmConnected) {
      // Start (or continue) tracking how long we've been down, so
      // we know when to give up on polite retries and force a
      // full reset instead.
      if (!fmDisconnectTimerRunning) {
        fmDisconnectTimerRunning = true;
        fmDisconnectedSinceMs = millis();
      } else if (millis() - fmDisconnectedSinceMs > FM_FORCE_RESET_MS) {
        // Polite retries (bus recovery + fm.begin() retries) have
        // had a full FM_FORCE_RESET_MS to work and haven't -
        // this is exactly the situation that previously required
        // pressing the physical reset button. Do that ourselves.
        forceFullReset(F("Si4713 unreachable after repeated recovery attempts"));
        // unreachable: forceFullReset() never returns
      }

      Serial.println(F("  [WARN] Si4713 not connected - attempting recovery"));
      if (initSi4713WithRetries()) {
        applyAllSettingsToChip();
        Serial.println(F("  [RECOVERY] Si4713 reconnected, settings reapplied"));
      }
    } else {
      fmDisconnectTimerRunning = false;
    }
  }

  updateScrollDisplay();
}

// ============================================================
void reinitReceiver(const __FlashStringHelper* reason) {
  Serial.print(F("  [REINIT] "));
  Serial.println(reason);
  IrReceiver.end();
  delay(50);
  IrReceiver.begin(IR_RECEIVE_PIN, ENABLE_LED_FEEDBACK);
  lastIrActivityMs = millis();
}

void printIR(uint8_t cmd, uint32_t raw, bool isRepeat) {
  Serial.println(F("--- IR ---"));
  Serial.print(F("  CMD: 0x"));
  Serial.print(cmd, HEX);
  Serial.print(F(" | RAW: 0x"));
  Serial.print(raw, HEX);
  Serial.print(F(" | Repeat: "));
  Serial.print(isRepeat ? F("YES") : F("NO"));
  Serial.print(F(" | RAM: "));
  Serial.println(freeRam());
}

// ============================================================
// Button dispatch
// ============================================================
void handleButton(uint8_t cmd) {
  switch (cmd) {
    case BTN_0: appendChar('0'); break;
    case BTN_1: appendChar('1'); break;
    case BTN_2: appendChar('2'); break;
    case BTN_3: appendChar('3'); break;
    case BTN_4: appendChar('4'); break;
    case BTN_5: appendChar('5'); break;
    case BTN_6: appendChar('6'); break;
    case BTN_7: appendChar('7'); break;
    case BTN_8: appendChar('8'); break;
    case BTN_9: appendChar('9'); break;
    case BTN_DOT: appendChar('.'); break;

    case BTN_MODE_FREQ: switchMode(MODE_FREQ); break;
    case BTN_MODE_PGA: switchMode(MODE_POWER); break;
    case BTN_MODE_RFGAIN: switchMode(MODE_AUDIOLEVEL); break;
    case BTN_MODE_REGION: switchMode(MODE_PREEMPHASIS); break;
    case BTN_MODE_STEREO: switchMode(MODE_STEREO); break;
    case BTN_MODE_BASS: switchMode(MODE_RDS); break;
    case BTN_MODE_STATUS: switchMode(MODE_STATUS); break;
    case BTN_MODE_CONTRAST: switchMode(MODE_CONTRAST); break;

    case BTN_APPLY: applyEntry(); break;
    case BTN_CLEAR_ENTRY: clearEntry(); break;
    case BTN_BACKSPACE: backspaceEntry(); break;

    case BTN_INC: adjustValue(+1); break;
    case BTN_DEC: adjustValue(-1); break;
    case BTN_NEXT: cycleOption(+1); break;
    case BTN_PREV: cycleOption(-1); break;

    case BTN_MUTE: toggleMute(); break;
    case BTN_SAVE: saveSettings(); break;
    case BTN_LOAD: loadSettingsAndApply(); break;

    default:
      Serial.print(F("  Unmapped: 0x"));
      Serial.println(cmd, HEX);
      break;
  }
}

// ============================================================
void switchMode(Mode m) {
  currentMode = m;
  entryBuffer[0] = '\0';
  if (m == MODE_STATUS) refreshStatusReadout();
  refreshDisplay();
}

void appendChar(char c) {
  if (currentMode != MODE_FREQ) {
    Serial.println(F("  [INFO] Manual number entry is FREQ-only; use +/- here"));
    return;
  }
  if (c == '.' && strchr(entryBuffer, '.') != NULL) return;
  int len = strlen(entryBuffer);
  if (len >= MAX_ENTRY-1) return;
  entryBuffer[len] = c;
  entryBuffer[len + 1] = '\0';
  refreshDisplay();
}

void backspaceEntry() {
  int len = strlen(entryBuffer);
  if (len > 0) entryBuffer[len-1] = '\0';
  refreshDisplay();
}

void clearEntry() {
  entryBuffer[0] = '\0';
  refreshDisplay();
}

void applyEntry() {
  if (strlen(entryBuffer) == 0) return;
  if (currentMode == MODE_FREQ) {
    trySetFrequency(atof(entryBuffer));
  } else {
    Serial.println(F("  [INFO] Nothing to apply in this mode"));
  }
  entryBuffer[0] = '\0';
  refreshDisplay();
}

// ============================================================
void adjustValue(int8_t dir) {
  switch (currentMode) {
    case MODE_FREQ:
      trySetFrequency(getCurrentFreqMHz() + (dir * 0.1f));
      break;
    case MODE_POWER:
      trySetPower((int16_t)settings.txPower + (dir * TXPOWER_STEP));
      break;
    case MODE_AUDIOLEVEL:
      trySetAudioLevel((int32_t)settings.audioLevelMv + (dir * AUDIOLEVEL_STEP));
      break;
    case MODE_STEREO:
      trySetStereo(!settings.stereo);
      break;
    case MODE_RDS:
      trySetRDS(!settings.rdsEnabled);
      break;
    case MODE_CONTRAST:
      trySetContrast((int16_t)settings.contrast + (dir * CONTRAST_STEP));
      break;
    default:
      Serial.println(F("  [INFO] +/- has no effect in this mode"));
      break;
  }
  refreshDisplay();
}

void cycleOption(int8_t dir) {
  switch (currentMode) {
    case MODE_FREQ:
      trySetFrequency(getCurrentFreqMHz() + (dir * 1.0f));
      break;
    case MODE_PREEMPHASIS: {
      uint8_t p = (settings.preemphasis == 0) ? 1 : 0;
      trySetPreemphasis(p);
      break;
    }
    case MODE_STATUS:
      refreshStatusReadout();
      Serial.println(F("  [STATUS] Refreshed"));
      break;
    default:
      Serial.println(F("  [INFO] next/prev has no effect in this mode"));
      break;
  }
  refreshDisplay();
}

void applyContrast() {
  analogWrite(CONTRAST_PIN, settings.contrast);
}

void toggleMute() {
  trySetMute(!settings.muted);
  Serial.print(F("  [MUTE] "));
  Serial.println(settings.muted ? F("ON (audio muted)") : F("OFF"));
}

void markDirty() {
  dirty = true;
  lastChangeMs = millis();
  emitState();
}

// ============================================================
// Setters
// ============================================================
float getCurrentFreqMHz() {
  return settings.freqUnits / 100.0f;
}

void trySetFrequency(float mhz) {
  if (mhz < FM_MIN_FREQ) mhz = FM_MIN_FREQ;
  if (mhz > FM_MAX_FREQ) mhz = FM_MAX_FREQ;
  uint16_t units = (uint16_t)(mhz * 100.0f + 0.5f); // Si4713 uses 10kHz steps
  fm.tuneFM(units);
  settings.freqUnits = units;
  markDirty();
  Serial.print(F("  [FREQ] Set to "));
  Serial.print(getCurrentFreqMHz());
  Serial.println(F(" MHz"));
}

void trySetPower(int16_t dbuv) {
  if (dbuv < 88) dbuv = 88;
  if (dbuv > 120) dbuv = 120;
  fm.setTXpower((uint8_t)dbuv); // antcap=0 -> chip auto-tunes antenna cap
  settings.txPower = (uint8_t)dbuv;
  markDirty();
  Serial.print(F("  [POWER] Set to "));
  Serial.print(dbuv);
  Serial.println(F(" dBuV"));
}

void trySetAudioLevel(int32_t mv) {
  if (mv < 0) mv = 0;
  if (mv > 1023) mv = 1023; // conservative clamp - confirm real max against your hardware
  fm.setProperty(SI4713_PROP_TX_LINE_LEVEL_INPUT_LEVEL, (uint16_t)mv);
  settings.audioLevelMv = (uint16_t)mv;
  markDirty();
  Serial.print(F("  [AUDIOLEVEL] Set to "));
  Serial.print(mv);
  Serial.println(F(" mV"));
}

void trySetPreemphasis(uint8_t v) {
  if (v > 1) v = 1;
  fm.setProperty(SI4713_PROP_TX_PREEMPHASIS, v);
  settings.preemphasis = v;
  markDirty();
  Serial.print(F("  [PREEMPHASIS] Set to "));
  Serial.println(v == 0 ? F("75us (USA)") : F("50us (Europe)"));
}

void applyComponentFlags() {
  uint16_t flags = 0;
  if (settings.stereo) flags |= (COMP_PILOT | COMP_LMR);
  if (settings.rdsEnabled) flags |= COMP_RDS;
  fm.setProperty(SI4713_PROP_TX_COMPONENT_ENABLE, flags);
}

void trySetStereo(bool stereo) {
  settings.stereo = stereo;
  applyComponentFlags();
  markDirty();
  Serial.print(F("  [AUDIO] "));
  Serial.println(stereo ? F("STEREO") : F("MONO"));
}

void trySetRDS(bool enabled) {
  settings.rdsEnabled = enabled;
  applyComponentFlags();
  markDirty();
  Serial.print(F("  [RDS] "));
  Serial.println(enabled ? F("ON") : F("OFF"));
}

void trySetMute(bool m) {
  settings.muted = m;
  fm.setProperty(SI4713_PROP_TX_LINE_INPUT_MUTE, m ? 0x0003 : 0x0000);
  markDirty();
}

void trySetContrast(int16_t v) {
  if (v < 0) v = 0;
  if (v > 255) v = 255;
  settings.contrast = (uint8_t)v;
  applyContrast();
  markDirty();
  Serial.print(F("  [CONTRAST] Set to "));
  Serial.println(settings.contrast);
}

// ============================================================
// Adafruit_Si4713's setRDSstation()/setRDSbuffer() only rewrite as
// many 4-character chip-internal slots as the string passed in
// needs (slots = (len+3)/4) - verified directly against the
// library source (Adafruit_Si4713.cpp). If a shorter message
// follows a longer one, the slots beyond the new message's length
// are NEVER touched - they keep whatever characters the *previous,
// longer* message left there, and the chip keeps broadcasting
// them right along with the new text. That's exactly the "new RDS
// text shows merged with leftover characters from the old text on
// the receiver" symptom - it's a property of the library/chip
// call, not something specific to this firmware or the desktop
// GUI. Fix: always pad what we hand to the library out to a fixed
// length with trailing spaces, so every slot gets explicitly
// overwritten (with real text or blanks) on every single call.
// ============================================================
void sendRDSStationPadded(const char* s) {
  char padded[9]; // 8 chars + null - matches settings.rdsStation capacity,
                  // and 8 chars is the actual fixed width of the RDS PS field
  memset(padded, ' ', 8);
  padded[8] = '\0';
  uint8_t n = strlen(s);
  if (n > 8) n = 8;
  memcpy(padded, s, n);
  fm.setRDSstation(padded);
}

void sendRDSTextPadded(const char* s) {
  char padded[33]; // 32 chars + null - matches settings.rdsText capacity
  memset(padded, ' ', 32);
  padded[32] = '\0';
  uint8_t n = strlen(s);
  if (n > 32) n = 32;
  memcpy(padded, s, n);
  fm.setRDSbuffer(padded);
}

void trySetRDSPI(uint16_t pi) {
  settings.rdsPI = pi;
  fm.beginRDS(pi); // re-inits the RDS engine with the new program ID
  if (strlen(settings.rdsStation) > 0) sendRDSStationPadded(settings.rdsStation);
  if (strlen(settings.rdsText) > 0) sendRDSTextPadded(settings.rdsText);
  markDirty();
  Serial.print(F("  [RDS PI] Set to 0x"));
  Serial.println(pi, HEX);
}

void trySetRDSStation(const char* s) {
  safeStrncpy(settings.rdsStation, s, sizeof(settings.rdsStation));
  sendRDSStationPadded(settings.rdsStation);
  markDirty();
  Serial.print(F("  [RDS PS] Set to '"));
  Serial.print(settings.rdsStation);
  Serial.println(F("'"));
}

// Queued rather than sent immediately - see the block comment near
// the queue variables up top for why.
void queueRDSText(const char* s) {
  safeStrncpy(pendingRdsText, s, sizeof(pendingRdsText));
  pendingRdsTextFlag = true;
  Serial.println(F("  [RDS TEXT] Queued"));
}

void serviceRDSTextQueue() {
  if (pendingRdsTextFlag && (millis() - lastRdsTextSendMs >= RDS_TEXT_MIN_INTERVAL_MS)) {
    sendRDSTextPadded(pendingRdsText);
    safeStrncpy(settings.rdsText, pendingRdsText, sizeof(settings.rdsText));
    pendingRdsTextFlag = false;
    lastRdsTextSendMs = millis();
    markDirty();
    Serial.print(F("  [RDS TEXT] Sent: "));
    Serial.println(settings.rdsText);
  }
}

// Pulls a fresh live readout from the chip: measured output level,
// noise floor, antenna cap, audio signal quality, input level.
// Not called on every display refresh (would be too chatty over
// I2C) - only on entering/adjusting MODE_STATUS, at boot, or on
// an explicit serial STATUS command.
void refreshStatusReadout() {
  fm.readTuneStatus();
  fm.readASQ();
}

// checkConnection() alone (fm.getRev() != 0) has a real weakness:
// if the Adafruit library's getRev() ever returns a cached/stale
// non-zero value instead of issuing a fresh I2C transaction, or if
// the chip ACKs the address but then fails to respond usefully
// (partial glitch, marginal power), this can report "connected"
// even when the chip is effectively unresponsive - which is exactly
// the "GUI shows connected, commands do nothing, only a manual
// Arduino reset fixes it" symptom: the periodic recovery logic in
// loop() never triggers because it only acts when fmConnected is
// false, and this was reporting true the whole time.
//
// Wire.setWireTimeout(25000, true) (set in initSi4713WithRetries())
// means ANY I2C transaction that hangs/fails sets a timeout flag we
// can check independently of what getRev() itself returns. Folding
// that into the health check catches "chip ACKs but doesn't really
// work" cases that getRev() alone can miss.
bool checkConnection() {
  bool revOk = (fm.getRev() != 0);
  bool timedOut = Wire.getWireTimeoutFlag();
  if (timedOut) {
    Wire.clearWireTimeoutFlag();
    Serial.println(F("  [WARN] I2C timeout detected during connection check"));
  }
  return revOk && !timedOut;
}

// ============================================================
// Serial command protocol
// ============================================================
// Line-terminated (\n or \r), space-separated tokens. Numeric SET
// commands take one value token; RDSSTATION/RDSTEXT take the rest
// of the line verbatim (so spaces in station names/text work).
//   SET FREQ <mhz>            e.g. SET FREQ 99.50
//   SET POWER <88-120>        TX power, dBuV
//   SET AUDIOLEVEL <0-1023>   line input level, mV
//   SET PREEMPHASIS <0|1>     0=75us(USA) 1=50us(Europe)
//   SET STEREO <0|1>
//   SET RDS <0|1>             enable/disable RDS broadcast
//   SET RDSPI <value>         decimal or 0xHEX, e.g. 0xADAF
//   SET RDSSTATION <text>     up to 8 chars, sent immediately
//   SET RDSTEXT <text>        up to 32 chars, queued/rate-limited
//   SET MUTE <0|1>
//   SET CONTRAST <0-255>
//   SAVE
//   LOAD
//   GET                       request an immediate STATE snapshot
//   STATUS                    force a live chip readout + STATE
// Any change (IR or serial) prints an unsolicited STATE line via
// markDirty(), so a GUI can just listen instead of polling.
void pollSerialCommands() {
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\n' || c == '\r') {
      if (serialLineLen > 0) {
        serialLineBuf[serialLineLen] = '\0';
        handleSerialCommand(serialLineBuf);
        serialLineLen = 0;
      }
    } else if (serialLineLen < SERIAL_LINE_MAX - 1) {
      serialLineBuf[serialLineLen++] = c;
    }
  }
}

void handleSerialCommand(char* line) {
  char* cmd = strtok(line, " ");
  if (cmd == NULL) return;

  if (strcmp(cmd, "SET") == 0) {
    char* key = strtok(NULL, " ");
    if (!key) {
      Serial.println(F("ERR missing args"));
      return;
    }

    // Text keys consume the rest of the line (may contain spaces);
    // everything else is a single numeric token.
    if (strcmp(key, "RDSSTATION") == 0) {
      char* val = strtok(NULL, "");
      if (!val) { Serial.println(F("ERR missing args")); return; }
      trySetRDSStation(val);
      refreshDisplay();
      return;
    }
    if (strcmp(key, "RDSTEXT") == 0) {
      char* val = strtok(NULL, "");
      if (!val) { Serial.println(F("ERR missing args")); return; }
      queueRDSText(val);
      return;
    }

    char* val = strtok(NULL, " ");
    if (!val) {
      Serial.println(F("ERR missing args"));
      return;
    }

    if (strcmp(key, "FREQ") == 0) {
      trySetFrequency(atof(val));
    } else if (strcmp(key, "POWER") == 0) {
      trySetPower((int16_t)atoi(val));
    } else if (strcmp(key, "AUDIOLEVEL") == 0) {
      trySetAudioLevel((int32_t)atol(val));
    } else if (strcmp(key, "PREEMPHASIS") == 0) {
      trySetPreemphasis((uint8_t)atoi(val));
    } else if (strcmp(key, "STEREO") == 0) {
      trySetStereo(atoi(val) != 0);
    } else if (strcmp(key, "RDS") == 0) {
      trySetRDS(atoi(val) != 0);
    } else if (strcmp(key, "RDSPI") == 0) {
      trySetRDSPI((uint16_t)strtoul(val, NULL, 0)); // accepts decimal or 0xHEX
    } else if (strcmp(key, "MUTE") == 0) {
      trySetMute(atoi(val) != 0);
    } else if (strcmp(key, "CONTRAST") == 0) {
      trySetContrast((int16_t)atoi(val));
    } else {
      Serial.println(F("ERR unknown key"));
      return;
    }
    refreshDisplay();
  } else if (strcmp(cmd, "SAVE") == 0) {
    saveSettings();
  } else if (strcmp(cmd, "LOAD") == 0) {
    loadSettingsAndApply();
  } else if (strcmp(cmd, "GET") == 0) {
    emitState();
  } else if (strcmp(cmd, "STATUS") == 0) {
    refreshStatusReadout();
    emitState();
  } else {
    Serial.println(F("ERR unknown command"));
  }
}

// Machine-parseable snapshot of every setting plus the last cached
// live readout, key=value pairs.
void emitState() {
  char freqBuf[10];
  formatFloat(getCurrentFreqMHz(), 2, freqBuf, sizeof(freqBuf));

  Serial.print(F("STATE FREQ="));
  Serial.print(freqBuf);
  Serial.print(F(" POWER="));
  Serial.print(settings.txPower);
  Serial.print(F(" AUDIOLEVEL="));
  Serial.print(settings.audioLevelMv);
  Serial.print(F(" PREEMPHASIS="));
  Serial.print(settings.preemphasis);
  Serial.print(F(" STEREO="));
  Serial.print(settings.stereo ? 1 : 0);
  Serial.print(F(" RDS="));
  Serial.print(settings.rdsEnabled ? 1 : 0);
  Serial.print(F(" RDSPI=0x"));
  Serial.print(settings.rdsPI, HEX);
  Serial.print(F(" RDSSTATION="));
  Serial.print(settings.rdsStation);
  Serial.print(F(" RDSTEXT="));
  Serial.print(settings.rdsText);
  Serial.print(F(" MUTE="));
  Serial.print(settings.muted ? 1 : 0);
  Serial.print(F(" CONTRAST="));
  Serial.print(settings.contrast);
  Serial.print(F(" TXDBUV="));
  Serial.print(fm.currdBuV);
  Serial.print(F(" ANTCAP="));
  Serial.print(fm.currAntCap);
  Serial.print(F(" NOISE="));
  Serial.print(fm.currNoiseLevel);
  Serial.print(F(" ASQ="));
  Serial.print(fm.currASQ);
  Serial.print(F(" INLEVEL="));
  Serial.print(fm.currInLevel);
  Serial.print(F(" CONN="));
  Serial.print(checkConnection() ? 1 : 0);
  Serial.print(F(" DIRTY="));
  Serial.println(dirty ? 1 : 0);
}

// ============================================================
// EEPROM persistence
// ============================================================
void defaultSettings() {
  settings.magic = EEPROM_MAGIC;
  settings.structSize = sizeof(Settings);
  settings.freqUnits = 8970;     // 89.70 MHz
  settings.txPower = 115;        // dBuV
  settings.audioLevelMv = 636;   // chip default
  settings.preemphasis = 1;      // 50us (Europe) - matches prior project defaults
  settings.stereo = true;
  settings.rdsEnabled = false;
  settings.muted = false;
  settings.contrast = 40;
  settings.rdsPI = 0xADAF;
  safeStrncpy(settings.rdsStation, "MyRadio", sizeof(settings.rdsStation));
  settings.rdsText[0] = '\0';
}

void logSettings(const __FlashStringHelper* label) {
  Serial.println(label);
  Serial.print(F("  FREQ:   ")); Serial.print(getCurrentFreqMHz()); Serial.println(F(" MHz"));
  Serial.print(F("  POWER:  ")); Serial.print(settings.txPower); Serial.println(F(" dBuV"));
  Serial.print(F("  AUDIOLEVEL: ")); Serial.print(settings.audioLevelMv); Serial.println(F(" mV"));
  Serial.print(F("  PREEMPHASIS: ")); Serial.println(settings.preemphasis == 0 ? F("75us") : F("50us"));
  Serial.print(F("  STEREO: ")); Serial.println(settings.stereo ? F("YES") : F("NO"));
  Serial.print(F("  RDS:    ")); Serial.println(settings.rdsEnabled ? F("ON") : F("OFF"));
  Serial.print(F("  RDS PI: 0x")); Serial.println(settings.rdsPI, HEX);
  Serial.print(F("  RDS PS: ")); Serial.println(settings.rdsStation);
  Serial.print(F("  RDS TEXT: ")); Serial.println(settings.rdsText);
  Serial.print(F("  MUTED:  ")); Serial.println(settings.muted ? F("YES") : F("NO"));
  Serial.print(F("  CONTRAST: ")); Serial.println(settings.contrast);
}

void saveSettings() {
  settings.magic = EEPROM_MAGIC;
  settings.structSize = sizeof(Settings);
  EEPROM.put(EEPROM_ADDR, settings);
  dirty = false;
  Serial.println(F("  [EEPROM] Settings saved"));
  refreshDisplay();
  emitState();
}

void loadSettingsAndApply() {
  Settings loaded;
  EEPROM.get(EEPROM_ADDR, loaded);
  if (loaded.magic == EEPROM_MAGIC && loaded.structSize == sizeof(Settings)) {
    settings = loaded;
    Serial.println(F("  [EEPROM] Loaded saved settings"));
  } else {
    defaultSettings();
    Serial.println(F("  [EEPROM] No valid saved settings, using defaults"));
  }
  applyAllSettingsToChip();
  dirty = false;
  logSettings(F("  [SETTINGS] Now active:"));
  refreshDisplay();
  emitState();
}

void applyAllSettingsToChip() {
  // Ramp TX power rather than jumping straight to the saved value:
  // apply the chip's minimum power first, let it settle briefly,
  // then step up to the real setting. This avoids drawing the RF
  // stage's peak current right at the moment other settings (RDS
  // engine init, property writes) are also being pushed over I2C -
  // helpful headroom on a weak/marginal 5V supply where a current
  // spike right after connecting could brown out the rail again.
  fm.setTXpower(FM_BOOT_SAFE_TXPOWER);
  delay(50);
  fm.setTXpower(settings.txPower);

  fm.tuneFM(settings.freqUnits);
  fm.setProperty(SI4713_PROP_TX_PREEMPHASIS, settings.preemphasis);
  fm.setProperty(SI4713_PROP_TX_LINE_LEVEL_INPUT_LEVEL, settings.audioLevelMv);
  fm.setProperty(SI4713_PROP_TX_LINE_INPUT_MUTE, settings.muted ? 0x0003 : 0x0000);
  applyComponentFlags();

  fm.beginRDS(settings.rdsPI);
  if (strlen(settings.rdsStation) > 0) sendRDSStationPadded(settings.rdsStation);
  if (strlen(settings.rdsText) > 0) sendRDSTextPadded(settings.rdsText);
  lastRdsTextSendMs = millis(); // don't let the boot-time push count against the queue's rate limit

  applyContrast();
}

// ============================================================
// Display
// ============================================================
void refreshDisplay() {
  char line1[MAX_DISPLAY] = "";
  char numBuf[10] = "";

  switch (currentMode) {
    case MODE_FREQ: {
      formatFloat(getCurrentFreqMHz(), 2, numBuf, sizeof(numBuf));
      snprintf(line1, MAX_DISPLAY, "FREQ %sMHz%s", numBuf, dirty ? "*" : "");
      break;
    }
    case MODE_POWER: {
      snprintf(line1, MAX_DISPLAY, "POWER %ddBuV%s", settings.txPower, dirty ? "*" : "");
      break;
    }
    case MODE_AUDIOLEVEL: {
      snprintf(line1, MAX_DISPLAY, "AUDIOLVL %dmV%s", settings.audioLevelMv, dirty ? "*" : "");
      break;
    }
    case MODE_PREEMPHASIS: {
      snprintf(line1, MAX_DISPLAY, "PREEMPH %s%s",
        settings.preemphasis == 0 ? "75us" : "50us", dirty ? "*" : "");
      break;
    }
    case MODE_STEREO: {
      snprintf(line1, MAX_DISPLAY, "AUDIO %s%s",
        settings.stereo ? "STEREO" : "MONO", dirty ? "*" : "");
      break;
    }
    case MODE_RDS: {
      snprintf(line1, MAX_DISPLAY, "RDS:%s PI:%04X%s",
        settings.rdsEnabled ? "ON" : "OFF", settings.rdsPI, dirty ? "*" : "");
      break;
    }
    case MODE_STATUS: {
      snprintf(line1, MAX_DISPLAY, "PWR:%ddBuV N:%d",
        fm.currdBuV, fm.currNoiseLevel);
      break;
    }
    case MODE_CONTRAST: {
      snprintf(line1, MAX_DISPLAY, "CONTRAST %d%s", settings.contrast, dirty ? "*" : "");
      break;
    }
  }

  if (settings.muted) {
    int len = strlen(line1);
    const char* tag = " MUTED";
    int tagLen = strlen(tag);
    if (len + tagLen <= 16) {
      strcat(line1, tag);
    } else if (len < 16) {
      line1[len] = 'M';
      line1[len + 1] = '\0';
    }
  }

  int len = strlen(line1);
  while (len < 16 && len < MAX_DISPLAY-1) line1[len++] = ' ';
  line1[16] = '\0';

  if (strcmp(line1, lastLine1) != 0) {
    smartPrintLCD(0, line1);
    safeStrncpy(lastLine1, line1, MAX_DISPLAY);
  }

  buildMarquee();
  scrollOffset = 0;
  lastScrollMs = millis();
}

void buildMarquee() {
  char freqBuf[10];
  formatFloat(getCurrentFreqMHz(), 2, freqBuf, sizeof(freqBuf));

  snprintf(marquee, MARQUEE_SIZE,
    "FREQ:%sMHz POWER:%ddBuV AUDIOLVL:%dmV PREEMPH:%s AUDIO:%s RDS:%s PI:%04X PS:%s MUTE:%s CONTRAST:%d CONN:%s" SCROLL_GAP,
    freqBuf,
    settings.txPower,
    settings.audioLevelMv,
    settings.preemphasis == 0 ? "75us" : "50us",
    settings.stereo ? "STEREO" : "MONO",
    settings.rdsEnabled ? "ON" : "OFF",
    settings.rdsPI,
    settings.rdsStation,
    settings.muted ? "ON" : "OFF",
    settings.contrast,
    checkConnection() ? "YES" : "NO");

  marqueeLen = strlen(marquee);
  if (marqueeLen == 0) marqueeLen = 1;
}

void updateScrollDisplay() {
  char line2[MAX_DISPLAY] = "";

  if (strlen(entryBuffer) > 0) {
    snprintf(line2, MAX_DISPLAY, "Set:%s_", entryBuffer);
  } else {
    if (millis()-lastScrollMs >= SCROLL_INTERVAL_MS) {
      lastScrollMs = millis();
      scrollOffset = (scrollOffset + 1) % marqueeLen;
    }
    if (marqueeLen <= 16) {
      safeStrncpy(line2, marquee, MAX_DISPLAY);
    } else {
      for (int i = 0; i < 16; i++) {
        line2[i] = marquee[(scrollOffset + i) % marqueeLen];
      }
      line2[16] = '\0';
    }
  }

  int len = strlen(line2);
  while (len < 16 && len < MAX_DISPLAY-1) line2[len++] = ' ';
  line2[16] = '\0';

  if (strcmp(line2, lastLine2) != 0) {
    smartPrintLCD(1, line2);
    safeStrncpy(lastLine2, line2, MAX_DISPLAY);
  }
}

void smartPrintLCD(int row, const char* text) {
  const char* last = (row == 0) ? lastLine1 : lastLine2;
  for (int i = 0; i < 16; i++) {
    char nc = (i < (int)strlen(text)) ? text[i] : ' ';
    char oc = (i < (int)strlen(last)) ? last[i] : ' ';
    if (nc != oc) {
      lcd.setCursor(i, row);
      lcd.print(nc);
    }
  }
}

// ============================================================
int freeRam() {
  extern int __heap_start, *__brkval;
  int v;
  return (int)&v - (__brkval == 0 ? (int)&__heap_start : (int)__brkval);
}
