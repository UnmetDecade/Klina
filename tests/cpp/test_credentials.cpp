#include "doctest.h"

#if !defined(_WIN32)

#include <sys/stat.h>
#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <string>

#include "klina/common/Uuid.h"
#include "klina/credentials/FileCredentialStore.h"

namespace fs = std::filesystem;

using klina::credentials::FileCredentialStore;

namespace
{

fs::path MakeRuntimeDir()
{
    const fs::path dir = fs::temp_directory_path()
        / ("klina-credentials-"
           + klina::common::Uuid::Generate().ToString());
    fs::create_directories(dir);
    ::chmod(dir.c_str(), 0700);
    return dir;
}

void WriteFile(const fs::path& path, const std::string& bytes)
{
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    REQUIRE(output.good());
    output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

} // namespace

TEST_CASE("File credentials are stored owner-only and resolve once")
{
    const fs::path root = MakeRuntimeDir();
    FileCredentialStore store(root.string());
    CHECK(store.IsSecure());
    CHECK(store.IsAvailable());

    const auto stored = store.Store("secret-value");
    REQUIRE(stored.ok());
    struct stat info
    {
    };
    REQUIRE(::stat(stored.Value().id.c_str(), &info) == 0);
    CHECK(S_ISREG(info.st_mode));
    CHECK((info.st_mode & 077) == 0);

    const auto secret = store.Resolve(stored.Value());
    REQUIRE(secret.ok());
    CHECK(secret.Value() == "secret-value");

    REQUIRE(store.Erase(stored.Value()).ok());
    CHECK_FALSE(store.Resolve(stored.Value()).ok());
    fs::remove_all(root);
}

TEST_CASE("Credential resolve never follows a swapped-in symlink")
{
    const fs::path root = MakeRuntimeDir();
    const fs::path outside =
        fs::temp_directory_path()
        / ("klina-credential-outside-"
           + klina::common::Uuid::Generate().ToString());
    WriteFile(outside, "attacker-value");
    ::chmod(outside.c_str(), 0600);

    FileCredentialStore store(root.string());
    const auto stored = store.Store("secret-value");
    REQUIRE(stored.ok());

    // Replace the regular file with a symlink after it was created. Resolve
    // must reject the link rather than read the target.
    fs::remove(stored.Value().id);
    fs::create_symlink(outside, stored.Value().id);
    const auto resolved = store.Resolve(stored.Value());
    CHECK_FALSE(resolved.ok());

    ::unlink(outside.c_str());
    fs::remove_all(root);
}

TEST_CASE("Credential resolve rejects files with group or world bits")
{
    const fs::path root = MakeRuntimeDir();
    FileCredentialStore store(root.string());
    const auto stored = store.Store("secret-value");
    REQUIRE(stored.ok());
    REQUIRE(::chmod(stored.Value().id.c_str(), 0640) == 0);

    const auto resolved = store.Resolve(stored.Value());
    CHECK_FALSE(resolved.ok());

    fs::remove_all(root);
}

#endif // !_WIN32
