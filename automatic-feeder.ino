//MEGA2560 (V21.0 - Rotação inversa aleatória a cada 1 a 3 acionamentos)
#include <Servo.h>
#include <string.h>

Servo servo;
const int servoPin = 13;

// --- Constantes de Lógica ---
const int START_HOUR = 7;
const int END_HOUR = 20;

// --- Buffer de Char para Serial ---
const int MSG_BUFFER_SIZE = 64;
char serialBuffer[MSG_BUFFER_SIZE];
int bufferIndex = 0;

// --- Variáveis de Estado ---
bool isInitialized = false;
int lastHour;
int feedInterval;
int feedQuantityTime;
int feedOpeningAngle;

// --- Controle de Rotação Inversa Aleatória (1 a 3 acionamentos) ---
int feedsUntilReverse = 1;

void setup() {
  servo.attach(servoPin);
  Serial.begin(115200);
  Serial3.begin(115200);

  servo.write(90);
  pinMode(servoPin, OUTPUT);
  feedInterval = 4;
  feedQuantityTime = 500;
  feedOpeningAngle = 0;

  // Inicializa semente aleatória e sorteia quantos acionamentos (1, 2 ou 3) ocorrerão até o giro inverso
  randomSeed(analogRead(A0));
  feedsUntilReverse = random(1, 4);

  Serial3.print("INIT_INTERVAL=");
  Serial3.println(feedInterval);
  Serial3.print("INIT_QUANTITY=");
  Serial3.println(feedQuantityTime);
  Serial3.println("INIT_HOUR=-1");
}

void feedNow(int hour) {
  feedsUntilReverse--;
  int targetAngle = feedOpeningAngle;

  if (feedsUntilReverse <= 0) {
    // 90 é parado e 0 (90 - 90) é normal; o sentido inverso (90 + 90) é 180
    targetAngle = constrain(180 - feedOpeningAngle, 0, 180);
    feedsUntilReverse = random(1, 4); // Sorteia novo intervalo de 1 a 3 acionamentos
    Serial.println("FEEDING REVERSE (180)");
  } else {
    Serial.println("FEEDING FORWARD (0)");
  }

  servo.write(targetAngle);
  delay(feedQuantityTime);
  servo.write(90);

  Serial.println("FEEDED");
  lastHour = hour;
  isInitialized = true;

  Serial3.print("LAST_HOUR=");
  Serial3.println(lastHour);
}

void parseCommand(char* command) {
  Serial.print("ESP Disse: ");
  Serial.println(command);

  char* valuePtr;

  if ((valuePtr = strstr(command, "TIME="))) {
    int newTime = atoi(valuePtr + 5);
    feedInterval = newTime;
    Serial.print("NEW TIME SET ");
    Serial.println(newTime);
    Serial3.print("ACK_TIME=");
    Serial3.println(feedInterval);
  }
  else if ((valuePtr = strstr(command, "FEED_NOW="))) {
    Serial.println("FEEDING NOW");
    int newHour = atoi(valuePtr + 9);
    feedNow(newHour);
  }
  else if ((valuePtr = strstr(command, "FEED_QUANTITY="))) {
    int newFeedQuantity = atoi(valuePtr + 14);
    feedQuantityTime = newFeedQuantity;
    Serial.print("NEW FEED QUANTITY ");
    Serial.println(newFeedQuantity);
    Serial3.print("ACK_QUANTITY=");
    Serial3.println(feedQuantityTime);
  }
  else if ((valuePtr = strstr(command, "FEED_OPENNING="))) {
    int newFeedOpenning = atoi(valuePtr + 14);
    feedOpeningAngle = newFeedOpenning;
    Serial.print("NEW FEED OPENNING ");
    Serial.println(newFeedOpenning);
  }
  else {
    int hour = atoi(command);
    Serial.print("UPDATE HOUR: ");
    Serial.println(hour);
    Serial.print("LAST HOUR: ");
    Serial.println(lastHour);

    if (!isInitialized) {
      Serial.println("SYSTEM STARTUP");
      lastHour = hour;
      isInitialized = true;
      Serial3.print("LAST_HOUR=");
      Serial3.println(lastHour);
    }
    else if (hour <= END_HOUR && hour >= START_HOUR) {
      if (abs(hour - lastHour) >= feedInterval) {
        feedNow(hour);
      }
    }
  }
}

void loop() {
  while (Serial3.available()) {
    char data = Serial3.read();

    if (data == '\n') {
      serialBuffer[bufferIndex] = '\0';
      parseCommand(serialBuffer);
      bufferIndex = 0;
    }
    else if (bufferIndex < MSG_BUFFER_SIZE - 1) {
      serialBuffer[bufferIndex] = data;
      bufferIndex++;
    }
  }
}
