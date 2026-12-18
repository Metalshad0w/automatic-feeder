//MEGA2560 (V22.1 - Relógio local, EEPROM, agendamento por tempo decorrido, horário de funcionamento configurável)
//
// O ESP8266 só corrige o relógio do Mega (T=...) e repassa comandos. A decisão de
// alimentar é do Mega, então ele continua alimentando mesmo sem WiFi/NTP.
//
// Protocolo (linhas terminadas em \n, 115200 baud, Serial3 <-> ESP8266)
//   ESP -> Mega:  T=<epoch no fuso local>   corrige o relógio (1x por minuto)
//                 SYNC                      pede o estado (ESP acabou de ligar)
//                 TIME=<1..24>              intervalo entre refeições (horas)
//                 FEED_QUANTITY=<100..5000> duração do acionamento (ms)
//                 FEED_NOW                  alimentar agora
//                 WINDOW=<inicio>,<fim>     horário de funcionamento: inicio 0..23, fim 1..24 (exclusivo), inicio < fim
//                 FEED_OPENNING=<0..180>    ângulo de abertura (opcional)
//   Mega -> ESP:  STATUS=<ultima_epoch>,<intervalo>,<duracao_ms>,<contador>,<relogio_ok>,<inicio>,<fim>
//                 (enviado ao ligar e como resposta a T=, SYNC, ajustes e alimentações)
#include <Servo.h>
#include <EEPROM.h>
#include <string.h>
#include <stdlib.h>

Servo servo;
const int servoPin = 13;

// --- Constantes de Lógica ---
const int DEFAULT_START_HOUR = 7;    // primeira hora com alimentação (inclusive): 07:00
const int DEFAULT_END_HOUR = 21;     // alimenta até 20:59 (exclusive): a partir das 21:00 só no dia seguinte

const int MIN_INTERVAL_H = 1;
const int MAX_INTERVAL_H = 24;
const int MIN_QUANTITY_MS = 100;
const int MAX_QUANTITY_MS = 5000;
const unsigned long MIN_VALID_EPOCH = 1700000000UL;   // qualquer "hora" anterior a 2023 é inválida

// --- Buffer de Char para Serial ---
const int MSG_BUFFER_SIZE = 64;
char serialBuffer[MSG_BUFFER_SIZE];
int bufferIndex = 0;
bool bufferOverflow = false;

// --- Configuração (persistida na EEPROM) ---
int feedInterval = 4;
int feedQuantityTime = 1000;
int startHour = DEFAULT_START_HOUR;  // horário de funcionamento: [startHour, endHour)
int endHour = DEFAULT_END_HOUR;      // endHour = 24 vale até 23:59
unsigned long lastFeedEpoch = 0;     // epoch local da última alimentação (0 = desconhecida)

// --- Estado em RAM ---
int feedOpeningAngle = 0;
unsigned int feedCount = 0;          // alimentações desde que o Mega ligou (o site usa p/ confirmar)
bool clockSynced = false;
unsigned long syncEpoch = 0;         // último epoch local recebido do ESP...
unsigned long syncMillis = 0;        // ...e o millis() daquele instante
unsigned long lastScheduleCheck = 0;

// --- Controle de Rotação Inversa Aleatória (1 a 3 acionamentos) ---
int feedsUntilReverse = 1;

// ----------------------------------------------------------------------
// EEPROM
// ----------------------------------------------------------------------
const uint8_t CONFIG_MAGIC = 0xA8;     // mudou junto com o formato (V22.0 usava 0xA7)

struct __attribute__((packed)) Config {
  uint8_t magic;
  uint8_t interval;
  uint16_t quantity;
  uint32_t lastFeed;
  uint8_t startHour;
  uint8_t endHour;
  uint8_t crc;
};

static_assert(sizeof(Config) == 11, "Config deve ter 11 bytes (packed)");

bool validWindow(long s, long e) {
  return s >= 0 && s <= 23 && e >= 1 && e <= 24 && s < e;
}

uint8_t configCrc(const Config& c) {
  const uint8_t* p = (const uint8_t*)&c;
  uint8_t x = 0x5A;
  for (size_t i = 0; i < sizeof(Config) - 1; i++) {
    x = (uint8_t)((x << 1) | (x >> 7)) ^ p[i];
  }
  return x;
}

void loadConfig() {
  Config c;
  EEPROM.get(0, c);
  if (c.magic == CONFIG_MAGIC && c.crc == configCrc(c) &&
      c.interval >= MIN_INTERVAL_H && c.interval <= MAX_INTERVAL_H &&
      c.quantity >= MIN_QUANTITY_MS && c.quantity <= MAX_QUANTITY_MS &&
      validWindow(c.startHour, c.endHour)) {
    feedInterval = c.interval;
    feedQuantityTime = c.quantity;
    lastFeedEpoch = c.lastFeed;
    startHour = c.startHour;
    endHour = c.endHour;
    Serial.println(F("CONFIG LOADED"));
  } else {
    Serial.println(F("CONFIG DEFAULTS"));
  }
}

void saveConfig() {
  Config c;
  c.magic = CONFIG_MAGIC;
  c.interval = (uint8_t)feedInterval;
  c.quantity = (uint16_t)feedQuantityTime;
  c.lastFeed = lastFeedEpoch;
  c.startHour = (uint8_t)startHour;
  c.endHour = (uint8_t)endHour;
  c.crc = configCrc(c);
  EEPROM.put(0, c);   // put() só regrava os bytes que mudaram
}

// ----------------------------------------------------------------------
// Relógio local e comunicação com o ESP
// ----------------------------------------------------------------------
unsigned long nowEpoch() {
  return syncEpoch + (millis() - syncMillis) / 1000UL;
}

void sendStatus() {
  Serial3.print(F("STATUS="));
  Serial3.print(lastFeedEpoch);
  Serial3.print(',');
  Serial3.print(feedInterval);
  Serial3.print(',');
  Serial3.print(feedQuantityTime);
  Serial3.print(',');
  Serial3.print(feedCount);
  Serial3.print(',');
  Serial3.print(clockSynced ? 1 : 0);
  Serial3.print(',');
  Serial3.print(startHour);
  Serial3.print(',');
  Serial3.println(endHour);
}

void handleTime(unsigned long epoch) {
  if (epoch >= MIN_VALID_EPOCH) {
    syncEpoch = epoch;
    syncMillis = millis();
    if (!clockSynced) {
      clockSynced = true;
      Serial.println(F("CLOCK SYNCED"));
    }
    // Primeira vez (EEPROM vazia): considera "acabou de alimentar" e espera um intervalo inteiro
    if (lastFeedEpoch == 0) {
      lastFeedEpoch = epoch - epoch % 60UL;
      saveConfig();
    }
  }
  sendStatus();
}

// ----------------------------------------------------------------------
// Alimentação
// ----------------------------------------------------------------------
void feedNow() {
  feedsUntilReverse--;
  int targetAngle = feedOpeningAngle;

  if (feedsUntilReverse <= 0) {
    // 90 é parado e 0 (90 - 90) é normal; o sentido inverso (90 + 90) é 180
    targetAngle = constrain(180 - feedOpeningAngle, 0, 180);
    feedsUntilReverse = random(1, 4); // Sorteia novo intervalo de 1 a 3 acionamentos
    Serial.println(F("FEEDING REVERSE (180)"));
  } else {
    Serial.println(F("FEEDING FORWARD (0)"));
  }

  // O servo só recebe sinal durante a alimentação: parado sem sinal não treme nem esquenta
  servo.attach(servoPin);
  servo.write(targetAngle);
  delay(feedQuantityTime);
  servo.write(90);
  delay(150);            // garante que o servo recebeu o pulso de parada antes de soltar o sinal
  servo.detach();
  digitalWrite(servoPin, LOW);

  feedCount++;
  if (clockSynced) {
    unsigned long now = nowEpoch();
    lastFeedEpoch = now - now % 60UL;   // arredonda ao minuto
    saveConfig();
  }
  Serial.println(F("FEEDED"));
  sendStatus();
}

// Alimenta quando já passou um intervalo desde a última e estamos dentro da janela do dia.
// Usa tempo decorrido (não a diferença de horas), então funciona com qualquer intervalo de 1 a 24 h
// e com alimentações manuais em qualquer horário.
void checkSchedule() {
  if (!clockSynced || lastFeedEpoch == 0) return;

  unsigned long now = nowEpoch();
  int hour = (now / 3600UL) % 24;
  if (hour < startHour || hour >= endHour) return;

  // Se lastFeedEpoch estiver "no futuro" (dado corrompido), a subtração dá um valor enorme
  // e o Mega alimenta uma vez e se corrige.
  if ((unsigned long)(now - lastFeedEpoch) >= (unsigned long)feedInterval * 3600UL) {
    feedNow();
  }
}

// ----------------------------------------------------------------------
// Parser de comandos (só aceita prefixos exatos; qualquer outra linha é ignorada)
// ----------------------------------------------------------------------
bool startsWith(const char* s, const char* prefix) {
  return strncmp(s, prefix, strlen(prefix)) == 0;
}

void parseCommand(char* command) {
  if (startsWith(command, "T=")) {
    handleTime(strtoul(command + 2, NULL, 10));
  }
  else if (strcmp(command, "SYNC") == 0) {
    sendStatus();
  }
  else if (startsWith(command, "TIME=")) {
    long v = atol(command + 5);
    if (v >= MIN_INTERVAL_H && v <= MAX_INTERVAL_H) {
      feedInterval = (int)v;
      saveConfig();
      Serial.print(F("NEW TIME SET "));
      Serial.println(feedInterval);
    }
    sendStatus();
  }
  else if (startsWith(command, "FEED_QUANTITY=")) {
    long v = atol(command + 14);
    if (v >= MIN_QUANTITY_MS && v <= MAX_QUANTITY_MS) {
      feedQuantityTime = (int)v;
      saveConfig();
      Serial.print(F("NEW FEED QUANTITY "));
      Serial.println(feedQuantityTime);
    }
    sendStatus();
  }
  else if (startsWith(command, "WINDOW=")) {
    // Formato exato "<inicio>,<fim>"; qualquer outra coisa é ignorada (e o STATUS devolve o valor atual)
    char* p;
    long s = strtol(command + 7, &p, 10);
    bool ok = (p != command + 7) && (*p == ',');
    long e = 0;
    if (ok) {
      char* q = p + 1;
      e = strtol(q, &p, 10);
      ok = (p != q) && (*p == '\0') && validWindow(s, e);
    }
    if (ok) {
      startHour = (int)s;
      endHour = (int)e;
      saveConfig();
      Serial.print(F("NEW WINDOW "));
      Serial.print(startHour);
      Serial.print('-');
      Serial.println(endHour);
    }
    sendStatus();
  }
  else if (startsWith(command, "FEED_NOW")) {
    Serial.println(F("FEEDING NOW"));
    feedNow();
  }
  else if (startsWith(command, "FEED_OPENNING=")) {
    feedOpeningAngle = constrain(atoi(command + 14), 0, 180);
    Serial.print(F("NEW FEED OPENNING "));
    Serial.println(feedOpeningAngle);
  }
  // else: lixo de boot do ESP, linha cortada, etc. -> ignora
}

void readSerial() {
  while (Serial3.available()) {
    char data = Serial3.read();

    if (data == '\r') continue;

    if (data == '\n') {
      if (!bufferOverflow && bufferIndex > 0) {
        serialBuffer[bufferIndex] = '\0';
        parseCommand(serialBuffer);
      }
      bufferIndex = 0;
      bufferOverflow = false;
    }
    else if (bufferIndex < MSG_BUFFER_SIZE - 1) {
      serialBuffer[bufferIndex++] = data;
    }
    else {
      bufferOverflow = true;   // linha grande demais: descarta até o próximo \n
    }
  }
}

// ----------------------------------------------------------------------
void setup() {
  Serial.begin(115200);
  Serial3.begin(115200);

  // Sem sinal no servo até a primeira alimentação (pino em nível baixo, não flutuando)
  pinMode(servoPin, OUTPUT);
  digitalWrite(servoPin, LOW);

  loadConfig();

  // Inicializa semente aleatória e sorteia quantos acionamentos (1, 2 ou 3) ocorrerão até o giro inverso
  randomSeed(analogRead(A0));
  feedsUntilReverse = random(1, 4);

  sendStatus();
}

void loop() {
  readSerial();

  unsigned long ms = millis();
  if (ms - lastScheduleCheck >= 1000UL) {
    lastScheduleCheck = ms;
    checkSchedule();
  }
}
