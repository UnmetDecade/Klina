#pragma once

#include <string>

#include "klina/common/Result.h"

namespace klina::console
{

// Persisted Home Assistant connection for the console setup wizard. The token
// is never part of this struct or the config file: SaveHomeConnection writes it
// into two 0600 credential files and stores only their paths.
struct HomeConnectionConfig
{
    std::string url;
    std::string read_credential;
    std::string write_credential;

    bool IsValid() const;
};

// Two 0600 credential files created from one token. They are not yet
// committed to ha-connection.json; the setup wizard verifies the daemon first
// and only then writes the config, so a bad token does not persist.
struct HomeCredentials
{
    std::string read_credential;
    std::string write_credential;
};

common::Result<HomeCredentials> StoreHomeCredentials(
    const std::string& runtime_dir, const std::string& token);
common::Result<void> EraseHomeCredentials(
    const std::string& runtime_dir, const HomeCredentials& credentials);
common::Result<void> WriteHomeConnectionFile(
    const std::string& runtime_dir, const std::string& url,
    const HomeCredentials& credentials);

// Accepts only absolute http:// or https:// URLs with a host and no spaces.
bool ValidateHomeAssistantUrl(const std::string& url, std::string* error);

// Creates the directory when missing and forces owner-only (0700).
common::Result<void> EnsurePrivateDirectory(const std::string& path);

// runtime_dir/ha-connection.json, mode 0600. Contains the URL and the two
// credential paths, never the token.
common::Result<HomeConnectionConfig> LoadHomeConnection(
    const std::string& runtime_dir);

common::Result<HomeConnectionConfig> SaveHomeConnection(
    const std::string& runtime_dir, const std::string& url,
    const std::string& token);

} // namespace klina::console
