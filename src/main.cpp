#include <Arduino.h>
/*
  Smart Home - NodeMCU ESP8266
  Điều khiển đèn, quạt qua MQTT; tự động theo ánh sáng, nhiệt độ, tiếng vỗ tay và hẹn giờ.

  D0: LED        D3: DHT11      D5: relay quạt   D6: KY-038 (DO)
  A0: quang trở  D4/D7/D8: DS1302 (DAT/CLK/RST)
*/

#define SIMULATION 0 // 1: mô phỏng Tinkered, 0: mạch thật

#if SIMULATION
const char *WIFI_SSID = "Tinkered-GUEST";
const char *WIFI_PASS = "";
#else
const char *WIFI_SSID = "your-wifi-name";
const char *WIFI_PASS = "your-wifi-password";
#endif

const char *MQTT_HOST = "broker.hivemq.com";
const uint16_t MQTT_PORT = 1883;
#define TOPIC_BASE "smarthome/ndtduc"

#define RELAY_ACTIVE_HIGH 1 // 0 nếu relay kích mức thấp
#define SOUND_ACTIVE HIGH

#define HW_TEST 0 // 1: kiểm tra từng thiết bị, không dùng WiFi

const float FAN_ON_TEMP = 32.0;
const float FAN_OFF_TEMP = 30.0;
const int LDR_DARK = 100;
const int LDR_BRIGHT = 180;

#include <ESP8266WiFi.h>
#include <PubSubClient.h>
#include <Wire.h>
#include <RTClib.h>
#include <DHT.h>
#include <time.h>

#define PIN_LIGHT D0
#define PIN_DHT D3
#define PIN_RELAY D5
#define PIN_SOUND D6
#define PIN_LDR A0
#define PIN_RTC_DAT D4
#define PIN_RTC_CLK D7
#define PIN_RTC_RST D8

#if !SIMULATION
// DS1302, giao tiếp 3 dây
class RTC_DS1302
{
public:
  bool begin()
  {
    digitalWrite(PIN_RTC_RST, LOW);
    pinMode(PIN_RTC_RST, OUTPUT);
    digitalWrite(PIN_RTC_CLK, LOW);
    pinMode(PIN_RTC_CLK, OUTPUT);
    pinMode(PIN_RTC_DAT, INPUT);
    writeReg(0x8E, 0x00); // tắt chống ghi
    writeReg(0xC0, 0xA5);
    return readReg(0xC1) == 0xA5;
  }
  bool isrunning()
  {
    uint8_t sec = readReg(0x81);
    return !(sec & 0x80) && fromBcd(sec) < 60;
  }
  void adjust(const DateTime &t)
  {
    writeReg(0x8E, 0x00);
    writeReg(0x80, 0x80);
    writeReg(0x82, toBcd(t.minute()));
    writeReg(0x84, toBcd(t.hour()));
    writeReg(0x86, toBcd(t.day()));
    writeReg(0x88, toBcd(t.month()));
    writeReg(0x8A, toBcd(t.dayOfTheWeek() == 0 ? 7 : t.dayOfTheWeek()));
    writeReg(0x8C, toBcd(t.year() - 2000));
    writeReg(0x80, toBcd(t.second()));
  }
  DateTime now()
  {
    uint8_t b[7];
    start(0xBF); // đọc liền 7 thanh ghi thời gian
    for (uint8_t i = 0; i < 7; i++)
      b[i] = readByte();
    stop();
    return DateTime(2000 + fromBcd(b[6]), fromBcd(b[4] & 0x1F), fromBcd(b[3] & 0x3F),
                    fromBcd(b[2] & 0x3F), fromBcd(b[1] & 0x7F), fromBcd(b[0] & 0x7F));
  }

private:
  static uint8_t toBcd(uint8_t v) { return ((v / 10) << 4) | (v % 10); }
  static uint8_t fromBcd(uint8_t v) { return ((v >> 4) & 0x0F) * 10 + (v & 0x0F); }
  void clockPulse()
  {
    digitalWrite(PIN_RTC_CLK, HIGH);
    delayMicroseconds(2);
    digitalWrite(PIN_RTC_CLK, LOW);
    delayMicroseconds(2);
  }
  void writeByte(uint8_t v, bool thenRead = false)
  {
    pinMode(PIN_RTC_DAT, OUTPUT);
    for (uint8_t i = 0; i < 8; i++)
    {
      digitalWrite(PIN_RTC_DAT, v & 0x01);
      v >>= 1;
      delayMicroseconds(1);
      digitalWrite(PIN_RTC_CLK, HIGH);
      delayMicroseconds(2);
      if (i == 7 && thenRead)
        pinMode(PIN_RTC_DAT, INPUT); // nhả DAT trước khi DS1302 trả dữ liệu
      digitalWrite(PIN_RTC_CLK, LOW);
      delayMicroseconds(2);
    }
  }
  uint8_t readByte()
  {
    uint8_t v = 0;
    for (uint8_t i = 0; i < 8; i++)
    {
      if (digitalRead(PIN_RTC_DAT))
        v |= 1 << i;
      clockPulse();
    }
    return v;
  }
  void start(uint8_t cmd)
  {
    digitalWrite(PIN_RTC_CLK, LOW);
    digitalWrite(PIN_RTC_RST, HIGH);
    delayMicroseconds(4);
    writeByte(cmd, cmd & 0x01);
  }
  void stop()
  {
    digitalWrite(PIN_RTC_RST, LOW);
    delayMicroseconds(4);
    pinMode(PIN_RTC_DAT, INPUT);
  }
  uint8_t readReg(uint8_t cmd)
  {
    start(cmd);
    uint8_t v = readByte();
    stop();
    return v;
  }
  void writeReg(uint8_t cmd, uint8_t v)
  {
    start(cmd);
    writeByte(v);
    stop();
  }
};
#endif

WiFiClient wifiClient;
PubSubClient mqtt(wifiClient);
#if SIMULATION
RTC_DS3231 rtc;
#else
RTC_DS1302 rtc;
#endif
DHT dht(PIN_DHT, DHT11);

bool rtcOk = false;

bool lightOn = false, lightAuto = true;
bool fanOn = false, fanAuto = true;

float temp = NAN, hum = NAN;
int ldrValue = 0;
bool isDark = false;

// Phút trong ngày, -1 = không hẹn
int lightOnMin = -1, lightOffMin = -1, fanOnMin = -1, fanOffMin = -1;
int lastSchedMinute = -1;

volatile unsigned long lastEdgeAt = 0;
volatile unsigned long firstClapAt = 0;
volatile uint8_t clapCount = 0;
volatile bool clapDouble = false;
bool soundPrev = false;

String eventText;
bool eventPending = false;

unsigned long lastMqttTry = 0, lastSensorPub = 0, lastDht = 0;
bool ntpSynced = false;
unsigned long ntpStartedAt = 0;

int pubLight = -1, pubFan = -1, pubLightMode = -1, pubFanMode = -1, pubMinute = -1;

String topic(const char *sub) { return String(TOPIC_BASE) + "/" + sub; }

void publish(const char *sub, const String &payload, bool retained = true)
{
  if (mqtt.connected())
    mqtt.publish(topic(sub).c_str(), payload.c_str(), retained);
}

uint32_t clockUnix = 0;
unsigned long clockReadAt = 0;
bool clockValid = false;

DateTime nowTime()
{
  if (!rtcOk)
    return DateTime(2026, 1, 1, 0, 0, 0) + TimeSpan(millis() / 1000);
  if (!clockValid || millis() - clockReadAt >= 1000)
  {
    clockUnix = rtc.now().unixtime();
    clockReadAt = millis();
    clockValid = true;
  }
  return DateTime(clockUnix);
}

String timeStamp()
{
  DateTime t = nowTime();
  char buf[32];
  snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d:%02d",
           t.year(), t.month(), t.day(), t.hour(), t.minute(), t.second());
  return String(buf);
}

void notify(const char *text)
{
  DateTime t = nowTime();
  char buf[12];
  snprintf(buf, sizeof(buf), "%02d:%02d ", t.hour(), t.minute());
  eventText = String(buf) + text;
  eventPending = true;
}

// "HH:MM-HH:MM" hoặc "off"
bool parseSchedule(String s, int &onMin, int &offMin)
{
  s.trim();
  if (s.equalsIgnoreCase("off"))
  {
    onMin = offMin = -1;
    return true;
  }
  int h1, m1, h2, m2;
  if (sscanf(s.c_str(), "%d:%d-%d:%d", &h1, &m1, &h2, &m2) == 4 &&
      h1 >= 0 && h2 >= 0 && m1 >= 0 && m2 >= 0 &&
      h1 < 24 && h2 < 24 && m1 < 60 && m2 < 60)
  {
    onMin = h1 * 60 + m1;
    offMin = h2 * 60 + m2;
    return true;
  }
  return false;
}

void readSensors()
{
  // Đọc A0 liên tục làm ESP8266 không vào được WiFi nên chỉ đọc 5 lần/giây
  static unsigned long lastLdr = 0;
  if (millis() - lastLdr >= 200)
  {
    lastLdr = millis();
#if SIMULATION
    ldrValue = analogRead(PIN_LDR);
#else
    ldrValue = 1023 - analogRead(PIN_LDR); // tối thì A0 cao, đảo lại để lớn = sáng
#endif
    if (isDark && ldrValue > LDR_BRIGHT)
      isDark = false;
    else if (!isDark && ldrValue < LDR_DARK)
      isDark = true;
  }

  if (millis() - lastDht >= 2000)
  {
    lastDht = millis();
    float t = dht.readTemperature();
    float h = dht.readHumidity();
    if (!isnan(t))
      temp = t;
    if (!isnan(h))
      hum = h;
  }
}

// Các xung cách nhau dưới 150 ms là cùng một tiếng vỗ
void IRAM_ATTR soundEdge(unsigned long now)
{
  bool newClap = now - lastEdgeAt > 150;
  lastEdgeAt = now;
  if (!newClap)
    return;
  if (clapCount == 0 || now - firstClapAt > 1000)
  {
    clapCount = 1;
    firstClapAt = now;
  }
  else
  {
    clapCount = 0;
    clapDouble = true;
  }
}

void IRAM_ATTR onSound() { soundEdge(millis()); }

void handleClap()
{
  bool s = digitalRead(PIN_SOUND) == SOUND_ACTIVE;
  if (s && !soundPrev)
  {
    noInterrupts();
    soundEdge(millis());
    interrupts();
  }
  soundPrev = s;

  if (!clapDouble)
    return;
  clapDouble = false;
  lightAuto = false;
  lightOn = !lightOn;
  notify(lightOn ? "Vỗ tay 2 lần: đèn BẬT" : "Vỗ tay 2 lần: đèn TẮT");
  Serial.println("[CLAP] Dao den luc " + timeStamp());
}

void handleSchedule()
{
  DateTime t = nowTime();
  int m = t.hour() * 60 + t.minute();
  if (m == lastSchedMinute)
    return;
  lastSchedMinute = m;
  if (m == lightOnMin)
  {
    lightAuto = false;
    lightOn = true;
    notify("Hẹn giờ: đèn BẬT");
  }
  if (m == lightOffMin)
  {
    lightAuto = false;
    lightOn = false;
    notify("Hẹn giờ: đèn TẮT");
  }
  if (m == fanOnMin)
  {
    fanAuto = false;
    fanOn = true;
    notify("Hẹn giờ: quạt BẬT");
  }
  if (m == fanOffMin)
  {
    fanAuto = false;
    fanOn = false;
    notify("Hẹn giờ: quạt TẮT");
  }
}

void updateDevices()
{
  if (lightAuto)
    lightOn = isDark;

  if (fanAuto && !isnan(temp))
  {
    if (temp >= FAN_ON_TEMP)
      fanOn = true;
    else if (temp <= FAN_OFF_TEMP)
      fanOn = false;
  }

  digitalWrite(PIN_LIGHT, lightOn ? HIGH : LOW);
  digitalWrite(PIN_RELAY, (RELAY_ACTIVE_HIGH ? fanOn : !fanOn) ? HIGH : LOW);
}

void onMqtt(char *tp, byte *payload, unsigned int len)
{
  String t(tp), p;
  for (unsigned int i = 0; i < len; i++)
    p += (char)payload[i];
  p.trim();
  String cmd = p;
  cmd.toUpperCase();
  Serial.printf("[MQTT] %s = %s\n", tp, p.c_str());

  if (t == topic("light/set"))
  {
    if (cmd == "AUTO")
      lightAuto = true;
    else if (cmd == "ON" || cmd == "OFF")
    {
      lightAuto = false;
      lightOn = (cmd == "ON");
    }
  }
  else if (t == topic("fan/set"))
  {
    if (cmd == "AUTO")
      fanAuto = true;
    else if (cmd == "ON" || cmd == "OFF")
    {
      fanAuto = false;
      fanOn = (cmd == "ON");
    }
  }
  else if (t == topic("light/schedule"))
  {
    if (parseSchedule(p, lightOnMin, lightOffMin))
    {
      lastSchedMinute = -1;
      publish("light/schedule/state", p);
    }
  }
  else if (t == topic("fan/schedule"))
  {
    if (parseSchedule(p, fanOnMin, fanOffMin))
    {
      lastSchedMinute = -1;
      publish("fan/schedule/state", p);
    }
  }
}

void handleNetwork()
{
  static unsigned long lastWifiLog = 0;
  static bool wifiWasOk = false;
  if (WiFi.status() != WL_CONNECTED)
  {
    wifiWasOk = false;
    if (millis() - lastWifiLog > 5000)
    {
      lastWifiLog = millis();
      Serial.printf("[WIFI] Chua ket noi, ma %d\n", WiFi.status());
    }
    return;
  }
  if (!wifiWasOk)
  {
    wifiWasOk = true;
    Serial.print("[WIFI] Da ket noi, IP ");
    Serial.println(WiFi.localIP());
  }

  if (!ntpSynced)
  {
    if (!ntpStartedAt)
    {
      configTime(0, 0, "pool.ntp.org", "time.google.com");
      ntpStartedAt = millis();
    }
    time_t now = time(nullptr);
    if (now > 1700000000)
    {
      ntpSynced = true;
      if (rtcOk)
        rtc.adjust(DateTime((uint32_t)(now + 7 * 3600))); // UTC+7
      clockValid = false;
      pubMinute = -1;
      Serial.println("[NTP] Da dong bo gio");
    }
    else if (millis() - ntpStartedAt > 30000)
    {
      ntpSynced = true;
    }
  }

  if (!mqtt.connected())
  {
    if (millis() - lastMqttTry < 5000)
      return;
    lastMqttTry = millis();
    String id = "esp8266-" + String(ESP.getChipId(), HEX);
    if (mqtt.connect(id.c_str(), topic("status").c_str(), 0, true, "offline"))
    { // last will: offline
      Serial.println("[MQTT] Da ket noi");
      mqtt.publish(topic("status").c_str(), "online", true);
      mqtt.subscribe(topic("+/set").c_str());
      mqtt.subscribe(topic("light/schedule").c_str());
      mqtt.subscribe(topic("fan/schedule").c_str());
      pubLight = pubFan = pubLightMode = pubFanMode = pubMinute = -1;
      lastSensorPub = 0;
    }
    else
    {
      Serial.printf("[MQTT] Ket noi that bai, ma loi %d\n", mqtt.state());
    }
    return;
  }
  mqtt.loop();

  if (pubLight != lightOn)
  {
    pubLight = lightOn;
    publish("light", lightOn ? "ON" : "OFF");
  }
  if (pubFan != fanOn)
  {
    pubFan = fanOn;
    publish("fan", fanOn ? "ON" : "OFF");
  }
  if (pubLightMode != lightAuto)
  {
    pubLightMode = lightAuto;
    publish("light/mode", lightAuto ? "AUTO" : "MANUAL");
  }
  if (pubFanMode != fanAuto)
  {
    pubFanMode = fanAuto;
    publish("fan/mode", fanAuto ? "AUTO" : "MANUAL");
  }

  DateTime t = nowTime();
  if (pubMinute != t.minute())
  {
    pubMinute = t.minute();
    char buf[8];
    snprintf(buf, sizeof(buf), "%02d:%02d", t.hour(), t.minute());
    publish("time", buf);
  }

  if (eventPending)
  {
    eventPending = false;
    publish("event", eventText);
  }

  if (!lastSensorPub || millis() - lastSensorPub > 10000)
  {
    lastSensorPub = millis();
    if (!isnan(temp))
      publish("temp", String(temp, 1));
    if (!isnan(hum))
      publish("hum", String(hum, 0));
    publish("light_level", String(map(ldrValue, 0, 1023, 0, 100)));
  }
}

#if HW_TEST && !SIMULATION
volatile unsigned long testSoundEdges = 0;
void IRAM_ATTR testOnSound()
{
  static unsigned long lastEdge = 0;
  unsigned long now = millis();
  if (now - lastEdge > 150)
    testSoundEdges++;
  lastEdge = now;
}

void hwTestSetup()
{
  Serial.begin(115200);
  delay(300);
  Serial.println("\n\n===== TEST PHAN CUNG =====");
  WiFi.mode(WIFI_OFF);
  pinMode(PIN_LIGHT, OUTPUT);
  pinMode(PIN_RELAY, OUTPUT);
  pinMode(PIN_SOUND, INPUT);
  attachInterrupt(digitalPinToInterrupt(PIN_SOUND), testOnSound, SOUND_ACTIVE == HIGH ? RISING : FALLING);
  dht.begin();

  rtcOk = rtc.begin();
  if (!rtcOk)
    Serial.println("[RTC]  LOI: kiem tra DAT->D4, CLK->D7, RST->D8, VCC->3V3");
  else
  {
    Serial.println("[RTC]  DS1302 OK");
    if (!rtc.isrunning())
    {
      rtc.adjust(DateTime(F(__DATE__), F(__TIME__)));
      Serial.println("[RTC]  Dong ho dang dung -> da dat gio va cho chay");
    }
  }
  Serial.println("Moi giay 1 dong: gio RTC | nhiet do, do am | anh sang A0 | so tieng | LED, relay\n");
}

void hwTestLoop()
{
  static unsigned long last = 0;
  static int tick = 0;
  if (millis() - last < 1000)
    return;
  last = millis();
  tick++;

  bool led = tick % 2;
  bool relay = (tick / 3) % 2;
  digitalWrite(PIN_LIGHT, led ? HIGH : LOW);
  digitalWrite(PIN_RELAY, (RELAY_ACTIVE_HIGH ? relay : !relay) ? HIGH : LOW);

  DateTime t = rtcOk ? rtc.now() : DateTime(2000, 1, 1, 0, 0, 0);
  float tc = dht.readTemperature();
  float h = dht.readHumidity();
  int a0 = analogRead(PIN_LDR);

  if (rtcOk)
    Serial.printf("%02d:%02d:%02d | ", t.hour(), t.minute(), t.second());
  else
    Serial.print("RTC LOI  | ");
  if (isnan(tc))
    Serial.print("DHT11 LOI    | ");
  else
    Serial.printf("%4.1fC %3.0f%% | ", tc, h);
  Serial.printf("A0 %4d | tieng %lu | LED %s, relay %s\n", a0, testSoundEdges,
                led ? "BAT" : "tat", relay ? "BAT" : "tat");
}
#endif

void setup()
{
#if HW_TEST && !SIMULATION
  hwTestSetup();
  return;
#endif
  pinMode(PIN_RELAY, OUTPUT);
  digitalWrite(PIN_RELAY, RELAY_ACTIVE_HIGH ? LOW : HIGH);
  pinMode(PIN_LIGHT, OUTPUT);
  digitalWrite(PIN_LIGHT, LOW);

  Serial.begin(115200);
  pinMode(PIN_SOUND, INPUT);
  attachInterrupt(digitalPinToInterrupt(PIN_SOUND), onSound, SOUND_ACTIVE == HIGH ? RISING : FALLING);
  Serial.println("\n[BOOT] Smart Home ESP8266");

#if SIMULATION
  Wire.begin(D2, D1);
#endif
  rtcOk = rtc.begin();
  if (rtcOk)
  {
#if SIMULATION
    if (rtc.lostPower())
      rtc.adjust(DateTime(F(__DATE__), F(__TIME__)));
#else
    if (!rtc.isrunning())
      rtc.adjust(DateTime(F(__DATE__), F(__TIME__)));
#endif
  }
  else
  {
    Serial.println("[RTC] Khong tim thay RTC");
  }

  dht.begin();

  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  mqtt.setServer(MQTT_HOST, MQTT_PORT);
  mqtt.setCallback(onMqtt);
  mqtt.setBufferSize(512);
  mqtt.setSocketTimeout(5);
}

void loop()
{
#if HW_TEST && !SIMULATION
  hwTestLoop();
  return;
#endif
  readSensors();
  handleClap();
  handleSchedule();
  updateDevices();
  handleNetwork();
  yield();
}
