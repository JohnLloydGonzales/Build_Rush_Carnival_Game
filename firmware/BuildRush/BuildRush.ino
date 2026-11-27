#include <Arduino.h>
#include <WebServer.h>
#include <WiFi.h>
#include <esp_random.h>
#include <esp_system.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include "WebAssets.h"
#include "AdminAccount.h"
#include "RoundRecords.h"

// TB6612 wiring from the tested motor sketch.
constexpr int PWMA = 25;
constexpr int AIN1 = 26;
constexpr int AIN2 = 27;
constexpr int PWMB = 14;
constexpr int BIN1 = 12;
constexpr int BIN2 = 13;
constexpr int STBY = 33;

constexpr int PWM_FREQ = 20000;
constexpr int PWM_RES = 8;
constexpr int DRIVE_SPEED = 180;
constexpr int TURN_SPEED = 155;
constexpr bool INVERT_LEFT = false;
constexpr bool INVERT_RIGHT = true;

constexpr char WIFI_NAME[] = "BuildRush-Car";
const IPAddress TRUCK_IP(192, 168, 4, 1);
uint32_t practiceSeconds = 20;
uint32_t classicSeconds = 60;
uint32_t challengeSeconds = 60;

constexpr uint32_t MOTOR_TIMEOUT_MS = 350;
constexpr uint32_t LEASE_TIMEOUT_MS = 20000;
constexpr uint32_t WIFI_RETRY_MS = 2500;
const char *REQUEST_HEADERS[] = {"X-BuildRush"};

enum class Direction { Stop, Forward, Reverse, Left, Right, Invalid };
enum class RoundEnd { None, Time, Link, Manual };

struct Round {
  uint32_t token = 0;
  uint32_t startedAt = 0;
  uint32_t duration = 0;
  uint32_t lastCommandAt = 0;
  uint32_t sequence = 0;
  RoundEnd end = RoundEnd::Manual;
  Direction direction = Direction::Stop;
  RoundRecord record;
};

WebServer server(80);
bool webConfigured = false;
bool networkReady = false;
uint32_t lastWifiAttempt = 0;
SemaphoreHandle_t motorLock;
Round roundState;
constexpr size_t RECENT_ROUNDS = 8;
RoundRecord completedRounds[RECENT_ROUNDS];
size_t nextCompleted = 0;
bool recordsReady = false;
bool adminReady = false;
uint32_t lastLoginAttempt = 0;
constexpr int ADMIN_SETUP_BUTTON = 0;
Registration approvedPlayer;
String finishPhoto;
uint32_t finishPhotoId = 0;
uint32_t finishPhotoAt = 0;
uint32_t lastVisionPoll = 0;
bool photoNeedsRetake = false;
constexpr size_t MAX_PHOTO_LENGTH = 24000;
constexpr uint32_t PHOTO_RETENTION_MS = 10UL * 60 * 1000;
constexpr uint32_t PHOTO_PASS_TTL_MS = 30UL * 60 * 1000;

struct PhotoPass {
  String code;
  String ticket;
  uint32_t turnToken = 0;
  uint32_t issued = 0;
};

PhotoPass photoPasses[8];
size_t nextPhotoPass = 0;

struct BoothRound {
  RoundEnd end = RoundEnd::Manual;
  Mode mode = Mode::Invalid;
  bool hasStarted = false;
  uint32_t duration = 0;
  uint32_t remaining = 0;
  uint32_t token = 0;
  int target = 0;
};

void clearFinishPhoto() {
  finishPhoto = String();
  finishPhotoId = 0;
  finishPhotoAt = 0;
  photoNeedsRetake = false;
}

String roundTimesJson() {
  return String("{\"practice\":") + practiceSeconds + ",\"classic\":" + classicSeconds
    + ",\"challenge\":" + challengeSeconds + "}";
}

const char *visionState() {
  if (photoNeedsRetake) return "retake";
  if (!lastVisionPoll || millis() - lastVisionPoll > 12000) return "offline";
  return finishPhoto.length() ? "scoring" : "ready";
}

void setMotor(int pwmPin, int in1, int in2, int speed) {
  ledcWrite(pwmPin, 0);
  digitalWrite(in1, speed > 0 ? HIGH : LOW);
  digitalWrite(in2, speed < 0 ? HIGH : LOW);
  ledcWrite(pwmPin, abs(speed));
}

// All callers hold motorLock. STBY stays low while parked and while changing polarity.
void drive(Direction direction) {
  if (roundState.direction == direction) return;
  int left = 0;
  int right = 0;
  switch (direction) {
    case Direction::Forward: left = DRIVE_SPEED; right = DRIVE_SPEED; break;
    case Direction::Reverse: left = -DRIVE_SPEED; right = -DRIVE_SPEED; break;
    case Direction::Left: left = -TURN_SPEED; right = TURN_SPEED; break;
    case Direction::Right: left = TURN_SPEED; right = -TURN_SPEED; break;
    default: break;
  }
  digitalWrite(STBY, LOW);
  setMotor(PWMA, AIN1, AIN2, INVERT_LEFT ? -left : left);
  setMotor(PWMB, BIN1, BIN2, INVERT_RIGHT ? -right : right);
  if (direction != Direction::Stop) digitalWrite(STBY, HIGH);
  roundState.direction = direction;
}

void endRound(RoundEnd reason) {
  drive(Direction::Stop);
  roundState.end = reason;
  if (roundState.record.mode != Mode::Practice && (reason == RoundEnd::Time || reason == RoundEnd::Manual)) {
    completedRounds[nextCompleted] = roundState.record;
    nextCompleted = (nextCompleted + 1) % RECENT_ROUNDS;
  }
}

void advanceRound(uint32_t now) {
  if (roundState.end != RoundEnd::None) return;
  if (roundState.duration && now - roundState.startedAt >= roundState.duration) {
    endRound(RoundEnd::Time);
  } else if (now - roundState.lastCommandAt >= LEASE_TIMEOUT_MS) {
    endRound(RoundEnd::Link);
  } else if (now - roundState.lastCommandAt >= MOTOR_TIMEOUT_MS && roundState.direction != Direction::Stop) {
    // End the round so delayed movement packets cannot restart the truck.
    endRound(RoundEnd::Link);
  }
}

// Keep checking the motion deadlines independently of slow HTTP requests.
void watchMotor(void *) {
  for (;;) {
    xSemaphoreTake(motorLock, portMAX_DELAY);
    advanceRound(millis());
    xSemaphoreGive(motorLock);
    vTaskDelay(pdMS_TO_TICKS(10));
  }
}

Direction readDirection(const String &name) {
  if (name == "stop") return Direction::Stop;
  if (name == "forward") return Direction::Forward;
  if (name == "reverse") return Direction::Reverse;
  if (name == "left") return Direction::Left;
  if (name == "right") return Direction::Right;
  return Direction::Invalid;
}

uint32_t unsignedArgument(const char *name) {
  const String value = server.arg(name);
  if (!value.length() || value.length() > 10) return 0;
  uint32_t result = 0;
  for (unsigned i = 0; i < value.length(); i++) {
    const char digit = value[i];
    if (digit < '0' || digit > '9' || result > (UINT32_MAX - (digit - '0')) / 10) return 0;
    result = result * 10 + (digit - '0');
  }
  return result;
}

void json(int status, const String &body) {
  server.sendHeader("Cache-Control", "no-store");
  server.send(status, "application/json", body);
}

bool isTruckHost() {
  const String host = server.hostHeader();
  return host == "192.168.4.1" || host == "192.168.4.1:80";
}

BoothRound boothRound() {
  BoothRound status;
  xSemaphoreTake(motorLock, portMAX_DELAY);
  const uint32_t now = millis();
  advanceRound(now);
  status.hasStarted = approvedPlayer.id.length() && approvedPlayer.id == roundState.record.id;
  if (status.hasStarted) {
    status.token = roundState.token;
    status.end = roundState.end;
    status.mode = roundState.record.mode;
    status.target = roundState.record.target;
    status.duration = roundState.duration;
    if (status.end == RoundEnd::None && status.duration) status.remaining = status.duration - (now - roundState.startedAt);
  }
  xSemaphoreGive(motorLock);
  return status;
}

const char *boothState(const BoothRound &round) {
  if (!round.hasStarted) return "approved";
  if (round.end == RoundEnd::None) return "playing";
  if (round.end == RoundEnd::Link) return "interrupted";
  if (round.mode == Mode::Practice) return "approved";
  return "tally";
}

const PhotoPass *findPhotoPass(const String &code) {
  if (!validRecordId(code)) return nullptr;
  for (const PhotoPass &pass : photoPasses) {
    if (pass.code == code && millis() - pass.issued < PHOTO_PASS_TTL_MS) return &pass;
  }
  return nullptr;
}

String issuePhotoPass(const String &ticket, uint32_t turnToken) {
  for (const PhotoPass &pass : photoPasses) {
    if (pass.ticket == ticket && pass.turnToken == turnToken && millis() - pass.issued < PHOTO_PASS_TTL_MS) return pass.code;
  }
  char code[33];
  for (size_t offset = 0; offset < 32; offset += 8) {
    snprintf(code + offset, 9, "%08lx", static_cast<unsigned long>(esp_random()));
  }
  photoPasses[nextPhotoPass] = {code, ticket, turnToken, millis()};
  nextPhotoPass = (nextPhotoPass + 1) % (sizeof(photoPasses) / sizeof(photoPasses[0]));
  return code;
}

bool verifyOperator() {
  if (!recordsReady) {
    json(503, R"({"error":"Booth storage is unavailable."})");
    return false;
  }
  if (adminReady && checkAdminSession(server.arg("session"))) return true;
  json(403, R"({"error":"Sign in with the booth admin account."})");
  return false;
}

void handleAdminAccount() {
  if (!isTruckHost() || server.header("X-BuildRush") != "controller") {
    json(403, R"({"error":"Open the Build Rush admin page first."})");
    return;
  }
  if (!recordsReady || !adminReady) {
    json(503, R"({"error":"Admin account storage is unavailable."})");
    return;
  }
  const String action = server.arg("action");
  if (action == "status") {
    json(200, adminAccountExists() ? R"({"setupRequired":false})" : R"({"setupRequired":true,"physicalSetup":true})");
    return;
  }
  if (action == "logout") {
    endAdminSession(server.arg("session"));
    json(200, R"({"ok":true})");
    return;
  }
  if (action != "setup" && action != "login" && action != "worker-login") {
    json(400, R"({"error":"Unknown admin account action."})");
    return;
  }
  const bool setup = action == "setup";
  if (setup == adminAccountExists()) {
    json(409, setup ? R"({"error":"The admin account already exists. Sign in."})" : R"({"error":"Create the admin account first."})");
    return;
  }
  if (setup && digitalRead(ADMIN_SETUP_BUTTON) != LOW) {
    json(409, R"({"error":"Hold the ESP32 BOOT button while pressing Create account."})");
    return;
  }
  const BoothRound round = boothRound();
  if (round.hasStarted && round.end == RoundEnd::None) {
    json(409, R"({"error":"Sign in after the active drive ends."})");
    return;
  }
  const uint32_t now = millis();
  if (!setup && lastLoginAttempt && now - lastLoginAttempt < 1500) {
    json(429, R"({"error":"Wait before trying to sign in again."})");
    return;
  }
  const String username = server.arg("username");
  const String password = server.arg("password");
  if (setup) {
    if (!validAdminCredentials(username, password)) {
      json(400, R"({"error":"Use a 3–32 character username and a password of at least 12 characters."})");
      return;
    }
    if (!createAdminAccount(username, password)) {
      json(503, R"({"error":"Could not save the admin account."})");
      return;
    }
  } else {
    lastLoginAttempt = now;
    if (!checkAdminPassword(username, password)) {
      json(403, R"({"error":"Incorrect username or password."})");
      return;
    }
    lastLoginAttempt = 0;
  }
  json(200, String("{\"session\":\"") + issueAdminSession(action == "worker-login") + "\"}");
}

void startRound() {
  if (!recordsReady) {
    json(503, R"({"error":"Round storage is unavailable. Check the ESP32 Serial Monitor."})");
    return;
  }
  RoundRecord record;
  record.mode = readMode(server.arg("mode"));
  if (record.mode == Mode::Invalid) {
    json(400, R"({"error":"Choose a valid game mode."})");
    return;
  }
  const BoothRound turn = boothRound();
  if (!approvedPlayer.id.length() || server.arg("ticket") != approvedPlayer.id || strcmp(boothState(turn), "approved") != 0) {
    json(409, R"({"error":"Wait for the booth operator to approve your turn."})");
    return;
  }
  approvedPlayer.student.toCharArray(record.student, sizeof(record.student));
  approvedPlayer.id.toCharArray(record.id, sizeof(record.id));
  if (record.mode == Mode::Challenge) {
    const uint32_t target = unsignedArgument("target");
    if (!target || target > sizeof(CHALLENGE_TARGETS) / sizeof(CHALLENGE_TARGETS[0])) {
      json(400, R"({"error":"Choose a valid Challenge target."})");
      return;
    }
    record.target = target;
  }
  uint32_t token = esp_random();
  if (!token) token = 1;
  if (record.mode == Mode::Practice && !markPracticeUsed(approvedPlayer.id)) {
    json(409, R"({"error":"Practice is already used or could not be saved. Choose Classic or Challenge."})");
    return;
  }
  const uint32_t duration = 1000 * (record.mode == Mode::Practice ? practiceSeconds
    : record.mode == Mode::Classic ? classicSeconds : challengeSeconds);
  xSemaphoreTake(motorLock, portMAX_DELAY);
  const uint32_t now = millis();
  advanceRound(now);
  const bool busy = roundState.end == RoundEnd::None;
  if (!busy) roundState = {token, now, duration, now, 0, RoundEnd::None, Direction::Stop, record};
  xSemaphoreGive(motorLock);

  if (busy) {
    json(409, R"({"error":"Another round is active. Wait for it to finish and try again."})");
    return;
  }
  json(200, String("{\"token\":") + token + ",\"durationMs\":" + duration + ",\"recordId\":\"" + record.id + "\"}");
}

bool readTally(int (&counts)[3]) {
  const char *keys[] = {"sand", "rock", "brick"};
  for (size_t i = 0; i < 3; i++) {
    const String value = server.arg(keys[i]);
    if (!value.length() || value.length() > 2) return false;
    for (unsigned j = 0; j < value.length(); j++) {
      if (value[j] < '0' || value[j] > '9') return false;
    }
    counts[i] = value.toInt();
    if (counts[i] > BLOCK_STOCK[i]) return false;
  }
  return true;
}

void recordRound() {
  if (!recordsReady) {
    json(503, R"({"error":"Round storage is unavailable."})");
    return;
  }
  const String id = server.arg("recordId");
  const uint32_t savedAt = unsignedArgument("savedAt");
  if (!validRecordId(id) || !savedAt) {
    json(400, R"({"error":"Invalid round record."})");
    return;
  }
  const String existing = readRecord(id);
  if (existing.length()) {
    json(200, playerResultJson(existing));
    return;
  }
  RoundRecord record;
  xSemaphoreTake(motorLock, portMAX_DELAY);
  advanceRound(millis());
  for (const RoundRecord &completed : completedRounds) {
    if (id == completed.id) {
      record = completed;
      break;
    }
  }
  xSemaphoreGive(motorLock);
  if (record.mode == Mode::Invalid) {
    json(409, R"({"error":"This round is no longer available to save."})");
    return;
  }
  int counts[3] = {};
  if (record.mode != Mode::Practice && !readTally(counts)) {
    json(400, R"({"error":"Enter a whole number within the available stock for each block type."})");
    return;
  }
  const String saved = saveRecord(record, savedAt, counts);
  if (saved.length()) {
    if (approvedPlayer.id == id) {
      approvedPlayer = {};
      clearFinishPhoto();
    }
    json(200, playerResultJson(saved));
  }
  else json(503, R"({"error":"Could not save to the truck. Check storage before trying again."})");
}

void handleCarCommand() {
  if (!isTruckHost() || server.header("X-BuildRush") != "controller") {
    json(403, R"({"error":"Open the Build Rush controller to drive."})");
    return;
  }
  const String action = server.arg("action");
  if (action == "start") {
    startRound();
    return;
  }
  if (action == "ai-score") {
    if (!adminReady || !checkAdminSession(server.arg("session"), true)) {
      json(403, R"({"error":"A scoring worker session is required."})");
      return;
    }
    const String id = server.arg("recordId");
    if (!validRecordId(id) || (!readRecord(id).length() && (id != approvedPlayer.id || !finishPhotoId || finishPhotoId != unsignedArgument("photoId")))) {
      json(409, R"({"error":"This photo is no longer awaiting scoring."})");
      return;
    }
    recordRound();
    return;
  }
  const bool finish = action == "finish";
  const uint32_t token = unsignedArgument("token");
  const uint32_t sequence = unsignedArgument("sequence");
  const Direction direction = finish ? Direction::Stop : readDirection(server.arg("direction"));
  if (!token || (!finish && (action != "drive" || !sequence || direction == Direction::Invalid))) {
    json(400, R"({"error":"Invalid round command."})");
    return;
  }

  xSemaphoreTake(motorLock, portMAX_DELAY);
  const uint32_t now = millis();
  advanceRound(now);
  const bool authorized = token == roundState.token;
  if (authorized && roundState.end == RoundEnd::None) {
    if (finish) {
      endRound(RoundEnd::Manual);
    } else if (sequence > roundState.sequence) {
      roundState.sequence = sequence;
      roundState.lastCommandAt = now;
      drive(direction);
    }
  }
  const RoundEnd end = roundState.end;
  xSemaphoreGive(motorLock);

  if (!authorized) {
    json(409, R"({"error":"This round no longer controls the truck."})");
  } else if (end == RoundEnd::Time) {
    json(200, R"({"state":"ended","reason":"time"})");
  } else if (end == RoundEnd::Link) {
    json(200, R"({"state":"ended","reason":"link"})");
  } else if (end == RoundEnd::Manual) {
    json(200, R"({"state":"ended","reason":"manual"})");
  } else {
    json(200, R"({"state":"active"})");
  }
}

void handleBooth() {
  if (!isTruckHost() || server.header("X-BuildRush") != "controller") {
    json(403, R"({"error":"Open the Build Rush website first."})");
    return;
  }
  if (!recordsReady) {
    json(503, R"({"error":"Booth storage is unavailable."})");
    return;
  }
  const String action = server.arg("action");
  const String ticket = server.arg("ticket");
  if (action == "register" || action == "renew-consent") {
    const uint32_t consentAt = unsignedArgument("consentAt");
    if (server.arg("consent") != "agreed" || unsignedArgument("consentVersion") != PRIVACY_NOTICE_VERSION || !consentAt) {
      json(400, R"({"error":"Agree to the current privacy notice before continuing."})");
      return;
    }
    if (action == "renew-consent") {
      Registration player = readRegistration(ticket);
      if (!player.id.length()) json(404, R"({"error":"Registration was not found."})");
      else if (!renewRegistrationConsent(player, consentAt)) json(503, R"({"error":"Consent could not be saved. Please retry."})");
      else json(200, R"({"registered":true})");
      return;
    }
  }
  if (action == "register") {
    Registration player{ticket, server.arg("name"), server.arg("studentNumber"), unsignedArgument("registeredAt")};
    player.name.trim();
    player.consentAt = unsignedArgument("consentAt");
    player.consentVersion = PRIVACY_NOTICE_VERSION;
    if (!validRecordId(ticket) || !validStudentNumber(player.student) || !validStudentName(player.name)
        || !player.registeredAt || player.consentAt > player.registeredAt) {
      json(400, R"({"error":"Enter your full name and a student number containing only digits."})");
      return;
    }
    const Registration previous = readRegistration(ticket);
    if (previous.id.length() && (previous.name != player.name || previous.student != player.student)) {
      json(409, R"({"error":"This registration is already in use."})");
      return;
    }
    if (!previous.id.length() && !saveRegistration(player)) {
      json(503, R"({"error":"The registration could not be saved. Please retry."})");
      return;
    }
    json(200, R"({"registered":true})");
    return;
  }
  if (action == "player") {
    const Registration player = readRegistration(ticket);
    if (!player.id.length()) {
      json(404, R"({"error":"Registration was not found."})");
      return;
    }
    const String result = playerResultJson(readRecord(ticket));
    if (result.length()) json(200, String("{\"state\":\"complete\",\"result\":") + result + "}");
    else if (!player.consentAt || player.consentVersion != PRIVACY_NOTICE_VERSION) {
      json(200, R"({"state":"consent-required"})");
    }
    else json(200, String("{\"state\":\"") + (ticket == approvedPlayer.id ? boothState(boothRound()) : "waiting")
      + "\",\"practiceUsed\":" + (practiceUsed(ticket) ? "true" : "false")
      + ",\"photoSubmitted\":" + (ticket == approvedPlayer.id && finishPhoto.length() ? "true" : "false")
      + ",\"vision\":\"" + (ticket == approvedPlayer.id ? visionState() : "offline") + "\"}");
    return;
  }
  if (action == "photo-handoff") {
    const BoothRound turn = boothRound();
    if (!ticket.length() || ticket != approvedPlayer.id || strcmp(boothState(turn), "tally") != 0) {
      json(409, R"({"error":"A finished Classic or Challenge round is required."})");
      return;
    }
    json(200, String("{\"photoPass\":\"") + issuePhotoPass(ticket, turn.token) + "\"}");
    return;
  }
  if (action == "photo-status") {
    const PhotoPass *pass = findPhotoPass(server.arg("photoPass"));
    if (pass) {
      const String result = playerResultJson(readRecord(pass->ticket));
      if (result.length()) {
        json(200, String("{\"state\":\"complete\",\"result\":") + result + "}");
        return;
      }
      const BoothRound turn = boothRound();
      if (pass->ticket == approvedPlayer.id && pass->turnToken == turn.token && strcmp(boothState(turn), "tally") == 0) {
        json(200, String("{\"state\":\"tally\",\"photoSubmitted\":") + (finishPhoto.length() ? "true" : "false")
          + ",\"vision\":\"" + visionState() + "\"}");
        return;
      }
    }
    json(410, R"({"error":"This finish-photo link expired or the turn was released."})");
    return;
  }
  if (action == "photo-submit") {
    const BoothRound turn = boothRound();
    const PhotoPass *pass = findPhotoPass(server.arg("photoPass"));
    const bool validTicket = ticket.length() && ticket == approvedPlayer.id;
    const bool validPass = pass && pass->ticket == approvedPlayer.id && pass->turnToken == turn.token;
    if ((!validTicket && !validPass) || strcmp(boothState(turn), "tally") != 0) {
      json(409, R"({"error":"A finished Classic or Challenge round is required."})");
      return;
    }
    String photo = server.arg("image");
    if (finishPhoto.length()) {
      if (photo == finishPhoto) json(200, R"({"ok":true})");
      else json(409, R"({"error":"A photo has already been submitted."})");
      return;
    }
    bool valid = photo.length() <= MAX_PHOTO_LENGTH && photo.length() % 4 == 0 && photo.startsWith("/9j/");
    for (unsigned i = 0; valid && i < photo.length(); i++) {
      const char c = photo[i];
      valid = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '+' || c == '/' || (c == '=' && i >= photo.length() - 2);
    }
    if (!valid) {
      json(400, R"({"error":"Submit a smaller JPEG photo of the finish zone."})");
      return;
    }
    finishPhoto = std::move(photo);
    finishPhotoId = esp_random() | 1U;
    finishPhotoAt = millis();
    photoNeedsRetake = false;
    json(200, R"({"ok":true})");
    return;
  }
  if (action == "ai-job" || action == "ai-retake") {
    if (!adminReady || !checkAdminSession(server.arg("session"), true)) {
      json(403, R"({"error":"A scoring worker session is required."})");
      return;
    }
    lastVisionPoll = millis();
    if (action == "ai-job") {
      if (!finishPhoto.length() || !approvedPlayer.id.length()) json(200, R"({"job":null})");
      else json(200, String("{\"job\":{\"ticket\":\"") + approvedPlayer.id + "\",\"photoId\":" + finishPhotoId + ",\"image\":\"" + finishPhoto + "\"}}");
    } else if (ticket != approvedPlayer.id || !finishPhotoId || finishPhotoId != unsignedArgument("photoId")) {
      json(409, R"({"error":"This photo is no longer awaiting scoring."})");
    } else {
      clearFinishPhoto();
      photoNeedsRetake = true;
      json(200, R"({"ok":true})");
    }
    return;
  }
  const bool requeue = action == "requeue-interrupted";
  if (!requeue && !verifyOperator()) return;
  const BoothRound status = boothRound();
  if (requeue) {
    if (!readRegistration(ticket).id.length()) {
      json(404, R"({"error":"Registration was not found."})");
      return;
    }
    if (approvedPlayer.id != ticket) {
      json(200, R"({"ok":true})");
      return;
    }
    if (!status.hasStarted || status.end != RoundEnd::Link) {
      json(409, R"({"error":"Only an interrupted drive can be returned to the queue here."})");
      return;
    }
  }
  if (action == "delete-player" || action == "delete-player-data") {
    const bool all = action == "delete-player-data";
    if (approvedPlayer.id.length()) {
      json(409, R"({"error":"Finish or release the current turn before deleting records."})");
      return;
    }
    if ((!all && !validRecordId(ticket)) || (all && server.arg("confirmation") != "DELETE")) {
      json(400, R"({"error":"Confirm which records to delete."})");
      return;
    }
    if (!(all ? deleteAllPlayerData() : deletePlayerData(ticket))) {
      json(503, R"({"error":"Could not finish deleting the records. Retry between turns."})");
      return;
    }
    xSemaphoreTake(motorLock, portMAX_DELAY);
    if (all || ticket == roundState.record.id) roundState = {};
    for (RoundRecord &completed : completedRounds) {
      if (all || ticket == completed.id) completed = {};
    }
    xSemaphoreGive(motorLock);
    for (PhotoPass &pass : photoPasses) {
      if (all || pass.ticket == ticket) pass = {};
    }
    clearFinishPhoto();
    json(200, R"({"ok":true})");
    return;
  }
  if (action == "set-round-times") {
    const uint32_t practice = unsignedArgument("practice");
    const uint32_t classic = unsignedArgument("classic");
    const uint32_t challenge = unsignedArgument("challenge");
    if (!practice || practice > 3600 || !classic || classic > 3600 || !challenge || challenge > 3600) {
      json(400, R"({"error":"Enter a whole number from 1 to 3600 seconds for each mode."})");
      return;
    }
    practiceSeconds = practice;
    classicSeconds = classic;
    challengeSeconds = challenge;
    json(200, roundTimesJson());
  } else if (action == "status") {
    const char *mode = status.mode == Mode::Classic ? "classic" : status.mode == Mode::Challenge ? "challenge" : status.mode == Mode::Practice ? "practice" : "";
    json(200, String("{\"player\":") + (approvedPlayer.id.length() ? registrationJson(approvedPlayer) : "null")
      + ",\"state\":\"" + (approvedPlayer.id.length() ? boothState(status) : "idle") + "\",\"remainingMs\":"
      + status.remaining + ",\"durationMs\":" + status.duration + ",\"mode\":\"" + mode + "\",\"targetIndex\":"
      + status.target + ",\"practice\":" + (status.mode == Mode::Practice ? "true" : "false")
      + ",\"photoSubmitted\":" + (finishPhoto.length() ? "true" : "false")
      + ",\"photoId\":" + finishPhotoId + ",\"vision\":\"" + visionState() + "\",\"roundTimes\":" + roundTimesJson() + "}");
  } else if (action == "photo-review") {
    if (ticket != approvedPlayer.id || !finishPhoto.length()) {
      json(404, R"({"error":"This turn has no submitted photo."})");
      return;
    }
    json(200, String("{\"photoId\":") + finishPhotoId + ",\"image\":\"" + finishPhoto + "\"}");
  } else if (action == "approve") {
    const Registration player = readRegistration(ticket);
    if (!player.id.length() || !player.consentAt || player.consentVersion != PRIVACY_NOTICE_VERSION
        || approvedPlayer.id.length() || readRecord(ticket).length()) {
      json(409, R"({"error":"Finish the current turn or choose a waiting player."})");
      return;
    }
    approvedPlayer = player;
    clearFinishPhoto();
    json(200, R"({"ok":true})");
  } else if (action == "release" || requeue) {
    if (ticket != approvedPlayer.id || !ticket.length() || (status.hasStarted && status.end == RoundEnd::None)) {
      json(409, R"({"error":"End the drive before returning this player to the queue."})");
      return;
    }
    xSemaphoreTake(motorLock, portMAX_DELAY);
    if (ticket == roundState.record.id) roundState.record.id[0] = '\0';
    for (RoundRecord &completed : completedRounds) {
      if (ticket == completed.id) completed = {};
    }
    xSemaphoreGive(motorLock);
    for (PhotoPass &pass : photoPasses) {
      if (pass.ticket == ticket) pass = {};
    }
    approvedPlayer = {};
    clearFinishPhoto();
    json(200, R"({"ok":true})");
  } else if (action == "list") {
    if (status.hasStarted && status.end == RoundEnd::None) {
      json(409, R"({"error":"Refresh registrations after the active drive ends."})");
      return;
    }
    File directory = openRegistrations();
    if (!directory || !directory.isDirectory()) {
      json(503, R"({"error":"Could not open registrations."})");
      return;
    }
    server.sendHeader("Cache-Control", "no-store");
    server.chunkResponseBegin("application/json");
    server.sendContent("[");
    bool first = true;
    for (File file = directory.openNextFile(); file && server.client().connected(); file = directory.openNextFile()) {
      if (!validRecordId(String(file.name()))) continue;
      const Registration entry = readStoredRegistration(file);
      if (!entry.id.length()) continue;
      const String result = readRecord(entry.id);
      if (!first) server.sendContent(",");
      first = false;
      server.sendContent(String("{\"player\":") + registrationJson(entry) + ",\"result\":" + (result.length() ? result : "null") + "}");
    }
    server.sendContent("]");
    server.chunkResponseEnd();
  } else {
    json(400, R"({"error":"Unknown booth command."})");
  }
}

void downloadRecords() {
  if (!isTruckHost()) {
    json(403, R"({"error":"Open the Build Rush controller to download records."})");
    return;
  }
  if (!recordsReady) {
    json(503, R"({"error":"Round storage is unavailable."})");
    return;
  }
  if (server.header("X-BuildRush") != "controller") {
    json(403, R"({"error":"Open the Build Rush admin page first."})");
    return;
  }
  if (!verifyOperator()) return;
  xSemaphoreTake(motorLock, portMAX_DELAY);
  advanceRound(millis());
  const bool busy = roundState.end == RoundEnd::None;
  xSemaphoreGive(motorLock);
  if (busy) {
    json(409, R"({"error":"Finish the active round before downloading records."})");
    return;
  }
  File directory = openRecords();
  if (!directory || !directory.isDirectory()) {
    json(503, R"({"error":"Could not open the round records."})");
    return;
  }
  server.sendHeader("Cache-Control", "no-store");
  server.sendHeader("Content-Disposition", "attachment; filename=buildrush-records.jsonl");
  server.chunkResponseBegin("application/x-ndjson");
  for (File file = directory.openNextFile(); file && server.client().connected(); file = directory.openNextFile()) {
    if (!file.isDirectory() && String(file.name()).endsWith(".json")) {
      const String entry = readStoredRecord(file);
      if (!entry.length()) {
        server.client().stop();
        server.chunkResponseEnd();
        return;
      }
      server.sendContent(entry);
    }
    file.close();
  }
  server.chunkResponseEnd();
}

void serveAsset(const char *contentType, const uint8_t *content, size_t size, bool compressed) {
  server.sendHeader("Cache-Control", "no-store");
  if (compressed) server.sendHeader("Content-Encoding", "gzip");
  server.send_P(200, contentType, reinterpret_cast<PGM_P>(content), size);
}

void startTruckNetwork() {
  lastWifiAttempt = millis();
  if (!WiFi.mode(WIFI_AP)
      || !WiFi.softAPConfig(TRUCK_IP, TRUCK_IP, IPAddress(255, 255, 255, 0), IPAddress(192, 168, 4, 2), TRUCK_IP)
      || !WiFi.softAP(WIFI_NAME, nullptr, 1, 0, 8)) {
    WiFi.mode(WIFI_OFF);
    Serial.println("BuildRush-Car Wi-Fi setup failed. Retrying with the motors parked.");
    return;
  }
  server.begin();
  networkReady = true;
  Serial.printf("Join %s and open http://%s\n", WIFI_NAME, WiFi.softAPIP().toString().c_str());
}

void setup() {
  Serial.begin(115200);
  pinMode(ADMIN_SETUP_BUTTON, INPUT_PULLUP);
  pinMode(STBY, OUTPUT);
  digitalWrite(STBY, LOW);
  for (int pin : {AIN1, AIN2, BIN1, BIN2}) {
    pinMode(pin, OUTPUT);
    digitalWrite(pin, LOW);
  }
  const esp_reset_reason_t resetReason = esp_reset_reason();
  Serial.printf("BuildRush startup. Reset reason %d%s\n", static_cast<int>(resetReason),
    resetReason == ESP_RST_BROWNOUT ? " (brownout)" : "");
  if (!ledcAttach(PWMA, PWM_FREQ, PWM_RES) || !ledcAttach(PWMB, PWM_FREQ, PWM_RES)) {
    Serial.println("PWM initialization failed. Motors are disabled.");
    return;
  }
  motorLock = xSemaphoreCreateMutex();
  if (!motorLock || xTaskCreate(watchMotor, "motor-watch", 3072, nullptr, 3, nullptr) != pdPASS) {
    Serial.println("Motor watchdog initialization failed. Motors are disabled.");
    return;
  }
  recordsReady = beginRecords();
  adminReady = beginAdminAccount();
  if (!recordsReady) {
    Serial.println("Round storage could not be mounted. Existing flash data was preserved.");
  }

  server.collectHeaders(REQUEST_HEADERS, 1);
  server.on("/", HTTP_GET, [] {
    if (!isTruckHost()) server.send(404, "text/plain", "Not found");
    else serveAsset("text/html; charset=utf-8", PAGE_HTML, sizeof(PAGE_HTML), true);
  });
  server.on("/styles.css", HTTP_GET, [] { serveAsset("text/css; charset=utf-8", PAGE_CSS, sizeof(PAGE_CSS), true); });
  server.on("/app.js", HTTP_GET, [] { serveAsset("text/javascript; charset=utf-8", PAGE_JS, sizeof(PAGE_JS), true); });
  server.on("/admin", HTTP_GET, [] { serveAsset("text/html; charset=utf-8", ADMIN_HTML, sizeof(ADMIN_HTML), true); });
  server.on("/admin.js", HTTP_GET, [] { serveAsset("text/javascript; charset=utf-8", ADMIN_JS, sizeof(ADMIN_JS), true); });
  server.on("/car.jpg", HTTP_GET, [] { serveAsset("image/jpeg", CAR_JPEG, sizeof(CAR_JPEG), false); });
  server.on("/api/car", HTTP_GET, [] {
    if (recordsReady) json(200, String("{\"ready\":true,\"simulator\":false,\"rules\":") + GAME_RULES_JSON
      + ",\"roundTimes\":" + roundTimesJson() + "}");
    else json(200, R"({"ready":false,"error":"Round storage is unavailable. Check the ESP32 Serial Monitor."})");
  });
  server.on("/api/car", HTTP_POST, handleCarCommand);
  server.on("/api/booth", HTTP_POST, handleBooth);
  server.on("/api/admin-account", HTTP_POST, handleAdminAccount);
  server.on("/api/records", HTTP_POST, downloadRecords);
  server.onNotFound([] {
    server.send(404, "text/plain", "Not found");
  });
  webConfigured = true;
  delay(300);
  startTruckNetwork();
}

void loop() {
  if (!networkReady) {
    if (webConfigured && millis() - lastWifiAttempt >= WIFI_RETRY_MS) startTruckNetwork();
    delay(20);
    return;
  }
  if (finishPhotoId && millis() - finishPhotoAt >= PHOTO_RETENTION_MS) {
    clearFinishPhoto();
    photoNeedsRetake = true;
  }
  server.handleClient();
  delay(2);
}
