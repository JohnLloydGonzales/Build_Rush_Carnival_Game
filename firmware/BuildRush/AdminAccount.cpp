#include "AdminAccount.h"

#include <Preferences.h>
#include <esp_random.h>
#include <mbedtls/pkcs5.h>

namespace {
constexpr unsigned PASSWORD_ITERATIONS = 120000;
constexpr uint32_t SESSION_IDLE_MS = 8UL * 60 * 60 * 1000;
constexpr char ACCOUNT_KEY[] = "account-v1";

struct Account {
  char username[33] = {};
  uint8_t salt[16] = {};
  uint8_t hash[32] = {};
};

Preferences storage;
Account account;
struct Session {
  String token;
  uint32_t lastActivity = 0;
};
Session operatorSession;
Session workerSession;

bool deriveKey(const String &password, const Account &entry, uint8_t *output) {
  return mbedtls_pkcs5_pbkdf2_hmac_ext(MBEDTLS_MD_SHA256,
    reinterpret_cast<const uint8_t *>(password.c_str()), password.length(),
    entry.salt, sizeof(entry.salt), PASSWORD_ITERATIONS, sizeof(entry.hash), output) == 0;
}
}

bool beginAdminAccount() {
  if (!storage.begin("booth-admin")) return false;
  if (!storage.isKey(ACCOUNT_KEY)) return true;
  return storage.getBytes(ACCOUNT_KEY, &account, sizeof(account)) == sizeof(account)
    && account.username[0] && account.username[sizeof(account.username) - 1] == '\0';
}

bool adminAccountExists() {
  return account.username[0] != '\0';
}

bool validAdminCredentials(const String &username, const String &password) {
  if (username.length() < 3 || username.length() > 32 || password.length() < 12 || password.length() > 128) return false;
  for (unsigned i = 0; i < username.length(); ++i) {
    const char ch = username[i];
    if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '.' || ch == '_' || ch == '-')) return false;
  }
  return true;
}

bool createAdminAccount(const String &username, const String &password) {
  if (storage.isKey(ACCOUNT_KEY) || !validAdminCredentials(username, password)) return false;
  Account entry;
  username.toCharArray(entry.username, sizeof(entry.username));
  esp_fill_random(entry.salt, sizeof(entry.salt));
  if (!deriveKey(password, entry, entry.hash) || storage.putBytes(ACCOUNT_KEY, &entry, sizeof(entry)) != sizeof(entry)) return false;
  account = entry;
  return true;
}

bool checkAdminPassword(const String &username, const String &password) {
  if (!adminAccountExists() || !validAdminCredentials(username, password)) return false;
  uint8_t hash[sizeof(account.hash)];
  if (!deriveKey(password, account, hash)) return false;
  uint8_t difference = 0;
  for (unsigned i = 0; i < sizeof(hash); ++i) difference |= hash[i] ^ account.hash[i];
  return difference == 0 && username == account.username;
}

String issueAdminSession(bool worker) {
  char token[33];
  for (size_t offset = 0; offset < 32; offset += 8) {
    snprintf(token + offset, 9, "%08lx", static_cast<unsigned long>(esp_random()));
  }
  Session &session = worker ? workerSession : operatorSession;
  session.token = token;
  session.lastActivity = millis();
  return session.token;
}

bool checkAdminSession(const String &token, bool worker) {
  Session &session = worker ? workerSession : operatorSession;
  const uint32_t now = millis();
  if (!session.token.length() || token != session.token || now - session.lastActivity >= SESSION_IDLE_MS) return false;
  session.lastActivity = now;
  return true;
}

void endAdminSession(const String &token) {
  if (checkAdminSession(token)) operatorSession.token = "";
}
