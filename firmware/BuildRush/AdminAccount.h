#pragma once

#include <Arduino.h>

bool beginAdminAccount();
bool adminAccountExists();
bool validAdminCredentials(const String &username, const String &password);
bool createAdminAccount(const String &username, const String &password);
bool checkAdminPassword(const String &username, const String &password);
String issueAdminSession(bool worker = false);
bool checkAdminSession(const String &token, bool worker = false);
void endAdminSession(const String &token);
