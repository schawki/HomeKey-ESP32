#pragma once
/**
 * @file DirectoryManager.hpp
 * @brief Credential directory: who may open, and with what.
 *
 * - Persons own credentials: a Home Key account (all devices of a person's
 *   Apple account), a single Home Key device, or an NFC tag (card, key fob,
 *   wristband). Fingerprints come later.
 * - Nothing opens unless it is explicitly authorized (setting
 *   "requireAuthorization", on by default). An unknown credential is refused
 *   and listed as "pending"; the administrator authorizes it from the web UI.
 * - Each opening is identified ("Saad iPhone"): the name goes to the Nuki
 *   activity log (name suffix) and to Home Assistant (event).
 * - Tag UIDs never leave the board through this module (they make cloning
 *   easier); Home Assistant only gets names and numbers.
 */
#include <cstdint>
#include <string>
#include <vector>

class MqttManager;
class NvsCredentialStore;
struct cJSON;

class DirectoryManager {
public:
  enum class Kind : uint8_t { HomeKeyAccount = 1, HomeKeyDevice = 2, Tag = 3 };
  enum class State : uint8_t { Active = 0, Disabled = 1, Revoked = 2 };

  /// Result of looking a credential up.
  struct Identity {
    bool known = false;       ///< found in the directory (any state)
    bool allowed = false;     ///< may open (directory only; lockout is checked separately)
    std::string verdict;      ///< "granted" | "denied" | "unknown"
    std::string person;       ///< empty when unknown
    std::string label;        ///< credential label, empty when unknown
    uint16_t credentialId = 0;
    std::string who() const;  ///< "Saad iPhone", shortened to fit the Nuki log
  };

  static DirectoryManager& instance();

  /// Loads the directory. On the very first start, existing Home Key accounts
  /// are imported as provisional persons so nothing stops working.
  void begin(MqttManager* mqtt, NvsCredentialStore& store);

  /// Looks up a credential without changing anything (used for lockout reports).
  Identity identifyHomeKey(const std::vector<uint8_t>& issuerId, const std::vector<uint8_t>& endpointId);
  Identity identifyTag(const std::vector<uint8_t>& uid);

  /// Decides an opening: records usage, lists unknown credentials as pending,
  /// publishes the access event and remembers who it was for the Nuki log.
  Identity checkHomeKey(const std::vector<uint8_t>& issuerId, const std::vector<uint8_t>& endpointId);
  Identity checkTag(const std::vector<uint8_t>& uid);

  /// A reader part refused an opening because of a lockout: kept in the
  /// recent openings list and in Home Assistant's "Last access".
  void noteLockoutRefusal(const char* method, const Identity& id);

  /// Name of the last authorized opening (within a few seconds), then forgotten.
  /// Used by the Nuki action for its log suffix.
  std::string takeRecentWho();

  /// Web UI: full directory as JSON (local only, includes identifiers).
  std::string toJson();
  /// Web UI command. Returns an error message, or "" on success (message set).
  std::string command(const cJSON* body, std::string& message);

  static constexpr size_t kMaxPersons = 16;
  static constexpr size_t kMaxCredentials = 48;
  static constexpr size_t kMaxPending = 8;
  static constexpr size_t kMaxRecent = 10;
  static constexpr size_t kNameMax = 23;   ///< bytes, person names and labels
  static constexpr size_t kNukiSuffixMax = 19;

private:
  DirectoryManager() = default;
  DirectoryManager(const DirectoryManager&) = delete;
  DirectoryManager& operator=(const DirectoryManager&) = delete;
  struct Impl;
  Impl* m = nullptr;
};
