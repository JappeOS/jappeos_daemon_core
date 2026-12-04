/*
 * jappeos_core, Core system management daemon for JappeOS.
 * Copyright (C) 2026  The JappeOS team.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as
 * published by the Free Software Foundation, either version 3 of the
 * License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <stdexcept>
#include <vector>
#include <dbus/dbus.h>

#include "daemon.h"
#include "../dbus/dbus_wrapper.h"

namespace fs = std::filesystem;

namespace JappeStudios::JappeOS::DaemonCore::Utils
{
    class FsUtils final
    {
    public:
        FsUtils() = delete;

        static fs::path GetConfigHome()
        {
            fs::path base;

            if (const char* xdg = std::getenv("XDG_CONFIG_HOME");
                xdg && *xdg && fs::path(xdg).is_absolute())
                base = xdg;
            else if (const char* home = std::getenv("HOME"); home && *home)
                base = fs::path(home) / ".config";
            else
                throw std::runtime_error("Neither absolute XDG_CONFIG_HOME nor HOME is available");

            std::error_code ec;
            fs::create_directories(base, ec);
            if (ec)
                throw fs::filesystem_error("Create config base directory", base, ec);

            const fs::path appDir = base / Daemon::GetName();

            if (!fs::create_directory(appDir, ec) && ec)
                throw fs::filesystem_error("Create app config directory", appDir, ec);

            std::filesystem::permissions(
                appDir,
                fs::perms::owner_all,
                ec
            );

            if (ec)
                throw fs::filesystem_error("Set app config directory permissions", appDir, ec);

            if (!fs::is_directory(appDir, ec) || ec)
                throw fs::filesystem_error(
                    "App config path is not a directory",
                    appDir, ec ? ec : std::make_error_code(
                    std::errc::not_a_directory)
                );

            return appDir;
        }
    };
}
