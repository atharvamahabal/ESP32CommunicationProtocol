#include <BLEDevice.h>
#include <BLEServer.h>
#include <BLEUtils.h>
#include <BLE2902.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include <time.h>
#include <WiFi.h>
#include <WebServer.h>

// =============================================================
// WiFi ACCESS POINT CONFIG
// =============================================================
const char* AP_SSID     = "ESP32-AP";
const char* AP_PASSWORD = "12345678";

WebServer wifiServer(80);

// =============================================================
// BLE GLOBALS
// =============================================================
BLEServer*         pServer         = NULL;
BLECharacteristic* pCharacteristic = NULL;
bool               deviceConnected = false;

Preferences prefs;

#define SERVICE_UUID        "12345678-1234-1234-1234-1234567890ab"
#define CHARACTERISTIC_UUID "87654321-4321-4321-4321-0987654321ab"

// =============================================================
// ALARM STORAGE
// =============================================================
#define MAX_ALARMS 100

struct Alarm {
  String id;
  int    hour;
  int    minute;
  bool   days[7];
  String name;
  int    rings;
  int    volume;
  int    delayMinutes;
  int    delaySeconds;
  bool   light;
  int    lightAlarm;
  bool   active;
};

Alarm alarms[MAX_ALARMS];
int   alarmCount = 0;

// =============================================================
// TIMER STORAGE
// =============================================================
bool          timerActive           = false;
int           timerHours            = 0;
int           timerMinutes          = 0;
int           timerSeconds          = 0;
unsigned long timerStartMillis      = 0;
bool          timerFinishedNotified = false;

bool          timerPaused           = false;
unsigned long timerPausedRemaining  = 0;

int           timerChimes           = 0;
int           timerChimesFired      = 0;
unsigned long timerChimeDelayMs     = 0;
unsigned long timerFinishedAtMillis = 0;

// =============================================================
// CONFIG STORAGE
// =============================================================
struct SoundConfig {
  bool chimeInTheHour;
  bool chimeOnce;
  bool chimeHourlyCount;
};

struct SilentHours {
  String start;
  String end;
};

struct DeviceConfig {
  String      setTimeMode;
  String      manualTime;
  SoundConfig addSound;
  SilentHours silentHours;
  int         lightAlarmRampMinutes;
  String      language;
};

DeviceConfig deviceConfig = {
  "auto", "",
  { false, false, false },
  { "22:00", "07:00" },
  10, "en"
};

// =============================================================
// COMMUNITY STORAGE
// =============================================================
#define MAX_COMMUNITIES 20
#define MAX_BREAKS      20
#define MAX_MEMBERS     25

struct CommunityBreak {
  String startTime;
  int    durationMinutes;
};

struct Community {
  String         id;
  String         communityType;
  String         startDate;
  String         endDate;
  String         startTime;
  String         endTime;
  String         name;
  String         createdBy;
  CommunityBreak breaks[MAX_BREAKS];
  int            breakCount;
  String         members[MAX_MEMBERS];
  int            memberCount;
  bool           isDraft;
};

Community communities[MAX_COMMUNITIES];
int       communityCount = 0;

// =============================================================
// FORWARD DECLARATIONS
// =============================================================
void handleReceivedJSON(String jsonStr, bool viaBLE);
void sendResponse(String request_id, bool status, String message, bool viaBLE);
void sendAllAlarmsResponse(String request_id, bool viaBLE);
void sendCommunityListResponse(String request_id, bool viaBLE);
void bleNotifyChunked(const String &payload);
void wifiSendJSON(const String &payload);
void sendToTransport(const String &payload, bool viaBLE);
void saveAlarmsToNVS();
void loadAlarmsFromNVS();
void saveConfigToNVS();
void loadConfigFromNVS();
void saveCommunitiesToNVS();
void loadCommunitiesFromNVS();
void deleteAlarmByIndex(int index, const String &request_id, bool viaBLE);
String getTimestamp();
void fireChime(int chimeNumber, int totalChimes);

// =============================================================
// TRANSPORT HELPER â€” routes output to BLE or WiFi response
// =============================================================
void sendToTransport(const String &payload, bool viaBLE) {
  Serial.println(payload);
  if (viaBLE) {
    if (deviceConnected) bleNotifyChunked(payload);
  } else {
    wifiSendJSON(payload);
  }
}

// =============================================================
// WiFi HANDLERS â€” each endpoint reads body and calls handleReceivedJSON
// =============================================================
void wifiSendJSON(const String &payload) {
  wifiServer.send(200, "application/json", payload);
}

// Generic handler: wraps the HTTP body with optional type injection
void wifiHandlePost() {
  String body = wifiServer.arg("plain");
  handleReceivedJSON(body, false);
}

// GET /status  â€” convenience shortcut (returns alarms + timer)
void wifiHandleStatus() {
  StaticJsonDocument<200> req;
  req["type"]       = "get_alarms";
  req["request_id"] = "wifi_status";
  String fakeJson;
  serializeJson(req, fakeJson);
  handleReceivedJSON(fakeJson, false);
}

// =============================================================
// BLE SERVER CALLBACKS
// =============================================================
class MyServerCallbacks : public BLEServerCallbacks {
  void onConnect(BLEServer* pServer) {
    deviceConnected = true;
    Serial.println("BLE Connected");
  }
  void onDisconnect(BLEServer* pServer) {
    deviceConnected = false;
    Serial.println("BLE Disconnected");
    pServer->startAdvertising();
  }
};

// =============================================================
// BLE CHARACTERISTIC CALLBACKS
// =============================================================
class MyCharacteristicCallbacks : public BLECharacteristicCallbacks {
  void onWrite(BLECharacteristic *pCharacteristic) {
    String rxValue = pCharacteristic->getValue().c_str();
    Serial.println("BLE RX RAW:");
    Serial.println(rxValue);
    if (!rxValue.endsWith("}")) {
      Serial.println("Waiting for full JSON...");
      return;
    }
    handleReceivedJSON(rxValue, true);
  }
};

// =============================================================
// SETUP
// =============================================================
void setup() {
  Serial.begin(115200);
  Serial.println("\n=== ESP32 BLE + WiFi ALARM SERVER START ===");

  prefs.begin("alarms", false);
  loadAlarmsFromNVS();
  loadConfigFromNVS();
  loadCommunitiesFromNVS();

  // â”€â”€ WiFi Access Point â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€
  WiFi.mode(WIFI_AP);
  WiFi.softAP(AP_SSID, AP_PASSWORD);
  Serial.print("WiFi AP started â€” IP: ");
  Serial.println(WiFi.softAPIP());

  // All commands go to /command as a POST with a JSON body.
  // Additional convenience shortcuts are kept for compatibility.
  wifiServer.on("/command",  HTTP_POST, wifiHandlePost);
  wifiServer.on("/alarm",    HTTP_POST, wifiHandlePost);
  wifiServer.on("/timer",    HTTP_POST, wifiHandlePost);
  wifiServer.on("/config",   HTTP_POST, wifiHandlePost);
  wifiServer.on("/community",HTTP_POST, wifiHandlePost);
  wifiServer.on("/status",   HTTP_GET,  wifiHandleStatus);
  wifiServer.begin();
  Serial.println("WiFi WebServer started");

  // â”€â”€ BLE â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€
  BLEDevice::init("ESP32_BLE_ALARM");
  pServer = BLEDevice::createServer();
  pServer->setCallbacks(new MyServerCallbacks());

  BLEService *pService = pServer->createService(SERVICE_UUID);
  pCharacteristic = pService->createCharacteristic(
    CHARACTERISTIC_UUID,
    BLECharacteristic::PROPERTY_READ  |
    BLECharacteristic::PROPERTY_WRITE |
    BLECharacteristic::PROPERTY_NOTIFY
  );
  pCharacteristic->addDescriptor(new BLE2902());
  pCharacteristic->setCallbacks(new MyCharacteristicCallbacks());
  pService->start();

  BLEAdvertising *pAdvertising = BLEDevice::getAdvertising();
  pAdvertising->addServiceUUID(SERVICE_UUID);
  BLEDevice::startAdvertising();

  configTime(0, 0, "pool.ntp.org");
  Serial.println("BLE Advertising started");
}

// =============================================================
// LOOP
// =============================================================
void loop() {
  // Handle WiFi HTTP clients
  wifiServer.handleClient();

  // Handle Serial input
  if (Serial.available()) {
    delay(50);
    String json = Serial.readString();
    json.trim();
    if (json.length()) {
      Serial.println("SERIAL RX:");
      Serial.println(json);
      handleReceivedJSON(json, true); // Serial mirrors to BLE notify if connected
    }
  }

  // Timer countdown
  if (timerActive && !timerPaused) {
    unsigned long elapsed      = millis() - timerStartMillis;
    unsigned long totalSeconds = timerHours * 3600UL + timerMinutes * 60UL + timerSeconds;
    if (elapsed / 1000UL >= totalSeconds) {
      timerActive = false;
      if (!timerFinishedNotified) {
        fireChime(0, timerChimes);
        timerFinishedNotified = true;
        timerChimesFired      = 0;
        timerFinishedAtMillis = millis();
      }
    }
  } else {
    if (!timerActive) timerFinishedNotified = false;
  }

  // Chime sequence after timer finishes
  if (timerFinishedNotified && timerChimes > 0 && timerChimesFired < timerChimes) {
    unsigned long msSinceFinish = millis() - timerFinishedAtMillis;
    unsigned long nextChimeAt   = (unsigned long)(timerChimesFired + 1) * timerChimeDelayMs;
    if (msSinceFinish >= nextChimeAt) {
      timerChimesFired++;
      fireChime(timerChimesFired, timerChimes);
    }
  }
}

// =============================================================
// JSON HANDLER  (viaBLE=true â†’ respond via BLE; false â†’ via WiFi)
// =============================================================
void handleReceivedJSON(String jsonStr, bool viaBLE) {
  Serial.println("handleReceivedJSON CALLED");
  StaticJsonDocument<4096> doc;
  if (deserializeJson(doc, jsonStr)) {
    sendResponse("", false, "Invalid JSON", viaBLE);
    return;
  }

  String type       = doc["type"]       | "";
  String request_id = doc["request_id"] | "";

  // â”€â”€ TIMER MODULE â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€
  if (type == "start_timer") {
    timerActive           = true;
    timerPaused           = false;
    timerPausedRemaining  = 0;
    timerHours            = doc["hours"]          | 0;
    timerMinutes          = doc["minutes"]         | 0;
    timerSeconds          = doc["seconds"]         | 0;
    timerStartMillis      = millis();
    timerFinishedNotified = false;
    timerChimes           = doc["chimes"]          | 0;
    int delayMins         = doc["delay_minutes"]   | 0;
    int delaySecs         = doc["delay_seconds"]   | 0;
    timerChimeDelayMs     = (delayMins * 60UL + delaySecs) * 1000UL;
  
    timerChimesFired      = 0;
    timerFinishedAtMillis = 0;
    DynamicJsonDocument response(512); String output;
    response["type"]="start_timer_response"; response["request_id"]=request_id;
    response["timestamp"]=getTimestamp(); response["status"]="ok";
    response["message"]="Timer started successfully";
    serializeJson(response, output);
    sendToTransport(output, viaBLE);
  }
  else if (type == "stop_timer") {
    timerActive=false; timerPaused=false; timerPausedRemaining=0;
    timerFinishedNotified=false; timerChimesFired=timerChimes;
    DynamicJsonDocument response(512); String output;
    response["type"]="stop_timer_response"; response["request_id"]=request_id;
    response["timestamp"]=getTimestamp(); response["status"]="ok";
    response["message"]="Timer stopped";
    serializeJson(response, output);
    sendToTransport(output, viaBLE);
  }
  else if (type == "pause_timer") {
    DynamicJsonDocument response(512); String output;
    response["type"]="pause_timer_response"; response["request_id"]=request_id;
    response["timestamp"]=getTimestamp();
    if (!timerActive || timerPaused) {
      response["status"]=false;
      response["message"]=timerPaused?"Already paused":"No active timer";
    } else {
      unsigned long totalMillis=(timerHours*3600UL+timerMinutes*60UL+timerSeconds)*1000UL;
      unsigned long elapsed=millis()-timerStartMillis;
      timerPausedRemaining=(elapsed<totalMillis)?(totalMillis-elapsed):0;
      timerPaused=true;
      long sec=timerPausedRemaining/1000;
      response["status"]=true; response["message"]="Timer paused";
      response["remaining_seconds"]=sec; response["hours"]=sec/3600;
      response["minutes"]=(sec%3600)/60; response["seconds"]=sec%60;
    }
    serializeJson(response, output);
    sendToTransport(output, viaBLE);
  }
  else if (type == "resume_timer") {
    DynamicJsonDocument response(512); String output;
    response["type"]="resume_timer_response"; response["request_id"]=request_id;
    response["timestamp"]=getTimestamp();
    if (!timerActive || !timerPaused) {
      response["status"]=false;
      response["message"]=!timerActive?"No active timer":"Timer is not paused";
    } else {
      unsigned long totalMillis=(timerHours*3600UL+timerMinutes*60UL+timerSeconds)*1000UL;
      timerStartMillis=millis()-(totalMillis-timerPausedRemaining);
      timerPaused=false; response["status"]=true; response["message"]="Timer resumed";
    }
    serializeJson(response, output);
    sendToTransport(output, viaBLE);
  }

  else if (type == "get_timer") {
    DynamicJsonDocument response(512); String output;
    response["type"]="get_timer_response"; response["request_id"]=request_id;
    response["timestamp"]=getTimestamp(); response["active"]=timerActive; response["paused"]=timerPaused;
    long remaining=0;
    if (timerActive) {
      if (timerPaused) {
        remaining=(long)(timerPausedRemaining/1000); if(remaining<0)remaining=0;
      } else {
        unsigned long elapsed=millis()-timerStartMillis;
        unsigned long totalSec=timerHours*3600UL+timerMinutes*60UL+timerSeconds;
        remaining=(long)totalSec-(long)(elapsed/1000UL); if(remaining<0)remaining=0;
      }
    }
    long h=remaining/3600, m=(remaining%3600)/60, s=remaining%60;
    char buf[16]; snprintf(buf,sizeof(buf),"%02ld:%02ld:%02ld",h,m,s);
    response["remaining_seconds"]=remaining; response["remaining_time"]=buf;
    response["hours"]=h; response["minutes"]=m; response["seconds"]=s;
    response["chimes"]        = timerChimes;
    response["delay_minutes"] = (timerChimeDelayMs / 1000UL) / 60;
    response["delay_seconds"] = (timerChimeDelayMs / 1000UL) % 60;
    response["chimes_fired"]  = timerChimesFired;
    serializeJson(response, output);
    sendToTransport(output, viaBLE);
}

/*
  else if (type == "get_timer") {
    DynamicJsonDocument response(512); String output;
    response["type"]="get_timer_response"; response["request_id"]=request_id;
    response["timestamp"]=getTimestamp(); response["active"]=timerActive; response["paused"]=timerPaused;
    long remaining=0;
    if (timerActive) {
      if (timerPaused) {
        remaining=(long)(timerPausedRemaining/1000); if(remaining<0)remaining=0;
      } else {
        unsigned long elapsed=millis()-timerStartMillis;
        unsigned long totalSec=timerHours*3600UL+timerMinutes*60UL+timerSeconds;
        remaining=(long)totalSec-(long)(elapsed/1000UL); if(remaining<0)remaining=0;
      }
    }
    long h=remaining/3600, m=(remaining%3600)/60, s=remaining%60;
    char buf[16]; snprintf(buf,sizeof(buf),"%02ld:%02ld:%02ld",h,m,s);
    response["remaining_seconds"]=remaining; response["remaining_time"]=buf;
    response["hours"]=h; response["minutes"]=m; response["seconds"]=s;
    serializeJson(response, output);
    sendToTransport(output, viaBLE);
  }*/

  // â”€â”€ ALARM MODULE â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€
  else if (type == "add_alarm") {
    String newId = doc["id"] | "";
    if (newId.length()==0)     { sendResponse(request_id,false,"Alarm ID missing",viaBLE);    return; }
    for(int i=0;i<alarmCount;i++)
      if(alarms[i].id==newId)  { sendResponse(request_id,false,"Alarm ID exists",viaBLE);     return; }
    if(alarmCount>=MAX_ALARMS) { sendResponse(request_id,false,"Alarm limit reached",viaBLE); return; }
    Alarm &a=alarms[alarmCount++];
    a.id=newId; a.hour=doc["hour"]; a.minute=doc["minute"];
    a.name=doc["name"]|""; a.rings=doc["rings"]|1; a.volume=doc["volume"]|5;
    a.light=doc["light"]|false; a.lightAlarm=doc["lightAlarm"]|0;
    a.active=doc["active"]|true;
    a.delayMinutes=doc["delay"]["minutes"]|0;
    a.delaySeconds=doc["delay"]["seconds"]|0;
    //  a.delayMinutes=doc["delay"]["minutes"]|0;
    JsonArray d=doc["days"]; for(int i=0;i<7;i++) a.days[i]=d[i]|false;
    saveAlarmsToNVS(); sendResponse(request_id,true,"Alarm added",viaBLE);
  }
  else if (type == "edit_alarm") {
    String id=doc["id"]|"";
    for(int i=0;i<alarmCount;i++) {
      if(alarms[i].id==id) {
        if(doc.containsKey("hour"))       alarms[i].hour=doc["hour"];
        if(doc.containsKey("minute"))     alarms[i].minute=doc["minute"];
        if(doc.containsKey("name"))       alarms[i].name=doc["name"].as<String>();
        if(doc.containsKey("rings"))      alarms[i].rings=doc["rings"];
        if(doc.containsKey("volume"))     alarms[i].volume=doc["volume"];
        if(doc.containsKey("light"))      alarms[i].light=doc["light"];
        if(doc.containsKey("lightAlarm")) alarms[i].lightAlarm=doc["lightAlarm"];
        if(doc.containsKey("active"))     alarms[i].active=doc["active"];
       if(doc.containsKey("delay")) {
    alarms[i].delayMinutes=doc["delay"]["minutes"]|alarms[i].delayMinutes;
    alarms[i].delaySeconds=doc["delay"]["seconds"]|alarms[i].delaySeconds;
}
        if(doc.containsKey("days")) { JsonArray d=doc["days"]; for(int j=0;j<7;j++) alarms[i].days[j]=d[j]|alarms[i].days[j]; }
        saveAlarmsToNVS(); sendResponse(request_id,true,"Alarm updated",viaBLE); return;
      }
    }
    sendResponse(request_id,false,"Alarm not found",viaBLE);
  }
  else if (type == "delete_alarm") {
    String id=doc["id"]|"";
    for(int i=0;i<alarmCount;i++) {
      if(alarms[i].id==id) {
        for(int j=i;j<alarmCount-1;j++) alarms[j]=alarms[j+1];
        alarmCount--; saveAlarmsToNVS(); sendResponse(request_id,true,"Alarm deleted",viaBLE); return;
      }
    }
    sendResponse(request_id,false,"Alarm not found",viaBLE);
  }
  else if (type == "delete_alarm_index") {
    deleteAlarmByIndex(doc["index"]|-1, request_id, viaBLE);
  }
  else if (type == "get_alarms") {
    sendAllAlarmsResponse(request_id, viaBLE);
  }

  // â”€â”€ CONFIG MODULE â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€
  else if (type == "set_config") {
    if(doc.containsKey("set_time_mode")) deviceConfig.setTimeMode=doc["set_time_mode"].as<String>();
    if(deviceConfig.setTimeMode=="manual") {
      if(doc.containsKey("manual_time")&&!doc["manual_time"].isNull()) {
        deviceConfig.manualTime=doc["manual_time"].as<String>();
        struct tm tm={}; int year,month,day,hour,minute,second;
        if(sscanf(deviceConfig.manualTime.c_str(),"%d-%d-%dT%d:%d:%dZ",&year,&month,&day,&hour,&minute,&second)==6) {
          tm.tm_year=year-1900; tm.tm_mon=month-1; tm.tm_mday=day;
          tm.tm_hour=hour; tm.tm_min=minute; tm.tm_sec=second;
          time_t t=mktime(&tm); struct timeval tv={.tv_sec=t,.tv_usec=0}; settimeofday(&tv,NULL);
        }
      }
    } else { deviceConfig.manualTime=""; configTime(0,0,"pool.ntp.org"); }
    if(doc.containsKey("add_sound")) {
      JsonObject s=doc["add_sound"];
      if(s.containsKey("chime_in_the_hour"))  deviceConfig.addSound.chimeInTheHour=s["chime_in_the_hour"];
      if(s.containsKey("chime_once"))         deviceConfig.addSound.chimeOnce=s["chime_once"];
      if(s.containsKey("chime_hourly_count")) deviceConfig.addSound.chimeHourlyCount=s["chime_hourly_count"];
    }
    if(doc.containsKey("silent_hours")) {
      JsonObject sh=doc["silent_hours"];
      if(sh.containsKey("start")) deviceConfig.silentHours.start=sh["start"].as<String>();
      if(sh.containsKey("end"))   deviceConfig.silentHours.end=sh["end"].as<String>();
    }
    if(doc.containsKey("light_alarm_ramp_minutes")) deviceConfig.lightAlarmRampMinutes=doc["light_alarm_ramp_minutes"];
    if(doc.containsKey("language")) deviceConfig.language=doc["language"].as<String>();
    saveConfigToNVS();
    DynamicJsonDocument response(512); String output;
    response["type"]="set_config_response"; response["request_id"]=request_id;
    response["timestamp"]=getTimestamp(); response["status"]="ok";
    response["message"]="Configuration updated successfully";
    serializeJson(response,output);
    sendToTransport(output, viaBLE);
  }
  else if (type == "get_config") {
    DynamicJsonDocument response(1024); String output;
    response["type"]="config_data"; response["request_id"]=request_id;
    response["timestamp"]=getTimestamp(); response["status"]="ok";
    JsonObject data=response.createNestedObject("data");
    data["set_time_mode"]=deviceConfig.setTimeMode;
    if(deviceConfig.setTimeMode=="manual"&&deviceConfig.manualTime.length()>0)
      data["manual_time"]=deviceConfig.manualTime;
    else data["manual_time"]=(char*)NULL;
    JsonObject sound=data.createNestedObject("add_sound");
    sound["chime_in_the_hour"]=deviceConfig.addSound.chimeInTheHour;
    sound["chime_once"]=deviceConfig.addSound.chimeOnce;
    sound["chime_hourly_count"]=deviceConfig.addSound.chimeHourlyCount;
    JsonObject silent=data.createNestedObject("silent_hours");
    silent["start"]=deviceConfig.silentHours.start; silent["end"]=deviceConfig.silentHours.end;
    data["light_alarm_ramp_minutes"]=deviceConfig.lightAlarmRampMinutes;
    data["language"]=deviceConfig.language;
    serializeJson(response,output);
    sendToTransport(output, viaBLE);
  }

  // â”€â”€ COMMUNITY MODULE â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€
  else if (type == "add_community") {
    String newId=doc["id"]|""; String userId=doc["user_id"]|"";
    if(newId.length()==0)  { sendResponse(request_id,false,"Community ID missing",viaBLE); return; }
    if(userId.length()==0) { sendResponse(request_id,false,"user_id missing",viaBLE);      return; }
    for(int i=0;i<communityCount;i++)
      if(communities[i].id==newId) { sendResponse(request_id,false,"Community ID exists",viaBLE); return; }
    if(communityCount>=MAX_COMMUNITIES) { sendResponse(request_id,false,"Community limit reached",viaBLE); return; }
    Community &c=communities[communityCount++];
    c.id=newId; c.createdBy=userId; c.communityType=doc["community_type"]|"";
    c.name=doc["name"]|""; c.isDraft=doc["is_draft"]|false;
    c.startDate=""; c.endDate=""; c.startTime=""; c.endTime="";
    c.breakCount=0; c.memberCount=0;
    saveCommunitiesToNVS();
    DynamicJsonDocument response(256); String output;
    response["type"]="add_community_response"; response["request_id"]=request_id;
    response["timestamp"]=getTimestamp(); response["status"]="ok";
    response["message"]="Community added successfully"; response["is_draft"]=c.isDraft;
    serializeJson(response,output);
    sendToTransport(output, viaBLE);
  }
  else if (type == "add_community_schedule") {
    String id=doc["id"]|""; String userId=doc["user_id"]|"";
    if(id.length()==0)     { sendResponse(request_id,false,"Community ID missing",viaBLE); return; }
    if(userId.length()==0) { sendResponse(request_id,false,"user_id missing",viaBLE);      return; }
    for(int i=0;i<communityCount;i++) {
      if(communities[i].id==id) {
        if(communities[i].createdBy!=userId) { sendResponse(request_id,false,"Only creator can update this community",viaBLE); return; }
        communities[i].startDate=doc["start_date"]|""; communities[i].endDate=doc["end_date"]|"";
        communities[i].startTime=doc["start_time"]|""; communities[i].endTime=doc["end_time"]|"";
        saveCommunitiesToNVS();
        DynamicJsonDocument response(256); String output;
        response["type"]="add_community_schedule_response"; response["request_id"]=request_id;
        response["timestamp"]=getTimestamp(); response["status"]="ok";
        response["message"]="Community schedule added successfully";
        serializeJson(response,output); sendToTransport(output, viaBLE); return;
      }
    }
    sendResponse(request_id,false,"Community not found",viaBLE);
  }
  else if (type == "add_community_breaks") {
    String id=doc["id"]|""; String userId=doc["user_id"]|"";
    if(id.length()==0)     { sendResponse(request_id,false,"Community ID missing",viaBLE); return; }
    if(userId.length()==0) { sendResponse(request_id,false,"user_id missing",viaBLE);      return; }
    for(int i=0;i<communityCount;i++) {
      if(communities[i].id==id) {
        if(communities[i].createdBy!=userId) { sendResponse(request_id,false,"Only creator can update this community",viaBLE); return; }
        communities[i].breakCount=0;
        if(doc.containsKey("breaks")) {
          JsonArray bArr=doc["breaks"];
          for(JsonObject b:bArr) {
            if(communities[i].breakCount>=MAX_BREAKS) break;
            communities[i].breaks[communities[i].breakCount].startTime=b["start_time"]|"";
            communities[i].breaks[communities[i].breakCount].durationMinutes=b["duration_minutes"]|0;
            communities[i].breakCount++;
          }
        }
        saveCommunitiesToNVS();
        DynamicJsonDocument response(256); String output;
        response["type"]="add_community_breaks_response"; response["request_id"]=request_id;
        response["timestamp"]=getTimestamp(); response["status"]="ok";
        response["message"]="Community breaks added successfully";
        serializeJson(response,output); sendToTransport(output, viaBLE); return;
      }
    }
    sendResponse(request_id,false,"Community not found",viaBLE);
  }
  else if (type == "edit_community") {
    String id=doc["id"]|""; String userId=doc["user_id"]|"";
    if(id.length()==0)     { sendResponse(request_id,false,"Community ID missing",viaBLE); return; }
    if(userId.length()==0) { sendResponse(request_id,false,"user_id missing",viaBLE);      return; }
    for(int i=0;i<communityCount;i++) {
      if(communities[i].id==id) {
        if(communities[i].createdBy!=userId) { sendResponse(request_id,false,"Only creator can edit this community",viaBLE); return; }
        if(doc.containsKey("name"))           communities[i].name=doc["name"].as<String>();
        if(doc.containsKey("community_type")) communities[i].communityType=doc["community_type"].as<String>();
        if(doc.containsKey("is_draft"))       communities[i].isDraft=doc["is_draft"].as<bool>();
        saveCommunitiesToNVS();
        DynamicJsonDocument response(256); String output;
        response["type"]="edit_community_response"; response["request_id"]=request_id;
        response["timestamp"]=getTimestamp(); response["status"]="ok";
        response["message"]="Community updated successfully"; response["is_draft"]=communities[i].isDraft;
        serializeJson(response,output); sendToTransport(output, viaBLE); return;
      }
    }
    sendResponse(request_id,false,"Community not found",viaBLE);
  }
  else if (type == "edit_community_schedule") {
    String id=doc["id"]|""; String userId=doc["user_id"]|"";
    if(id.length()==0)     { sendResponse(request_id,false,"Community ID missing",viaBLE); return; }
    if(userId.length()==0) { sendResponse(request_id,false,"user_id missing",viaBLE);      return; }
    for(int i=0;i<communityCount;i++) {
      if(communities[i].id==id) {
        if(communities[i].createdBy!=userId) { sendResponse(request_id,false,"Only creator can edit this community",viaBLE); return; }
        if(doc.containsKey("start_date")) communities[i].startDate=doc["start_date"].as<String>();
        if(doc.containsKey("end_date"))   communities[i].endDate=doc["end_date"].as<String>();
        if(doc.containsKey("start_time")) communities[i].startTime=doc["start_time"].as<String>();
        if(doc.containsKey("end_time"))   communities[i].endTime=doc["end_time"].as<String>();
        saveCommunitiesToNVS();
        DynamicJsonDocument response(256); String output;
        response["type"]="edit_community_schedule_response"; response["request_id"]=request_id;
        response["timestamp"]=getTimestamp(); response["status"]="ok";
        response["message"]="Community schedule updated successfully";
        serializeJson(response,output); sendToTransport(output, viaBLE); return;
      }
    }
    sendResponse(request_id,false,"Community not found",viaBLE);
  }
  else if (type == "edit_community_breaks") {
    String id=doc["id"]|""; String userId=doc["user_id"]|"";
    if(id.length()==0)     { sendResponse(request_id,false,"Community ID missing",viaBLE); return; }
    if(userId.length()==0) { sendResponse(request_id,false,"user_id missing",viaBLE);      return; }
    for(int i=0;i<communityCount;i++) {
      if(communities[i].id==id) {
        if(communities[i].createdBy!=userId) { sendResponse(request_id,false,"Only creator can edit this community",viaBLE); return; }
        communities[i].breakCount=0;
        if(doc.containsKey("breaks")) {
          JsonArray bArr=doc["breaks"];
          for(JsonObject b:bArr) {
            if(communities[i].breakCount>=MAX_BREAKS) break;
            communities[i].breaks[communities[i].breakCount].startTime=b["start_time"]|"";
            communities[i].breaks[communities[i].breakCount].durationMinutes=b["duration_minutes"]|0;
            communities[i].breakCount++;
          }
        }
        saveCommunitiesToNVS();
        DynamicJsonDocument response(256); String output;
        response["type"]="edit_community_breaks_response"; response["request_id"]=request_id;
        response["timestamp"]=getTimestamp(); response["status"]="ok";
        response["message"]="Community breaks updated successfully";
        serializeJson(response,output); sendToTransport(output, viaBLE); return;
      }
    }
    sendResponse(request_id,false,"Community not found",viaBLE);
  }
  else if (type == "delete_community") {
    String id=doc["id"]|"";
    for(int i=0;i<communityCount;i++) {
      if(communities[i].id==id) {
        for(int j=i;j<communityCount-1;j++) communities[j]=communities[j+1];
        communityCount--; saveCommunitiesToNVS();
        DynamicJsonDocument response(256); String output;
        response["type"]="delete_community_response"; response["request_id"]=request_id;
        response["timestamp"]=getTimestamp(); response["status"]="ok";
        response["message"]="Community deleted successfully";
        serializeJson(response,output); sendToTransport(output, viaBLE); return;
      }
    }
    sendResponse(request_id,false,"Community not found",viaBLE);
  }
  else if (type == "get_community") {
    sendCommunityListResponse(request_id, viaBLE);
  }
  else if (type == "publish_community") {
    String communityId=doc["id"]|""; String userId=doc["user_id"]|"";
    if(communityId.length()==0) { sendResponse(request_id,false,"Community ID missing",viaBLE); return; }
    if(userId.length()==0)      { sendResponse(request_id,false,"user_id missing",viaBLE);       return; }
    for(int i=0;i<communityCount;i++) {
      if(communities[i].id==communityId) {
        if(communities[i].createdBy!=userId) { sendResponse(request_id,false,"Only creator can publish this community",viaBLE); return; }
        communities[i].isDraft=false; saveCommunitiesToNVS();
        DynamicJsonDocument response(256); String output;
        response["type"]="publish_community_response"; response["request_id"]=request_id;
        response["timestamp"]=getTimestamp(); response["status"]="ok";
        response["message"]="Community published successfully";
        response["community_id"]=communityId; response["is_draft"]=false;
        serializeJson(response,output); sendToTransport(output, viaBLE); return;
      }
    }
    sendResponse(request_id,false,"Community not found",viaBLE);
  }
 else if (type == "join_community") {
    String communityId = doc["id"] | "";
    String userId      = doc["user_id"] | "";

    if (communityId.length() == 0) { sendResponse(request_id, false, "Community ID missing", viaBLE); return; }
    if (userId.length() == 0)      { sendResponse(request_id, false, "user_id missing", viaBLE);       return; }

    for (int i = 0; i < communityCount; i++) {
      if (communities[i].id == communityId) {

        // â”€â”€ CREATOR joining their own community â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€
        // Creator is implicitly a participant. Instead of rejecting, we
        // acknowledge and (optionally) schedule the community timer for them.
        if (communities[i].createdBy == userId) {
          // Calculate total community duration in seconds for a timer
          // (only if start_time and end_time are set)
          bool timerScheduled = false;
          if (communities[i].startTime.length() > 0 && communities[i].endTime.length() > 0) {
            int sh, sm, eh, em;
            if (sscanf(communities[i].startTime.c_str(), "%d:%d", &sh, &sm) == 2 &&
                sscanf(communities[i].endTime.c_str(),   "%d:%d", &eh, &em) == 2) {
              long startSec = sh * 3600L + sm * 60L;
              long endSec   = eh * 3600L + em * 60L;
              long durSec   = endSec - startSec;
              if (durSec > 0) {
                // Start community timer for creator
                timerActive           = true;
                timerPaused           = false;
                timerPausedRemaining  = 0;
                timerHours            = (int)(durSec / 3600);
                timerMinutes          = (int)((durSec % 3600) / 60);
                timerSeconds          = (int)(durSec % 60);
                timerStartMillis      = millis();
                timerFinishedNotified = false;
                timerChimes           = communities[i].breakCount; // chime at each break
                timerChimeDelayMs     = 0;
                timerChimesFired      = 0;
                timerFinishedAtMillis = 0;
                timerScheduled        = true;
              }
            }
          }

          DynamicJsonDocument response(256); String output;
          response["type"]         = "join_community_response";
          response["request_id"]   = request_id;
          response["timestamp"]    = getTimestamp();
          response["status"]       = "ok";
          response["community_id"] = communityId;
          response["role"]         = "creator";
          response["message"]      = timerScheduled
                                       ? "Creator activated community â€” timer started"
                                       : "Creator is already a participant of this community";
          response["timer_started"] = timerScheduled;
          serializeJson(response, output);
          sendToTransport(output, viaBLE);
          return;
        }

        // â”€â”€ REGULAR MEMBER joining â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€
        for (int m = 0; m < communities[i].memberCount; m++)
          if (communities[i].members[m] == userId) {
            sendResponse(request_id, false, "User is already a member", viaBLE);
            return;
          }
        if (communities[i].memberCount >= MAX_MEMBERS) {
          sendResponse(request_id, false, "Community is full", viaBLE);
          return;
        }
        communities[i].members[communities[i].memberCount++] = userId;
        saveCommunitiesToNVS();

        DynamicJsonDocument response(256); String output;
        response["type"]         = "join_community_response";
        response["request_id"]   = request_id;
        response["timestamp"]    = getTimestamp();
        response["status"]       = "ok";
        response["message"]      = "Joined community successfully";
        response["community_id"] = communityId;
        response["member_count"] = communities[i].memberCount;
        response["role"]         = "member";
        serializeJson(response, output);
        sendToTransport(output, viaBLE);
        return;
      }
    }
    sendResponse(request_id, false, "Community not found", viaBLE);
  }
 
  else {
    sendResponse(request_id,false,"Unknown command type: "+type,viaBLE);
  }
}

// =============================================================
// DELETE BY INDEX
// =============================================================
void deleteAlarmByIndex(int index, const String &request_id, bool viaBLE) {
  if(index<0||index>=alarmCount) { sendResponse(request_id,false,"Invalid alarm index",viaBLE); return; }
  for(int i=index;i<alarmCount-1;i++) alarms[i]=alarms[i+1];
  alarmCount--; saveAlarmsToNVS();
  sendResponse(request_id,true,"Alarm deleted by index",viaBLE);
}

// =============================================================
// RESPONSES
// =============================================================
void sendResponse(String request_id, bool status, String message, bool viaBLE) {
  DynamicJsonDocument doc(256);
  doc["request_id"]=request_id; doc["status"]=status; doc["message"]=message;
  String res; serializeJson(doc,res);
  sendToTransport(res, viaBLE);
}

void sendAllAlarmsResponse(String request_id, bool viaBLE) {
  DynamicJsonDocument doc(4096);
  doc["request_id"]=request_id; doc["status"]=true;
  JsonArray arr=doc.createNestedArray("alarms");
  for(int i=0;i<alarmCount;i++) {
    JsonObject a=arr.createNestedObject();
    int h24=alarms[i].hour; bool isPM=h24>=12; int dh=h24%12; if(dh==0)dh=12;
    a["index"]=i; a["id"]=alarms[i].id; a["hour"]=h24; a["minute"]=alarms[i].minute;
    a["display_hour"]=dh; a["ampm"]=isPM?"PM":"AM"; a["name"]=alarms[i].name;
    a["active"]=alarms[i].active; a["rings"]=alarms[i].rings; a["volume"]=alarms[i].volume;
    a["light"]=alarms[i].light; a["lightAlarm"]=alarms[i].lightAlarm;
    JsonObject delay=a.createNestedObject("delay");   
    delay["minutes"]=alarms[i].delayMinutes;
    delay["seconds"]=alarms[i].delaySeconds;
    JsonArray d=a.createNestedArray("days"); for(int j=0;j<7;j++) d.add(alarms[i].days[j]);
  }
  String res; serializeJson(doc,res);
  sendToTransport(res, viaBLE);
}

void sendCommunityListResponse(String request_id, bool viaBLE) {
  DynamicJsonDocument doc(8192);
  doc["type"]="community_list"; doc["request_id"]=request_id;
  doc["timestamp"]=getTimestamp(); doc["status"]="ok";
  JsonObject dataObj=doc.createNestedObject("data");
  JsonArray  commArr=dataObj.createNestedArray("community");
  for(int i=0;i<communityCount;i++) {
    JsonObject c=commArr.createNestedObject();
    c["id"]=communities[i].id; c["community_type"]=communities[i].communityType;
    c["start_date"]=communities[i].startDate; c["end_date"]=communities[i].endDate;
    c["start_time"]=communities[i].startTime; c["end_time"]=communities[i].endTime;
    c["name"]=communities[i].name; c["created_by"]=communities[i].createdBy;
    c["is_draft"]=communities[i].isDraft; c["member_count"]=communities[i].memberCount;
    JsonArray mArr=c.createNestedArray("members");
    for(int m=0;m<communities[i].memberCount;m++) mArr.add(communities[i].members[m]);
    JsonArray bArr=c.createNestedArray("breaks");
    for(int j=0;j<communities[i].breakCount;j++) {
      JsonObject b=bArr.createNestedObject();
      b["start_time"]=communities[i].breaks[j].startTime;
      b["duration_minutes"]=communities[i].breaks[j].durationMinutes;
    }
  }
  String res; serializeJson(doc,res);
  sendToTransport(res, viaBLE);
}

// =============================================================
// NVS â€” ALARMS
// =============================================================
void saveAlarmsToNVS() {
  DynamicJsonDocument doc(8192);
  JsonArray arr=doc.createNestedArray("alarms");
  for(int i=0;i<alarmCount;i++) {
    JsonObject a=arr.createNestedObject();
    a["id"]=alarms[i].id; a["hour"]=alarms[i].hour; a["minute"]=alarms[i].minute;
    a["name"]=alarms[i].name; a["rings"]=alarms[i].rings; a["volume"]=alarms[i].volume;
    a["delayMinutes"]=alarms[i].delayMinutes; a["light"]=alarms[i].light;
    a["lightAlarm"]=alarms[i].lightAlarm; a["active"]=alarms[i].active;
    JsonArray d=a.createNestedArray("days"); for(int j=0;j<7;j++) d.add(alarms[i].days[j]);
  }
  String json; serializeJson(doc,json); prefs.putString("alarms_json",json);
}

void loadAlarmsFromNVS() {
  alarmCount=0;
  String json=prefs.getString("alarms_json",""); if(json.length()==0) return;
  DynamicJsonDocument doc(8192); if(deserializeJson(doc,json)) return;
  JsonArray arr=doc["alarms"];
  for(JsonObject a:arr) {
    if(alarmCount>=MAX_ALARMS) break;
    Alarm &al=alarms[alarmCount++];
    al.id=a["id"].as<String>(); al.hour=a["hour"]; al.minute=a["minute"];
    al.name=a["name"].as<String>(); al.rings=a["rings"]; al.volume=a["volume"];
    al.delayMinutes=a["delayMinutes"]; al.light=a["light"];
    al.lightAlarm=a["lightAlarm"]|0; al.active=a["active"];
    JsonArray d=a["days"]; for(int j=0;j<7;j++) al.days[j]=d[j];
  }
}

// =============================================================
// NVS â€” CONFIG
// =============================================================
void saveConfigToNVS() {
  DynamicJsonDocument doc(1024);
  doc["setTimeMode"]=deviceConfig.setTimeMode; doc["manualTime"]=deviceConfig.manualTime;
  doc["chimeInTheHour"]=deviceConfig.addSound.chimeInTheHour;
  doc["chimeOnce"]=deviceConfig.addSound.chimeOnce;
  doc["chimeHourlyCount"]=deviceConfig.addSound.chimeHourlyCount;
  doc["silentStart"]=deviceConfig.silentHours.start; doc["silentEnd"]=deviceConfig.silentHours.end;
  doc["lightAlarmRampMinutes"]=deviceConfig.lightAlarmRampMinutes; doc["language"]=deviceConfig.language;
  String json; serializeJson(doc,json); prefs.putString("config_json",json);
}

void loadConfigFromNVS() {
  String json=prefs.getString("config_json","");
  if(json.length()==0) return;
  DynamicJsonDocument doc(1024);
  if(deserializeJson(doc,json)) return;
  deviceConfig.setTimeMode               =doc["setTimeMode"]           |"auto";
  deviceConfig.manualTime                =doc["manualTime"]            |"";
  deviceConfig.addSound.chimeInTheHour   =doc["chimeInTheHour"]        |false;
  deviceConfig.addSound.chimeOnce        =doc["chimeOnce"]             |false;
  deviceConfig.addSound.chimeHourlyCount =doc["chimeHourlyCount"]      |false;
  deviceConfig.silentHours.start         =doc["silentStart"]           |"22:00";
  deviceConfig.silentHours.end           =doc["silentEnd"]             |"07:00";
  deviceConfig.lightAlarmRampMinutes     =doc["lightAlarmRampMinutes"] |10;
  deviceConfig.language                  =doc["language"]              |"en";
}

// =============================================================
// NVS â€” COMMUNITY
// =============================================================
void saveCommunitiesToNVS() {
  DynamicJsonDocument doc(16384);
  JsonArray arr=doc.createNestedArray("communities");
  for(int i=0;i<communityCount;i++) {
    JsonObject c=arr.createNestedObject();
    c["id"]=communities[i].id; c["communityType"]=communities[i].communityType;
    c["startDate"]=communities[i].startDate; c["endDate"]=communities[i].endDate;
    c["startTime"]=communities[i].startTime; c["endTime"]=communities[i].endTime;
    c["name"]=communities[i].name; c["createdBy"]=communities[i].createdBy;
    c["isDraft"]=communities[i].isDraft;
    JsonArray mArr=c.createNestedArray("members");
    for(int m=0;m<communities[i].memberCount;m++) mArr.add(communities[i].members[m]);
    JsonArray bArr=c.createNestedArray("breaks");
    for(int j=0;j<communities[i].breakCount;j++) {
      JsonObject b=bArr.createNestedObject();
      b["startTime"]=communities[i].breaks[j].startTime;
      b["durationMinutes"]=communities[i].breaks[j].durationMinutes;
    }
  }
  String json; serializeJson(doc,json); prefs.putString("comm_json",json);
}

void loadCommunitiesFromNVS() {
  communityCount=0;
  String json=prefs.getString("comm_json",""); if(json.length()==0) return;
  DynamicJsonDocument doc(16384);
  if(deserializeJson(doc,json)) return;
  JsonArray arr=doc["communities"];
  for(JsonObject c:arr) {
    if(communityCount>=MAX_COMMUNITIES) break;
    Community &cm=communities[communityCount++];
    cm.id=c["id"].as<String>(); cm.communityType=c["communityType"].as<String>();
    cm.startDate=c["startDate"].as<String>(); cm.endDate=c["endDate"].as<String>();
    cm.startTime=c["startTime"].as<String>(); cm.endTime=c["endTime"].as<String>();
    cm.name=c["name"].as<String>(); cm.createdBy=c["createdBy"].as<String>();
    cm.isDraft=c["isDraft"]|false;
    cm.breakCount=0; cm.memberCount=0;
    JsonArray mArr=c["members"];
    for(JsonVariant v:mArr) { if(cm.memberCount>=MAX_MEMBERS) break; cm.members[cm.memberCount++]=v.as<String>(); }
    JsonArray bArr=c["breaks"];
    for(JsonObject b:bArr) {
      if(cm.breakCount>=MAX_BREAKS) break;
      cm.breaks[cm.breakCount].startTime=b["startTime"].as<String>();
      cm.breaks[cm.breakCount].durationMinutes=b["durationMinutes"]|0;
      cm.breakCount++;
    }
  }
}

// =============================================================
// FIRE CHIME
// =============================================================
void fireChime(int chimeNumber, int totalChimes) {
  DynamicJsonDocument doc(256); String output;
  if(chimeNumber==0) {
    doc["type"]="timer_finished"; doc["timestamp"]=getTimestamp(); doc["status"]="ok";
    doc["message"]="Timer finished"; doc["chime_number"]=0; doc["total_chimes"]=totalChimes;
  } else {
    doc["type"]="timer_chime"; doc["timestamp"]=getTimestamp(); doc["status"]="ok";
    doc["chime_number"]=chimeNumber; doc["total_chimes"]=totalChimes;
    doc["message"]="Chime "+String(chimeNumber)+" of "+String(totalChimes);
  }
  serializeJson(doc,output);
  Serial.println(output);
  // Push to BLE subscribers (WiFi clients won't receive async events)
  if(deviceConnected) bleNotifyChunked(output);
}

// =============================================================
// BLE CHUNKED NOTIFY
// =============================================================
void bleNotifyChunked(const String &payload) {
  const size_t CHUNK=180; // DO NOT CHANGE TO 512 THIS MIGHT BE CAUSING THE ISSUE
  for(size_t i=0;i<payload.length();i+=CHUNK) {
    pCharacteristic->setValue(payload.substring(i,i+CHUNK).c_str());
    pCharacteristic->notify(); delay(10);
  }
}

// =============================================================
// TIMESTAMP
// =============================================================
String getTimestamp() {
  time_t now; time(&now);
  struct tm timeinfo; gmtime_r(&now,&timeinfo);
  char buf[32]; strftime(buf,sizeof(buf),"%Y-%m-%dT%H:%M:%SZ",&timeinfo);
  return String(buf);
}
