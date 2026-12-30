#include "CatalogSession.hpp"

#if defined(__APPLE__)
#include <Security/Security.h>
#endif

namespace t3k {

namespace {

#if defined(__APPLE__)
// The login keychain. Its access rules apply to the host, not to this plug-in,
// so a read can bring up a macOS dialog in each host.
class CatalogKeychain final : public CatalogStore {
public:
  bool readsSilently() const override { return false; }

  Read savedSignInHint() const override {
    // Ask only whether our item exists. Even a no-UI flag cannot make a
    // legacy keychain password read safe in an arbitrary DAW on launch.
    using String = std::unique_ptr<const void, decltype(&CFRelease)>;
    String service(CFStringCreateWithCString(nullptr, service_, kCFStringEncodingUTF8), &CFRelease);
    String account(CFStringCreateWithCString(nullptr, account_, kCFStringEncodingUTF8), &CFRelease);
    if (!service || !account) return Read::unavailable;
    const void* keys[] = {kSecClass, kSecAttrService, kSecAttrAccount, kSecUseAuthenticationUI};
    const void* values[] = {kSecClassGenericPassword, service.get(), account.get(), kSecUseAuthenticationUIFail};
    auto query = CFDictionaryCreate(nullptr, keys, values, 4,
                                    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    if (!query) return Read::unavailable;
    const auto status = SecItemCopyMatching(query, nullptr);
    CFRelease(query);
    if (status == errSecItemNotFound) return Read::empty;
    return status == errSecSuccess ? Read::found : Read::unavailable;
  }

  Read read(CatalogGrant& grant) override {
    UInt32 length = 0;
    void* data = nullptr;
    const auto result = SecKeychainFindGenericPassword(nullptr, sizeof(service_) - 1, service_,
        sizeof(account_) - 1, account_, &length, &data, nullptr);
    if (result == errSecItemNotFound) return Read::empty;
    if (result != errSecSuccess) return Read::unavailable;
    const auto freeData = [](void* p) { SecKeychainItemFreeContent(nullptr, p); };
    std::unique_ptr<void, decltype(freeData)> stored(data, freeData);
    if (!data || length > 8192) return Read::unavailable;
    grant.refresh.assign(static_cast<const char*>(data), length);
    return Read::found;
  }

  bool write(const CatalogGrant& grant) override {
    SecKeychainItemRef item = nullptr;
    const auto lookup = find(item);
    if (lookup == errSecSuccess) {
      const auto result = SecKeychainItemModifyAttributesAndData(
          item, nullptr, static_cast<UInt32>(grant.refresh.size()), grant.refresh.data());
      CFRelease(item);
      return result == errSecSuccess;
    }
    if (lookup != errSecItemNotFound) return false;
    return SecKeychainAddGenericPassword(nullptr, sizeof(service_) - 1, service_,
        sizeof(account_) - 1, account_, static_cast<UInt32>(grant.refresh.size()), grant.refresh.data(),
        nullptr) == errSecSuccess;
  }

  bool erase() override {
    SecKeychainItemRef item = nullptr;
    const auto lookup = find(item);
    if (lookup == errSecItemNotFound) return true;
    if (lookup != errSecSuccess) return false;
    const auto deletion = SecKeychainItemDelete(item);
    CFRelease(item);
    return deletion == errSecSuccess || deletion == errSecItemNotFound;
  }

  // Comparing would need a read.
  Write replace(std::string_view, const CatalogGrant*) override { return Write::failed; }

private:
  static OSStatus find(SecKeychainItemRef& item) {
    return SecKeychainFindGenericPassword(nullptr, sizeof(service_) - 1, service_,
        sizeof(account_) - 1, account_, nullptr, nullptr, &item);
  }

  static constexpr char service_[] = "com.generouscorp.tone3000.oauth";
  static constexpr char account_[] = "catalog";
};
#else
// Nothing outlives the process here.
class CatalogKeychain final : public CatalogStore {
public:
  bool readsSilently() const override { return false; }
  Read savedSignInHint() const override { return Read::empty; }
  Read read(CatalogGrant&) override { return Read::empty; }
  bool write(const CatalogGrant&) override { return true; }
  bool erase() override { return true; }
  Write replace(std::string_view, const CatalogGrant*) override { return Write::failed; }
};
#endif

} // namespace

std::shared_ptr<CatalogSession> catalogSession() {
  static const auto session = std::make_shared<CatalogSession>(
      std::make_shared<CatalogKeychain>(),
      [](std::string_view route, std::string form) {
        // Never cancelled: a reply cut short could lose a replaced token.
        pulp::runtime::BackgroundJobContext job({}, {});
        return catalogRequest(job, route, std::move(form));
      },
      T3K_CATALOG_CLIENT_ID);
  return session;
}

} // namespace t3k
