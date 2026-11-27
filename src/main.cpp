/*
 * RIRAOSAN
 *
 * Licensed under the MIT License
 */
#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <StackChan-BSP.h>
#include <Avatar.h>
#include <SanoTTS.h>
#include <SanoTTSSpeakerM5.h>
#include <ArduinoJson.h>
#include <ChatGPT.hpp>



#define SD_CS          4
#define SD_MOSI       37
#define SD_MISO       35
#define SD_SCK        36
#define I2S_DOUT      13
#define I2S_BCLK      34
#define I2S_LRC       33

using namespace m5avatar;

static const char *TAG = "MAIN";

//for 2.4GHz WiFi
String ssid =     "俺のiPhone";
String password = "room03601";

/**
 * @brief
 * Angle unit: 10 = 1 degrees, Speed range: 0~1000
 * Range X: -1280 ~ 1280 (-128° ~ 128°), Range Y: 0 ~ 900 (0° ~ 90°)
 *
 */
struct Keyframe_t {
    int x             = 0;
    int y             = 0;
    int speed         = 500;
    uint32_t interval = 0;
};

/* Move around */
std::vector<Keyframe_t> dance_1 = {
    {0, 0, 500, 1000},      // Home, 1s
    {600, 200, 800, 500},   // Left, fast
    {-600, 200, 800, 500},  // Right, fast
    {600, 200, 800, 500},   // Left, fast
    {-600, 200, 800, 500},  // Right, fast
    {0, 800, 900, 400},     // Look Up
    {0, 0, 900, 400},       // Look Down
    {0, 800, 900, 400},     // Look Up
    {0, 0, 900, 400},       // Look Down
    {800, 700, 700, 500},   // Top Left
    {-800, 700, 700, 500},  // Top Right
    {800, 700, 700, 500},   // Top Left
    {-800, 700, 700, 500},  // Top Right
    {0, 0, 500, 1000}       // Back Home
};

/* Shake */
std::vector<Keyframe_t> dance_2 = {
    {0, 0, 500, 1000},    // Home
    {300, 0, 750, 250},   // Shake Left
    {-300, 0, 750, 250},  // Shake Right
    {300, 0, 750, 250},   // Shake Left
    {-300, 0, 750, 250},  // Shake Right
    {300, 0, 750, 250},   // Shake Left
    {-300, 0, 750, 250},  // Shake Right
    {0, 0, 500, 1000}     // Back Home
};

/* Nod */
std::vector<Keyframe_t> dance_3 = {
    {0, 0, 500, 1000},   // Home
    {0, 350, 900, 250},  // Nod Up
    {0, 0, 900, 250},    // Nod Down
    {0, 350, 900, 250},  // Nod Up
    {0, 0, 900, 250},    // Nod Down
    {0, 350, 900, 250},  // Nod Up
    {0, 0, 900, 250},    // Nod Down
    {0, 0, 500, 500}     // Back Home
};

std::vector<std::vector<Keyframe_t>*> dances = {
    //&dance_1,
    &dance_2,
    &dance_3,
};

static const float kMouthRefRms = 2500.0f;

class LipSyncSpeaker : public SanoTTSSpeakerM5 {
public:
  bool beginUtterance(size_t n) override {
    m_playing = false;
    m_head = m_tail = 0;
    m_written = 0;
    return SanoTTSSpeakerM5::beginUtterance(n);
  }
  bool prerollPush(const int16_t* pcm, size_t n) override {
    push(pcm, n);
    return SanoTTSSpeakerM5::prerollPush(pcm, n);
  }
  bool start() override {
    m_t0 = millis();
    m_playing = true;
    return SanoTTSSpeakerM5::start();
  }
  bool write(const int16_t* pcm, size_t n) override {
    push(pcm, n);                       /* write() はキューが空くまでブロックするので先に記録 */
    return SanoTTSSpeakerM5::write(pcm, n);
  }
  void stop() override {
    SanoTTSSpeakerM5::stop();           /* 鳴り終わるまで待ってから */
    m_playing = false;
  }

  /* 今この瞬間に鳴っているチャンクの口の開き具合 (0..1)。loop() から呼ぶ。 */
  float mouthOpenRatio() {
    if (!m_playing) return 0.0f;
    const uint32_t pos = (uint32_t)((uint64_t)(millis() - m_t0) * SanoTTS::kSampleRate / 1000);
    while (m_head != m_tail && m_ring[m_head].end <= pos) m_head = (m_head + 1) % kRing;
    if (m_head == m_tail || m_ring[m_head].start > pos) return 0.0f;
    return m_ring[m_head].level;
  }

private:
  struct Entry { uint32_t start, end; float level; };
  /* 書き手（TTS タスク）は再生より数チャンク先行するだけなので 32 で足りる */
  static const size_t kRing = 32;

  void push(const int16_t* pcm, size_t n) {
    uint64_t sq = 0;
    for (size_t i = 0; i < n; ++i) sq += (int32_t)pcm[i] * (int32_t)pcm[i];
    const float rms = n ? sqrtf((float)sq / (float)n) : 0.0f;
    float level = rms / kMouthRefRms;
    if (level > 1.0f) level = 1.0f;

    const size_t next = (m_tail + 1) % kRing;
    if (next == m_head) return;         /* 満杯なら捨てる（起きない想定） */
    m_ring[m_tail] = { m_written, (uint32_t)(m_written + n), level };
    m_written += n;
    m_tail = next;
  }

  Entry m_ring[kRing];
  volatile size_t m_head = 0, m_tail = 0;   /* 書き手 1 / 読み手 1 */
  uint32_t m_written = 0;
  uint32_t m_t0 = 0;
  volatile bool m_playing = false;
};

SanoTTS tts;
LipSyncSpeaker spk;
Avatar avatar;

WiFiClientSecure client;
ChatGPT<WiFiClientSecure> chatGPT_Client(&client, "v1", "<OpenAI_API_KEY>", 60000);

static const char* kLines[] = {
  "こんにちは。私はスタックチャンです。",
  "今日は良い天気ですね。",
  "電池の残量は八十五パーセントです。",
  "今日の降水確率はゼロパーセントです。",
  "画面をタッチすると、次の文を喋ります。",
};
static const size_t kNumLines = sizeof(kLines) / sizeof(kLines[0]);
static const char* kKanaLine = "きょ][おわよ][いて][んきです°ね";

static QueueHandle_t g_queue;           /* const char* を積む */

static void ttsTask(void*) {
  const char* text;
  for (;;) {
    if (xQueueReceive(g_queue, &text, portMAX_DELAY) != pdTRUE) continue;
    avatar.setSpeechText(text);
    if (!tts.say(text)) Serial.println(tts.lastError());
    else Serial.printf("%s (%u samples, absmax %d)\n", text,
                       (unsigned)tts.samples(), (int)tts.absmax());
    avatar.setSpeechText("");
  }
}

static void say(const char* text) {
  xQueueSend(g_queue, &text, 0);        /* 喋っている最中なら後回し（最大 4 件） */
}

static int dance_index = 0;

static int flag = 0;

bool g_isServoTaskRunning = false;

void servo(void *args)
{
  float gazeX, gazeY;
  DriveContext *ctx = (DriveContext *)args;
  Avatar *avatar = ctx->getAvatar();

  for (;;)
  {
    if(g_isServoTaskRunning) {
      avatar->getGaze(&gazeY, &gazeX);

      M5StackChan.Motion.move(90 + (int)(120.0 * gazeX), 90 + (int)(120.0 * gazeY) , 500);
      delay(1000);

      if(flag == 1){
        M5StackChan.Motion.move(90, 90, 500);
        delay(500);
        flag = 0;
      }
    }
    delay(1);
  }
}

void exampleTextQuestion() {
  /*
  model: Model to use for generating the response (e.g., "gpt-4o", "gpt-3.5-turbo").
  role: Role of the message sender (e.g., "user" or "assistant").
  content: Content of the message to send.
  max_tokens: Maximum number of tokens to generate in the response.
  content_only: Flag indicating whether to extract only the content of the response. (e.g., true - answer only, false - full response)
  result: Reference to a String variable to store the result of the API call.
  mem_dynamic: Select whether to use dynamic memory or static memory when configuring the post body (default: dynamic memory)
  */

  String result;
  Serial.println("\n\n[ChatGPT] - Asking a Text Question");
  if (chatGPT_Client.chat_message("gpt-3.5-turbo", "user", "スタックチャンって知ってる？", 100, false, result, false))
  {
    Serial.print("[ChatGPT] Response: ");
    Serial.println(result);
  }
  else
  {
    Serial.print("[ChatGPT] Error: ");
    Serial.println(result);
  }
}

void setup()
{
  log_i("Setup");
  M5StackChan.begin();
  M5.Speaker.setVolume(200);   // 0〜255

  avatar.setSpeechFont(&fonts::efontJA_16);   /* 吹き出しを日本語で */
  avatar.init();
  avatar.addTask(servo, "servo", 4096);
  M5StackChan.Motion.setAutoAngleSyncEnabled(false);

  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.begin(ssid.c_str(), password.c_str());
  while (!WiFi.isConnected()) delay(10);
  log_i("WiFi connected");

  tts.setSpeaker(&spk);
  if (!tts.begin()) { Serial.println(tts.lastError()); return; }
  Serial.printf("kanji: %s\n", tts.kanjiReady() ? "ready" : "NOT ready (dict missing)");

  g_queue = xQueueCreate(4, sizeof(const char*));
  xTaskCreatePinnedToCore(ttsTask, "tts", 16384, nullptr, 2, nullptr, PRO_CPU_NUM);

  say(tts.kanjiReady() ? kLines[0] : kKanaLine);

  exampleTextQuestion();
}

void loop()
{
    M5StackChan.update();
    if (M5StackChan.TouchSensor.wasPressed()) {
        g_isServoTaskRunning = false;
        delay(200);
        log_i("enter1");

        for (const auto& frame : *dances[dance_index]) {
            M5StackChan.Motion.move(frame.x, frame.y, frame.speed);
            delay(frame.interval);
        }

        dance_index = (dance_index + 1) % dances.size();
    }

    static size_t idx = 1;
    auto t = M5.Touch.getDetail();

    if(t.wasPressed()){
        say(tts.kanjiReady() ? kLines[idx] : kKanaLine);
        idx = (idx + 1) % kNumLines;
        flag = 1;
    }

    g_isServoTaskRunning = true;

    delay(1);
}
