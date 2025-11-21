#include <ESP8266httpUpdate.h>
#include <ESP8266WiFi.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>
#include <ESP8266WebServer.h>
#include <DNSServer.h>
#include <EEPROM.h>
#include <ESP8266HTTPClient.h>
#include <time.h>

// Function declarations
void connectWiFi();
void connectMQTT();
void mqttCallback(char* topic, byte* payload, unsigned int length);
void readAndQueueSensors();
void processSensorQueue();
void publishHeartbeat();
void publishStatus(String status);
void handleReboot();
void handleStatusRequest();
void handleFirmwareUpdate(String url);
void handleRelayControl(int relayNumber, bool state);
void handleLightControl(bool state);
void handleFanControl(bool state);
void handleRealModelControl(bool state);
void handleSmartAutomation();
void testMQTTPublish();
bool connectToWiFi(bool initialAttempt = false);
void startAPMode();
void loadCredentialsFromEEPROM();
void handleRoot();
void handleSave();
void checkButtonAndSendWebhook();
void sendGetRequest();
bool enqueueSensorData(float temp, float hum, float mqPercent, int mqRaw);
bool enqueueMqttMessage(String topic, String payload);
void processMqttQueue();

// Sensor data queue
#define SENSOR_QUEUE_SIZE 20
struct SensorData {
  float temperature;
  float humidity;
  float humidityMQPercent;
  int humidityMQRaw;
  unsigned long timestamp;
};
SensorData sensorQueue[SENSOR_QUEUE_SIZE];
int sensorQueueHead = 0;
int sensorQueueTail = 0;
int sensorQueueCount = 0;

// MQTT message queue
#define MQTT_QUEUE_SIZE 10
struct MqttMessage {
  String topic;
  String payload;
};
MqttMessage mqttQueue[MQTT_QUEUE_SIZE];
int mqttQueueHead = 0;
int mqttQueueTail = 0;
int mqttQueueCount = 0;
unsigned long lastQueueFullTime = 0;
const unsigned long QUEUE_FULL_TIMEOUT = 60000; // Restart if queues full for 60s

// WiFi EEPROM Configuration
#define EEPROM_SIZE 128
#define SSID_ADDR 0
#define PASS_ADDR 33
char actual_ssid[33] = "";
char actual_password[65] = "";

// Push button pin definition for webhook
const int buttonPin = 4;  // GPIO4 for push button
const int LEDPin = 2;     // GPIO2 for LED

// Webhook URL
const char* webhookURL = "https://webhook.site/739356a7-2da8-4a56-a6f3-4acf162aaecb";

// AP Mode Configuration
const char* apConfigSsid = "IoTPlatform-Setup";
ESP8266WebServer webServer(80);
DNSServer dnsServer;
bool apModeActive = false;

// WiFi and Button State Management
bool wifiEverConnected = false;
int lastStableButtonState = HIGH;
int lastFlickerButtonState = HIGH;
unsigned long lastDebounceTime = 0;
unsigned long debounceDelay = 50;
int staReconnectFailures = 0;

// MQTT Configuration
const char* mqtt_server = "47.236.59.210";
const int mqtt_port = 1883;
const char* mqtt_user = "rnr_iot_user";
const char* mqtt_password = "rnr_iot_2025!";

// MQTT retry configuration
int mqtt_retry_count = 0;
const int MAX_MQTT_RETRIES = 3;
unsigned long lastMqttReconnectAttempt = 0;
const unsigned long MQTT_RECONNECT_BACKOFF = 5000;

// NTP Configuration
const char* ntpServer = "pool.ntp.org";
const long gmtOffset_sec = 5.5 * 3600; // UTC+5:30 for India
const int daylightOffset_sec = 0;

// Device Configuration
String node_id;
String data_topic;
String command_topic;

// MQTT and WiFi clients
WiFiClient espClient;
PubSubClient client(espClient);

// Relay/Switch Configuration for intelligent control
const int relay1Pin = 5;  // GPIO5 for Relay 1 (Light control)
const int relay2Pin = 14; // GPIO14 for Relay 2 (Fan control)
const int relay3Pin = 13; // GPIO13 for Relay 3 (General purpose)
const int realModelPin = 16; // GPIO16 for Real Model connection

// Device states
bool lightState = false;
bool fanState = false;
bool relay3State = false;
bool realModelState = false;

// Smart automation settings
bool smartModeEnabled = true;
int lightOnHour = 18;
int lightOffHour = 6;
float fanTempThreshold = 28.0;
float fanHumidityThreshold = 70.0;

// Humidity MQ Sensor Configuration (ESP8266: Only one ADC, A0)
const int humidityMQPin = A0;

// Sensor simulation variables
float temperature = 20.0;
float humidity = 50.0;
int humidityMQValue = 0;
float humidityMQPercent = 0.0;
unsigned long lastSensorRead = 0;
unsigned long lastStatusDisplay = 0;
unsigned long lastHeartbeat = 0;
const unsigned long SENSOR_INTERVAL = 2000;
const unsigned long STATUS_DISPLAY_INTERVAL = 10000;
const unsigned long HEARTBEAT_INTERVAL = 5000;

float baseTemperature = 20.0;
float baseHumidity = 50.0;
unsigned long systemStartTime = 0;

void setup() {
  Serial.begin(115200);
  delay(1000);

  Serial.println("\n=== IoT Platform ESP8266 Node with Smart Device Control ===");
  Serial.println("Firmware compiled: " __DATE__ " " __TIME__);

  // Initialize button and LED pins for WiFi configuration
  pinMode(buttonPin, INPUT_PULLUP);
  pinMode(LEDPin, OUTPUT);
  digitalWrite(LEDPin, LOW);

  // Initialize GPIO pins for relays
  pinMode(relay1Pin, OUTPUT);
  pinMode(relay2Pin, OUTPUT);
  pinMode(relay3Pin, OUTPUT);
  pinMode(realModelPin, OUTPUT);

  // === FORCE ALL RELAYS OFF AT BOOT (CLOSED) ===
  digitalWrite(relay1Pin, HIGH);
  digitalWrite(relay2Pin, HIGH);
  digitalWrite(relay3Pin, HIGH);
  digitalWrite(realModelPin, HIGH);

  // Sync software state
  lightState = false;
  fanState = false;
  relay3State = false;
  realModelState = false;

  Serial.println("Relay configuration (ALL FORCED OFF):");
  Serial.println("   - Relay 1 (Light): GPIO5 - OFF");
  Serial.println("   - Relay 2 (Fan): GPIO14 - OFF");
  Serial.println("   - Relay 3 (General): GPIO13 - OFF");
  Serial.println("   - Real Model: GPIO16 - OFF");

  // Initialize MQ humidity sensor
  Serial.println("Initializing MQ Humidity sensor on A0");

  // Take initial readings
  humidityMQValue = analogRead(humidityMQPin);
  humidityMQPercent = map(humidityMQValue, 0, 1023, 0, 100);

  Serial.print("Initial readings - MQ Humidity: ");
  Serial.print(humidityMQPercent);
  Serial.println("%");

  // Initialize WiFi with stored credentials or AP mode
  EEPROM.begin(EEPROM_SIZE);
  for (int i = 0; i < 32; i++) actual_ssid[i] = EEPROM.read(SSID_ADDR + i);
  actual_ssid[32] = '\0';
  for (int i = 0; i < 64; i++) actual_password[i] = EEPROM.read(PASS_ADDR + i);
  actual_password[64] = '\0';

  if (strlen(actual_ssid) > 0) {
    Serial.println("Found saved WiFi credentials.");
    if (!connectToWiFi(true)) {
      Serial.println("Failed to connect with saved credentials. Starting AP mode.");
      startAPMode();
    } else {
      Serial.println("Connected using saved credentials during setup.");
    }
  } else {
    Serial.println("No saved credentials found. Using default or starting AP mode.");
    if (!connectToWiFi(true)) {
      Serial.println("Failed to connect with default credentials. Starting AP mode.");
      startAPMode();
    }
  }

  // Generate and display MAC address after WiFi connection
  String macAddress = WiFi.macAddress();
  node_id = macAddress;
  node_id.replace(":", "");
  Serial.print("MAC Address: ");
  Serial.println(macAddress);
  Serial.print("Node ID: ");
  Serial.println(node_id);
  if (macAddress == "" || macAddress == "00:00:00:00:00:00") {
    Serial.println("Warning: Failed to retrieve valid MAC address");
  }

  // Setup MQTT topics
  data_topic = "devices/" + node_id + "/data";
  command_topic = "devices/" + node_id + "/commands";

  Serial.println("Data Topic: " + data_topic);
  Serial.println("Command Topic: " + command_topic);

  // Initialize NTP
  configTime(gmtOffset_sec, daylightOffset_sec, ntpServer);
  Serial.println("Waiting for NTP time sync...");
  delay(2000);

  // Setup MQTT only if WiFi is connected and not in AP mode
  if (WiFi.status() == WL_CONNECTED && !apModeActive) {
    client.setServer(mqtt_server, mqtt_port);
    client.setCallback(mqttCallback);
    client.setBufferSize(512);
    client.setKeepAlive(15);

    connectMQTT();
    delay(1000);
    testMQTTPublish();
    processMqttQueue();
  }

  Serial.println("=== Setup Complete ===\n");
}

void loop() {
  if (apModeActive) {
    dnsServer.processNextRequest();
    webServer.handleClient();
    digitalWrite(LEDPin, (millis() / 700) % 2);
    delay(10);
    return;
  }

  if (WiFi.status() != WL_CONNECTED) {
    if (wifiEverConnected) {
      Serial.println("WiFi disconnected.");
    }
    wifiEverConnected = false;
    digitalWrite(LEDPin, LOW);

    static unsigned long lastTryConnectTime = 0;
    if (millis() - lastTryConnectTime > 30000 || lastTryConnectTime == 0) {
      Serial.println("Attempting to reconnect to WiFi...");
      if (!connectToWiFi()) {
        Serial.println("Reconnect attempt failed.");
        staReconnectFailures++;
        if (staReconnectFailures > 3 && strlen(actual_ssid) > 0) {
          Serial.println("Too many reconnection failures. Switching to AP mode.");
          startAPMode();
          staReconnectFailures = 0;
          lastTryConnectTime = millis();
          return;
        } else if (strlen(actual_ssid) == 0) {
          Serial.println("No credentials, forcing AP mode.");
          startAPMode();
          staReconnectFailures = 0;
          lastTryConnectTime = millis();
          return;
        }
      } else {
        staReconnectFailures = 0;
      }
      lastTryConnectTime = millis();
    }
  } else {
    staReconnectFailures = 0;
    if (!wifiEverConnected) {
      Serial.println("\n(Re)Connected to WiFi!");
      Serial.print("IP address: ");
      Serial.println(WiFi.localIP());
      wifiEverConnected = true;
      digitalWrite(LEDPin, HIGH);
      delay(1000);
      if (digitalRead(buttonPin) == HIGH && lastStableButtonState == HIGH) {
        digitalWrite(LEDPin, LOW);
      }
    }
  }

  if (WiFi.status() == WL_CONNECTED) {
    if (!client.connected()) {
      if (millis() - lastMqttReconnectAttempt > MQTT_RECONNECT_BACKOFF) {
        lastMqttReconnectAttempt = millis();
        connectMQTT();
      }
    } else {
      processMqttQueue();
    }
    client.loop();

    if (millis() - lastSensorRead > SENSOR_INTERVAL) {
      lastSensorRead = millis();
      readAndQueueSensors();
      processSensorQueue();
      if (smartModeEnabled) {
        handleSmartAutomation();
      }
    }

    if (millis() - lastHeartbeat > HEARTBEAT_INTERVAL) {
      lastHeartbeat = millis();
      publishHeartbeat();
    }

    checkButtonAndSendWebhook();
  }

  // Restart if queues are full for too long
  if ((sensorQueueCount >= SENSOR_QUEUE_SIZE || mqttQueueCount >= MQTT_QUEUE_SIZE) &&
      lastQueueFullTime == 0) {
    lastQueueFullTime = millis();
  } else if (sensorQueueCount < SENSOR_QUEUE_SIZE && mqttQueueCount < MQTT_QUEUE_SIZE) {
    lastQueueFullTime = 0;
  } else if (lastQueueFullTime > 0 && (millis() - lastQueueFullTime > QUEUE_FULL_TIMEOUT)) {
    Serial.println("Queues full for too long. Restarting ESP8266...");
    delay(2000);
    ESP.restart();
  }

  if (millis() - lastStatusDisplay > STATUS_DISPLAY_INTERVAL) {
    lastStatusDisplay = millis();
    Serial.println("=== Device Status ===");
    Serial.print("MQ Humidity (A0): ");
    Serial.print(humidityMQPercent);
    Serial.print("% (Raw: ");
    Serial.print(humidityMQValue);
    Serial.println(")");
    Serial.print("WiFi: ");
    Serial.print(WiFi.status() == WL_CONNECTED ? "Connected" : "Disconnected");
    Serial.print(" (RSSI: ");
    Serial.print(WiFi.RSSI());
    Serial.println(" dBm)");
    Serial.print("MQTT: ");
    Serial.print(client.connected() ? "Connected" : "Disconnected");
    Serial.print(" (State: ");
    Serial.print(client.state());
    Serial.println(")");
    Serial.print("Sensor Queue Size: ");
    Serial.println(sensorQueueCount);
    Serial.print("MQTT Queue Size: ");
    Serial.println(mqttQueueCount);
    Serial.print("Free Heap: ");
    Serial.print(ESP.getFreeHeap());
    Serial.println(" bytes");
    Serial.print("Uptime: ");
    Serial.print(millis() / 1000);
    Serial.println(" seconds");
    Serial.println("========================");
  }

  delay(10);
}

bool connectToWiFi(bool initialAttempt) {
  if (strlen(actual_ssid) == 0) {
    if (!initialAttempt) Serial.println("connectToWiFi: No SSID configured to connect to.");
    return false;
  }

  Serial.print("Connecting to: ");
  Serial.println(actual_ssid);

  for (int i = 0; i < 3; ++i) {
    digitalWrite(LEDPin, HIGH); delay(150);
    digitalWrite(LEDPin, LOW);  delay(150);
  }

  WiFi.disconnect(true);
  WiFi.mode(WIFI_STA);
  WiFi.begin(actual_ssid, actual_password);

  int connectionAttempts = 0;
  while (WiFi.status() != WL_CONNECTED && connectionAttempts < 40) {
    digitalWrite(LEDPin, !digitalRead(LEDPin));
    delay(250);
    Serial.print(".");
    connectionAttempts++;
  }

  if (WiFi.status() == WL_CONNECTED) {
    Serial.println("\nWiFi Connected successfully!");
    Serial.print("IP address: ");
    Serial.println(WiFi.localIP());
    wifiEverConnected = true;
    digitalWrite(LEDPin, HIGH);
    return true;
  } else {
    Serial.println("\nFailed to connect to WiFi.");
    digitalWrite(LEDPin, LOW);
    WiFi.disconnect(true);
    return false;
  }
}

void connectWiFi() {
  connectToWiFi(false);
}

void connectMQTT() {
  if (client.connected()) {
    mqtt_retry_count = 0;
    Serial.println("MQTT already connected.");
    return;
  }

  Serial.print("Connecting to MQTT broker: ");
  Serial.print(mqtt_server);
  Serial.print(":");
  Serial.println(mqtt_port);
  Serial.print("User: ");
  Serial.println(mqtt_user);
  Serial.print("Client ID: ESP8266-");
  Serial.println(node_id);

  String clientId = "ESP8266-" + node_id;

  if (client.connect(clientId.c_str(), mqtt_user, mqtt_password)) {
    Serial.println("MQTT connected successfully!");
    mqtt_retry_count = 0;
    if (client.subscribe(command_topic.c_str(), 1)) {
      Serial.println("Subscribed to: " + command_topic);
    } else {
      Serial.println("Failed to subscribe to: " + command_topic);
    }
    publishStatus("online");
    processMqttQueue();
  } else {
    mqtt_retry_count++;
    Serial.print("MQTT connection failed, rc=");
    Serial.print(client.state());
    Serial.print(", retry count: ");
    Serial.println(mqtt_retry_count);
    switch (client.state()) {
      case -4: Serial.println("Error: Connection timeout"); break;
      case -3: Serial.println("Error: Connection lost"); break;
      case -2: Serial.println("Error: Connect failed (check server/port)"); break;
      case -1: Serial.println("Error: Disconnected"); break;
      case 0: Serial.println("Error: Bad protocol"); break;
      case 1: Serial.println("Error: Bad client ID"); break;
      case 2: Serial.println("Error: Server unavailable"); break;
      case 3: Serial.println("Error: Bad credentials"); break;
      case 4: Serial.println("Error: Not authorized"); break;
      default: Serial.println("Error: Unknown"); break;
    }
    if (mqtt_retry_count >= MAX_MQTT_RETRIES) {
      Serial.println("Max MQTT retries reached. Restarting ESP8266...");
      delay(2000);
      ESP.restart();
    }
  }
}

void mqttCallback(char* topic, byte* payload, unsigned int length) {
  Serial.print("Message received on topic: ");
  Serial.println(topic);

  String message = "";
  for (int i = 0; i < length; i++) {
    message += (char)payload[i];
  }

  Serial.print("Message: ");
  Serial.println(message);

  StaticJsonDocument<200> doc;
  DeserializationError error = deserializeJson(doc, message);

  if (error) {
    Serial.print("JSON parsing failed: ");
    Serial.println(error.c_str());
    return;
  }

  String action = doc["action"];
  Serial.print("Action: ");
  Serial.println(action);

  if (action == "REBOOT") {
    handleReboot();
  } else if (action == "STATUS_REQUEST") {
    handleStatusRequest();
  } else if (action == "FIRMWARE_UPDATE") {
    String url = doc["url"];
    handleFirmwareUpdate(url);
  } else if (action == "LIGHT_CONTROL") {
    bool state = doc["state"];
    handleLightControl(state);
  } else if (action == "FAN_CONTROL") {
    bool state = doc["state"];
    handleFanControl(state);
  } else if (action == "RELAY_CONTROL") {
    int relayNumber = doc["relay"];
    bool state = doc["state"];
    handleRelayControl(relayNumber, state);
  } else if (action == "REAL_MODEL_CONTROL") {
    bool state = doc["state"];
    handleRealModelControl(state);
  } else if (action == "SMART_MODE") {
    smartModeEnabled = doc["enabled"];
    Serial.print("Smart mode ");
    Serial.println(smartModeEnabled ? "ENABLED" : "DISABLED");
  } else if (action == "SET_LIGHT_SCHEDULE") {
    lightOnHour = doc["on_hour"];
    lightOffHour = doc["off_hour"];
    Serial.print("Light schedule updated: ON at ");
    Serial.print(lightOnHour);
    Serial.print(":00, OFF at ");
    Serial.print(lightOffHour);
    Serial.println(":00");
  } else {
    Serial.println("Unknown action: " + action);
  }
}

void readAndQueueSensors() {
  temperature += random(-25, 26) / 100.0;
  humidity += random(-100, 101) / 100.0;

  humidityMQValue = analogRead(humidityMQPin);
  humidityMQPercent = map(humidityMQValue, 0, 1023, 0, 100);
  humidityMQPercent = constrain(humidityMQPercent, 0.0, 100.0);

  temperature = constrain(temperature, 15.0, 35.0);
  humidity = constrain(humidity, 30.0, 80.0);

  if (!enqueueSensorData(temperature, humidity, humidityMQPercent, humidityMQValue)) {
    Serial.println("Sensor queue is full, discarding oldest data");
    sensorQueueTail = (sensorQueueTail + 1) % SENSOR_QUEUE_SIZE;
    sensorQueueCount--;
    enqueueSensorData(temperature, humidity, humidityMQPercent, humidityMQValue);
  }
}

bool enqueueSensorData(float temp, float hum, float mqPercent, int mqRaw) {
  if (sensorQueueCount >= SENSOR_QUEUE_SIZE) {
    Serial.println("Sensor queue is full!");
    return false;
  }
  sensorQueue[sensorQueueHead].temperature = temp;
  sensorQueue[sensorQueueHead].humidity = hum;
  sensorQueue[sensorQueueHead].humidityMQPercent = mqPercent;
  sensorQueue[sensorQueueHead].humidityMQRaw = mqRaw;
  sensorQueue[sensorQueueHead].timestamp = millis();
  sensorQueueHead = (sensorQueueHead + 1) % SENSOR_QUEUE_SIZE;
  sensorQueueCount++;
  Serial.println("Enqueued sensor data. Queue size: " + String(sensorQueueCount));
  return true;
}

void processSensorQueue() {
  while (sensorQueueCount > 0) {
    SensorData data = sensorQueue[sensorQueueTail];

    StaticJsonDocument<250> doc;
    time_t now;
    struct tm timeinfo;
    if (!getLocalTime(&timeinfo)) {
      doc["timestamp"] = "unknown";
    } else {
      char timeString[20];
      strftime(timeString, sizeof(timeString), "%H:%M:%S", &timeinfo);
      doc["timestamp"] = timeString;
    }

    doc["temperature"] = round(data.temperature * 10) / 10.0;
    doc["humidity"] = round(data.humidity * 10) / 10.0;
    doc["humidity_mq"] = round(data.humidityMQPercent * 10) / 10.0;
    doc["humidity_mq_raw"] = data.humidityMQRaw;
    doc["status"] = "online";
    doc["node_id"] = node_id;
    doc["light_state"] = lightState;
    doc["fan_state"] = fanState;
    doc["relay3_state"] = relay3State;
    doc["real_model_state"] = realModelState;
    doc["smart_mode"] = smartModeEnabled;
    doc["uptime"] = data.timestamp;
    doc["wifi_rssi"] = WiFi.RSSI();

    String payload;
    serializeJson(doc, payload);

    if (payload.length() > 300) {
      Serial.println("Payload too large: " + String(payload.length()) + " bytes");
    } else if (client.connected()) {
      if (client.publish(data_topic.c_str(), (uint8_t*)payload.c_str(), payload.length(), false)) {
        Serial.println("Sensor data published: " + payload);
      } else {
        Serial.println("Publish failed, enqueuing to MQTT queue");
        enqueueMqttMessage(data_topic, payload);
      }
    } else {
      Serial.println("MQTT not connected, enqueuing to MQTT queue");
      enqueueMqttMessage(data_topic, payload);
    }

    sensorQueueTail = (sensorQueueTail + 1) % SENSOR_QUEUE_SIZE;
    sensorQueueCount--;
  }
}

void publishHeartbeat() {
  StaticJsonDocument<100> doc;

  doc["type"] = "heartbeat";
  doc["status"] = "online";
  doc["node_id"] = node_id;
  doc["uptime"] = millis();

  String payload;
  serializeJson(doc, payload);

  if (client.connected()) {
    if (client.publish(data_topic.c_str(), (uint8_t*)payload.c_str(), payload.length(), false)) {
      Serial.println("Heartbeat sent - Device Online");
      digitalWrite(LEDPin, LOW);   // Pulse start
      delay(200);
      digitalWrite(LEDPin, HIGH);
    } else {
      Serial.println("Heartbeat publish failed, enqueuing");
      enqueueMqttMessage(data_topic, payload);
    }
  } else {
    Serial.println("MQTT not connected, enqueuing heartbeat");
    enqueueMqttMessage(data_topic, payload);
  }
}

void publishStatus(String status) {
  StaticJsonDocument<250> doc;

  time_t now;
  struct tm timeinfo;
  if (!getLocalTime(&timeinfo)) {
    Serial.println("Failed to obtain time");
    doc["timestamp"] = "unknown";
  } else {
    char timeString[25];
    strftime(timeString, sizeof(timeString), "%Y-%m-%d %H:%M:%S", &timeinfo);
    doc["timestamp"] = timeString;
  }

  doc["status"] = status;
  doc["uptime"] = millis();
  doc["free_heap"] = ESP.getFreeHeap();
  doc["wifi_rssi"] = WiFi.RSSI();
  doc["node_id"] = node_id;
  doc["humidity_mq"] = humidityMQPercent;
  doc["humidity_mq_raw"] = humidityMQValue;
  doc["signal_strength"] = map(WiFi.RSSI(), -100, -30, 0, 100);

  String payload;
  serializeJson(doc, payload);

  if (client.connected()) {
    if (client.publish(data_topic.c_str(), (uint8_t*)payload.c_str(), payload.length(), false)) {
      Serial.println("Status published: " + status);
      Serial.println(payload);
      Serial.print("MQ Humidity Analog Value: ");
      Serial.println(humidityMQValue);
    } else {
      Serial.println("Status publish failed, enqueuing");
      enqueueMqttMessage(data_topic, payload);
    }
  } else {
    Serial.println("Status publish failed, MQTT not connected, enqueuing");
    enqueueMqttMessage(data_topic, payload);
  }
}

void handleReboot() {
  Serial.println("Reboot command received. Restarting in 2 seconds...");
  publishStatus("rebooting");
  delay(2000);
  ESP.restart();
}

void handleStatusRequest() {
  Serial.println("Status request received. Publishing current status...");
  publishStatus("online");
}

void handleFirmwareUpdate(String url) {
  Serial.println("Firmware update command received.");
  Serial.println("Update URL: " + url);

  publishStatus("updating");

  WiFiClient client;
  Serial.println("Starting OTA update...");

  t_httpUpdate_return ret = ESPhttpUpdate.update(client, url);

  switch (ret) {
    case HTTP_UPDATE_FAILED:
      Serial.printf("HTTP_UPDATE_FAILED Error (%d): %s\n",
                    ESPhttpUpdate.getLastError(),
                    ESPhttpUpdate.getLastErrorString().c_str());
      publishStatus("update_failed");
      break;

    case HTTP_UPDATE_NO_UPDATES:
      Serial.println("HTTP_UPDATE_NO_UPDATES");
      publishStatus("no_update_needed");
      break;

    case HTTP_UPDATE_OK:
      Serial.println("HTTP_UPDATE_OK");
      publishStatus("update_success");
      break;
  }
}

void testMQTTPublish() {
  StaticJsonDocument<50> doc;
  doc["test"] = "ping";
  doc["node_id"] = node_id;

  String payload;
  serializeJson(doc, payload);

  Serial.println("Testing MQTT publish...");
  Serial.print("Payload: ");
  Serial.println(payload);
  Serial.print("Topic: ");
  Serial.println(data_topic);
  Serial.print("Client connected: ");
  Serial.println(client.connected());
  Serial.print("Client state: ");
  Serial.println(client.state());

  if (client.connected()) {
    if (client.publish(data_topic.c_str(), (uint8_t*)payload.c_str(), payload.length(), false)) {
      Serial.println("Test message published successfully");
    } else {
      Serial.println("Test message publish failed, enqueuing");
      enqueueMqttMessage(data_topic, payload);
    }
  } else {
    Serial.println("MQTT client not connected, enqueuing");
    enqueueMqttMessage(data_topic, payload);
  }
}

bool enqueueMqttMessage(String topic, String payload) {
  if (mqttQueueCount >= MQTT_QUEUE_SIZE) {
    Serial.println("MQTT queue is full!");
    return false;
  }
  mqttQueue[mqttQueueHead].topic = topic;
  mqttQueue[mqttQueueHead].payload = payload;
  mqttQueueHead = (mqttQueueHead + 1) % MQTT_QUEUE_SIZE;
  mqttQueueCount++;
  Serial.println("Enqueued MQTT message. Queue size: " + String(mqttQueueCount));
  return true;
}

void processMqttQueue() {
  if (!client.connected() || mqttQueueCount == 0) return;

  Serial.println("Processing MQTT queue...");
  while (mqttQueueCount > 0) {
    Serial.print("Attempting to publish queued message to: ");
    Serial.println(mqttQueue[mqttQueueTail].topic);
    if (client.publish(mqttQueue[mqttQueueTail].topic.c_str(), (uint8_t*)mqttQueue[mqttQueueTail].payload.c_str(), mqttQueue[mqttQueueTail].payload.length(), false)) {
      Serial.println("Published queued message: " + mqttQueue[mqttQueueTail].payload);
      mqttQueueTail = (mqttQueueTail + 1) % MQTT_QUEUE_SIZE;
      mqttQueueCount--;
    } else {
      Serial.println("Failed to publish queued message");
      break;
    }
  }
}

// === RELAY CONTROL: NORMAL OPERATION ===

void handleLightControl(bool state) {
  lightState = state;
  digitalWrite(relay1Pin, state ? LOW : HIGH);  // Active LOW: LOW = ON, HIGH = OFF
  Serial.println("Light turned " + String(state ? "ON" : "OFF"));
  publishStatus(state ? "light_on" : "light_off");
}

void handleFanControl(bool state) {
  fanState = state;
  digitalWrite(relay2Pin, state ? LOW : HIGH);  // Active LOW: LOW = ON, HIGH = OFF
  Serial.println("Fan turned " + String(state ? "ON" : "OFF"));
  publishStatus(state ? "fan_on" : "fan_off");
}

void handleRelayControl(int relayNumber, bool state) {
  int relayPin = -1;
  String deviceName = "";
  bool* stateVar = nullptr;

  switch (relayNumber) {
    case 1: relayPin = relay1Pin; deviceName = "Light"; stateVar = &lightState; break;
    case 2: relayPin = relay2Pin; deviceName = "Fan"; stateVar = &fanState; break;
    case 3: relayPin = relay3Pin; deviceName = "Relay 3"; stateVar = &relay3State; break;
    case 5: relayPin = realModelPin; deviceName = "Real Model"; stateVar = &realModelState; break;
    default:
      Serial.println("Invalid relay number: " + String(relayNumber));
      return;
  }

  digitalWrite(relayPin, state ? LOW : HIGH);  // Active LOW: LOW = ON, HIGH = OFF
  if (stateVar) *stateVar = state;
  Serial.println(deviceName + " (Relay " + String(relayNumber) + ") turned " + String(state ? "ON" : "OFF"));
  publishStatus("relay" + String(relayNumber) + "_" + String(state ? "on" : "off"));
}

void handleRealModelControl(bool state) {
  realModelState = state;
  digitalWrite(realModelPin, state ? LOW : HIGH);  // Active LOW: LOW = ON, HIGH = OFF
  Serial.println("Real Model turned " + String(state ? "ON" : "OFF"));
  publishStatus(state ? "real_model_on" : "real_model_off");
}

void handleSmartAutomation() {
  // Smart automation is disabled when relays are forced OFF
  return;
}

// === WiFi CONFIGURATION AND WEBHOOK FUNCTIONS ===

void startAPMode() {
  apModeActive = true;
  Serial.println("Starting AP Mode...");
  digitalWrite(LED_BUILTIN, LOW);

  WiFi.disconnect(true);
  WiFi.mode(WIFI_AP);
  WiFi.softAP(apConfigSsid);

  IPAddress apIP = WiFi.softAPIP();
  Serial.print("AP IP address: ");
  Serial.println(apIP);

  dnsServer.setErrorReplyCode(DNSReplyCode::NoError);
  dnsServer.start(53, "*", apIP);

  webServer.on("/", HTTP_GET, handleRoot);
  webServer.on("/save", HTTP_POST, handleSave);
  webServer.on("/generate_204", HTTP_GET, handleRoot);
  webServer.on("/fwlink", HTTP_GET, handleRoot);
  webServer.on("/ncsi.txt", HTTP_GET, handleRoot);
  webServer.onNotFound(handleRoot);

  webServer.begin();
  Serial.print("Web Server started. Connect to SSID: '");
  Serial.print(apConfigSsid);
  Serial.println("' to configure WiFi.");
}

void handleRoot() {
  String html = R"rawliteral(
<!DOCTYPE HTML><html><head>
<title>IoT Platform WiFi Setup</title>
<meta name="viewport" content="width=device-width, initial-scale=1">
<style>
  body { font-family: Arial, sans-serif; margin: 0; padding: 20px; background-color: #f0f8ff; display: flex; justify-content: center; align-items: center; min-height: 100vh; text-align: center;}
  .container { background-color: #fff; padding: 25px; border-radius: 10px; box-shadow: 0 4px 8px rgba(0,0,0,0.15); max-width: 450px; width: 90%; }
  h1 { color: #005a9c; margin-bottom: 20px; }
  label { display: block; margin-bottom: 8px; font-weight: bold; color: #333; text-align: left; }
  input[type="text"], input[type="password"] { width: calc(100% - 22px); padding: 12px; margin-bottom: 20px; border: 1px solid #ccc; border-radius: 5px; box-sizing: border-box; }
  input[type="submit"] { background-color: #007bff; color: white; padding: 12px 20px; border: none; border-radius: 5px; cursor: pointer; font-size: 16px; width: 100%; transition: background-color 0.3s; }
  input[type="submit"]:hover { background-color: #0056b3; }
</style>
</head><body>
<div class="container">
  <h1>IoT Platform WiFi Setup</h1>
  <form method="POST" action="/save">
    <label for="ssid">WiFi Network Name (SSID):</label>
    <input type="text" id="ssid" name="ssid" placeholder="Enter WiFi SSID" required><br>
    <label for="password">Password:</label>
    <input type="password" id="password" name="password" placeholder="Enter WiFi Password"><br>
    <input type="submit" value="Save & Connect">
  </form>
</div>
</body></html>
)rawliteral";
  webServer.send(200, "text/html", html);
}

void handleSave() {
  String new_ssid_str = webServer.arg("ssid");
  String new_pass_str = webServer.arg("password");

  Serial.println("Received new WiFi credentials via web form:");
  Serial.print("SSID: '"); Serial.print(new_ssid_str); Serial.println("'");
  Serial.println(new_pass_str.length() > 0 ? "Password: [set]" : "Password: [not set]");

  if (new_ssid_str.length() == 0 || new_ssid_str.length() > sizeof(actual_ssid) - 1) {
    String err_html = R"rawliteral(
    <!DOCTYPE HTML><html><head><title>Error</title></head><body>
    <h1>Error: Invalid SSID. It cannot be empty or too long.</h1><a href="/">Try again</a>
    </body></html>)rawliteral";
    webServer.send(400, "text/html", err_html);
    return;
  }
  if (new_pass_str.length() > sizeof(actual_password) - 1) {
    String err_html = R"rawliteral(
    <!DOCTYPE HTML><html><head><title>Error</title></head><body>
    <h1>Error: Password too long.</h1><a href="/">Try again</a>
    </body></html>)rawliteral";
    webServer.send(400, "text/html", err_html);
    return;
  }

  strncpy(actual_ssid, new_ssid_str.c_str(), sizeof(actual_ssid) - 1);
  actual_ssid[sizeof(actual_ssid) - 1] = '\0';
  strncpy(actual_password, new_pass_str.c_str(), sizeof(actual_password) - 1);
  actual_password[sizeof(actual_password) - 1] = '\0';

  EEPROM.begin(EEPROM_SIZE);
  for (int i = 0; i < sizeof(actual_ssid); i++) {
    EEPROM.write(SSID_ADDR + i, actual_ssid[i]);
  }
  for (int i = 0; i < sizeof(actual_password); i++) {
    EEPROM.write(PASS_ADDR + i, actual_password[i]);
  }
  EEPROM.commit();
  EEPROM.end();

  Serial.println("Credentials saved to EEPROM.");

  String ok_html = R"rawliteral(
<!DOCTYPE HTML><html><head><title>IoT Platform Setup</title>
<meta http-equiv="refresh" content="7;url=http://connectivitycheck.gstatic.com/generate_204">
<style> body { font-family: Arial, sans-serif; text-align: center; padding: 50px; background-color: #e6f7ff; color: #004085;} h1 {color: #007bff;} p {font-size: 1.1em;} </style>
</head><body>
<h1>Credentials Saved!</h1><p>Attempting to connect to '<b>)rawliteral" + new_ssid_str + R"rawliteral(</b>'.</p>
<p>If connection is successful, this device will exit setup mode. You may need to reconnect your phone/computer to your regular WiFi network.</p>
<p>This page will attempt to redirect in 7 seconds to help your device recognize the network change...</p>
</body></html>
)rawliteral";
  webServer.send(200, "text/html", ok_html);
  delay(200);

  Serial.println("Stopping AP Mode...");
  webServer.stop();
  dnsServer.stop();
  WiFi.softAPdisconnect(true);
  apModeActive = false;
  digitalWrite(LED_BUILTIN, LOW);

  Serial.println("Attempting to connect with new credentials...");
  connectToWiFi(true);
}

void loadCredentialsFromEEPROM() {
  EEPROM.begin(EEPROM_SIZE);
  for (int i = 0; i < sizeof(actual_ssid); i++) {
    actual_ssid[i] = EEPROM.read(SSID_ADDR + i);
  }
  actual_ssid[sizeof(actual_ssid) - 1] = '\0';
  for (int i = 0; i < sizeof(actual_password); i++) {
    actual_password[i] = EEPROM.read(PASS_ADDR + i);
  }
  actual_password[sizeof(actual_password) - 1] = '\0';
  EEPROM.end();
}

void checkButtonAndSendWebhook() {
  int currentButtonReading = digitalRead(buttonPin);

  if (currentButtonReading != lastFlickerButtonState) {
    lastDebounceTime = millis();
  }
  lastFlickerButtonState = currentButtonReading;

  if ((millis() - lastDebounceTime) > debounceDelay) {
    if (currentButtonReading != lastStableButtonState) {
      lastStableButtonState = currentButtonReading;

      if (lastStableButtonState == LOW) {
        Serial.println("Button pressed!");
        if (WiFi.status() == WL_CONNECTED) {
          digitalWrite(LEDPin, HIGH);
          sendGetRequest();
        } else {
          Serial.println("WiFi not connected. Cannot send webhook.");
          for (int i = 0; i < 3; ++i) {
            digitalWrite(LEDPin, HIGH); delay(80);
            digitalWrite(LEDPin, LOW); delay(80);
          }
        }
      } else {
        Serial.println("Button released.");
        if (WiFi.status() == WL_CONNECTED) {
          digitalWrite(LEDPin, LOW);
        }
      }
    }
  }
}

void sendGetRequest() {
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("sendGetRequest: WiFi not connected. Aborting.");
    return;
  }

  WiFiClientSecure client;
  client.setInsecure();
  HTTPClient http;
  Serial.print("Sending GET request to: ");
  Serial.println(webhookURL);

  if (http.begin(client, webhookURL)) {
    int httpResponseCode = http.GET();
    if (httpResponseCode > 0) {
      Serial.print("HTTP Response code: ");
      Serial.println(httpResponseCode);
      String payload = http.getString();
      Serial.println("Response payload: ");
      Serial.println(payload);
    } else {
      Serial.print("Error on sending GET request. HTTP Response code: ");
      Serial.println(httpResponseCode);
      Serial.printf("HTTPClient error: %s\n", http.errorToString(httpResponseCode).c_str());
    }
    http.end();
  } else {
    Serial.println("Failed to initialize HTTP connection");
  }
}