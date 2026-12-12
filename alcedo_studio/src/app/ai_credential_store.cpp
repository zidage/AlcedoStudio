//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "app/ai_credential_store.hpp"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#include <wincred.h>
#include <wincrypt.h>
#elif defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#include <Security/Security.h>
#endif

namespace alcedo {

namespace {

#if defined(_WIN32)
// All Alcedo AI credentials live under this prefix so they are easy to audit
// and do not collide with other applications in the OS store. The full target
// name is `AlcedoStudio/AiCredential/<slot>`.
constexpr const char* kTargetPrefix = "AlcedoStudio/AiCredential/";
constexpr const char* kFilePrefix   = "ALCEDO_DPAPI_FILE_CREDENTIAL_V1:";
constexpr const char* kSplitPrefix  = "ALCEDO_SPLIT_CREDENTIAL_V1:";
constexpr size_t      kWinCredInlineBytes = 2000;

auto TargetName(const std::string& slot) -> std::string {
  return std::string(kTargetPrefix) + slot;
}

auto FileManifest(const std::string& slot) -> std::string {
  return std::string(kFilePrefix) + slot + ".bin";
}

auto ParseFileManifest(const std::string& value, std::string* filename) -> bool {
  if (!value.starts_with(kFilePrefix)) {
    return false;
  }
  const std::string name = value.substr(std::char_traits<char>::length(kFilePrefix));
  if (name.empty() || name.find('/') != std::string::npos || name.find('\\') != std::string::npos ||
      name.find("..") != std::string::npos) {
    return false;
  }
  if (filename) *filename = name;
  return true;
}

auto ChunkSlot(const std::string& slot, size_t index) -> std::string {
  return slot + "_chunk_" + std::to_string(index);
}
#endif  // _WIN32

// Validate the slot is a safe label ([a-z0-9_]+) before it reaches the OS
// store, so a malformed slot can never inject a path separator into the target
// name. This mirrors the Rust provider_config `credential_slot` rule.
auto IsValidSlot(const std::string& slot) -> bool {
  if (slot.empty()) {
    return false;
  }
  return std::all_of(slot.begin(), slot.end(), [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
  });
}

}  // namespace

// ---------------- In-memory store ----------------

auto InMemoryAiCredentialStore::SaveCredential(const std::string& slot,
                                               const std::string& secret, std::string* error)
    -> bool {
  if (!IsValidSlot(slot)) {
    if (error) *error = "invalid credential slot";
    return false;
  }
  entries_[slot] = secret;
  return true;
}

auto InMemoryAiCredentialStore::LoadCredential(const std::string& slot, std::string* secret,
                                               std::string* error) -> bool {
  auto it = entries_.find(slot);
  if (it == entries_.end()) {
    if (error) *error = "no credential stored for slot";
    return false;
  }
  if (secret) *secret = it->second;
  return true;
}

auto InMemoryAiCredentialStore::DeleteCredential(const std::string& slot, std::string* /*error*/)
    -> bool {
  entries_.erase(slot);
  return true;
}

auto InMemoryAiCredentialStore::HasCredential(const std::string& slot) -> bool {
  return entries_.find(slot) != entries_.end();
}

// ---------------- Windows wincred store ----------------

#if defined(_WIN32)

// Converts a UTF-8 string to a wide string for wincred target/user names.
auto ToWide(const std::string& utf8) -> std::wstring {
  if (utf8.empty()) {
    return std::wstring();
  }
  int len = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(),
                                static_cast<int>(utf8.size()), nullptr, 0);
  std::wstring out(static_cast<size_t>(len), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), static_cast<int>(utf8.size()), out.data(), len);
  return out;
}

auto FromWide(const wchar_t* wide, int wide_len) -> std::string {
  if (wide == nullptr || wide_len <= 0) {
    return std::string();
  }
  int len = WideCharToMultiByte(CP_UTF8, 0, wide, wide_len, nullptr, 0, nullptr, nullptr);
  std::string out(static_cast<size_t>(len), '\0');
  WideCharToMultiByte(CP_UTF8, 0, wide, wide_len, out.data(), len, nullptr, nullptr);
  return out;
}

auto WriteWinCredentialBlob(const std::string& slot, const std::string& secret, std::string* error)
    -> bool {
  if (!IsValidSlot(slot)) {
    if (error) *error = "invalid credential slot";
    return false;
  }
  const std::wstring target = ToWide(TargetName(slot));
  const std::wstring user   = ToWide(slot);

  CREDENTIALW cred{};
  cred.Type     = CRED_TYPE_GENERIC;
  cred.TargetName = const_cast<LPWSTR>(target.c_str());
  cred.UserName   = const_cast<LPWSTR>(user.c_str());
  cred.Persist    = CRED_PERSIST_LOCAL_MACHINE;
  // Store the UTF-8 secret as raw bytes (CredentialBlob is a binary blob; the
  // size is in BYTES, not characters).
  cred.CredentialBlobSize = static_cast<DWORD>(secret.size());
  cred.CredentialBlob = reinterpret_cast<LPBYTE>(const_cast<char*>(secret.data()));

  if (!CredWriteW(&cred, 0)) {
    if (error) *error = "CredWriteW failed (code " + std::to_string(GetLastError()) + ")";
    return false;
  }
  return true;
}

auto ReadWinCredentialBlob(const std::string& slot, std::string* secret, std::string* error)
    -> bool {
  if (!IsValidSlot(slot)) {
    if (error) *error = "invalid credential slot";
    return false;
  }
  const std::wstring target = ToWide(TargetName(slot));
  PCREDENTIALW raw = nullptr;
  if (!CredReadW(target.c_str(), CRED_TYPE_GENERIC, 0, &raw)) {
    DWORD code = GetLastError();
    if (code == ERROR_NOT_FOUND) {
      if (error) *error = "no credential stored for slot";
    } else if (error) {
      *error = "CredReadW failed (code " + std::to_string(code) + ")";
    }
    return false;
  }
  bool ok = false;
  if (raw != nullptr) {
    if (secret != nullptr && raw->CredentialBlob != nullptr && raw->CredentialBlobSize > 0) {
      secret->assign(reinterpret_cast<const char*>(raw->CredentialBlob),
                     raw->CredentialBlobSize);
      ok = true;
    } else if (secret != nullptr) {
      // An entry exists but holds an empty blob — treat as present-but-empty.
      secret->clear();
      ok = true;
    }
    CredFree(raw);
  }
  if (!ok && error) {
    *error = "credential entry was malformed";
  }
  return ok;
}

auto DeleteWinCredentialBlob(const std::string& slot, std::string* error) -> bool {
  if (!IsValidSlot(slot)) {
    if (error) *error = "invalid credential slot";
    return false;
  }
  const std::wstring target = ToWide(TargetName(slot));
  // CredDeleteW returns ERROR_NOT_FOUND when the entry does not exist; treat
  // that as success (idempotent delete).
  if (!CredDeleteW(target.c_str(), CRED_TYPE_GENERIC, 0)) {
    DWORD code = GetLastError();
    if (code != ERROR_NOT_FOUND) {
      if (error) *error = "CredDeleteW failed (code " + std::to_string(code) + ")";
      return false;
    }
  }
  return true;
}

auto LocalAppDataDir() -> std::string {
  char*  value = nullptr;
  size_t len   = 0;
  if (_dupenv_s(&value, &len, "LOCALAPPDATA") != 0 || value == nullptr) {
    return {};
  }
  std::string out = value;
  std::free(value);
  return out;
}

auto CredentialFileRoot() -> std::filesystem::path {
  const std::string local_app_data = LocalAppDataDir();
  if (!local_app_data.empty()) {
    return std::filesystem::path(local_app_data) / "AlcedoStudio" / "AiCredentialStore";
  }
  return std::filesystem::temp_directory_path() / "AlcedoStudio" / "AiCredentialStore";
}

auto CredentialFilePath(const std::string& filename) -> std::filesystem::path {
  return CredentialFileRoot() / filename;
}

auto ProtectSecret(const std::string& secret, std::vector<unsigned char>* encrypted,
                   std::string* error) -> bool {
  DATA_BLOB input{};
  input.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(secret.data()));
  input.cbData = static_cast<DWORD>(secret.size());

  DATA_BLOB output{};
  if (!CryptProtectData(&input, L"Alcedo Studio AI credential", nullptr, nullptr, nullptr,
                        CRYPTPROTECT_UI_FORBIDDEN, &output)) {
    if (error) *error = "CryptProtectData failed (code " + std::to_string(GetLastError()) + ")";
    return false;
  }
  encrypted->assign(output.pbData, output.pbData + output.cbData);
  LocalFree(output.pbData);
  return true;
}

auto UnprotectSecret(const std::vector<unsigned char>& encrypted, std::string* secret,
                     std::string* error) -> bool {
  DATA_BLOB input{};
  input.pbData = const_cast<BYTE*>(encrypted.data());
  input.cbData = static_cast<DWORD>(encrypted.size());

  DATA_BLOB output{};
  if (!CryptUnprotectData(&input, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN,
                          &output)) {
    if (error) *error = "CryptUnprotectData failed (code " + std::to_string(GetLastError()) + ")";
    return false;
  }
  if (secret) {
    secret->assign(reinterpret_cast<const char*>(output.pbData), output.cbData);
  }
  LocalFree(output.pbData);
  return true;
}

auto WriteEncryptedCredentialFile(const std::string& filename, const std::string& secret,
                                  std::string* error) -> bool {
  std::vector<unsigned char> encrypted;
  if (!ProtectSecret(secret, &encrypted, error)) {
    return false;
  }

  const auto path = CredentialFilePath(filename);
  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(), ec);
  if (ec) {
    if (error) *error = "could not create credential directory: " + ec.message();
    return false;
  }

  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) {
    if (error) *error = "could not open credential file for writing";
    return false;
  }
  out.write(reinterpret_cast<const char*>(encrypted.data()),
            static_cast<std::streamsize>(encrypted.size()));
  if (!out) {
    if (error) *error = "could not write credential file";
    return false;
  }
  return true;
}

auto ReadEncryptedCredentialFile(const std::string& filename, std::string* secret,
                                 std::string* error) -> bool {
  const auto path = CredentialFilePath(filename);
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    if (error) *error = "credential file is missing";
    return false;
  }
  std::vector<unsigned char> encrypted((std::istreambuf_iterator<char>(in)),
                                       std::istreambuf_iterator<char>());
  if (encrypted.empty()) {
    if (error) *error = "credential file is empty";
    return false;
  }
  return UnprotectSecret(encrypted, secret, error);
}

auto DeleteCredentialFile(const std::string& filename, std::string* error) -> bool {
  std::error_code ec;
  std::filesystem::remove(CredentialFilePath(filename), ec);
  if (ec) {
    if (error) *error = "could not delete credential file: " + ec.message();
    return false;
  }
  return true;
}

auto ParseSplitManifest(const std::string& value, size_t* count, size_t* total_bytes) -> bool {
  if (!value.starts_with(kSplitPrefix)) {
    return false;
  }
  const std::string rest = value.substr(std::char_traits<char>::length(kSplitPrefix));
  const size_t      sep  = rest.find(':');
  if (sep == std::string::npos || sep == 0 || sep + 1 >= rest.size()) {
    return false;
  }
  const std::string count_text = rest.substr(0, sep);
  const std::string total_text = rest.substr(sep + 1);
  char*       count_end = nullptr;
  char*       total_end = nullptr;
  const auto  parsed_count = std::strtoull(count_text.c_str(), &count_end, 10);
  const auto  parsed_total = std::strtoull(total_text.c_str(), &total_end, 10);
  const bool count_ok = count_end != nullptr && *count_end == '\0' && parsed_count > 0;
  const bool total_ok = total_end != nullptr && *total_end == '\0';
  if (!count_ok || !total_ok) {
    return false;
  }
  if (count) *count = static_cast<size_t>(parsed_count);
  if (total_bytes) *total_bytes = static_cast<size_t>(parsed_total);
  return true;
}

auto DeleteWinCredentialChunks(const std::string& slot, size_t count, std::string* error) -> bool {
  for (size_t i = 0; i < count; ++i) {
    if (!DeleteWinCredentialBlob(ChunkSlot(slot, i), error)) {
      return false;
    }
  }
  return true;
}

auto WinCredAiCredentialStore::SaveCredential(const std::string& slot, const std::string& secret,
                                              std::string* error) -> bool {
  if (!IsValidSlot(slot)) {
    if (error) *error = "invalid credential slot";
    return false;
  }

  // WinCred generic credentials have a small blob limit. Keep small secrets in
  // WinCred; store large token bundles as a DPAPI-encrypted local secret and put
  // only a tiny manifest in WinCred.
  if (secret.size() <= kWinCredInlineBytes) {
    std::string ignored;
    DeleteCredential(slot, &ignored);
    return WriteWinCredentialBlob(slot, secret, error);
  }

  std::string ignored;
  DeleteCredential(slot, &ignored);
  const std::string filename = slot + ".bin";
  if (!WriteEncryptedCredentialFile(filename, secret, error)) {
    return false;
  }
  if (!WriteWinCredentialBlob(slot, FileManifest(slot), error)) {
    DeleteCredentialFile(filename, &ignored);
    return false;
  }
  return true;
}

auto WinCredAiCredentialStore::LoadCredential(const std::string& slot, std::string* secret,
                                              std::string* error) -> bool {
  std::string main;
  if (!ReadWinCredentialBlob(slot, &main, error)) {
    return false;
  }
  size_t count       = 0;
  size_t total_bytes = 0;
  if (!ParseSplitManifest(main, &count, &total_bytes)) {
    std::string filename;
    if (ParseFileManifest(main, &filename)) {
      return ReadEncryptedCredentialFile(filename, secret, error);
    }
    if (secret) *secret = std::move(main);
    return true;
  }

  std::string joined;
  joined.reserve(total_bytes);
  for (size_t i = 0; i < count; ++i) {
    std::string chunk;
    if (!ReadWinCredentialBlob(ChunkSlot(slot, i), &chunk, error)) {
      if (error && error->empty()) *error = "credential chunk is missing";
      return false;
    }
    joined += chunk;
  }
  if (joined.size() != total_bytes) {
    if (error) *error = "credential chunks were malformed";
    return false;
  }
  if (secret) *secret = std::move(joined);
  return true;
}

auto WinCredAiCredentialStore::DeleteCredential(const std::string& slot, std::string* error)
    -> bool {
  if (!IsValidSlot(slot)) {
    if (error) *error = "invalid credential slot";
    return false;
  }

  std::string main;
  std::string read_error;
  if (ReadWinCredentialBlob(slot, &main, &read_error)) {
    size_t count       = 0;
    size_t total_bytes = 0;
    std::string filename;
    if (ParseFileManifest(main, &filename) && !DeleteCredentialFile(filename, error)) {
      return false;
    }
    if (ParseSplitManifest(main, &count, &total_bytes) &&
        !DeleteWinCredentialChunks(slot, count, error)) {
      return false;
    }
  }
  return DeleteWinCredentialBlob(slot, error);
}

auto WinCredAiCredentialStore::HasCredential(const std::string& slot) -> bool {
  if (!IsValidSlot(slot)) {
    return false;
  }
  const std::wstring target = ToWide(TargetName(slot));
  PCREDENTIALW raw = nullptr;
  if (!CredReadW(target.c_str(), CRED_TYPE_GENERIC, 0, &raw)) {
    return false;
  }
  CredFree(raw);
  return true;
}

#endif  // _WIN32

// ---------------- macOS Keychain Services store ----------------

#if defined(__APPLE__)

namespace {

// All Alcedo AI credentials on macOS live under this service label so they are
// easy to audit and do not collide with other applications in the keychain. The
// item is keyed by (service = kMacService, account = <slot>), matching the
// Windows `AlcedoStudio/AiCredential/<slot>` target naming.
constexpr const char* kMacService = "AlcedoStudio.AiCredential";

// RAII wrapper for a retained CoreFoundation object. `CFRef` is the CF type
// (e.g. CFStringRef); the deleter calls CFRelease on destruction. Uses the
// `using pointer = CFRef;` idiom so unique_ptr stores the CF ref directly.
template <typename CFRef>
struct CfDeleter {
  using pointer = CFRef;
  auto operator()(pointer p) const noexcept -> void {
    if (p) {
      CFRelease(p);
    }
  }
};
template <typename CFRef>
using CfPtr = std::unique_ptr<void, CfDeleter<CFRef>>;

auto MakeCfString(const std::string& utf8) -> CfPtr<CFStringRef> {
  // slot is validated to [a-z0-9_]+ (pure ASCII) and kMacService is a literal,
  // so UTF-8 conversion cannot fail here.
  return CfPtr<CFStringRef>(
      CFStringCreateWithCString(kCFAllocatorDefault, utf8.c_str(), kCFStringEncodingUTF8));
}

// Copies the bytes into a new CFData. Secrets are small (API keys), so copying
// is preferred over a no-copy binding that would couple the CFData lifetime to
// the caller's std::string. Handles empty secrets (length 0) correctly.
auto MakeCfData(const std::string& bytes) -> CfPtr<CFDataRef> {
  return CfPtr<CFDataRef>(CFDataCreate(kCFAllocatorDefault,
                                       reinterpret_cast<const UInt8*>(bytes.data()),
                                       static_cast<CFIndex>(bytes.size())));
}

auto MakeMutableDict() -> CfPtr<CFMutableDictionaryRef> {
  return CfPtr<CFMutableDictionaryRef>(CFDictionaryCreateMutable(
      kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks));
}

// Update the kSecValueData of the (service, account) generic-password item.
// Returns errSecItemNotFound when no item exists yet (caller falls through to
// SecItemAdd), errSecSuccess on update, or another OSStatus on failure.
auto UpdateItemData(CFStringRef service, CFStringRef account, CFDataRef data, bool use_dp)
    -> OSStatus {
  auto query = MakeMutableDict();
  CFDictionaryAddValue(query.get(), kSecClass, kSecClassGenericPassword);
  CFDictionaryAddValue(query.get(), kSecAttrService, service);
  CFDictionaryAddValue(query.get(), kSecAttrAccount, account);
  if (use_dp) {
    CFDictionaryAddValue(query.get(), kSecUseDataProtectionKeychain, kCFBooleanTrue);
  }
  auto update = MakeMutableDict();
  CFDictionaryAddValue(update.get(), kSecValueData, data);
  return SecItemUpdate(query.get(), update.get());
}

}  // namespace

MacKeychainAiCredentialStore::MacKeychainAiCredentialStore() {
  // Probe whether the Data Protection keychain accepts writes here. On
  // unsigned/dev builds without a keychain-access-groups entitlement, DP writes
  // fail with errSecMissingEntitlement (-34018); a mere *search* returns
  // errSecItemNotFound instead, so only a real write can detect the problem. We
  // add a throwaway item under a dedicated probe service (so it can never
  // collide with real credentials) and delete it immediately on success. On
  // -34018 (or any other failure) we fall back to the legacy file-based login
  // keychain, which needs no entitlement. Resolved once at construction
  // (single-threaded) so later reads of the flag are race-free.
  constexpr const char* kProbeService = "AlcedoStudio.DpProbe";
  CfPtr<CFStringRef>    service       = MakeCfString(kProbeService);
  CfPtr<CFStringRef>    account       = MakeCfString("probe");
  CfPtr<CFDataRef>      data          = MakeCfData(std::string{});

  auto                  add           = MakeMutableDict();
  CFDictionaryAddValue(add.get(), kSecClass, kSecClassGenericPassword);
  CFDictionaryAddValue(add.get(), kSecAttrService, service.get());
  CFDictionaryAddValue(add.get(), kSecAttrAccount, account.get());
  CFDictionaryAddValue(add.get(), kSecValueData, data.get());
  CFDictionaryAddValue(add.get(), kSecUseDataProtectionKeychain, kCFBooleanTrue);
  CFDictionaryAddValue(add.get(), kSecAttrAccessible, kSecAttrAccessibleAfterFirstUnlock);

  OSStatus status               = SecItemAdd(add.get(), nullptr);
  use_data_protection_keychain_ = (status == errSecSuccess || status == errSecDuplicateItem);
  if (use_data_protection_keychain_) {
    // DP is usable. Remove the probe item — this cleans up both the item just
    // added and any leftover from a prior probe that crashed before deleting.
    auto del = MakeMutableDict();
    CFDictionaryAddValue(del.get(), kSecClass, kSecClassGenericPassword);
    CFDictionaryAddValue(del.get(), kSecAttrService, service.get());
    CFDictionaryAddValue(del.get(), kSecAttrAccount, account.get());
    CFDictionaryAddValue(del.get(), kSecUseDataProtectionKeychain, kCFBooleanTrue);
    SecItemDelete(del.get());
  }
}

auto MacKeychainAiCredentialStore::SaveCredential(const std::string& slot,
                                                  const std::string& secret, std::string* error)
    -> bool {
  if (!IsValidSlot(slot)) {
    if (error) *error = "invalid credential slot";
    return false;
  }
  const bool         use_dp  = use_data_protection_keychain_;
  CfPtr<CFStringRef> service = MakeCfString(kMacService);
  CfPtr<CFStringRef> account = MakeCfString(slot);
  CfPtr<CFDataRef>   data    = MakeCfData(secret);

  // Upsert: update an existing item's data, or add a new one if none exists.
  OSStatus           status  = UpdateItemData(service.get(), account.get(), data.get(), use_dp);
  if (status == errSecSuccess) {
    return true;
  }
  if (status != errSecItemNotFound) {
    if (error)
      *error = "SecItemUpdate failed (code " + std::to_string(static_cast<int>(status)) + ")";
    return false;
  }

  auto add = MakeMutableDict();
  CFDictionaryAddValue(add.get(), kSecClass, kSecClassGenericPassword);
  CFDictionaryAddValue(add.get(), kSecAttrService, service.get());
  CFDictionaryAddValue(add.get(), kSecAttrAccount, account.get());
  CFDictionaryAddValue(add.get(), kSecValueData, data.get());
  if (use_dp) {
    CFDictionaryAddValue(add.get(), kSecUseDataProtectionKeychain, kCFBooleanTrue);
    // AfterFirstUnlock: accessible from first login until reboot, so reads do
    // not require the session to be re-unlocked. No kSecAttrAccessControl, so
    // no biometric/passcode prompt per access.
    CFDictionaryAddValue(add.get(), kSecAttrAccessible, kSecAttrAccessibleAfterFirstUnlock);
  }

  status = SecItemAdd(add.get(), nullptr);
  if (status == errSecDuplicateItem) {
    // Race: item appeared between the update and the add. Retry the update.
    status = UpdateItemData(service.get(), account.get(), data.get(), use_dp);
  }
  if (status != errSecSuccess) {
    if (error) *error = "SecItemAdd failed (code " + std::to_string(static_cast<int>(status)) + ")";
    return false;
  }
  return true;
}

auto MacKeychainAiCredentialStore::LoadCredential(const std::string& slot, std::string* secret,
                                                  std::string* error) -> bool {
  if (!IsValidSlot(slot)) {
    if (error) *error = "invalid credential slot";
    return false;
  }
  CfPtr<CFStringRef> service = MakeCfString(kMacService);
  CfPtr<CFStringRef> account = MakeCfString(slot);
  auto               query   = MakeMutableDict();
  CFDictionaryAddValue(query.get(), kSecClass, kSecClassGenericPassword);
  CFDictionaryAddValue(query.get(), kSecAttrService, service.get());
  CFDictionaryAddValue(query.get(), kSecAttrAccount, account.get());
  CFDictionaryAddValue(query.get(), kSecReturnData, kCFBooleanTrue);
  CFDictionaryAddValue(query.get(), kSecMatchLimit, kSecMatchLimitOne);
  if (use_data_protection_keychain_) {
    CFDictionaryAddValue(query.get(), kSecUseDataProtectionKeychain, kCFBooleanTrue);
  }

  CFTypeRef out    = nullptr;
  OSStatus  status = SecItemCopyMatching(query.get(), &out);
  if (status == errSecItemNotFound) {
    if (error) *error = "no credential stored for slot";
    return false;
  }
  if (status != errSecSuccess) {
    if (error)
      *error = "SecItemCopyMatching failed (code " + std::to_string(static_cast<int>(status)) + ")";
    return false;
  }
  bool ok = false;
  if (out != nullptr) {
    if (CFGetTypeID(out) == CFDataGetTypeID()) {
      CFDataRef data = reinterpret_cast<CFDataRef>(out);
      if (secret != nullptr) {
        secret->assign(reinterpret_cast<const char*>(CFDataGetBytePtr(data)),
                       static_cast<size_t>(CFDataGetLength(data)));
      }
      ok = true;
    }
    CFRelease(out);
  }
  if (!ok && error) {
    *error = "credential entry was malformed";
  }
  return ok;
}

auto MacKeychainAiCredentialStore::DeleteCredential(const std::string& slot, std::string* error)
    -> bool {
  if (!IsValidSlot(slot)) {
    if (error) *error = "invalid credential slot";
    return false;
  }
  CfPtr<CFStringRef> service = MakeCfString(kMacService);
  CfPtr<CFStringRef> account = MakeCfString(slot);
  auto               query   = MakeMutableDict();
  CFDictionaryAddValue(query.get(), kSecClass, kSecClassGenericPassword);
  CFDictionaryAddValue(query.get(), kSecAttrService, service.get());
  CFDictionaryAddValue(query.get(), kSecAttrAccount, account.get());
  if (use_data_protection_keychain_) {
    CFDictionaryAddValue(query.get(), kSecUseDataProtectionKeychain, kCFBooleanTrue);
  }
  OSStatus status = SecItemDelete(query.get());
  // errSecItemNotFound means nothing to delete — treat as success (idempotent),
  // mirroring the Windows CredDeleteW behavior.
  if (status == errSecItemNotFound) {
    return true;
  }
  if (status != errSecSuccess) {
    if (error)
      *error = "SecItemDelete failed (code " + std::to_string(static_cast<int>(status)) + ")";
    return false;
  }
  return true;
}

auto MacKeychainAiCredentialStore::HasCredential(const std::string& slot) -> bool {
  if (!IsValidSlot(slot)) {
    return false;
  }
  CfPtr<CFStringRef> service = MakeCfString(kMacService);
  CfPtr<CFStringRef> account = MakeCfString(slot);
  auto               query   = MakeMutableDict();
  CFDictionaryAddValue(query.get(), kSecClass, kSecClassGenericPassword);
  CFDictionaryAddValue(query.get(), kSecAttrService, service.get());
  CFDictionaryAddValue(query.get(), kSecAttrAccount, account.get());
  // Return attributes (not the secret) for a lightweight existence check that
  // works with the Data Protection keychain (kSecReturnRef is unsupported for
  // generic-password items there).
  CFDictionaryAddValue(query.get(), kSecReturnAttributes, kCFBooleanTrue);
  CFDictionaryAddValue(query.get(), kSecMatchLimit, kSecMatchLimitOne);
  if (use_data_protection_keychain_) {
    CFDictionaryAddValue(query.get(), kSecUseDataProtectionKeychain, kCFBooleanTrue);
  }
  CFTypeRef out    = nullptr;
  OSStatus  status = SecItemCopyMatching(query.get(), &out);
  if (out != nullptr) {
    CFRelease(out);
  }
  return status == errSecSuccess;
}

#endif  // __APPLE__

auto MakeDefaultAiCredentialStore() -> std::shared_ptr<IAiCredentialStore> {
#if defined(_WIN32)
  return std::make_shared<WinCredAiCredentialStore>();
#elif defined(__APPLE__)
  return std::make_shared<MacKeychainAiCredentialStore>();
#else
  // Non-Windows, non-Apple (e.g. Linux): in-memory fallback. A native OS
  // credential store is not yet provided on these platforms.
  return std::make_shared<InMemoryAiCredentialStore>();
#endif
}

}  // namespace alcedo
