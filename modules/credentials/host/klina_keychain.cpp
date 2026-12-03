// klina_keychain: put Home Assistant tokens into the macOS Keychain and print
// the opaque reference the daemon expects.
//
//   clina_keychain available
//   printf '%s' "$HA_TOKEN" | klina_keychain store      # prints the ref
//   klina_keychain erase <ref>
//
// The secret is read from stdin so it never lands in argv, shell history or a
// log. There is deliberately no command that prints a secret back.

#include <iostream>
#include <iterator>
#include <string>

#include "klina/credentials/FileCredentialStore.h"
#include "klina/credentials/MacKeychainCredentialStore.h"

namespace credentials = klina::credentials;
namespace security = klina::security;

namespace
{

void PrintUsage()
{
    std::cout
        << "klina_keychain - macOS Keychain helper for Klina credentials\n"
        << "\n"
        << "  klina_keychain available      exit 0 when the keychain is usable\n"
        << "  klina_keychain store         read a secret from stdin, print its ref\n"
        << "  klina_keychain store-file <dir>  write a 0600 file, print its path\n"
        << "  klina_keychain erase <ref>   remove a stored secret\n";
}

std::string ReadSecret()
{
    std::string secret((std::istreambuf_iterator<char>(std::cin)),
                       std::istreambuf_iterator<char>());
    while (!secret.empty()
           && (secret.back() == '\n' || secret.back() == '\r'))
    {
        secret.pop_back();
    }
    return secret;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc < 2)
    {
        PrintUsage();
        return 1;
    }
    credentials::MacKeychainCredentialStore store;
    const std::string command = argv[1];

    if (command == "available")
    {
        const bool available = store.IsAvailable();
        std::cout << (available ? "yes" : "no") << "\n";
        return available ? 0 : 1;
    }
    if (command == "store")
    {
        const std::string secret = ReadSecret();
        if (secret.empty())
        {
            std::cerr << "klina_keychain: no secret on stdin\n";
            return 1;
        }
        const auto stored = store.Store(secret);
        if (!stored.ok())
        {
            std::cerr << "klina_keychain: " << stored.GetError().message
                      << "\n";
            return 1;
        }
        std::cout << stored.Value().id << "\n";
        return 0;
    }
    if (command == "store-file")
    {
        if (argc < 3)
        {
            std::cerr << "klina_keychain: store-file needs a directory\n";
            return 1;
        }
        credentials::FileCredentialStore file_store(argv[2]);
        const std::string secret = ReadSecret();
        if (secret.empty())
        {
            std::cerr << "klina_keychain: no secret on stdin\n";
            return 1;
        }
        const auto stored = file_store.Store(secret);
        if (!stored.ok())
        {
            std::cerr << "klina_keychain: " << stored.GetError().message
                      << "\n";
            return 1;
        }
        std::cout << stored.Value().id << "\n";
        return 0;
    }
    if (command == "erase")
    {
        if (argc < 3)
        {
            std::cerr << "klina_keychain: erase needs a reference\n";
            return 1;
        }
        const auto erased =
            store.Erase(security::CredentialRef{argv[2]});
        if (!erased.ok())
        {
            std::cerr << "klina_keychain: " << erased.GetError().message
                      << "\n";
            return 1;
        }
        std::cout << "erased\n";
        return 0;
    }
    PrintUsage();
    return 1;
}
