#include "RoundRecords.h"

#include <LittleFS.h>
#include <esp_partition.h>

#include "WebAssets.h"

namespace {
constexpr char RECORDS_DIR[] = "/rounds";
constexpr char TEMP_RECORD[] = "/rounds/pending.tmp";
constexpr char REGISTRATIONS_DIR[] = "/registrations";
uint32_t lastQueueOrder = 0;
constexpr size_t MAX_RECORD_BYTES = 384;

bool partitionIsBlank() {
  const esp_partition_t *partition = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, "spiffs");
  if (!partition) return false;
  uint8_t buffer[256];
  for (size_t offset = 0; offset < partition->size; offset += sizeof(buffer)) {
    const size_t remaining = partition->size - offset;
    const size_t length = remaining < sizeof(buffer) ? remaining : sizeof(buffer);
    if (esp_partition_read(partition, offset, buffer, length) != ESP_OK) return false;
    for (size_t i = 0; i < length; i++) {
      if (buffer[i] != 0xff) return false;
    }
  }
  return true;
}

String recordPath(const String &id) {
  return String(RECORDS_DIR) + "/" + id + ".json";
}

bool removeIfPresent(const String &path) {
  return !LittleFS.exists(path) || LittleFS.remove(path);
}

// Reopen the directory after each removal so iteration does not skip entries.
bool emptyDirectory(const char *path) {
  while (true) {
    File directory = LittleFS.open(path, FILE_READ);
    if (!directory || !directory.isDirectory()) return false;
    File file = directory.openNextFile();
    if (!file) return true;
    const String entryPath = file.path();
    const bool isDirectory = file.isDirectory();
    file.close();
    directory.close();
    if (isDirectory || !LittleFS.remove(entryPath)) return false;
    delay(1);
  }
}

void writeCounts(char (&output)[16], const int *counts) {
  if (counts) snprintf(output, sizeof(output), "[%d,%d,%d]", counts[0], counts[1], counts[2]);
  else strcpy(output, "null");
}
}

Mode readMode(const String &name) {
  if (name == "practice") return Mode::Practice;
  if (name == "classic") return Mode::Classic;
  if (name == "challenge") return Mode::Challenge;
  return Mode::Invalid;
}

bool validStudentName(const String &name) {
  if (!name.length() || name.length() > 96) return false;
  bool hasLetter = false;
  for (unsigned i = 0; i < name.length(); ++i) {
    const uint8_t character = name[i];
    if ((character >= 'A' && character <= 'Z') || (character >= 'a' && character <= 'z')) {
      hasLetter = true;
      continue;
    }
    if (character == ' ' || character == '-' || character == '\'' || character == '.') continue;
    if (character != 0xc3 || ++i >= name.length()) return false;
    const uint8_t tail = name[i];
    if (tail < 0x80 || tail > 0xbf || tail == 0x97 || tail == 0xb7) return false;
    hasLetter = true;
  }
  return hasLetter;
}

bool validStudentNumber(const String &number) {
  if (!number.length() || number.length() > 24) return false;
  for (unsigned i = 0; i < number.length(); i++) {
    if (number[i] < '0' || number[i] > '9') return false;
  }
  return true;
}

bool validRecordId(const String &id) {
  if (id.length() != 32) return false;
  for (unsigned i = 0; i < id.length(); i++) {
    const char character = id[i];
    if ((character < '0' || character > '9') && (character < 'a' || character > 'f')) return false;
  }
  return true;
}

bool beginRecords() {
  // Initialize a blank data partition once. Keep existing bytes if a mount fails.
  if (!LittleFS.begin() && (!partitionIsBlank() || !LittleFS.begin(true))) return false;
  if ((!LittleFS.exists(RECORDS_DIR) && !LittleFS.mkdir(RECORDS_DIR))
      || (!LittleFS.exists(REGISTRATIONS_DIR) && !LittleFS.mkdir(REGISTRATIONS_DIR))) return false;
  removeIfPresent("/registrations/.pending");
  removeIfPresent(TEMP_RECORD);
  File directory = openRegistrations();
  if (!directory || !directory.isDirectory()) return false;
  lastQueueOrder = 0;
  for (File file = directory.openNextFile(); file; file = directory.openNextFile()) {
    if (!validRecordId(String(file.name()))) continue;
    const Registration player = readStoredRegistration(file);
    if (player.queueOrder > lastQueueOrder) lastQueueOrder = player.queueOrder;
  }
  return true;
}

File openRegistrations() {
  return LittleFS.open(REGISTRATIONS_DIR, FILE_READ);
}

bool practiceUsed(const String &ticket) {
  return validRecordId(ticket) && LittleFS.exists(String(REGISTRATIONS_DIR) + "/" + ticket + ".practice");
}

bool markPracticeUsed(const String &ticket) {
  if (!validRecordId(ticket) || practiceUsed(ticket)) return false;
  File marker = LittleFS.open(String(REGISTRATIONS_DIR) + "/" + ticket + ".practice", FILE_WRITE);
  if (!marker) return false;
  marker.close();
  return practiceUsed(ticket);
}

Registration readStoredRegistration(File &file) {
  const String row = readStoredRecord(file);
  const int first = row.indexOf('\t');
  const int second = row.indexOf('\t', first + 1);
  const int third = row.indexOf('\t', second + 1);
  const int fourth = row.indexOf('\t', third + 1);
  const int fifth = fourth < 0 ? -1 : row.indexOf('\t', fourth + 1);
  const int sixth = fifth < 0 ? -1 : row.indexOf('\t', fifth + 1);
  if (first != 32 || second < 0 || third < 0 || !validRecordId(row.substring(0, first))) return {};
  return {row.substring(0, first), row.substring(first + 1, second), row.substring(second + 1, third),
    static_cast<uint32_t>(strtoul(row.c_str() + third + 1, nullptr, 10)),
    fourth < 0 ? 0U : static_cast<uint32_t>(strtoul(row.c_str() + fourth + 1, nullptr, 10)),
    fifth < 0 ? 0U : static_cast<uint32_t>(strtoul(row.c_str() + fifth + 1, nullptr, 10)),
    sixth < 0 ? 0U : static_cast<uint32_t>(strtoul(row.c_str() + sixth + 1, nullptr, 10))};
}

Registration readRegistration(const String &id) {
  if (!validRecordId(id)) return {};
  File file = LittleFS.open(String(REGISTRATIONS_DIR) + "/" + id, FILE_READ);
  return readStoredRegistration(file);
}

static bool writeRegistration(const Registration &player) {
  const String row = player.id + '\t' + player.name + '\t' + player.student + '\t' + player.registeredAt
    + '\t' + player.queueOrder + '\t' + player.consentAt + '\t' + player.consentVersion + '\n';
  const String path = String(REGISTRATIONS_DIR) + "/" + player.id;
  const char *temporary = "/registrations/.pending";
  File file = LittleFS.open(temporary, FILE_WRITE);
  if (!file) return false;
  const bool written = file.print(row) == row.length();
  file.close();
  File check = LittleFS.open(temporary, FILE_READ);
  const bool complete = readStoredRecord(check) == row;
  check.close();
  if (!written || !complete || !LittleFS.rename(temporary, path)) {
    removeIfPresent(temporary);
    return false;
  }
  return true;
}

bool saveRegistration(Registration &player) {
  if (lastQueueOrder == UINT32_MAX || readRegistration(player.id).id.length()) return false;
  player.queueOrder = lastQueueOrder + 1;
  if (!writeRegistration(player)) return false;
  lastQueueOrder = player.queueOrder;
  return true;
}

bool renewRegistrationConsent(Registration &player, uint32_t consentAt) {
  if (player.consentVersion == PRIVACY_NOTICE_VERSION && player.consentAt) return true;
  player.consentAt = consentAt;
  player.consentVersion = PRIVACY_NOTICE_VERSION;
  return writeRegistration(player);
}

bool deletePlayerData(const String &id) {
  if (!validRecordId(id)) return false;
  const String registrationPath = String(REGISTRATIONS_DIR) + "/" + id;
  return removeIfPresent(recordPath(id)) && removeIfPresent(registrationPath + ".practice")
    && removeIfPresent(registrationPath);
}

bool deleteAllPlayerData() {
  if (!emptyDirectory(RECORDS_DIR) || !emptyDirectory(REGISTRATIONS_DIR)) return false;
  lastQueueOrder = 0;
  return true;
}

String playerResultJson(const String &record) {
  const int mode = record.indexOf(",\"mode\":");
  if (mode < 0) return {};
  return String("{") + record.substring(mode + 1);
}

String registrationJson(const Registration &player) {
  String escaped;
  for (unsigned i = 0; i < player.name.length(); i++) {
    if (player.name[i] == '"' || player.name[i] == '\\') escaped += '\\';
    escaped += player.name[i];
  }
  return String("{\"id\":\"") + player.id + "\",\"name\":\"" + escaped + "\",\"student\":\""
    + player.student + "\",\"registeredAt\":" + player.registeredAt + ",\"queueOrder\":" + player.queueOrder
    + ",\"consentAt\":" + player.consentAt + ",\"consentVersion\":" + player.consentVersion + "}";
}

File openRecords() {
  return LittleFS.open(RECORDS_DIR, FILE_READ);
}

String readRecord(const String &id) {
  File file = LittleFS.open(recordPath(id), FILE_READ);
  return readStoredRecord(file);
}

String readStoredRecord(File &file) {
  if (!file) return {};
  char buffer[MAX_RECORD_BYTES] = {};
  const size_t length = file.size();
  if (!length || length >= sizeof(buffer)) return {};
  if (file.read(reinterpret_cast<uint8_t *>(buffer), length) != length || buffer[length - 1] != '\n') return {};
  return String(buffer);
}

String saveRecord(const RoundRecord &record, uint32_t savedAt, const int counts[3]) {
  const char *mode = "practice";
  const char *prize = "null";
  const char *outcome = "completed";
  char score[16] = "null";
  char actual[16];
  char target[16];
  const int *expected = nullptr;
  if (record.mode == Mode::Classic) {
    mode = "classic";
    const int rawScore = counts[0] * BLOCK_POINTS[0] + counts[1] * BLOCK_POINTS[1] + counts[2] * BLOCK_POINTS[2];
    const int total = rawScore < CLASSIC_SCORE_CAP ? rawScore : CLASSIC_SCORE_CAP;
    snprintf(score, sizeof(score), "%d", total);
    const char *labels[] = {"\"Class A\"", "\"Class B\"", "\"Class C\""};
    outcome = "no_prize";
    for (size_t i = 0; i < 3; i++) {
      if (total >= PRIZE_THRESHOLDS[i]) {
        prize = labels[i];
        outcome = "won";
        break;
      }
    }
  } else if (record.mode == Mode::Challenge) {
    mode = "challenge";
    expected = CHALLENGE_TARGETS[record.target - 1];
    const bool match = counts[0] == expected[0] && counts[1] == expected[1] && counts[2] == expected[2];
    outcome = match ? "won" : "no_match";
    if (match) prize = "\"Challenge prize\"";
  }
  writeCounts(actual, record.mode == Mode::Practice ? nullptr : counts);
  writeCounts(target, expected);
  char payload[MAX_RECORD_BYTES];
  const int length = snprintf(payload, sizeof(payload),
    "{\"id\":\"%s\",\"student_number\":\"%s\",\"mode\":\"%s\",\"saved_at\":%lu,"
    "\"counts\":%s,\"target\":%s,\"score\":%s,\"prize\":%s,\"outcome\":\"%s\"}\n",
    record.id, record.student, mode, static_cast<unsigned long>(savedAt), actual, target, score, prize, outcome);
  if (length <= 0 || static_cast<size_t>(length) >= sizeof(payload)) return {};
  const String path = recordPath(record.id);
  if (LittleFS.exists(path)) return {};
  File temporary = LittleFS.open(TEMP_RECORD, FILE_WRITE);
  if (!temporary) return {};
  const bool fullWrite = temporary.write(reinterpret_cast<const uint8_t *>(payload), length) == static_cast<size_t>(length);
  temporary.close();
  File check = LittleFS.open(TEMP_RECORD, FILE_READ);
  const bool durable = readStoredRecord(check) == payload;
  check.close();
  if (!fullWrite || !durable || !LittleFS.rename(TEMP_RECORD, path)) return {};
  return String(payload);
}
