#include "config/config_file.h"
#include "utils/scope_guard.h"

#include <cstdlib>
#include <fstream>
#include <iostream>

using namespace JappeStudios::JappeOS::DaemonCore;
using namespace JappeStudios::JappeOS::DaemonCore::Config;

namespace
{
    void Check(bool condition, const char* message)
    {
        if (!condition) throw std::runtime_error(message);
    }

    void RunTests()
    {
        char temporary[] = "/tmp/jappeos-config-test-XXXXXX";
        const char* directory = mkdtemp(temporary);
        Check(directory != nullptr, "Failed to create temporary directory");
        const fs::path root(directory);
        Utils::ScopeGuard cleanup([&] { fs::remove_all(root); });
        Check(setenv("XDG_CONFIG_HOME", directory, 1) == 0, "Failed to isolate config home");
        const auto configHome = Utils::FsUtils::GetConfigHome();

        {
            auto file = ConfigFile::Open("missing/desktop_settings.toml");
            auto& wallpaper = file.AddEntry("appearance", "wallpaper", std::string("default.png"));
            Check(wallpaper.GetAs<std::string>() == "default.png", "Missing file lost default");
            Check(wallpaper.GetPath() == "appearance" && wallpaper.GetName() == "wallpaper",
                  "Returned entry has incorrect identity");
            bool rejected = false;
            try { file.AddEntry("appearance", "wallpaper", std::string("duplicate.png")); }
            catch (const std::runtime_error&) { rejected = true; }
            Check(rejected, "Duplicate entry was accepted");
            Check(wallpaper.GetAs<std::string>() == "default.png", "Duplicate changed original");
            wallpaper.Set(std::string("updated.png"));
        }
        const auto saved = toml::parse_file((configHome / "missing/desktop_settings.toml").string());
        Check(saved["appearance"]["wallpaper"].value<std::string>() == "updated.png",
              "Returned entry could not be updated and saved");

        {
            std::ofstream fixture(configHome / "existing.toml");
            fixture << "[appearance]\nwallpaper = 'loaded.png'\nscale = 'wrong type'\n";
            Check(static_cast<bool>(fixture), "Failed to write fixture");
        }
        {
            auto file = ConfigFile::Open("existing.toml");
            auto& wallpaper = file.AddEntry("appearance", "wallpaper", std::string("default.png"));
            Check(wallpaper.GetAs<std::string>() == "loaded.png", "Saved value was not loaded");
            auto& scale = file.AddEntry("appearance", "scale", std::int64_t{2});
            Check(scale.GetAs<std::int64_t>() == 2, "Wrong saved type lost default");
            auto& enabled = file.AddEntry("appearance", "enabled", true);
            Check(enabled.GetAs<bool>(), "Missing entry lost default");
            Check(file.RemoveEntry(enabled), "Returned entry could not be removed");
        }
        {
            std::ofstream fixture(configHome / "invalid.toml");
            fixture << "[invalid\n";
        }
        {
            auto file = ConfigFile::Open("invalid.toml");
            auto& entry = file.AddEntry("appearance", "wallpaper", std::string("default.png"));
            Check(entry.GetAs<std::string>() == "default.png", "Malformed file lost default");
        }
    }
}

int main()
{
    Daemon daemon({}, [&]() -> DaemonClass*
    {
        try
        {
            RunTests();
            daemon.Quit(EXIT_SUCCESS);
        }
        catch (const std::exception& e)
        {
            std::cerr << e.what() << '\n';
            daemon.Quit(EXIT_FAILURE);
        }
        return new DaemonClass;
    });
    daemon.Run();
}
