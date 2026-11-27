#pragma once

#include <Arduino.h>
#include <FS.h>

enum class Mode { Practice, Classic, Challenge, Invalid };
constexpr uint32_t PRIVACY_NOTICE_VERSION = 1;

struct RoundRecord {
  char id[33] = {};
  char student[25] = {};
  Mode mode = Mode::Invalid;
  int target = 0;
};

struct Registration {
  String id;
  String name;
  String student;
  uint32_t registeredAt = 0;
  uint32_t queueOrder = 0;
  uint32_t consentAt = 0;
  uint32_t consentVersion = 0;
};

bool saveRegistration(Registration &player);
bool renewRegistrationConsent(Registration &player, uint32_t consentAt);
bool deletePlayerData(const String &id);
bool deleteAllPlayerData();
String playerResultJson(const String &record);
bool practiceUsed(const String &ticket);
bool markPracticeUsed(const String &ticket);
Registration readRegistration(const String &id);
Registration readStoredRegistration(File &file);
File openRegistrations();
String registrationJson(const Registration &player);

Mode readMode(const String &name);
bool validStudentNumber(const String &number);
bool validStudentName(const String &name);
bool validRecordId(const String &id);
bool beginRecords();
File openRecords();
String readStoredRecord(File &file);
String readRecord(const String &id);
String saveRecord(const RoundRecord &record, uint32_t savedAt, const int counts[3]);
