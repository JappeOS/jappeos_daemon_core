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

#include "config_file.h"

#include <ranges>

namespace JappeStudios::JappeOS::DaemonCore::Config
{

    // ConfigFile

    ConfigFile::~ConfigFile()
    {
        if (_saveTaskId != 0)
        {
            g_source_remove(_saveTaskId);
            _saveTaskId = 0;
            try
            {
                Save();
            }
            catch (const std::exception& e)
            {
                Log().Err(std::format(
                    "Failed to save config file at `{}` during cleanup: {}",
                    _path.string(), e.what()
                ));
            }
            catch (...)
            {
                Log().Err(std::format(
                    "Failed to save config file at `{}` during cleanup: unknown error.",
                    _path.string()
                ));
            }
        }
    }

    ConfigEntry& ConfigFile::AddEntry(std::string path, std::string name, TomlValue defaultValue)
    {
        if (!_isLoaded)
            throw std::runtime_error("Config file is not loaded");

        if (!IsValidPathOrName(path, true))
            throw std::runtime_error("Invalid path or nil");

        if (!IsValidPathOrName(name, false))
            throw std::runtime_error("Invalid name or nil");

        auto entry = std::make_unique<ConfigEntry>(
            *this,
            std::move(path),
            std::move(name),
            std::move(defaultValue)
        );

        const auto key = GetKey(*entry);
        const auto [entryIt, inserted] = _map.emplace(key, std::move(entry));
        if (!inserted)
            throw std::runtime_error("Config entry already exists");

        auto& storedEntry = *entryIt->second;
        if (const auto it = _loadedData.find(key); it != _loadedData.end())
        {
            try
            {
                storedEntry.Set(it->second);
            }
            catch (const std::exception& e)
            {
                Log().Warn(std::format(
                    "Configuration entry `{}` for file `{}` exists but could not be applied: {}",
                    key, _path.string(), e.what()
                ));
            }
            catch (...)
            {
                Log().Warn(std::format(
                    "Configuration entry `{}` for file `{}` exists but could not be applied because of unknown error.",
                    key, _path.string()
                ));
            }
        }
        else
        {
            Log().Info(std::format(
                "Configuration entry `{}` for file `{}` does not exist. Using default value.",
                key, _path.string()
            ));
        }

        return storedEntry;
    }

    bool ConfigFile::RemoveEntry(const ConfigEntry& entry)
    {
        return _map.erase(GetKey(entry));
    }

    std::optional<std::reference_wrapper<ConfigEntry>> ConfigFile::GetEntry(const std::string& key)
    {
        if (!_isLoaded)
            throw std::runtime_error("Config file is not loaded");

        if (!IsValidPathOrName(key, true))
            throw std::runtime_error("Invalid path or nil");

        const auto it = _map.find(key);
        if (it == _map.end())
            return std::nullopt;
        return std::ref(*it->second);
    }

    ConfigFile ConfigFile::Open(const fs::path& path)
    {
        fs::path joined = FsUtils::GetConfigHome() / path.relative_path();
        auto cfgFile = ConfigFile(std::move(joined));

        try
        {
            cfgFile.Load();
        }
        catch (const std::exception& e)
        {
            Log().Err(std::format(
                "Failed to load config file at `{}` during init, using default values: {}",
                cfgFile._path.string(), e.what()
            ));
        }
        catch (...)
        {
            Log().Err(std::format(
                "Failed to load config file at `{}` during init, using default values: unknown error.",
                cfgFile._path.string()
            ));
        }

        return cfgFile;
    }

    ConfigFile::ConfigFile(fs::path path) : _path(std::move(path)) {}

    void ConfigFile::Load()
    {
        if (_isLoaded)
            throw std::runtime_error("Config file is already loaded");
        _isLoaded = true;

        const auto document = toml::parse_file(_path.string());
        std::map<const std::string, TomlValue> entries;

        ParseTable(document, "", entries);
        _loadedData = entries;

        Log().Debug(std::format(
            "Configuration file at `{}` loaded.",
            _path.string()
        ));
    }

    void ConfigFile::Save(guint timeMSec)
    {
        if (!_isLoaded)
            throw std::runtime_error("Config file is not loaded");

        if (timeMSec > 0)
        {
            if (_saveTaskId != 0)
                g_source_remove(_saveTaskId);

            _saveTaskId = g_timeout_add(
                timeMSec,
                [](gpointer data) -> gboolean
                {
                    auto* userData = static_cast<ConfigFile*>(data);
                    try
                    {
                        userData->Save();
                    }
                    catch (const std::exception& e)
                    {
                        Log().Err(std::format(
                            "Failed to save config file at `{}` after delay: {}",
                            userData->_path.string(), e.what()
                        ));
                    }
                    catch (...)
                    {
                        Log().Err(std::format(
                            "Failed to save config file at `{}` after delay: unknown error.",
                            userData->_path.string()
                        ));
                    }
                    userData->_saveTaskId = 0;
                    return G_SOURCE_REMOVE;
                },
                this
            );

            return;
        }

        toml::table document;

        // Reconstruct the TOML document.
        for (const auto &entry: _map | std::views::values)
        {
            InsertEntry(document, *entry);
        }

        // Ensure the configuration directory exists.
        if (!_path.parent_path().empty())
            std::filesystem::create_directories(_path.parent_path());

        // Write to a temporary file first.
        auto temporary = _path;
        temporary += ".tmp";

        try
        {
            {
                std::ofstream file(
                    temporary,
                    std::ios::out | std::ios::trunc
                );

                if (!file)
                    throw std::runtime_error(
                        "Failed to open temporary configuration file"
                    );

                file << document << '\n';
                file.flush();

                if (!file)
                    throw std::runtime_error(
                        "Failed to write configuration file"
                    );
            }

            // Atomically replace the original file.
            std::filesystem::rename(temporary, _path);
        }
        catch (...)
        {
            std::error_code ec;
            std::filesystem::remove(temporary, ec);
            throw;
        }

        Log().Debug(std::format(
            "Configuration file at `{}` saved.",
            _path.string()
        ));
    }

    void ConfigFile::ParseTable(
        const toml::table& table,
        const std::string& path,
        std::map<const std::string, TomlValue>& entries
    )
    {
        for (const auto& [key, node] : table)
        {
            const auto name = std::string(key.str());

            // Check whether this is a regular TOML table.
            const auto* childTable = node.as_table();

            if (childTable && !childTable->is_inline())
            {
                // Build the path for the nested table.
                std::string childPath = path.empty()
                    ? name
                    : path + "." + name;

                // Recursively process the nested table.
                ParseTable(*childTable, childPath, entries);
            }
            else
            {
                // Build the full configuration entry key.
                std::string fullKey = path.empty()
                    ? name
                    : GetKey(path, name);

                // Create the configuration entry.
                entries.try_emplace(
                    fullKey,
                    ToTomlValue(node)
                );
            }
        }
    }

    toml::table& ConfigFile::GetOrCreateTable(
        toml::table& parent,
        const std::string_view name
    )
    {
        if (auto* existing = parent.get(name))
        {
            auto* table = existing->as_table();

            if (!table || table->is_inline())
                throw std::runtime_error(
                    "Configuration path conflicts with an existing value: "
                    + std::string(name)
                );

            return *table;
        }

        auto [it, inserted] = parent.insert(
            std::string(name),
            toml::table{}
        );

        if (!inserted)
            throw std::runtime_error("Failed to create TOML table");

        return *it->second.as_table();
    }

    void ConfigFile::InsertValue(
        toml::table& table,
        const std::string& name,
        const TomlValue& value
    )
    {
        std::visit(
            [&]<typename T>(const T& v)
            {
                if constexpr (std::is_same_v<T, std::monostate>)
                {
                    throw std::runtime_error(
                        "Cannot serialize an unset configuration value: " + name
                    );
                }
                else
                {
                    table.insert_or_assign(name, v);
                }
            },
            value
        );
    }

    void ConfigFile::InsertEntry(
        toml::table& document,
        const ConfigEntry& entry
    )
    {
        toml::table* current = &document;

        const std::string path = entry.GetPath();

        // Traverse the nested sections.
        std::size_t start = 0;

        while (start < path.size())
        {
            const auto end = path.find('.', start);

            const std::string_view component(
                path.data() + start,
                (end == std::string::npos ? path.size() : end) - start
            );

            if (component.empty())
                throw std::runtime_error("Invalid configuration path");

            current = &GetOrCreateTable(*current, component);

            if (end == std::string::npos)
                break;

            start = end + 1;

            if (start == path.size())
                throw std::runtime_error("Invalid configuration path");
        }

        // Insert the actual setting.
        InsertValue(
            *current,
            entry.GetName(),
            entry.Get()
        );
    }

    std::string ConfigFile::GetKey(const ConfigEntry& entry)
    {
        return GetKey(entry.GetPath(), entry.GetName());
    }

    std::string ConfigFile::GetKey(const std::string& path, const std::string& name)
    {
        return path + "." + name;
    }

    TomlValue ConfigFile::ToTomlValue(const toml::node& node)
    {
        switch (node.type())
        {
            case toml::node_type::table:
                return *node.as_table();

            case toml::node_type::array:
                return *node.as_array();

            case toml::node_type::string:
                return *node.value_exact<std::string>();

            case toml::node_type::integer:
                return *node.value_exact<std::int64_t>();

            case toml::node_type::floating_point:
                return *node.value_exact<double>();

            case toml::node_type::boolean:
                return *node.value_exact<bool>();

            case toml::node_type::date:
                return *node.value_exact<toml::date>();

            case toml::node_type::time:
                return *node.value_exact<toml::time>();

            case toml::node_type::date_time:
                return *node.value_exact<toml::date_time>();

            default:
                throw std::runtime_error("Unsupported TOML node type");
        }
    }

    bool ConfigFile::IsValidPathOrName(const std::string_view str, const bool allowDots)
    {
        if (str.empty())
            return false;

        // Disallow leading and trailing dots.
        if (str.front() == '.' || str.back() == '.')
            return false;

        bool previousWasDot = false;

        for (const char c : str)
        {
            if (c == '.')
            {
                // Dots must be allowed and cannot be consecutive.
                if (!allowDots || previousWasDot)
                    return false;

                previousWasDot = true;
            }
            else
            {
                // Allow only A-Z, a-z, 0-9, and underscores.
                if (!((c >= 'A' && c <= 'Z') ||
                      (c >= 'a' && c <= 'z') ||
                      (c >= '0' && c <= '9') ||
                      c == '_'))
                {
                    return false;
                }

                previousWasDot = false;
            }
        }

        return true;
    }

    // ConfigEntry

    ConfigEntry::ConfigEntry(ConfigFile& file, std::string path, std::string name, TomlValue defaultValue)
            : _file(file), _path(std::move(path)), _name(std::move(name)), _value(std::move(defaultValue))
    { }

    TomlValue ConfigEntry::Get() const { return _value; }

    void ConfigEntry::Set(TomlValue value)
    {
        if (value.index() != _value.index())
        {
            throw std::invalid_argument(
                "Invalid type for configuration entry: "
                + _path + "." + _name
            );
        }

        if (_value == value)
            return;

        _value = std::move(value);
        _file.Save(10000);
        OnChange(_value);
    }

}
