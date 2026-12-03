#include "klina/credentials/MacKeychainCredentialStore.h"

#include <CoreFoundation/CoreFoundation.h>
#include <Security/Security.h>

#include <string>

#include "klina/common/Uuid.h"

namespace klina::credentials
{

namespace
{

std::string StatusText(OSStatus status)
{
    return std::string("keychain operation failed (status ")
        + std::to_string(static_cast<long>(status)) + ")";
}

CFStringRef CreateString(const std::string& text)
{
    return CFStringCreateWithBytes(
        kCFAllocatorDefault, reinterpret_cast<const UInt8*>(text.data()),
        static_cast<CFIndex>(text.size()), kCFStringEncodingUTF8, false);
}

CFMutableDictionaryRef CreateQuery(const std::string& account)
{
    CFMutableDictionaryRef query = CFDictionaryCreateMutable(
        kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks,
        &kCFTypeDictionaryValueCallBacks);
    if (query == nullptr)
    {
        return nullptr;
    }
    CFStringRef service = CreateString(MacKeychainCredentialStore::kService);
    CFStringRef account_ref = CreateString(account);
    CFDictionaryAddValue(query, kSecClass, kSecClassGenericPassword);
    CFDictionaryAddValue(query, kSecAttrService, service);
    CFDictionaryAddValue(query, kSecAttrAccount, account_ref);
    CFRelease(service);
    CFRelease(account_ref);
    return query;
}

common::Error KeychainError(OSStatus status)
{
    return common::MakeError(common::ErrorCode::Unavailable,
                             StatusText(status));
}

} // namespace

common::Result<security::CredentialRef> MacKeychainCredentialStore::Store(
    std::string_view secret)
{
    if (secret.empty())
    {
        return common::Result<security::CredentialRef>::Err(
            common::MakeError(common::ErrorCode::InvalidArgument,
                              "credential secret is empty"));
    }
    const std::string account =
        "klina-" + common::Uuid::Generate().ToString();
    CFMutableDictionaryRef item = CreateQuery(account);
    if (item == nullptr)
    {
        return common::Result<security::CredentialRef>::Err(
            common::MakeError(common::ErrorCode::Internal,
                              "could not allocate keychain item"));
    }
    CFDataRef data = CFDataCreate(
        kCFAllocatorDefault, reinterpret_cast<const UInt8*>(secret.data()),
        static_cast<CFIndex>(secret.size()));
    if (data == nullptr)
    {
        CFRelease(item);
        return common::Result<security::CredentialRef>::Err(
            common::MakeError(common::ErrorCode::Internal,
                              "could not allocate keychain secret"));
    }
    CFDictionaryAddValue(item, kSecValueData, data);
    CFDictionaryAddValue(item, kSecAttrAccessible,
                         kSecAttrAccessibleWhenUnlockedThisDeviceOnly);
    const OSStatus status = SecItemAdd(item, nullptr);
    CFRelease(data);
    CFRelease(item);
    if (status != errSecSuccess)
    {
        return common::Result<security::CredentialRef>::Err(
            KeychainError(status));
    }
    return common::Result<security::CredentialRef>::Ok(
        security::CredentialRef{account});
}

common::Result<std::string> MacKeychainCredentialStore::Resolve(
    const security::CredentialRef& credential)
{
    if (!credential.IsValid())
    {
        return common::Result<std::string>::Err(
            common::MakeError(common::ErrorCode::InvalidArgument,
                              "credential reference is empty"));
    }
    CFMutableDictionaryRef query = CreateQuery(credential.id);
    if (query == nullptr)
    {
        return common::Result<std::string>::Err(
            common::MakeError(common::ErrorCode::Internal,
                              "could not allocate keychain query"));
    }
    CFDictionaryAddValue(query, kSecReturnData, kCFBooleanTrue);
    CFDictionaryAddValue(query, kSecMatchLimit, kSecMatchLimitOne);
    CFTypeRef result = nullptr;
    const OSStatus status = SecItemCopyMatching(query, &result);
    CFRelease(query);
    if (status == errSecItemNotFound)
    {
        return common::Result<std::string>::Err(
            common::MakeError(common::ErrorCode::NotFound,
                              "credential reference is not stored"));
    }
    if (status != errSecSuccess || result == nullptr
        || CFGetTypeID(result) != CFDataGetTypeID())
    {
        if (result != nullptr)
        {
            CFRelease(result);
        }
        return common::Result<std::string>::Err(KeychainError(status));
    }
    CFDataRef data = static_cast<CFDataRef>(result);
    std::string secret(
        reinterpret_cast<const char*>(CFDataGetBytePtr(data)),
        static_cast<std::size_t>(CFDataGetLength(data)));
    CFRelease(result);
    return common::Result<std::string>::Ok(std::move(secret));
}

common::Result<void> MacKeychainCredentialStore::Erase(
    const security::CredentialRef& credential)
{
    if (!credential.IsValid())
    {
        return common::Result<void>::Ok();
    }
    CFMutableDictionaryRef query = CreateQuery(credential.id);
    if (query == nullptr)
    {
        return common::Result<void>::Err(
            common::MakeError(common::ErrorCode::Internal,
                              "could not allocate keychain query"));
    }
    const OSStatus status = SecItemDelete(query);
    CFRelease(query);
    if (status == errSecSuccess || status == errSecItemNotFound)
    {
        return common::Result<void>::Ok();
    }
    return common::Result<void>::Err(KeychainError(status));
}

bool MacKeychainCredentialStore::IsAvailable() const
{
    // A probe lookup is enough: not-found means the keychain is reachable and
    // the item is simply absent. A locked or unavailable keychain fails.
    CFMutableDictionaryRef query = CreateQuery("klina-probe");
    if (query == nullptr)
    {
        return false;
    }
    CFDictionaryAddValue(query, kSecMatchLimit, kSecMatchLimitOne);
    const OSStatus status = SecItemCopyMatching(query, nullptr);
    CFRelease(query);
    return status == errSecSuccess || status == errSecItemNotFound;
}

} // namespace klina::credentials
