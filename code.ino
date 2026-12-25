
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <Wire.h>
#include <time.h>
#include <LittleFS.h>
#include <ArduinoJson.h>
#include <LiquidCrystal_I2C.h>

// ============================================================
// 1. WI-FI DETAILS — ENTER YOUR OWN DETAILS
// ============================================================

const char* WIFI_SSID = "";
const char* WIFI_PASSWORD = "";

// ============================================================
// 2. GITHUB JSON DATABASE
// ============================================================

const char* WEEKDAY_URL =
  "https://raw.githubusercontent.com/1bi24ec004/namma-metro/refs/heads/main/weekday.json";

const char* SATURDAY_URL =
  "https://raw.githubusercontent.com/1bi24ec004/namma-metro/refs/heads/main/saturday.json";

const char* SUNDAY_URL =
  "https://raw.githubusercontent.com/1bi24ec004/namma-metro/refs/heads/main/sunday.json";

// ============================================================
// 3. HARDWARE PINS — EXISTING WIRING
// ============================================================

LiquidCrystal_I2C lcdP1(0x27, 16, 2);
LiquidCrystal_I2C lcdP2(0x26, 16, 2);

const int BUTTON_PIN = 18;

const int P1_RED = 25;
const int P1_GREEN = 26;

const int P2_RED = 27;
const int P2_GREEN = 23;

// ============================================================
// 4. TIMING
// ============================================================

const unsigned long DISPLAY_INTERVAL = 250;
const unsigned long BUTTON_DEBOUNCE = 35;
const unsigned long DOUBLE_TAP_WINDOW = 400;

const unsigned long DATABASE_REFRESH_INTERVAL =
  6UL * 60UL * 60UL * 1000UL;

const unsigned long NETWORK_RETRY_INTERVAL =
  5UL * 60UL * 1000UL;

const unsigned long STARTUP_RETRY_INTERVAL = 30000;

const int MAX_DELAY_SECONDS = 300;

// ============================================================
// 5. DATABASE AND SYSTEM STATE
// ============================================================

// The JSON files are parsed one at a time into this document.
DynamicJsonDocument timetable(120 * 1024);

bool systemReady = false;
bool clockReady = false;
bool databaseReady = false;

String dayName = "";
String timetableFile = "";
String activeDateKey = "";

unsigned long nextDatabaseRefresh = 0;
unsigned long nextStartupRetry = 0;
unsigned long lastDisplayUpdate = 0;
unsigned long lastDateCheck = 0;

// LCD text cache prevents unnecessary LCD writes.
String lcdCache[2][2] = {
  {"", ""},
  {"", ""}
};

// ============================================================
// 6. TRAIN AND PLATFORM STRUCTURES
// ============================================================

struct TrainInfo {
  bool found = false;
  String destination = "";
  String originalTime = "";
  time_t arrivalEpoch = 0;
};

struct PlatformState {
  TrainInfo train;

  bool pending = false;
  int delaySeconds = 0;

  // Lower value means this platform entered delay first.
  unsigned long pendingOrder = 0;
};

PlatformState platform1;
PlatformState platform2;

unsigned long arrivalEventSequence = 0;

// ============================================================
// 7. BUTTON STATE
// ============================================================

bool buttonRawState = HIGH;
bool buttonStableState = HIGH;

unsigned long lastButtonChange = 0;

bool waitingForSecondTap = false;
unsigned long firstTapTime = 0;

// ============================================================
// 8. TIME FUNCTIONS
// ============================================================

int timeToSeconds(String value) {
  value.trim();

  int colon = value.indexOf(':');

  if (colon < 0)
    return -1;

  int hour = value.substring(0, colon).toInt();
  int minute = value.substring(colon + 1).toInt();

  if (hour < 0 || hour > 23 ||
      minute < 0 || minute > 59) {
    return -1;
  }

  return hour * 3600 + minute * 60;
}

time_t getTodayMidnight() {
  time_t now = time(nullptr);

  if (now < 100000)
    return 0;

  struct tm info;
  localtime_r(&now, &info);

  info.tm_hour = 0;
  info.tm_min = 0;
  info.tm_sec = 0;
  info.tm_isdst = -1;

  return mktime(&info);
}

String getCurrentDateKey() {
  time_t now = time(nullptr);

  if (now < 100000)
    return "";

  struct tm info;
  localtime_r(&now, &info);

  char buffer[16];

  snprintf(
    buffer,
    sizeof(buffer),
    "%04d-%02d-%02d",
    info.tm_year + 1900,
    info.tm_mon + 1,
    info.tm_mday
  );

  return String(buffer);
}

String countdownMinutes(int seconds) {
  if (seconds <= 0)
    return "00";

  int minutes = (seconds + 59) / 60;

  if (minutes < 10)
    return "0" + String(minutes);

  return String(minutes);
}

String formatDelay(int seconds) {
  if (seconds < 0)
    seconds = 0;

  if (seconds > MAX_DELAY_SECONDS)
    seconds = MAX_DELAY_SECONDS;

  int minutes = seconds / 60;
  int remainingSeconds = seconds % 60;

  char buffer[10];

  snprintf(
    buffer,
    sizeof(buffer),
    "%02d:%02d",
    minutes,
    remainingSeconds
  );

  return String(buffer);
}

// ============================================================
// 9. LCD FUNCTIONS
// ============================================================

void printLCDRow(
  LiquidCrystal_I2C &lcd,
  int row,
  String message
) {
  if (message.length() > 16)
    message = message.substring(0, 16);

  while (message.length() < 16)
    message += " ";

  int displayIndex = (&lcd == &lcdP1) ? 0 : 1;

  if (lcdCache[displayIndex][row] == message)
    return;

  lcdCache[displayIndex][row] = message;

  lcd.setCursor(0, row);
  lcd.print(message);
}

void showBothLCDs(String row1, String row2) {
  printLCDRow(lcdP1, 0, row1);
  printLCDRow(lcdP1, 1, row2);

  printLCDRow(lcdP2, 0, row1);
  printLCDRow(lcdP2, 1, row2);
}

// ============================================================
// 10. SHORT STATION AND DESTINATION NAMES
// ============================================================

String shortStationName(String name) {
  String check = name;
  check.trim();
  check.toLowerCase();

  if (check == "south end circle" ||
      check == "s. end circle" ||
      check == "south end" ||
      check == "s end circle") {
    return "S.E Circle";
  }

  if (check == "peenya industry")
    return "Peenya Ind.";

  if (check == "silk institute" ||
      check == "silk inst.") {
    return "Silk Inst.";
  }

  if (check == "national college")
    return "Natl College";

  if (check == "yelachenahalli")
    return "Yelachen.";

  if (check == "goraguntepalya")
    return "Goragunte.";

  if (check == "mahalakshmi")
    return "Mahalakshmi";

  if (check == "rajajinagar")
    return "Rajajinagar";

  if (check == "mantri square")
    return "Mantri Sq.";

  return name;
}

// ============================================================
// 11. WI-FI CONNECTION
// ============================================================

bool connectWiFi() {
  if (WiFi.status() == WL_CONNECTED)
    return true;

  if (String(WIFI_SSID) == "YOUR_WIFI_NAME" ||
      strlen(WIFI_SSID) == 0) {
    Serial.println("Enter Wi-Fi credentials first.");
    return false;
  }

  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

  Serial.print("Connecting to Wi-Fi");

  unsigned long started = millis();

  while (WiFi.status() != WL_CONNECTED &&
         millis() - started < 20000) {
    delay(200);
    Serial.print(".");
  }

  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("\nWi-Fi connection failed.");
    return false;
  }

  Serial.println("\nWi-Fi connected.");
  Serial.println(WiFi.localIP());

  return true;
}

void disconnectWiFi() {
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);
}

// ============================================================
// 12. NTP TIME SYNCHRONISATION — IST
// ============================================================

bool synchroniseClock() {
  configTime(
    19800,
    0,
    "pool.ntp.org",
    "time.nist.gov"
  );

  Serial.println("Synchronising IST time...");

  struct tm timeInfo;

  unsigned long started = millis();

  while (!getLocalTime(&timeInfo) &&
         millis() - started < 15000) {
    delay(200);
  }

  if (!getLocalTime(&timeInfo)) {
    Serial.println("NTP synchronisation failed.");
    return false;
  }

  Serial.printf(
    "IST time: %02d:%02d:%02d\n",
    timeInfo.tm_hour,
    timeInfo.tm_min,
    timeInfo.tm_sec
  );

  return true;
}

// ============================================================
// 13. VALIDATE A DOWNLOADED JSON FILE
// ============================================================

bool validateScheduleFile(
  const char* path,
  const String &expectedDay
) {
  File file = LittleFS.open(path, "r");

  if (!file) {
    Serial.println("Cannot open downloaded JSON.");
    return false;
  }

  timetable.clear();

  DeserializationError error =
    deserializeJson(timetable, file);

  file.close();

  if (error) {
    Serial.print("JSON parsing error: ");
    Serial.println(error.c_str());
    return false;
  }

  if (timetable["schema_version"].as<int>() != 1)
    return false;

  if (String(timetable["station"] | "") !=
      "National College") {
    return false;
  }

  if (String(timetable["day_type"] | "") !=
      expectedDay) {
    return false;
  }

  JsonArray stations =
    timetable["route"]["stations"].as<JsonArray>();

  JsonArray madavaraArrivals =
    timetable["platforms"]["madavara"]["arrivals"]
      .as<JsonArray>();

  JsonArray silkArrivals =
    timetable["platforms"]["silk_institute"]["arrivals"]
      .as<JsonArray>();

  if (stations.size() < 20 ||
      madavaraArrivals.isNull() ||
      silkArrivals.isNull() ||
      madavaraArrivals.size() == 0 ||
      silkArrivals.size() == 0) {
    return false;
  }

  if (String(stations[19]["name"] | "") !=
      "National College") {
    return false;
  }

  return true;
}

// ============================================================
// 14. SAFELY DOWNLOAD AND REPLACE ONE JSON FILE
// ============================================================

bool downloadOneSchedule(
  const char* url,
  const char* destinationPath,
  const char* expectedDay
) {
  const char* temporaryPath = "/download.tmp";
  const char* backupPath = "/schedule.bak";

  LittleFS.remove(temporaryPath);

  WiFiClientSecure client;
  client.setInsecure();

  HTTPClient http;
  http.setTimeout(15000);

  if (!http.begin(client, url)) {
    Serial.println("HTTP begin failed.");
    return false;
  }

  Serial.print("Downloading ");
  Serial.println(destinationPath);

  int responseCode = http.GET();

  if (responseCode != HTTP_CODE_OK) {
    Serial.print("HTTP error: ");
    Serial.println(responseCode);

    http.end();
    return false;
  }

  File output = LittleFS.open(temporaryPath, FILE_WRITE);

  if (!output) {
    http.end();
    return false;
  }

  int written = http.writeToStream(&output);

  output.flush();
  output.close();

  http.end();

  if (written <= 0 ||
      !LittleFS.exists(temporaryPath)) {
    LittleFS.remove(temporaryPath);
    Serial.println("Download was empty or failed.");
    return false;
  }

  if (!validateScheduleFile(
        temporaryPath,
        String(expectedDay))) {
    Serial.println("Downloaded JSON validation failed.");

    LittleFS.remove(temporaryPath);
    return false;
  }

  // Keep the previous file until the new one is validated.
  LittleFS.remove(backupPath);

  bool hadOldFile = LittleFS.exists(destinationPath);

  if (hadOldFile) {
    if (!LittleFS.rename(destinationPath, backupPath)) {
      LittleFS.remove(temporaryPath);
      Serial.println("Could not back up old JSON.");
      return false;
    }
  }

  if (!LittleFS.rename(temporaryPath, destinationPath)) {
    Serial.println("Could not install new JSON.");

    if (hadOldFile)
      LittleFS.rename(backupPath, destinationPath);

    LittleFS.remove(temporaryPath);
    return false;
  }

  LittleFS.remove(backupPath);

  Serial.print("Updated: ");
  Serial.println(destinationPath);

  return true;
}

// ============================================================
// 15. DOWNLOAD ALL THREE SCHEDULES
// ============================================================

bool downloadAllSchedules() {
  bool weekdayOK = downloadOneSchedule(
    WEEKDAY_URL,
    "/weekday.json",
    "weekday"
  );

  bool saturdayOK = downloadOneSchedule(
    SATURDAY_URL,
    "/saturday.json",
    "saturday"
  );

  bool sundayOK = downloadOneSchedule(
    SUNDAY_URL,
    "/sunday.json",
    "sunday"
  );

  Serial.println("Database download results:");

  Serial.printf("Weekday: %s\n",
                weekdayOK ? "OK" : "FAILED");

  Serial.printf("Saturday: %s\n",
                saturdayOK ? "OK" : "FAILED");

  Serial.printf("Sunday: %s\n",
                sundayOK ? "OK" : "FAILED");

  return weekdayOK && saturdayOK && sundayOK;
}

// ============================================================
// 16. SELECT AND LOAD TODAY'S DATABASE
// ============================================================

bool loadDatabase() {
  time_t now = time(nullptr);

  if (now < 100000)
    return false;

  struct tm info;
  localtime_r(&now, &info);

  if (info.tm_wday == 0) {
    dayName = "sunday";
    timetableFile = "/sunday.json";
  }
  else if (info.tm_wday == 6) {
    dayName = "saturday";
    timetableFile = "/saturday.json";
  }
  else {
    dayName = "weekday";
    timetableFile = "/weekday.json";
  }

  timetable.clear();

  File file = LittleFS.open(timetableFile, "r");

  if (!file) {
    Serial.println("Today's JSON file is missing.");
    return false;
  }

  DeserializationError error =
    deserializeJson(timetable, file);

  file.close();

  if (error) {
    Serial.print("Database parsing error: ");
    Serial.println(error.c_str());
    return false;
  }

  if (String(timetable["station"] | "") !=
      "National College") {
    Serial.println("Wrong station in database.");
    return false;
  }

  if (String(timetable["day_type"] | "") != dayName) {
    Serial.println("Wrong day type in database.");
    return false;
  }

  JsonArray stations =
    timetable["route"]["stations"].as<JsonArray>();

  if (stations.size() < 20 ||
      String(stations[19]["name"] | "") !=
      "National College") {
    Serial.println("National College route position invalid.");
    return false;
  }

  activeDateKey = getCurrentDateKey();

  Serial.print("DATABASE READY: ");
  Serial.println(dayName);

  return true;
}

// ============================================================
// 17. FIND NEXT TRAIN
// ============================================================

void considerTrain(
  TrainInfo &best,
  String timeText,
  String destination,
  time_t afterEpoch,
  time_t midnight
) {
  int seconds = timeToSeconds(timeText);

  if (seconds < 0)
    return;

  time_t candidate = midnight + seconds;

  if (candidate <= afterEpoch)
    return;

  if (!best.found ||
      candidate < best.arrivalEpoch) {
    best.found = true;
    best.destination = destination;
    best.originalTime = timeText;
    best.arrivalEpoch = candidate;
  }
}

TrainInfo findNextTrain(
  bool towardMadavara,
  time_t afterEpoch
) {
  TrainInfo best;

  time_t midnight = getTodayMidnight();

  if (midnight == 0)
    return best;

  String platformName =
    towardMadavara ? "madavara" : "silk_institute";

  String exceptionName =
    towardMadavara
      ? "toward_madavara"
      : "toward_silk_institute";

  String defaultDestination =
    towardMadavara ? "Madavara" : "Silk Institute";

  JsonArray arrivals =
    timetable["platforms"][platformName]["arrivals"]
      .as<JsonArray>();

  // Monday special timetable entries are OBJECTS,
  // containing "time" and "origin".
  struct tm today;
  time_t currentTime = time(nullptr);
  localtime_r(&currentTime, &today);

  if (dayName == "weekday" &&
      today.tm_wday == 1) {

    JsonObject exception =
      timetable["monday_exceptions"][exceptionName];

    JsonArray specialTimes =
      exception["special_times"].as<JsonArray>();

    String resumeText =
      exception["resume_regular_at"] | "";

    int resumeSeconds = timeToSeconds(resumeText);

    for (JsonObject item : specialTimes) {
      String specialTime = item["time"] | "";

      // The exception JSON does not contain destination.
      // Use the direction's normal endpoint.
      considerTrain(
        best,
        specialTime,
        defaultDestination,
        afterEpoch,
        midnight
      );
    }

    // Regular trains before the resume time are skipped.
    for (JsonObject train : arrivals) {
      String trainTime = train["time"] | "";

      int trainSeconds = timeToSeconds(trainTime);

      if (trainSeconds < 0 ||
          trainSeconds < resumeSeconds) {
        continue;
      }

      considerTrain(
        best,
        trainTime,
        train["destination"] | defaultDestination,
        afterEpoch,
        midnight
      );
    }

    return best;
  }

  // Normal weekday, Saturday and Sunday timetable.
  for (JsonObject train : arrivals) {
    considerTrain(
      best,
      train["time"] | "",
      train["destination"] | defaultDestination,
      afterEpoch,
      midnight
    );
  }

  return best;
}

// ============================================================
// 18. FIND NATIONAL COLLEGE IN THE ROUTE
// ============================================================

int findNationalCollegeIndex() {
  JsonArray stations =
    timetable["route"]["stations"].as<JsonArray>();

  for (int i = 0; i < stations.size(); i++) {
    String name = stations[i]["name"] | "";

    if (name.equalsIgnoreCase("National College"))
      return i;
  }

  return -1;
}

// ============================================================
// 19. ESTIMATE CURRENT STATION
//
// Route order:
// Madavara -> National College -> Silk Institute
//
// Platform 1: toward Madavara.
// Approaches National College from Silk Institute side.
//
// Platform 2: toward Silk Institute.
// Approaches National College from Madavara side.
// ============================================================

String estimateStation(
  int remainingSeconds,
  bool towardMadavara
) {
  int nationalIndex = findNationalCollegeIndex();

  if (nationalIndex < 0)
    return "Route error";

  JsonArray stations =
    timetable["route"]["stations"].as<JsonArray>();

  int count = stations.size();
  int elapsedSeconds = 0;

  if (remainingSeconds <= 0)
    return "National College";

  if (towardMadavara) {
    // P1 approaches NC from the Silk Institute side.
    // Start with Lalbagh, immediately beyond NC.

    for (int i = nationalIndex + 1; i < count; i++) {
      int segment =
        stations[i]["minutes_from_previous"] | 0;

      elapsedSeconds += segment * 60;

      if (remainingSeconds <= elapsedSeconds)
        return stations[i]["name"] | "Unknown";
    }

    return stations[count - 1]["name"] | "Unknown";
  }

  // P2 approaches NC from the Madavara side.
  // Start with KR Market, immediately before NC.

  for (int i = nationalIndex - 1; i >= 0; i--) {
    int segment =
      stations[i + 1]["minutes_from_previous"] | 0;

    elapsedSeconds += segment * 60;

    if (remainingSeconds <= elapsedSeconds)
      return stations[i]["name"] | "Unknown";
  }

  return stations[0]["name"] | "Unknown";
}

// ============================================================
// 20. INITIALISE PLATFORM STATES
// ============================================================

void initialisePlatform(
  PlatformState &platform,
  bool towardMadavara,
  time_t now
) {
  platform.pending = false;
  platform.delaySeconds = 0;
  platform.pendingOrder = 0;

  platform.train =
    findNextTrain(towardMadavara, now - 1);
}

void initialiseBothPlatforms() {
  time_t now = time(nullptr);

  arrivalEventSequence = 0;

  initialisePlatform(platform1, true, now);
  initialisePlatform(platform2, false, now);

  Serial.println("Both platform schedules initialised.");
}

// ============================================================
// 21. LED CONTROL
// ============================================================

void updateLEDs() {
  digitalWrite(P1_RED,
               platform1.pending ? HIGH : LOW);

  digitalWrite(P1_GREEN,
               platform1.pending ? LOW : HIGH);

  digitalWrite(P2_RED,
               platform2.pending ? HIGH : LOW);

  digitalWrite(P2_GREEN,
               platform2.pending ? LOW : HIGH);
}

// ============================================================
// 22. ARRIVAL AND DELAY STATE UPDATES
// ============================================================

void updatePlatformState(
  PlatformState &platform,
  time_t now,
  const char* label
) {
  if (!platform.train.found)
    return;

  if (!platform.pending &&
      now >= platform.train.arrivalEpoch) {

    platform.pending = true;

    // Record the actual order in which the software
    // detects each platform entering the pending state.
    platform.pendingOrder = ++arrivalEventSequence;

    Serial.print(label);
    Serial.println(" ENTERED DELAY STATE.");
  }

  if (platform.pending) {
    long elapsed =
      now - platform.train.arrivalEpoch;

    if (elapsed < 0)
      elapsed = 0;

    if (elapsed > MAX_DELAY_SECONDS)
      elapsed = MAX_DELAY_SECONDS;

    platform.delaySeconds = (int)elapsed;
  }
}

// ============================================================
// 23. CONFIRM ONE PLATFORM
// ============================================================

void confirmPlatform(
  PlatformState &platform,
  bool towardMadavara,
  const char* label
) {
  if (!platform.pending)
    return;

  Serial.println("---------------------------");
  Serial.print(label);
  Serial.println(" ARRIVAL CONFIRMED");

  Serial.print("Scheduled time: ");
  Serial.println(platform.train.originalTime);

  Serial.print("Recorded delay: ");
  Serial.print(platform.delaySeconds);
  Serial.println(" seconds");

  time_t previousArrival =
    platform.train.arrivalEpoch;

  platform.pending = false;
  platform.delaySeconds = 0;
  platform.pendingOrder = 0;

  // Advance to the next train after this train's
  // scheduled arrival time.
  platform.train =
    findNextTrain(
      towardMadavara,
      previousArrival + 1
    );

  if (platform.train.found) {
    Serial.print("Next arrival: ");
    Serial.println(platform.train.originalTime);
  }
  else {
    Serial.println("No more trains today.");
  }

  Serial.println("---------------------------");
}

// ============================================================
// 24. DETERMINE WHICH PLATFORM ENTERED DELAY FIRST
// ============================================================

void acknowledgeSingleTap() {
  if (!platform1.pending && !platform2.pending) {
    Serial.println("No pending arrival. Button ignored.");
    return;
  }

  if (platform1.pending && platform2.pending) {
    if (platform1.pendingOrder <=
        platform2.pendingOrder) {
      confirmPlatform(
        platform1,
        true,
        "PLATFORM 1"
      );
    }
    else {
      confirmPlatform(
        platform2,
        false,
        "PLATFORM 2"
      );
    }

    return;
  }

  if (platform1.pending) {
    confirmPlatform(
      platform1,
      true,
      "PLATFORM 1"
    );
  }
  else {
    confirmPlatform(
      platform2,
      false,
      "PLATFORM 2"
    );
  }
}

// ============================================================
// 25. CROSSING TRAIN CHECK
//
// Double tap clears BOTH platforms only when:
// - Both platforms are pending.
// - Their scheduled arrival times are less than
//   60 seconds apart.
//
// This is the crossing-train condition.
// ============================================================

bool areCrossingTrains() {
  if (!platform1.pending || !platform2.pending)
    return false;

  long difference =
    labs(
      (long)(platform1.train.arrivalEpoch -
             platform2.train.arrivalEpoch)
    );

  return difference < 60;
}

// ============================================================
// 26. DOUBLE TAP ACTION
// ============================================================

void acknowledgeDoubleTap() {
  if (areCrossingTrains()) {
    Serial.println("CROSSING TRAINS: BOTH CONFIRMED.");

    confirmPlatform(
      platform1,
      true,
      "PLATFORM 1"
    );

    confirmPlatform(
      platform2,
      false,
      "PLATFORM 2"
    );

    return;
  }

  // A double tap that is NOT a crossing-train event
  // must not clear both platforms.
  // It clears only the platform that entered delay first.
  Serial.println("Not crossing trains: clearing first pending.");

  acknowledgeSingleTap();
}

// ============================================================
// 27. BUTTON DEBOUNCE AND DOUBLE-TAP DETECTION
// ============================================================

void processButton() {
  unsigned long now = millis();

  bool reading = digitalRead(BUTTON_PIN);

  if (reading != buttonRawState) {
    buttonRawState = reading;
    lastButtonChange = now;
  }

  if (now - lastButtonChange >= BUTTON_DEBOUNCE) {
    if (buttonStableState != buttonRawState) {
      buttonStableState = buttonRawState;

      // A new press is detected on LOW.
      if (buttonStableState == LOW) {
        if (waitingForSecondTap &&
            now - firstTapTime <= DOUBLE_TAP_WINDOW) {

          waitingForSecondTap = false;

          acknowledgeDoubleTap();
        }
        else {
          // If the previous tap window expired,
          // commit the previous single tap first.
          if (waitingForSecondTap) {
            waitingForSecondTap = false;
            acknowledgeSingleTap();
          }

          waitingForSecondTap = true;
          firstTapTime = now;
        }
      }
    }
  }

  // Commit a single tap after the double-tap window.
  if (waitingForSecondTap &&
      now - firstTapTime > DOUBLE_TAP_WINDOW) {

    waitingForSecondTap = false;
    acknowledgeSingleTap();
  }
}

// ============================================================
// 28. PLATFORM LCD DISPLAY
// ============================================================

void updatePlatformLCD(
  LiquidCrystal_I2C &lcd,
  PlatformState &platform,
  bool towardMadavara,
  time_t now
) {
  if (!platform.train.found) {
    printLCDRow(lcd, 0, "NO MORE TRAINS");
    printLCDRow(lcd, 1, "TODAY");
    return;
  }

  if (platform.pending) {
    printLCDRow(lcd, 0, "ARRIVING NOW");

    printLCDRow(
      lcd,
      1,
      "Delay: " + formatDelay(platform.delaySeconds)
    );

    return;
  }

  long remaining =
    platform.train.arrivalEpoch - now;

  if (remaining < 0)
    remaining = 0;

  String destination =
    shortStationName(platform.train.destination);

  String row1 =
    destination + " : " +
    countdownMinutes((int)remaining);

  // At one minute or less, stop estimating the station
  // and show the delay placeholder.
  if (remaining <= 60) {
    printLCDRow(lcd, 0, row1);
    printLCDRow(lcd, 1, "Delay: --");
    return;
  }

  String currentStation =
    shortStationName(
      estimateStation(
        (int)remaining,
        towardMadavara
      )
    );

  String row2 = "At: " + currentStation;

  printLCDRow(lcd, 0, row1);
  printLCDRow(lcd, 1, row2);
}

// ============================================================
// 29. REFRESH DATABASE FROM GITHUB
// ============================================================

void refreshDatabase() {
  Serial.println("Starting scheduled database refresh.");

  if (!connectWiFi()) {
    nextDatabaseRefresh =
      millis() + NETWORK_RETRY_INTERVAL;

    return;
  }

  // Refresh the clock as well when network is available.
  if (synchroniseClock())
    clockReady = true;

  downloadAllSchedules();

  disconnectWiFi();

  // Reload today's JSON into the working document.
  if (loadDatabase()) {
    databaseReady = true;
    Serial.println("Database refresh completed.");
  }
  else {
    Serial.println("Could not reload today's database.");
  }

  nextDatabaseRefresh =
    millis() + DATABASE_REFRESH_INTERVAL;
}

// ============================================================
// 30. DATE ROLLOVER
// ============================================================

void checkDateRollover() {
  String currentDate = getCurrentDateKey();

  if (currentDate.length() == 0 ||
      currentDate == activeDateKey) {
    return;
  }

  Serial.println("New date detected. Loading today's schedule.");

  if (loadDatabase()) {
    databaseReady = true;
    initialiseBothPlatforms();
  }
  else {
    databaseReady = false;
    systemReady = false;

    showBothLCDs(
      "DATABASE ERROR",
      "CHECK JSON FILES"
    );
  }
}

// ============================================================
// 31. STARTUP AND RECOVERY
// ============================================================

bool tryStartSystem() {
  showBothLCDs(
    "NAMMA METRO PIDS",
    "Connecting WiFi"
  );

  if (!connectWiFi()) {
    showBothLCDs(
      "WIFI CONNECTION",
      "FAILED"
    );
    return false;
  }

  clockReady = synchroniseClock();

  if (!clockReady) {
    disconnectWiFi();

    showBothLCDs(
      "TIME SYNC FAILED",
      "CHECK WIFI"
    );

    return false;
  }

  showBothLCDs(
    "TIME SYNC: OK",
    "DOWNLOADING DATA"
  );

  downloadAllSchedules();

  disconnectWiFi();

  if (!loadDatabase()) {
    showBothLCDs(
      "DATABASE ERROR",
      "CHECK GITHUB/WIFI"
    );

    return false;
  }

  databaseReady = true;

  initialiseBothPlatforms();

  nextDatabaseRefresh =
    millis() + DATABASE_REFRESH_INTERVAL;

  systemReady = true;

  showBothLCDs(
    "DATABASE: READY",
    "NATIONAL COLLEGE"
  );

  Serial.println("==============================");
  Serial.println("NAMMA METRO PIDS STARTED");
  Serial.println("LOCATION: NATIONAL COLLEGE");
  Serial.println("MODE: LIVE CLOCK + JSON CACHE");
  Serial.println("P1: TOWARD MADAVARA");
  Serial.println("P2: TOWARD SILK INSTITUTE");
  Serial.println("TIME OFFSETS: NONE");
  Serial.println("BUTTON: SINGLE / CROSSING DOUBLE TAP");
  Serial.println("==============================");

  return true;
}

// ============================================================
// 32. SETUP
// ============================================================

void setup() {
  Serial.begin(115200);

  pinMode(BUTTON_PIN, INPUT_PULLUP);

  pinMode(P1_RED, OUTPUT);
  pinMode(P1_GREEN, OUTPUT);

  pinMode(P2_RED, OUTPUT);
  pinMode(P2_GREEN, OUTPUT);

  digitalWrite(P1_RED, LOW);
  digitalWrite(P1_GREEN, HIGH);

  digitalWrite(P2_RED, LOW);
  digitalWrite(P2_GREEN, HIGH);

  Wire.begin(21, 22);

  lcdP1.init();
  lcdP1.backlight();

  lcdP2.init();
  lcdP2.backlight();

  showBothLCDs(
    "NAMMA METRO PIDS",
    "Starting..."
  );

  // Automatically initialise LittleFS if it has
  // been erased or cannot be mounted.
  if (!LittleFS.begin(true)) {
    showBothLCDs(
      "STORAGE ERROR",
      "LITTLEFS FAILED"
    );

    Serial.println("LittleFS mount failed.");
    return;
  }

  Serial.println("LittleFS mounted.");

  if (!tryStartSystem()) {
    systemReady = false;
    nextStartupRetry =
      millis() + STARTUP_RETRY_INTERVAL;
  }
}

// ============================================================
// 33. MAIN LOOP
// ============================================================

void loop() {
  unsigned long currentMillis = millis();

  // Retry startup if Wi-Fi, time or database was
  // unavailable after a fresh flash erase.
  if (!systemReady) {
    if (currentMillis >= nextStartupRetry) {
      nextStartupRetry =
        currentMillis + STARTUP_RETRY_INTERVAL;

      tryStartSystem();
    }

    return;
  }

  // Button processing runs continuously.
  processButton();

  // Detect midnight and load the correct day's schedule.
  if (currentMillis - lastDateCheck >= 1000) {
    lastDateCheck = currentMillis;
    checkDateRollover();
  }

  if (!systemReady || !databaseReady)
    return;

  // Refresh the remote JSON files periodically.
  // Do not interrupt a pending arrival acknowledgement.
  if (currentMillis >= nextDatabaseRefresh &&
      !platform1.pending &&
      !platform2.pending &&
      !waitingForSecondTap) {
    refreshDatabase();
  }

  // Display and arrival state updates.
  if (currentMillis - lastDisplayUpdate <
      DISPLAY_INTERVAL) {
    return;
  }

  lastDisplayUpdate = currentMillis;

  time_t now = time(nullptr);

  if (now < 100000) {
    showBothLCDs(
      "CLOCK ERROR",
      "CHECK TIME"
    );

    return;
  }

  // Update P1 and P2 independently.
  updatePlatformState(
    platform1,
    now,
    "PLATFORM 1"
  );

  updatePlatformState(
    platform2,
    now,
    "PLATFORM 2"
  );

  updateLEDs();

  updatePlatformLCD(
    lcdP1,
    platform1,
    true,
    now
  );

  updatePlatformLCD(
    lcdP2,
    platform2,
    false,
    now
  );
}
