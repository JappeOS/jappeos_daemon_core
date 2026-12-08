#include "dbus/dbus_wrapper.h"

#include <cerrno>
#include <filesystem>
#include <fcntl.h>
#include <iostream>
#include <unistd.h>

using namespace JappeStudios::JappeOS::DaemonCore::DBus;

namespace
{
    void Check(bool ok, const char* message)
    {
        if (!ok) throw std::runtime_error(message);
    }

    UnixFd Open()
    {
        return UnixFd::Adopt(open("/dev/null", O_RDWR | O_CLOEXEC));
    }

    void Usable(const UnixFd& fd)
    {
        Check(fcntl(fd.Get(), F_GETFD) & FD_CLOEXEC, "Missing CLOEXEC");
        Check(write(fd.Get(), "x", 1) == 1, "Descriptor is not usable");
    }

    Message NewMessage()
    {
        return Message::CreateSignal(ObjectPath("/org/jappeos/Test"),
            InterfaceName("org.jappeos.Test"), "Descriptor");
    }

    void Ownership()
    {
        auto fd = Open();
        const int original = fd.Get();
        auto copy = fd;
        Check(copy.Get() != original, "Copy must duplicate");
        auto moved = std::move(fd);
        Check(!fd.IsValid() && moved.Get() == original, "Move must transfer");
        copy = copy;
        copy = std::move(copy);
        Usable(copy);
        moved = copy;
        Check(fcntl(original, F_GETFD) == -1 && errno == EBADF, "Assignment leaked fd");
        const int released = moved.Release();
        Check(!moved.IsValid(), "Release must empty owner");
        close(released);
        int closed;
        { auto temporary = Open(); closed = temporary.Get(); }
        Check(fcntl(closed, F_GETFD) == -1 && errno == EBADF, "Destructor leaked fd");
        auto borrowed = UnixFd::Duplicate(copy.Get());
        Usable(borrowed);
        bool rejected = false;
        try { auto message = NewMessage(); message.SetArgs(UnixFd{}); }
        catch (const DBusException&) { rejected = true; }
        Check(rejected, "Empty descriptor accepted");
        rejected = false;
        try { auto invalid = UnixFd::Adopt(-1); }
        catch (const std::invalid_argument&) { rejected = true; }
        Check(rejected, "Negative descriptor adopted");
    }

    void Marshalling()
    {
        Check(std::string(DBusGetSignature<int>()) == "i", "Integer signature changed");
        UnixFd received;
        {
            auto message = NewMessage();
            { auto fd = Open(); message.SetArgs(fd, int32_t{42}); }
            Check(std::string(dbus_message_get_signature(message.GetRawMessage())) == "hi", "Wrong signature");
            auto [fd, number] = message.GetArgs<UnixFd, int32_t>();
            Check(number == 42, "Iterator did not advance");
            received = std::move(fd);
        }
        Usable(received);

        auto variant = []
        {
            auto message = NewMessage();
            std::map<std::string, std::tuple<UnixFd, int32_t>> values;
            values.emplace("fd", std::make_tuple(Open(), 7));
            message.SetArgs(DBusVariant::make(std::move(values)));
            return std::get<0>(message.GetArgs<DBusVariant>());
        }();
        using Values = std::map<std::string, std::tuple<UnixFd, int32_t>>;
        Usable(std::get<0>(variant.get<Values>().at("fd")));
        auto forwarded = NewMessage();
        forwarded.SetArgs(variant);
        auto [again] = forwarded.GetArgs<DBusVariant>();
        Usable(std::get<0>(again.get<Values>().at("fd")));

        auto message = NewMessage();
        message.SetArgs(DBusVariant::make(Open()),
            DBusVariant::make(std::make_tuple(Open(), int32_t{3})),
            std::vector<UnixFd>{Open()});
        auto [scalar, structure, array] = message.GetArgs<DBusVariant, DBusVariant, std::vector<UnixFd>>();
        Usable(scalar.get<UnixFd>());
        Usable(std::get<0>(structure.get<std::tuple<UnixFd, int32_t>>()));
        Usable(array.at(0));

        auto wrong = NewMessage();
        wrong.SetArgs(std::vector<int32_t>{1});
        bool rejected = false;
        try { (void)wrong.GetArgs<std::vector<UnixFd>>(); }
        catch (const DBusException&) { rejected = true; }
        Check(rejected, "Nested type mismatch accepted");
    }

    DBusConnection* Connect()
    {
        DBusError error;
        dbus_error_init(&error);
        auto* raw = dbus_bus_get_private(DBUS_BUS_SESSION, &error);
        const std::string description = error.message ? error.message : "Cannot connect";
        dbus_error_free(&error);
        Check(raw, description.c_str());
        dbus_connection_set_exit_on_disconnect(raw, false);
        return raw;
    }

    Message Receive(DBusConnection* raw, int type)
    {
        for (int i = 0; i < 100; ++i)
        {
            dbus_connection_read_write(raw, 20);
            while (auto* message = dbus_connection_pop_message(raw))
            {
                Message incoming(message);
                if (incoming.GetType() == type) return incoming;
            }
        }
        throw std::runtime_error("Timed out waiting for descriptor message");
    }

    void Transport()
    {
        auto* senderRaw = Connect();
        auto* receiverRaw = Connect();
        {
            Connection sender(senderRaw), receiver(receiverRaw);
            Check(sender.CanSendUnixFd() && receiver.CanSendUnixFd(), "FD passing unavailable");
            auto call = Message::CreateMethodCall(dbus_bus_get_unique_name(receiverRaw),
                ObjectPath("/org/jappeos/Test"), InterfaceName("org.jappeos.Test"), "Echo");
            { auto fd = Open(); call.SetArgs(fd); }
            call.Send(sender);
            dbus_connection_flush(senderRaw);
            auto incoming = Receive(receiverRaw, DBUS_MESSAGE_TYPE_METHOD_CALL);
            auto [fd] = incoming.GetArgs<UnixFd>();
            Usable(fd);
            auto reply = Message::CreateMethodReturn(incoming);
            reply.SetArgs(fd);
            reply.Send(receiver);
            dbus_connection_flush(receiverRaw);
            auto result = Receive(senderRaw, DBUS_MESSAGE_TYPE_METHOD_RETURN);
            Usable(std::get<0>(result.GetArgs<UnixFd>()));
            dbus_connection_close(senderRaw);
            dbus_connection_close(receiverRaw);
        }
    }

    size_t DescriptorCount()
    {
        return std::distance(std::filesystem::directory_iterator("/proc/self/fd"),
            std::filesystem::directory_iterator{});
    }
}

int main()
{
    try
    {
        const auto count = DescriptorCount();
        Ownership();
        for (int i = 0; i < 50; ++i) Marshalling();
        Check(DescriptorCount() == count, "Descriptor leak during marshalling");
        Transport();
        std::cout << "Unix descriptor tests passed\n";
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
