#include "dbus/dbus_wrapper.h"

#include <atomic>
#include <chrono>
#include <iostream>
#include <thread>

using namespace JappeStudios::JappeOS::DaemonCore::DBus;
using namespace std::chrono_literals;

namespace
{
    constexpr auto serviceName = "org.jappeos.ProxyTest";
    const ObjectPath path("/org/jappeos/Test");
    const InterfaceName interface("org.jappeos.Test");

    void Check(bool condition, const char* message)
    {
        if (!condition) throw std::runtime_error(message);
    }

    // Each service instance gets a fresh unique name on the isolated test bus.
    class Service
    {
    public:
        Service()
        {
            DBusError error;
            dbus_error_init(&error);
            raw = dbus_bus_get_private(DBUS_BUS_SESSION, &error);
            if (!raw)
            {
                std::string message = error.message ? error.message : "Cannot connect";
                dbus_error_free(&error);
                throw std::runtime_error(message);
            }
            dbus_connection_set_exit_on_disconnect(raw, false);
        }

        void Start()
        {
            worker = std::thread([this]
            {
                while (!stop)
                {
                    dbus_connection_read_write(raw, 0);
                    while (auto* incoming = dbus_connection_pop_message(raw))
                    {
                        Message message(incoming);
                        if (message.GetType() == DBUS_MESSAGE_TYPE_METHOD_CALL)
                        {
                            auto reply = Message::CreateMethodReturn(message);
                            if (message.GetMember() == "Get")
                                reply.SetArgs(DBusVariant::make(int32_t{42}));
                            else
                                reply.SetArgs(std::string(dbus_bus_get_unique_name(raw)));
                            dbus_connection_send(raw, reply.GetRawMessage(), nullptr);
                        }
                    }
                    std::this_thread::sleep_for(1ms);
                }
            });
        }

        ~Service()
        {
            stop = true;
            if (worker.joinable()) worker.join();
            dbus_connection_close(raw);
            dbus_connection_unref(raw);
        }

        std::string Owner() const { return dbus_bus_get_unique_name(raw); }

        void Acquire(const char* name = serviceName, unsigned flags = DBUS_NAME_FLAG_DO_NOT_QUEUE)
        {
            DBusError error;
            dbus_error_init(&error);
            const auto result = dbus_bus_request_name(raw, name, flags, &error);
            dbus_error_free(&error);
            Check(result == DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER, "Cannot acquire test name");
        }

        void Signal(bool property = false)
        {
            auto message = Message::CreateSignal(path,
                property ? InterfaceName(DBUS_INTERFACE_PROPERTIES) : interface,
                property ? "PropertiesChanged" : "Changed");
            if (property)
            {
                std::map<std::string, DBusVariant> values;
                values.emplace("Value", DBusVariant::make(int32_t{42}));
                message.SetArgs(interface.ToString(), values, std::vector<std::string>{});
            }
            dbus_connection_send(raw, message.GetRawMessage(), nullptr);
            dbus_connection_flush(raw);
        }

    private:
        DBusConnection* raw{};
        std::atomic<bool> stop{false};
        std::thread worker;
    };

    void Pump(Connection& connection)
    {
        const auto deadline = std::chrono::steady_clock::now() + 150ms;
        do
        {
            Check(connection.ReadWrite(10), "Client disconnected");
            while (auto message = connection.PopMessage())
                connection.HandleMessage(*message);
        } while (std::chrono::steady_clock::now() < deadline);
    }
}

int main()
{
    try
    {
        Check(dbus_threads_init_default(), "Cannot initialize D-Bus threading");
        Connection client(DBUS_BUS_SESSION);
        Proxy proxy(client, serviceName, path, interface);
        int signals = 0, properties = 0, arrivals = 0, departures = 0;
        auto changes = proxy.SubscribeOwnerChanged([&](const auto& oldOwner, const auto& newOwner)
        {
            if (!oldOwner.empty()) ++departures;
            if (!newOwner.empty()) ++arrivals;
        });
        // Subscribe before the service exists, then retain subscriptions throughout.
        auto subscription = proxy.SubscribeSignal("Changed", [&](const Message&) { ++signals; });
        auto movedSubscription = std::move(subscription);
        auto property = proxy.SubscribePropertyChanged<int32_t>("Value", [&](int32_t value)
        {
            Check(value == 42, "Wrong property value");
            ++properties;
        });
        auto service = std::make_unique<Service>();
        service->Acquire(serviceName, DBUS_NAME_FLAG_ALLOW_REPLACEMENT);
        service->Start();
        Pump(client);
        Check(arrivals == 1, "Missing initial arrival");
        Check(std::get<0>(proxy.CallMethod<std::string>("Identify")) == service->Owner(), "Wrong call destination");
        Check(proxy.GetProperty<int32_t>("Value") == 42, "Property read failed");
        service->Signal();
        service->Signal(true);
        Pump(client);
        Check(signals == 1 && properties == 1, "Missing initial signals");

        Service unrelated;
        unrelated.Acquire("org.jappeos.OtherTest");
        Proxy other(client, "org.jappeos.OtherTest", path, interface);
        int otherSignals = 0;
        auto otherSubscription = other.SubscribeSignal("Changed", [&](const Message&) { ++otherSignals; });
        unrelated.Signal();
        Pump(client);
        Check(signals == 1 && otherSignals == 1, "Signals leaked between services");

        const auto oldOwner = service->Owner();
        Proxy unique(client, oldOwner, path, interface);
        int uniqueSignals = 0;
        auto uniqueSubscription = unique.SubscribeSignal("Changed", [&](const Message&) { ++uniqueSignals; });
        service.reset();
        Pump(client);
        Check(departures == 1, "Missing departure");
        bool failed = false;
        try { proxy.CallMethod<std::string>("Identify"); }
        catch (const DBusException&) { failed = true; }
        Check(failed, "Call should fail while service is absent");

        service = std::make_unique<Service>();
        service->Acquire(serviceName, DBUS_NAME_FLAG_ALLOW_REPLACEMENT);
        service->Start();
        // Deliberately queue signals before dispatching the owner transition.
        service->Signal();
        service->Signal(true);
        Pump(client);
        Check(arrivals == 2 && signals == 2 && properties == 2, "Subscriptions did not survive restart");
        Check(uniqueSignals == 0, "Unique-name subscription followed restart");
        Check(std::get<0>(proxy.CallMethod<std::string>("Identify")) == service->Owner(), "Call did not follow restart");

        Service replacement;
        replacement.Acquire(serviceName, DBUS_NAME_FLAG_REPLACE_EXISTING);
        Pump(client);
        service->Signal();
        replacement.Signal();
        Pump(client);
        Check(arrivals == 3 && departures == 2 && signals == 3, "Direct owner replacement failed");

        {
            auto temporary = proxy.SubscribeSignal("Changed", [](const Message&) {});
        }
        replacement.Signal();
        Pump(client);
        Check(signals == 4, "Destroying duplicate subscription removed surviving match");
        std::cout << "Proxy restart integration tests passed\n";
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
