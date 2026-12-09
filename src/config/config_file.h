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

#include <filesystem>
#include <map>
#include <variant>
#include <glib.h>

#include "utils/fs_utils.h"
#include "../vendor/toml.hpp"
#include "logging/logger.h"
#include "utils/event.h"

namespace fs = std::filesystem;

namespace JappeStudios::JappeOS::DaemonCore::Config
{
    using TomlValue = std::variant<
        std::monostate,
        toml::v3::table,
        toml::v3::array,
        std::string,
        std::int64_t,
        double,
        bool,
        toml::v3::date,
        toml::v3::time,
        toml::v3::stdopt::date_time
    >;

    template<typename T>
    struct EnumTraits;
    class ConfigEntry;

    class ConfigFile
    {
    public:
        ConfigFile() = delete;
        ~ConfigFile();

        ConfigFile(const ConfigFile&) = delete;
        ConfigFile(ConfigFile&&) noexcept = default;
        ConfigFile& operator=(const ConfigFile&) = delete;
        ConfigFile& operator=(ConfigFile&&) noexcept = delete;

        ConfigEntry& AddEntry(std::string path, std::string name, TomlValue defaultValue);
        bool RemoveEntry(const ConfigEntry& entry);
        std::optional<std::reference_wrapper<ConfigEntry>> GetEntry(const std::string& key);

    public:
        static ConfigFile Open(const fs::path& path);

    private:
        const fs::path _path;
        std::map<const std::string, TomlValue> _loadedData;
        std::map<const std::string, std::unique_ptr<ConfigEntry>> _map;
        bool _isLoaded = false;
        guint _saveTaskId = 0;

        explicit ConfigFile(fs::path path);

        void Load();
        void Save(guint timeMSec = 0);

    private:
        CREATE_LOGGER("ConfigFile")

        static void ParseTable(
            const toml::table& table,
            const std::string& path,
            std::map<const std::string, TomlValue>& entries
        );

        static toml::table& GetOrCreateTable(
            toml::table& parent,
            std::string_view name
        );
        static void InsertValue(
            toml::table& table,
            const std::string& name,
            const TomlValue& value
        );
        static void InsertEntry(
            toml::table& document,
            const ConfigEntry& entry
        );

        static std::string GetKey(const ConfigEntry& entry);
        static std::string GetKey(const std::string& path, const std::string& name);
        static TomlValue ToTomlValue(const toml::node& node);
        static bool IsValidPathOrName(std::string_view str, bool allowDots);

        friend class ConfigEntry;
    };

    class ConfigEntry
    {
    public:
        Event<const TomlValue&> OnChange{ "OnChange" };

        ConfigEntry(
            ConfigFile& file,
            std::string path,
            std::string name,
            TomlValue defaultValue
        );

        template<typename E>
        requires std::is_enum_v<E>
        ConfigEntry(
            ConfigFile& file,
            std::string path,
            std::string name,
            E value
        ) :
            _file(file),
            _path(std::move(path)),
            _name(std::move(name)),
            _value(TomlValue{EnumTraits<E>::ToString(value)})
            {}

        ConfigEntry(const ConfigEntry&) = delete;
        ConfigEntry(ConfigEntry&&) noexcept = default;
        ConfigEntry& operator=(const ConfigEntry&) = delete;
        ConfigEntry& operator=(ConfigEntry&&) noexcept = delete;

        [[nodiscard]] TomlValue Get() const;

        template<typename T>
        [[nodiscard]] const T& GetAs() const { return std::get<T>(_value); }

        void Set(TomlValue value);

        template<typename E>
        requires std::is_enum_v<E>
        [[nodiscard]] E Get() const
        {
            const auto& value = std::get<std::string>(_value);

            auto result = EnumTraits<E>::FromString(value);

            if (!result)
                throw std::runtime_error(
                    "Invalid enum value for configuration entry: "
                    + _path + "." + _name
                );

            return *result;
        }

        template<typename E>
        requires std::is_enum_v<E>
        void Set(E value)
        {
            Set(TomlValue{
                EnumTraits<E>::ToString(value)
            });
        }

        [[nodiscard]] std::string GetPath() const { return _path; }
        [[nodiscard]] std::string GetName() const { return _name; }
        [[nodiscard]] std::string GetKey() const { return ConfigFile::GetKey(*this); }

    private:
        ConfigFile& _file;
        std::string _path;
        std::string _name;
        TomlValue _value;
    };
}
