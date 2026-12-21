#include "DirectoryManager.hpp"
#include "MqttManager.hpp"
#include "ReaderDataManager.hpp"
#include "app_event_loop.hpp"
#include "app_events.hpp"
#include "cJSON.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "nvs.h"
#include <algorithm>
#include <cstring>
#include <mutex>

static const char* TAG = "Directory";
static constexpr const char* kNvsNs = "directory";
static constexpr const char* kNvsKey = "data";
static constexpr uint8_t kFormat = 1;
static constexpr int64_t kRecentWhoMs = 10000;

static int64_t nowMs() { return esp_timer_get_time() / 1000; }

namespace {
using Kind = DirectoryManager::Kind;
using State = DirectoryManager::State;

std::string jsonEscape(const std::string& in) {
  std::string out;
  out.reserve(in.size() + 4);
  for (char c : in) {
    if (c == '"' || c == '\\') { out += '\\'; out += c; }
    else if (static_cast<unsigned char>(c) < 0x20) out += ' ';
    else out += c;
  }
  return out;
}

std::string hex(const std::vector<uint8_t>& v) {
  static const char* digits = "0123456789ABCDEF";
  std::string out;
  out.reserve(v.size() * 2);
  for (uint8_t b : v) { out += digits[b >> 4]; out += digits[b & 0x0F]; }
  return out;
}

// Longest prefix of at most `max` bytes that does not cut a UTF-8 character.
std::string utf8Prefix(const std::string& s, size_t max) {
  if (s.size() <= max) return s;
  size_t cut = max;
  while (cut > 0 && (static_cast<unsigned char>(s[cut]) & 0xC0) == 0x80) --cut;
  return s.substr(0, cut);
}

// Trims spaces, drops control characters, limits the length. "" if nothing is left.
std::string cleanName(const std::string& in) {
  std::string out;
  for (char c : in) {
    if (static_cast<unsigned char>(c) < 0x20) continue;
    out += c;
  }
  const auto first = out.find_first_not_of(' ');
  if (first == std::string::npos) return "";
  const auto last = out.find_last_not_of(' ');
  out = out.substr(first, last - first + 1);
  return utf8Prefix(out, DirectoryManager::kNameMax);
}

const char* kindName(Kind k) {
  switch (k) {
    case Kind::HomeKeyAccount: return "homekey_account";
    case Kind::HomeKeyDevice: return "homekey_device";
    case Kind::Tag: return "tag";
  }
  return "unknown";
}

const char* stateName(State s) {
  switch (s) {
    case State::Active: return "active";
    case State::Disabled: return "disabled";
    case State::Revoked: return "revoked";
  }
  return "unknown";
}
} // namespace

std::string DirectoryManager::Identity::who() const {
  if (person.empty()) return utf8Prefix(label, kNukiSuffixMax);
  std::string s = person;
  if (!label.empty() && s.size() + 1 < kNukiSuffixMax) {
    const size_t room = kNukiSuffixMax - s.size() - 1;
    if (room >= 3) s += " " + utf8Prefix(label, room);
  }
  return utf8Prefix(s, kNukiSuffixMax);
}

struct DirectoryManager::Impl {
  struct Person {
    uint16_t id = 0;
    bool enabled = true;
    std::string name;
  };
  struct Cred {
    uint16_t id = 0;
    Kind kind = Kind::Tag;
    State state = State::Active;
    uint16_t personId = 0;
    std::vector<uint8_t> ident;   // account: issuer id; device: endpoint id; tag: UID
    std::vector<uint8_t> issuer;  // device only
    std::string label;
    // usage since boot (not stored)
    uint32_t uses = 0;
    int64_t lastUsedMs = -1;
  };
  struct Pending {
    Kind kind = Kind::Tag; // HomeKeyDevice or Tag
    std::vector<uint8_t> ident;
    std::vector<uint8_t> issuer;
    int64_t firstMs = 0;
    int64_t lastMs = 0;
    uint16_t count = 0;
  };

  std::mutex mutex;
  bool requireAuthorization = true;
  uint16_t nextId = 1;
  std::vector<Person> persons;
  std::vector<Cred> creds;
  std::vector<Pending> pending;
  std::string recentWho;
  int64_t recentWhoMs = -1;

  // Recent decisions (RAM only, newest last).
  struct Recent {
    int64_t ms = 0;
    std::string verdict; // granted | denied | unknown | lockout
    bool allowed = false;
    std::string summary;
  };
  std::vector<Recent> recent;

  MqttManager* mqtt = nullptr;
  NvsCredentialStore* store = nullptr;
  std::string topicAccess;
  std::string topicLast;
  AppEventLoop::SubscriptionHandle accessSub;

  // ---- lookups (mutex held) ------------------------------------------------
  Person* person(uint16_t id) {
    for (auto& p : persons) if (p.id == id) return &p;
    return nullptr;
  }
  Cred* cred(uint16_t id) {
    for (auto& c : creds) if (c.id == id) return &c;
    return nullptr;
  }
  Cred* account(const std::vector<uint8_t>& issuer) {
    for (auto& c : creds) if (c.kind == Kind::HomeKeyAccount && c.ident == issuer) return &c;
    return nullptr;
  }
  Cred* device(const std::vector<uint8_t>& issuer, const std::vector<uint8_t>& endpoint) {
    for (auto& c : creds)
      if (c.kind == Kind::HomeKeyDevice && c.ident == endpoint && c.issuer == issuer) return &c;
    return nullptr;
  }
  Cred* tag(const std::vector<uint8_t>& uid) {
    for (auto& c : creds) if (c.kind == Kind::Tag && c.ident == uid) return &c;
    return nullptr;
  }
  bool personEnabled(uint16_t id) {
    const Person* p = person(id);
    return p && p->enabled;
  }
  uint16_t newId() {
    uint16_t id = nextId++;
    if (nextId == 0) nextId = 1;
    return id;
  }

  Identity identityOf(const Cred& c, bool allowed) {
    Identity id;
    id.known = true;
    id.allowed = allowed;
    id.verdict = allowed ? "granted" : "denied";
    id.credentialId = c.id;
    id.label = c.label;
    if (const Person* p = person(c.personId)) id.person = p->name;
    return id;
  }

  // Home Key decision. With `learn`, a new device of an authorized account is
  // added to the directory (as "Device N") so it can be named or revoked later.
  Identity lookupHomeKey(const std::vector<uint8_t>& issuer, const std::vector<uint8_t>& endpoint, bool learn,
                         bool& changed) {
    Cred* acc = account(issuer);
    const bool accountOk = !acc || (acc->state == State::Active && personEnabled(acc->personId));
    if (Cred* dev = device(issuer, endpoint)) {
      const bool ok = dev->state == State::Active && personEnabled(dev->personId) && accountOk;
      return identityOf(*dev, ok);
    }
    if (acc) {
      if (!accountOk) return identityOf(*acc, false);
      if (learn && creds.size() < kMaxCredentials) {
        int n = 1;
        for (const auto& c : creds)
          if (c.kind == Kind::HomeKeyDevice && c.issuer == issuer) ++n;
        Cred d;
        d.id = newId();
        d.kind = Kind::HomeKeyDevice;
        d.personId = acc->personId;
        d.ident = endpoint;
        d.issuer = issuer;
        d.label = "Device " + std::to_string(n);
        creds.push_back(d);
        changed = true;
        ESP_LOGI(TAG, "New device of an authorized Home Key account added as \"%s\"", d.label.c_str());
        return identityOf(creds.back(), true);
      }
      return identityOf(*acc, true);
    }
    Identity id;
    id.verdict = "unknown";
    return id;
  }

  Identity lookupTag(const std::vector<uint8_t>& uid) {
    if (Cred* c = tag(uid)) return identityOf(*c, c->state == State::Active && personEnabled(c->personId));
    Identity id;
    id.verdict = "unknown";
    return id;
  }

  void touch(uint16_t credId) {
    if (Cred* c = cred(credId)) {
      ++c->uses;
      c->lastUsedMs = nowMs();
    }
  }

  void addPending(Kind kind, const std::vector<uint8_t>& ident, const std::vector<uint8_t>& issuer) {
    const int64_t now = nowMs();
    for (auto& p : pending) {
      if (p.kind == kind && p.ident == ident && p.issuer == issuer) {
        p.lastMs = now;
        if (p.count < 0xFFFF) ++p.count;
        return;
      }
    }
    if (pending.size() >= kMaxPending) pending.erase(pending.begin());
    Pending p;
    p.kind = kind;
    p.ident = ident;
    p.issuer = issuer;
    p.firstMs = p.lastMs = now;
    p.count = 1;
    pending.push_back(p);
  }

  // ---- persistence ----------------------------------------------------------
  static void putStr(std::vector<uint8_t>& b, const std::string& s) {
    const size_t n = std::min<size_t>(s.size(), 255);
    b.push_back(static_cast<uint8_t>(n));
    b.insert(b.end(), s.begin(), s.begin() + n);
  }
  static void putBytes(std::vector<uint8_t>& b, const std::vector<uint8_t>& v) {
    const size_t n = std::min<size_t>(v.size(), 255);
    b.push_back(static_cast<uint8_t>(n));
    b.insert(b.end(), v.begin(), v.begin() + n);
  }
  static void putU16(std::vector<uint8_t>& b, uint16_t v) {
    b.push_back(static_cast<uint8_t>(v & 0xFF));
    b.push_back(static_cast<uint8_t>(v >> 8));
  }

  // Mutex held by the caller.
  std::vector<uint8_t> serialize() {
    std::vector<uint8_t> b;
    b.push_back(kFormat);
    b.push_back(requireAuthorization ? 1 : 0);
    putU16(b, nextId);
    b.push_back(static_cast<uint8_t>(persons.size()));
    for (const auto& p : persons) {
      putU16(b, p.id);
      b.push_back(p.enabled ? 1 : 0);
      putStr(b, p.name);
    }
    b.push_back(static_cast<uint8_t>(creds.size()));
    for (const auto& c : creds) {
      putU16(b, c.id);
      b.push_back(static_cast<uint8_t>(c.kind));
      b.push_back(static_cast<uint8_t>(c.state));
      putU16(b, c.personId);
      putBytes(b, c.ident);
      putBytes(b, c.issuer);
      putStr(b, c.label);
    }
    return b;
  }

  bool deserialize(const std::vector<uint8_t>& b) {
    size_t i = 0;
    auto u8 = [&](uint8_t& out) {
      if (i >= b.size()) return false;
      out = b[i++];
      return true;
    };
    auto u16 = [&](uint16_t& out) {
      if (i + 2 > b.size()) return false;
      out = static_cast<uint16_t>(b[i] | (b[i + 1] << 8));
      i += 2;
      return true;
    };
    auto bytes = [&](std::vector<uint8_t>& out) {
      uint8_t n;
      if (!u8(n) || i + n > b.size()) return false;
      out.assign(b.begin() + i, b.begin() + i + n);
      i += n;
      return true;
    };
    auto str = [&](std::string& out) {
      std::vector<uint8_t> v;
      if (!bytes(v)) return false;
      out.assign(v.begin(), v.end());
      return true;
    };
    uint8_t fmt = 0, req = 1, n = 0;
    if (!u8(fmt) || fmt != kFormat || !u8(req) || !u16(nextId)) return false;
    requireAuthorization = req != 0;
    if (!u8(n)) return false;
    persons.clear();
    for (uint8_t k = 0; k < n; ++k) {
      Person p;
      uint8_t en;
      if (!u16(p.id) || !u8(en) || !str(p.name)) return false;
      p.enabled = en != 0;
      persons.push_back(p);
    }
    if (!u8(n)) return false;
    creds.clear();
    for (uint8_t k = 0; k < n; ++k) {
      Cred c;
      uint8_t kind, state;
      if (!u16(c.id) || !u8(kind) || !u8(state) || !u16(c.personId) || !bytes(c.ident) || !bytes(c.issuer) ||
          !str(c.label))
        return false;
      if (kind < 1 || kind > 3 || state > 2) continue;
      c.kind = static_cast<Kind>(kind);
      c.state = static_cast<State>(state);
      creds.push_back(c);
    }
    return true;
  }

  // Returns false when nothing is stored yet (first start).
  bool load() {
    nvs_handle_t h;
    if (nvs_open(kNvsNs, NVS_READONLY, &h) != ESP_OK) return false;
    size_t len = 0;
    bool ok = false;
    if (nvs_get_blob(h, kNvsKey, nullptr, &len) == ESP_OK && len > 0) {
      std::vector<uint8_t> b(len);
      if (nvs_get_blob(h, kNvsKey, b.data(), &len) == ESP_OK) {
        ok = deserialize(b);
        if (!ok) ESP_LOGE(TAG, "Stored directory is unreadable");
      }
    }
    nvs_close(h);
    return ok;
  }

  // Mutex held by the caller.
  bool save() {
    const std::vector<uint8_t> b = serialize();
    nvs_handle_t h;
    if (nvs_open(kNvsNs, NVS_READWRITE, &h) != ESP_OK) return false;
    const bool ok = nvs_set_blob(h, kNvsKey, b.data(), b.size()) == ESP_OK && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    if (!ok) ESP_LOGE(TAG, "Could not store the directory");
    return ok;
  }

  // Mutex held. Adds every Home Key account of the reader that is not in the
  // directory yet, each as a new provisional person. Returns how many.
  int importAccounts() {
    if (!store) return 0;
    const auto snap = store->snapshot();
    int added = 0;
    int n = static_cast<int>(persons.size()) + 1;
    for (const auto& iss : snap.issuers) {
      if (iss.id.empty() || account(iss.id)) continue;
      if (persons.size() >= kMaxPersons || creds.size() >= kMaxCredentials) break;
      Person p;
      p.id = newId();
      p.name = "Person " + std::to_string(n++);
      persons.push_back(p);
      Cred c;
      c.id = newId();
      c.kind = Kind::HomeKeyAccount;
      c.personId = p.id;
      c.ident = iss.id;
      c.label = "Apple account";
      creds.push_back(c);
      ++added;
    }
    return added;
  }

  // ---- Home Assistant ---------------------------------------------------------
  static const char* methodLabel(const char* method) {
    if (strcmp(method, "homekey") == 0) return "Home Key";
    if (strcmp(method, "tag") == 0) return "NFC tag";
    if (strcmp(method, "fingerprint") == 0) return "fingerprint";
    return method;
  }

  // One readable line, e.g. "Saad · iPhone (Home Key)" or "Refused: unknown NFC tag".
  static std::string summaryOf(const Identity& id, const char* method, bool lockout) {
    std::string what;
    if (id.known) {
      what = id.person + " \xC2\xB7 " + id.label + " (" + methodLabel(method) + ")";
    } else {
      what = std::string("unknown ") + methodLabel(method);
    }
    if (lockout) return "Refused (lockout): " + what;
    if (!id.allowed) return "Refused: " + what;
    if (!id.known) return "Opened by an " + what + " (not in the directory)";
    return what;
  }

  // Mutex NOT held. Records the decision and sends it to Home Assistant.
  void record(const Identity& id, const char* method, bool lockout) {
    const std::string summary = summaryOf(id, method, lockout);
    {
      std::scoped_lock lock(mutex);
      if (recent.size() >= kMaxRecent) recent.erase(recent.begin());
      Recent r;
      r.ms = nowMs();
      r.verdict = lockout ? "lockout" : id.verdict;
      r.allowed = id.allowed && !lockout;
      r.summary = summary;
      recent.push_back(std::move(r));
    }
    std::string payload = std::string("{\"event_type\":\"") + (lockout ? "denied" : id.verdict.c_str()) +
                          "\",\"method\":\"" + method + "\",\"allowed\":" + (id.allowed && !lockout ? "true" : "false") +
                          ",\"lockout\":" + (lockout ? "true" : "false");
    if (id.known) {
      payload += ",\"person\":\"" + jsonEscape(id.person) + "\",\"credential\":\"" + jsonEscape(id.label) +
                 "\",\"credential_id\":" + std::to_string(id.credentialId);
    }
    // The event loop carries at most 256 bytes: shorten the summary if needed
    // (only with very long names).
    std::string sum = summary;
    while (payload.size() + jsonEscape(sum).size() + 14 > 256 && !sum.empty())
      sum = utf8Prefix(sum, sum.size() - 1);
    payload += ",\"summary\":\"" + jsonEscape(sum) + "\"}";
    AppEventLoop::publish(DIRECTORY_EVENT, DIRECTORY_ACCESS, payload.data(), payload.size());
  }
};

// ---------------------------------------------------------------------------
DirectoryManager& DirectoryManager::instance() {
  static DirectoryManager inst;
  if (!inst.m) inst.m = new Impl();
  return inst;
}

void DirectoryManager::begin(MqttManager* mqtt, NvsCredentialStore& store) {
  m->store = &store;
  {
    std::scoped_lock lock(m->mutex);
    if (!m->load()) {
      // First start with a directory: keep existing Home Keys working.
      const int added = m->importAccounts();
      ESP_LOGW(TAG, "Directory created; %d existing Home Key account(s) imported as provisional persons", added);
      m->save();
    }
    ESP_LOGI(TAG, "Directory: %u person(s), %u credential(s), authorization %s", (unsigned)m->persons.size(),
             (unsigned)m->creds.size(), m->requireAuthorization ? "required" : "not required");
  }
  m->mqtt = mqtt;
  if (mqtt && mqtt->configured()) {
    m->topicAccess = mqtt->clientId() + "/directory/access";
    m->topicLast = mqtt->clientId() + "/directory/last";
  }
  m->accessSub = AppEventLoop::subscribe(DIRECTORY_EVENT, DIRECTORY_ACCESS, [this](const uint8_t* data, size_t size) {
    if (!m->mqtt || m->topicAccess.empty() || !m->mqtt->isConnected() || !data || size == 0) return;
    const std::string payload(reinterpret_cast<const char*>(data), size);
    // Lockout refusals already have their own "Refused opening" event.
    if (payload.find("\"lockout\":true") == std::string::npos) m->mqtt->publish(m->topicAccess, payload, 0, false);
    m->mqtt->publish(m->topicLast, payload, 0, true); // retained: "Last access" survives an HA restart
  });
}

DirectoryManager::Identity DirectoryManager::identifyHomeKey(const std::vector<uint8_t>& issuerId,
                                                             const std::vector<uint8_t>& endpointId) {
  std::scoped_lock lock(m->mutex);
  bool changed = false;
  return m->lookupHomeKey(issuerId, endpointId, false, changed);
}

DirectoryManager::Identity DirectoryManager::identifyTag(const std::vector<uint8_t>& uid) {
  std::scoped_lock lock(m->mutex);
  return m->lookupTag(uid);
}

DirectoryManager::Identity DirectoryManager::checkHomeKey(const std::vector<uint8_t>& issuerId,
                                                          const std::vector<uint8_t>& endpointId) {
  Identity id;
  {
    std::scoped_lock lock(m->mutex);
    bool changed = false;
    id = m->lookupHomeKey(issuerId, endpointId, true, changed);
    if (id.known) {
      m->touch(id.credentialId);
    } else {
      m->addPending(Kind::HomeKeyDevice, endpointId, issuerId);
      id.allowed = !m->requireAuthorization;
    }
    if (changed) m->save();
    if (id.allowed) {
      m->recentWho = id.known ? id.who() : "";
      m->recentWhoMs = nowMs();
    }
  }
  ESP_LOGI(TAG, "Home Key %s: %s", id.verdict.c_str(), id.known ? id.who().c_str() : "not in the directory");
  m->record(id, "homekey", false);
  return id;
}

DirectoryManager::Identity DirectoryManager::checkTag(const std::vector<uint8_t>& uid) {
  Identity id;
  {
    std::scoped_lock lock(m->mutex);
    id = m->lookupTag(uid);
    if (id.known) {
      m->touch(id.credentialId);
    } else {
      m->addPending(Kind::Tag, uid, {});
      id.allowed = !m->requireAuthorization;
    }
    if (id.allowed) {
      m->recentWho = id.known ? id.who() : "";
      m->recentWhoMs = nowMs();
    }
  }
  ESP_LOGI(TAG, "Tag %s: %s", id.verdict.c_str(), id.known ? id.who().c_str() : "not in the directory");
  m->record(id, "tag", false);
  return id;
}

void DirectoryManager::noteLockoutRefusal(const char* method, const Identity& id) {
  m->record(id, method, true);
}

std::string DirectoryManager::takeRecentWho() {
  std::scoped_lock lock(m->mutex);
  std::string who;
  if (m->recentWhoMs >= 0 && nowMs() - m->recentWhoMs <= kRecentWhoMs) who = m->recentWho;
  m->recentWho.clear();
  m->recentWhoMs = -1;
  return who;
}

std::string DirectoryManager::toJson() {
  std::scoped_lock lock(m->mutex);
  const int64_t now = nowMs();
  std::string out;
  out.reserve(256 + m->persons.size() * 48 + m->creds.size() * 140 + m->pending.size() * 110 + m->recent.size() * 100);
  out += "{\"requireAuthorization\":";
  out += m->requireAuthorization ? "true" : "false";
  out += ",\"limits\":{\"persons\":" + std::to_string(kMaxPersons) + ",\"credentials\":" +
         std::to_string(kMaxCredentials) + ",\"name\":" + std::to_string(kNameMax) + "}";
  out += ",\"persons\":[";
  for (size_t i = 0; i < m->persons.size(); ++i) {
    const auto& p = m->persons[i];
    if (i) out += ",";
    out += "{\"id\":" + std::to_string(p.id) + ",\"name\":\"" + jsonEscape(p.name) +
           "\",\"enabled\":" + (p.enabled ? "true" : "false") + "}";
  }
  out += "],\"credentials\":[";
  for (size_t i = 0; i < m->creds.size(); ++i) {
    const auto& c = m->creds[i];
    if (i) out += ",";
    out += "{\"id\":" + std::to_string(c.id) + ",\"kind\":\"" + kindName(c.kind) + "\",\"state\":\"" +
           stateName(c.state) + "\",\"personId\":" + std::to_string(c.personId) + ",\"label\":\"" +
           jsonEscape(c.label) + "\",\"ident\":\"" + hex(c.ident) + "\",\"issuer\":\"" + hex(c.issuer) +
           "\",\"uses\":" + std::to_string(c.uses) + ",\"lastUsedAgeS\":" +
           std::to_string(c.lastUsedMs < 0 ? -1 : (now - c.lastUsedMs) / 1000) + "}";
  }
  out += "],\"pending\":[";
  for (size_t i = 0; i < m->pending.size(); ++i) {
    const auto& p = m->pending[i];
    if (i) out += ",";
    out += "{\"index\":" + std::to_string(i) + ",\"kind\":\"" + kindName(p.kind) + "\",\"ident\":\"" +
           hex(p.ident) + "\",\"issuer\":\"" + hex(p.issuer) + "\",\"count\":" + std::to_string(p.count) +
           ",\"firstAgeS\":" + std::to_string((now - p.firstMs) / 1000) +
           ",\"lastAgeS\":" + std::to_string((now - p.lastMs) / 1000) + "}";
  }
  out += "],\"recent\":[";
  for (size_t i = m->recent.size(); i-- > 0;) {
    const auto& r = m->recent[i];
    if (i + 1 != m->recent.size()) out += ",";
    out += "{\"ageS\":" + std::to_string((now - r.ms) / 1000) + ",\"verdict\":\"" + r.verdict +
           "\",\"allowed\":" + (r.allowed ? "true" : "false") + ",\"summary\":\"" + jsonEscape(r.summary) + "\"}";
  }
  out += "]}";
  return out;
}

std::string DirectoryManager::command(const cJSON* body, std::string& message) {
  const cJSON* cmdItem = cJSON_GetObjectItem(body, "cmd");
  if (!cJSON_IsString(cmdItem)) return "Missing command";
  const std::string cmd = cmdItem->valuestring;

  auto num = [&](const char* key, int& out) {
    const cJSON* it = cJSON_GetObjectItem(body, key);
    if (!cJSON_IsNumber(it)) return false;
    out = it->valueint;
    return true;
  };
  auto text = [&](const char* key, std::string& out) {
    const cJSON* it = cJSON_GetObjectItem(body, key);
    if (!cJSON_IsString(it)) return false;
    out = it->valuestring;
    return true;
  };

  std::scoped_lock lock(m->mutex);

  if (cmd == "settings") {
    const cJSON* it = cJSON_GetObjectItem(body, "requireAuthorization");
    if (!cJSON_IsBool(it)) return "Missing setting";
    m->requireAuthorization = cJSON_IsTrue(it);
    message = m->requireAuthorization ? "Only authorized credentials open now."
                                      : "Credentials that are not in the directory open too.";
  } else if (cmd == "person_add") {
    std::string name;
    text("name", name);
    name = cleanName(name);
    if (name.empty()) return "Enter a name";
    if (m->persons.size() >= kMaxPersons) return "The directory is full (persons)";
    Impl::Person p;
    p.id = m->newId();
    p.name = name;
    m->persons.push_back(p);
    message = "Person added.";
  } else if (cmd == "person_update") {
    int id = 0;
    if (!num("id", id)) return "Missing person";
    Impl::Person* p = m->person(static_cast<uint16_t>(id));
    if (!p) return "Unknown person";
    std::string name;
    if (text("name", name)) {
      name = cleanName(name);
      if (name.empty()) return "Enter a name";
      p->name = name;
    }
    const cJSON* en = cJSON_GetObjectItem(body, "enabled");
    if (cJSON_IsBool(en)) p->enabled = cJSON_IsTrue(en);
    message = "Person updated.";
  } else if (cmd == "person_delete") {
    int id = 0;
    if (!num("id", id)) return "Missing person";
    const uint16_t pid = static_cast<uint16_t>(id);
    if (!m->person(pid)) return "Unknown person";
    m->creds.erase(std::remove_if(m->creds.begin(), m->creds.end(),
                                  [pid](const Impl::Cred& c) { return c.personId == pid; }),
                   m->creds.end());
    m->persons.erase(std::remove_if(m->persons.begin(), m->persons.end(),
                                    [pid](const Impl::Person& p) { return p.id == pid; }),
                     m->persons.end());
    message = "Person and their credentials deleted.";
  } else if (cmd == "authorize") {
    int idx = -1;
    if (!num("pending", idx) || idx < 0 || idx >= static_cast<int>(m->pending.size())) return "Unknown pending entry";
    const Impl::Pending pend = m->pending[idx];
    // Person: an existing one, or a new one.
    uint16_t personId = 0;
    int pidNum = 0;
    std::string newPerson;
    if (num("personId", pidNum) && pidNum > 0) {
      if (!m->person(static_cast<uint16_t>(pidNum))) return "Unknown person";
      personId = static_cast<uint16_t>(pidNum);
    } else if (text("newPerson", newPerson) && !(newPerson = cleanName(newPerson)).empty()) {
      if (m->persons.size() >= kMaxPersons) return "The directory is full (persons)";
    } else {
      return "Choose a person";
    }
    std::string scope = "device";
    text("scope", scope);
    const bool wholeAccount = pend.kind == Kind::HomeKeyDevice && scope == "account";
    const size_t needed = wholeAccount ? 2 : 1;
    if (m->creds.size() + needed > kMaxCredentials) return "The directory is full (credentials)";
    if (pend.kind == Kind::HomeKeyDevice && m->device(pend.issuer, pend.ident)) return "Already in the directory";
    if (pend.kind == Kind::Tag && m->tag(pend.ident)) return "Already in the directory";
    if (wholeAccount && m->account(pend.issuer)) return "This Apple account is already in the directory";
    std::string label;
    text("label", label);
    label = cleanName(label);
    if (label.empty()) label = pend.kind == Kind::Tag ? "Tag" : "Device";

    if (personId == 0) {
      Impl::Person p;
      p.id = m->newId();
      p.name = newPerson;
      m->persons.push_back(p);
      personId = p.id;
    }
    if (wholeAccount) {
      Impl::Cred acc;
      acc.id = m->newId();
      acc.kind = Kind::HomeKeyAccount;
      acc.personId = personId;
      acc.ident = pend.issuer;
      acc.label = "Apple account";
      m->creds.push_back(acc);
    }
    Impl::Cred c;
    c.id = m->newId();
    c.kind = pend.kind;
    c.personId = personId;
    c.ident = pend.ident;
    c.issuer = pend.issuer;
    c.label = label;
    m->creds.push_back(c);
    // Drop the pending entries this authorization now covers.
    m->pending.erase(std::remove_if(m->pending.begin(), m->pending.end(),
                                    [&](const Impl::Pending& p) {
                                      if (p.kind == pend.kind && p.ident == pend.ident && p.issuer == pend.issuer) return true;
                                      return wholeAccount && p.kind == Kind::HomeKeyDevice && p.issuer == pend.issuer;
                                    }),
                     m->pending.end());
    message = wholeAccount ? "Apple account authorized: all its devices open." : "Authorized.";
  } else if (cmd == "cred_update") {
    int id = 0;
    if (!num("id", id)) return "Missing credential";
    Impl::Cred* c = m->cred(static_cast<uint16_t>(id));
    if (!c) return "Unknown credential";
    std::string label;
    if (text("label", label)) {
      label = cleanName(label);
      if (label.empty()) return "Enter a label";
      c->label = label;
    }
    int pid = 0;
    if (num("personId", pid) && pid > 0 && pid != c->personId) {
      if (!m->person(static_cast<uint16_t>(pid))) return "Unknown person";
      if (c->kind == Kind::HomeKeyDevice || c->kind == Kind::HomeKeyAccount)
        return "A Home Key belongs to an Apple account and cannot be transferred";
      c->personId = static_cast<uint16_t>(pid);
    }
    std::string state;
    if (text("state", state)) {
      if (c->state == State::Revoked) return "A revoked credential cannot be turned back on; delete it and authorize it again";
      if (state == "active") c->state = State::Active;
      else if (state == "disabled") c->state = State::Disabled;
      else return "Unknown state";
    }
    message = "Updated.";
  } else if (cmd == "cred_revoke") {
    int id = 0;
    if (!num("id", id)) return "Missing credential";
    Impl::Cred* c = m->cred(static_cast<uint16_t>(id));
    if (!c) return "Unknown credential";
    c->state = State::Revoked;
    message = "Revoked: it is refused from now on.";
  } else if (cmd == "cred_delete") {
    int id = 0;
    if (!num("id", id)) return "Missing credential";
    Impl::Cred* c = m->cred(static_cast<uint16_t>(id));
    if (!c) return "Unknown credential";
    const uint16_t cid = c->id;
    const bool isAccount = c->kind == Kind::HomeKeyAccount;
    const std::vector<uint8_t> issuer = c->ident;
    m->creds.erase(std::remove_if(m->creds.begin(), m->creds.end(),
                                  [&](const Impl::Cred& x) {
                                    if (x.id == cid) return true;
                                    // Devices learned through an account go with it.
                                    return isAccount && x.kind == Kind::HomeKeyDevice && x.issuer == issuer;
                                  }),
                   m->creds.end());
    message = "Deleted from the directory.";
  } else if (cmd == "pending_dismiss") {
    int idx = -1;
    if (!num("pending", idx) || idx < 0 || idx >= static_cast<int>(m->pending.size())) return "Unknown pending entry";
    m->pending.erase(m->pending.begin() + idx);
    message = "Removed from the list.";
    return ""; // pending entries are not stored
  } else if (cmd == "import_accounts") {
    const int added = m->importAccounts();
    message = added ? std::to_string(added) + " Home Key account(s) added as provisional persons."
                    : "No new Home Key account to add.";
  } else {
    return "Unknown command";
  }
  if (!m->save()) return "Could not store the directory";
  return "";
}
