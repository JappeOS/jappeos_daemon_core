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

#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <string>
#include <system_error>
#include <utility>
#include <glib.h>
#include <sys/poll.h>

#include "globals.h"
#include "dbus/dbus_wrapper.h"
#include "logging/daemon_logger.h"
#include "logging/stdout_logger.h"
#include "utils/jos_exception.h"
#include "utils/null_check_exception.h"
#include "utils/stack_trace.h"

using namespace JappeStudios::JappeOS::DaemonCore::Utils;

namespace JappeStudios::JappeOS::DaemonCore
{
#define CREATE_DAEMON(factory, dbusConfig) \
    int main(int argc, char* argv[]) \
    { \
        std::vector<std::string> arguments(argv + 1, argv + argc); \
        JappeStudios::JappeOS::DaemonCore::Daemon daemon(arguments, (factory), (dbusConfig)); \
        daemon.Run(); \
    }

    enum class DaemonState
    {
#define X(name) name,
#include "daemon_state.def"
#undef X
    };
    const char* DaemonState_ToString(DaemonState state);

    struct DaemonDBusConfig
    {
    public:
        static DaemonDBusConfig System(std::string name, const unsigned int flags = DBUS_NAME_FLAG_DO_NOT_QUEUE)
        {
            return DaemonDBusConfig{
                .name = std::move(name),
                .flags = flags,
                .busType = DBUS_BUS_SYSTEM,
                .systemConnectionFactory = [] { return std::make_unique<DBus::Connection>(DBUS_BUS_SYSTEM); },
                .sessionConnectionFactory = [] { return nullptr; },
            };
        }

        static DaemonDBusConfig Session(std::string name, const unsigned int flags = DBUS_NAME_FLAG_DO_NOT_QUEUE)
        {
            return DaemonDBusConfig{
                .name = std::move(name),
                .flags = flags,
                .busType = DBUS_BUS_SESSION,
                .systemConnectionFactory = [] { return std::make_unique<DBus::Connection>(DBUS_BUS_SYSTEM); },
                .sessionConnectionFactory = [] { return std::make_unique<DBus::Connection>(DBUS_BUS_SESSION); },
            };
        }

        const std::string name; // Own the name: configuration outlives its initializer.
        const unsigned int flags = DBUS_NAME_FLAG_DO_NOT_QUEUE;
        const DBusBusType busType;
        const std::function<std::unique_ptr<DBus::Connection>()> systemConnectionFactory;
        const std::function<std::unique_ptr<DBus::Connection>()> sessionConnectionFactory;
    };

    class DaemonClass
    {
    public:
        virtual ~DaemonClass() = default;
    };

    class Daemon
    {
    public:
        explicit Daemon(
            std::vector<std::string> startupArgs,
            std::function<DaemonClass*()> factory,
            std::optional<DaemonDBusConfig> dbusConfig = std::nullopt);

        ~Daemon();

        Daemon(const Daemon&) = delete;
        Daemon& operator=(const Daemon&) = delete;

        Daemon(Daemon&&) = delete;
        Daemon& operator=(Daemon&&) = delete;

        void Quit(const uint8_t exitCode = EXIT_SUCCESS) { _shouldRun = false; _exitCode = exitCode; }

        void Run();

    public:
        [[nodiscard]] static std::string GetName()
        {
            NULL_CHECK_VAR(s_instance, "s_instance");
            if (!s_instance->_daemonName.empty())
                return s_instance->_daemonName;

            constexpr char link[] = "/proc/self/exe";
            std::string path(256, '\0');

            for (;;)
            {
                const ssize_t n = ::readlink(link, path.data(), path.size());

                if (n < 0)
                {
                    if (errno == EINTR)
                        continue;

                    throw std::system_error(
                        errno,
                        std::generic_category(),
                        "readlink(/proc/self/exe)"
                    );
                }

                if (static_cast<std::size_t>(n) < path.size())
                {
                    path.resize(static_cast<std::size_t>(n));
                    break;
                }

                if (path.size() > path.max_size() / 2)
                    throw std::length_error("executable path is too long");

                path.resize(path.size() * 2);
            }

            constexpr std::string_view deleted = " (deleted)";
            if (path.size() >= deleted.size() &&
                path.compare(path.size() - deleted.size(), deleted.size(), deleted) == 0)
            {
                path.resize(path.size() - deleted.size());
            }

            const auto slash = path.find_last_of('/');
            std::string name = path.substr(slash == std::string::npos ? 0 : slash + 1);

            for (char& c : name)
            {
                const bool safe =
                    (c >= 'a' && c <= 'z') ||
                    (c >= 'A' && c <= 'Z') ||
                    (c >= '0' && c <= '9') ||
                    c == '.' || c == '_' || c == '-';

                if (!safe)
                    c = '_';
            }

            if (name.empty() || name == "." || name == "..")
                throw std::runtime_error("Executable has no usable basename");

            s_instance->_daemonName = name;
            return name;
        }

        [[nodiscard]] static Logging::DaemonLogger& GetLogger()
        {
            NULL_CHECK_VAR(s_instance, "s_instance");
            NULL_CHECK_VAR(s_instance->_logger, "_logger");
            return *s_instance->_logger;
        }

        [[nodiscard]] static DBus::Connection& GetConnection()
        {
            NULL_CHECK_VAR(s_instance, "s_instance");
            NULL_CHECK_VAR(s_instance->_conn, "_conn");
            return *s_instance->_conn;
        }

        [[nodiscard]] static bool HasConnection()
        {
            NULL_CHECK_VAR(s_instance, "s_instance");
            return s_instance->_conn != nullptr;
        }

        /**
         * @brief Allows you to get the connection of a specific bus.
         * Use [GetConnection] to get the connection of the service. This method should only need to be used when
         * a session service needs to send a message to the system bus.
         * @param busType Whether to get the system or session bus connection
         * @return The connection for the specified bus
         */
        [[nodiscard]] static DBus::Connection& TryGetConnectionOnBus(const DBusBusType busType)
        {
            NULL_CHECK_VAR(s_instance, "s_instance");

            DBus::Connection* conn;
            if (busType == DBUS_BUS_SYSTEM)
                conn = s_instance->_systemConn.get();
            else if (busType == DBUS_BUS_SESSION)
                conn = s_instance->_sessionConn.get();
            else
                throw JosException("DBUS_BUS_TYPE_UNHANDLED", "Unknown bus type");

            NULL_CHECK_VAR(conn, "conn");
            return *conn;
        }

        [[nodiscard]] static DBus::InterfaceName GetBaseInterface()
        {
            if (!s_instance->_baseInterfacePath.has_value())
                throw std::logic_error("GetBaseInterface called but DBus was not initialized");
            return s_instance->_baseInterfacePath.value();
        }

        [[nodiscard]] static DBus::ObjectPath GetBaseObject()
        {
            if (!s_instance->_baseObjectPath.has_value())
                throw std::logic_error("GetBaseObject called but DBus was not initialized");
            return s_instance->_baseObjectPath.value();
        }

    private:
        bool             _shouldRun = true;
        uint8_t          _exitCode = EXIT_SUCCESS;
        DaemonState      _state = DaemonState::Initializing;
        pollfd           _fds[3]{};

        std::vector<std::string>        _startupArgs;
        std::function<DaemonClass*()>   _factory;
        std::optional<DaemonDBusConfig> _dbusConfig;

        DaemonClass*           _daemonInstance = nullptr;
        std::string            _daemonName;
        Logging::DaemonLogger* _logger = nullptr;
        DBus::Connection*      _conn = nullptr;
        std::unique_ptr<DBus::Connection> _systemConn = nullptr;
        std::unique_ptr<DBus::Connection> _sessionConn = nullptr;
        std::optional<DBus::InterfaceName> _baseInterfacePath;
        std::optional<DBus::ObjectPath>    _baseObjectPath;

        void Initialize();
        void InitDBus(int& dbusSystemFd, int& dbusSessionFd);
        void AcquireDBusName() const;
        void Cleanup();

        void Update();
        void UpdateDBus() const;

        void FailFastFatalError(const std::string& errCode,
                                const std::string& message,
                                const std::string& stack) const;

    private:
        static Daemon* s_instance;
        static volatile std::sig_atomic_t s_signalCaught;
        static int s_pipeFds[2]; // pipe_fds[0] = read, pipe_fds[1] = write

        static void SignalHandler(const int signal)
        {
            s_signalCaught = signal;

            constexpr char signal_byte = 1;
            write(s_pipeFds[1], &signal_byte, 1);
        }
    };
}
