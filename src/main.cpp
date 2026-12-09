#include "resp.hpp"
#include "store.hpp"
#include <arpa/inet.h>
#include <cerrno>
#include <charconv>
#include <iostream>
#include <netinet/in.h>
#include <stdexcept>
#include <string_view>
#include <sys/socket.h>
#include <sys/time.h>
#include <system_error>
#include <unistd.h>

namespace {
class Fd {
    int number_;
public:
    explicit Fd(int n) : number_(n) {}
    ~Fd() { if (number_ >= 0) ::close(number_); }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    int get() const { return number_; }
};
[[noreturn]] void sys_error(const char* action) {
    throw std::system_error(errno, std::generic_category(), action);
}
bool send_all(int fd, std::string_view bytes) {
    while (!bytes.empty()) {
        auto n = ::send(fd, bytes.data(), bytes.size(), MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        bytes.remove_prefix(static_cast<std::size_t>(n));
    }
    return true;
}
std::string execute(tinykv::Store& store, const tinykv::Request& r) {
    const auto& args = r.args;
    // Supported command names have at most four letters; checking the length
    // first avoids copying an argument that may be up to 1 MiB.
    if (args[0].size() > 4) return "-ERR unknown command\r\n";
    std::string cmd(args[0]);
    for (auto& ch : cmd) if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
    std::size_t arity = 0;
    if (cmd == "ping") arity = 1;
    else if (cmd == "get" || cmd == "del") arity = 2;
    else if (cmd == "set") arity = 3;
    else return "-ERR unknown command\r\n";
    // A wrong argument count is a command error, not a protocol error: reply
    // and keep the connection, as Redis does.
    if (args.size() != arity)
        return "-ERR wrong number of arguments for '" + cmd + "' command\r\n";
    if (cmd == "ping") return "+PONG\r\n";
    if (cmd == "set") {
        store.set(std::string(args[1]), std::string(args[2]));
        return "+OK\r\n";
    }
    if (cmd == "get") {
        auto value = store.get(std::string(args[1]));
        if (!value) return "$-1\r\n";
        return "$" + std::to_string(value->size()) + "\r\n" + *value + "\r\n";
    }
    return store.erase(std::string(args[1])) ? ":1\r\n" : ":0\r\n";
}
// Serves one connection until it closes, times out or sends an invalid frame.
// Requests may arrive split across reads or several in one read.
void serve(int fd, tinykv::Store& store) {
    std::string input;
    char chunk[8192];
    for (;;) {
        auto n = ::recv(fd, chunk, sizeof chunk, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return;
        input.append(chunk, static_cast<std::size_t>(n));
        std::size_t used = 0;
        while (used < input.size()) {
            const auto r = tinykv::parse(std::string_view(input).substr(used));
            if (r.state == tinykv::State::incomplete) break;
            if (r.state == tinykv::State::invalid) {
                send_all(fd, "-ERR invalid RESP frame\r\n");
                return;
            }
            if (!send_all(fd, execute(store, r))) return;
            used += r.consumed;
        }
        input.erase(0, used);
        if (input.size() > tinykv::max_frame) return;
    }
}
int run(unsigned port, const char* wal) {
    tinykv::Store store(wal);
    Fd server(::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0));
    if (server.get() < 0) sys_error("socket");
    int yes = 1;
    if (::setsockopt(server.get(), SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes) < 0)
        sys_error("setsockopt");
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(static_cast<std::uint16_t>(port));
    if (::bind(server.get(), reinterpret_cast<sockaddr*>(&address), sizeof address) < 0)
        sys_error("bind");
    if (::listen(server.get(), 16) < 0) sys_error("listen");
    socklen_t size = sizeof address;
    if (::getsockname(server.get(), reinterpret_cast<sockaddr*>(&address), &size) < 0)
        sys_error("getsockname");
    std::cout << "Listening on 127.0.0.1:" << ntohs(address.sin_port) << std::endl;
    for (;;) {
        Fd client(::accept4(server.get(), nullptr, nullptr, SOCK_CLOEXEC));
        if (client.get() < 0) { if (errno == EINTR) continue; sys_error("accept"); }
        // One client at a time. The timeout bounds each read or write, not the
        // whole connection (see Known limitations in the README).
        const timeval timeout{5, 0};
        if (::setsockopt(client.get(), SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout) < 0 ||
            ::setsockopt(client.get(), SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof timeout) < 0)
            sys_error("client timeout");
        // A storage error is thrown out of serve() and stops the process: after
        // a failed write or fsync the state on disk is uncertain.
        serve(client.get(), store);
    }
}
}
int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--help") {
        std::cout << "Usage: tinykv [port (0-65535)] [wal-file]\n";
        return 0;
    }
    try {
        if (argc > 3) throw std::runtime_error("usage: tinykv [port] [wal-file]");
        unsigned port = 6380;
        if (argc > 1) {
            const std::string_view s(argv[1]);
            const auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), port);
            if (ec != std::errc{} || end != s.data() + s.size() || port > 65535)
                throw std::runtime_error("port must be between 0 and 65535");
        }
        return run(port, argc > 2 ? argv[2] : "tinykv.wal");
    } catch (const std::exception& e) {
        std::cerr << "tinykv: " << e.what() << '\n';
        return 1;
    }
}
