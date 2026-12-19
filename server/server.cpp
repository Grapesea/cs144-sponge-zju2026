#include "../common/protocol.hpp"

#include <algorithm>
#include <arpa/inet.h>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstring>
#include <ctime>
#include <iostream>
#include <limits>
#include <memory>
#include <mutex>
#include <netinet/in.h>
#include <sstream>
#include <string>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

using lab6::Message;
using lab6::MessageParser;
using lab6::MessageType;

constexpr int kListenBacklog = 128;

std::atomic<bool> g_running{true};
volatile std::sig_atomic_t g_stop_requested = 0;
std::mutex g_log_mutex{};

void print_server_line(const std::string &text) {
    std::lock_guard<std::mutex> lock(g_log_mutex);
    std::cout << text << std::endl;
}

void handle_signal(const int) { g_stop_requested = 1; }

std::string system_error_text(const std::string &prefix) { return prefix + ": " + std::strerror(errno); }

bool parse_positive_id(const std::string &text, int &id) {
    if (text.empty()) {
        return false;
    }
    try {
        std::size_t parsed = 0;
        const long value = std::stol(text, &parsed, 10);
        if (parsed != text.size() || value <= 0 || value > std::numeric_limits<int>::max()) {
            return false;
        }
        id = static_cast<int>(value);
        return true;
    } catch (const std::exception &) {
        return false;
    }
}

std::string current_time_string() {
    const std::time_t now = std::time(nullptr);
    std::tm local_time{};
    if (localtime_r(&now, &local_time) == nullptr) {
        return {};
    }
    char output[32]{};
    if (std::strftime(output, sizeof(output), "%Y-%m-%d %H:%M:%S", &local_time) == 0) {
        return {};
    }
    return output;
}

std::string host_name_string() {
    char hostname[256]{};
    if (gethostname(hostname, sizeof(hostname) - 1) != 0) {
        return {};
    }
    hostname[sizeof(hostname) - 1] = '\0';
    return hostname;
}

struct ClientSession {
    ClientSession(const int socket_fd, const sockaddr_in &peer_address) : fd(socket_fd), peer(peer_address) {}

    ~ClientSession() {
        if (fd >= 0) {
            ::close(fd);
        }
    }

    const int fd;
    const sockaddr_in peer;
    int id{0};
    std::atomic<bool> active{true};
    std::atomic<bool> removal_logged{false};
    std::mutex send_mutex{};
};

class ServerState {
  public:
    int register_client(const std::shared_ptr<ClientSession> &session) {
        std::lock_guard<std::mutex> lock(_clients_mutex);
        while (true) {
            const int candidate = _next_id;
            _next_id = (_next_id == std::numeric_limits<int>::max()) ? 1 : _next_id + 1;
            if (_clients.find(candidate) == _clients.end()) {
                session->id = candidate;
                _clients.emplace(candidate, session);
                return candidate;
            }
        }
    }

    std::shared_ptr<ClientSession> find_client(const int id) {
        std::lock_guard<std::mutex> lock(_clients_mutex);
        const auto iterator = _clients.find(id);
        return iterator == _clients.end() ? nullptr : iterator->second;
    }

    bool send_to(const std::shared_ptr<ClientSession> &session, const MessageType type, const std::string &payload) {
        if (!session) {
            return false;
        }

        std::lock_guard<std::mutex> send_lock(session->send_mutex);
        if (!session->active.load()) {
            return false;
        }
        if (!lab6::send_message(session->fd, type, payload)) {
            session->active.store(false);
            ::shutdown(session->fd, SHUT_RDWR);
            return false;
        }
        return true;
    }

    void remove_client(const std::shared_ptr<ClientSession> &session) {
        if (!session) {
            return;
        }
        {
            std::lock_guard<std::mutex> send_lock(session->send_mutex);
            session->active.store(false);
            ::shutdown(session->fd, SHUT_RDWR);
        }
        {
            std::lock_guard<std::mutex> lock(_clients_mutex);
            const auto iterator = _clients.find(session->id);
            if (iterator != _clients.end() && iterator->second == session) {
                _clients.erase(iterator);
            }
        }
        if (!session->removal_logged.exchange(true)) {
            print_server_line("[SRV] Client " + std::to_string(session->id) + " Disconnect Successfully.");
        }
        _clients_cv.notify_all();
    }

    std::string online_client_list() {
        std::vector<std::pair<int, std::shared_ptr<ClientSession>>> ordered{};
        {
            std::lock_guard<std::mutex> lock(_clients_mutex);
            ordered.reserve(_clients.size());
            for (const auto &[id, session] : _clients) {
                ordered.emplace_back(id, session);
            }
        }
        std::sort(
            ordered.begin(), ordered.end(), [](const auto &lhs, const auto &rhs) { return lhs.first < rhs.first; });

        std::ostringstream output{};
        bool first = true;
        for (const auto &[id, session] : ordered) {
            if (!session->active.load()) {
                continue;
            }
            char ip[INET_ADDRSTRLEN]{};
            if (inet_ntop(AF_INET, &session->peer.sin_addr, ip, sizeof(ip)) == nullptr) {
                continue;
            }
            if (!first) {
                output << '\n';
            }
            first = false;
            output << id << '$' << ip << '$' << ntohs(session->peer.sin_port);
        }
        return output.str();
    }

    void stop_all() {
        std::vector<std::shared_ptr<ClientSession>> sessions{};
        {
            std::lock_guard<std::mutex> lock(_clients_mutex);
            sessions.reserve(_clients.size());
            for (const auto &[id, session] : _clients) {
                (void)id;
                sessions.push_back(session);
            }
        }
        for (const auto &session : sessions) {
            std::lock_guard<std::mutex> send_lock(session->send_mutex);
            session->active.store(false);
            ::shutdown(session->fd, SHUT_RDWR);
        }
    }

    bool wait_for_empty(const std::chrono::milliseconds timeout) {
        std::unique_lock<std::mutex> lock(_clients_mutex);
        return _clients_cv.wait_for(lock, timeout, [this] { return _clients.empty(); });
    }

    void serve_client(const std::shared_ptr<ClientSession> &session) {
        MessageParser parser{};
        char buffer[4096];
        bool registered = false;
        bool should_continue = true;

        while (should_continue && g_running.load()) {
            const ssize_t received = ::recv(session->fd, buffer, sizeof(buffer), 0);
            if (!should_continue || !g_running.load()) {
                break;
            }
            if (received == 0) {
                break;
            }
            if (received < 0) {
                if (errno == EINTR) {
                    continue;
                }
                break;
            }

            parser.append(buffer, static_cast<std::size_t>(received));
            Message request{};
            while (should_continue && parser.pop_message(request)) {
                if (!registered) {
                    if (request.type != MessageType::Connect) {
                        should_continue = send_to(session, MessageType::Invalid, "首条请求必须为 CONNECT");
                        continue;
                    }
                    if (!request.payload.empty()) {
                        should_continue = send_to(session, MessageType::Invalid, "CONNECT 请求负载必须为空");
                        continue;
                    }

                    const int client_id = register_client(session);
                    registered = true;
                    print_server_line("[SRV] Client " + std::to_string(client_id) + " connect successfully!");
                    if (!send_to(session, MessageType::Connect, std::to_string(client_id))) {
                        should_continue = false;
                        continue;
                    }
                    print_server_line("[SRV] Client ID returned.");
                    continue;
                }

                should_continue = handle_request(session, request);
            }
        }

        if (registered) {
            remove_client(session);
        }
    }

  private:
    bool handle_request(const std::shared_ptr<ClientSession> &session, const Message &request) {
        switch (request.type) {
            case MessageType::Time:
                return handle_time_request(session, request);
            case MessageType::Name:
                return handle_name_request(session, request);
            case MessageType::List:
                return handle_list_request(session, request);
            case MessageType::Message:
                return handle_forward_request(session, request);
            case MessageType::Disconnect:
                if (!request.payload.empty()) {
                    return send_invalid(session, "DISCONNECT 请求负载必须为空");
                }
                print_server_line("[SRV] Client " + std::to_string(session->id) + " requested disconnect.");
                return false;
            case MessageType::Connect:
                return send_invalid(session, "连接已经完成注册，不能重复发送 CONNECT");
            case MessageType::Signal:
            case MessageType::Invalid:
                break;
        }
        return send_invalid(session, "客户端不能发送该类型的请求");
    }

    bool handle_time_request(const std::shared_ptr<ClientSession> &session, const Message &request) {
        if (!request.payload.empty()) {
            return send_invalid(session, "TIME 请求负载必须为空");
        }
        print_server_line("[SRV] Receive a TIME request from client " + std::to_string(session->id));
        const std::string current_time = current_time_string();
        if (current_time.empty() || !send_to(session, MessageType::Time, current_time)) {
            return false;
        }
        print_server_line("[SRV] Time Sending Back Successfully.");
        return true;
    }

    bool handle_name_request(const std::shared_ptr<ClientSession> &session, const Message &request) {
        if (!request.payload.empty()) {
            return send_invalid(session, "NAME 请求负载必须为空");
        }
        print_server_line("[SRV] Receive a NAME request from client " + std::to_string(session->id));
        const std::string host_name = host_name_string();
        if (host_name.empty() || !send_to(session, MessageType::Name, host_name)) {
            return false;
        }
        print_server_line("[SRV] Name Sending Back Successfully.");
        return true;
    }

    bool handle_list_request(const std::shared_ptr<ClientSession> &session, const Message &request) {
        if (!request.payload.empty()) {
            return send_invalid(session, "LIST 请求负载必须为空");
        }
        print_server_line("[SRV] Receive a LIST request from client " + std::to_string(session->id));
        const std::string clients = online_client_list();
        if (clients.size() > lab6::kMaxPayloadSize) {
            return send_invalid(session, "在线客户端列表超过协议长度上限");
        }
        if (!send_to(session, MessageType::List, clients)) {
            return false;
        }
        print_server_line("[SRV] List Sending Back Successfully.");
        return true;
    }

    bool handle_forward_request(const std::shared_ptr<ClientSession> &session, const Message &request) {
        const std::size_t separator = request.payload.find('$');
        if (separator == std::string::npos) {
            return send_invalid(session, "MESSAGE 请求格式应为 目标ID$内容");
        }

        int target_id = 0;
        if (!parse_positive_id(request.payload.substr(0, separator), target_id)) {
            return send_invalid(session, "目标客户端编号无效");
        }
        const std::string content = request.payload.substr(separator + 1);
        const std::string sender_id = std::to_string(session->id);
        const std::string signal_payload = sender_id + "$" + content;
        if (signal_payload.size() > lab6::kMaxPayloadSize) {
            return send_invalid(session, "转发后的消息超过协议长度上限");
        }

        print_server_line("[SRV] Receive a MESSAGE request from client " + sender_id);
        const std::shared_ptr<ClientSession> target = find_client(target_id);
        if (!target || !send_to(target, MessageType::Signal, signal_payload)) {
            if (target) {
                remove_client(target);
            }
            return send_invalid(session, "目标客户端当前不在线");
        }

        if (!send_to(session, MessageType::Message, "")) {
            return false;
        }
        print_server_line("[SRV] Message Sending Success");
        return true;
    }

    bool send_invalid(const std::shared_ptr<ClientSession> &session, const std::string &reason) {
        return send_to(session, MessageType::Invalid, reason);
    }

    std::mutex _clients_mutex{};
    std::condition_variable _clients_cv{};
    std::unordered_map<int, std::shared_ptr<ClientSession>> _clients{};
    int _next_id{1};
};

int parse_server_port(const char *argument, std::uint16_t &port) {
    if (argument == nullptr) {
        port = lab6::kServerPort;
        return 0;
    }
    try {
        std::size_t parsed = 0;
        const long value = std::stol(argument, &parsed, 10);
        if (parsed != std::strlen(argument) || value <= 0 || value > std::numeric_limits<std::uint16_t>::max()) {
            return -1;
        }
        port = static_cast<std::uint16_t>(value);
        return 0;
    } catch (const std::exception &) {
        return -1;
    }
}

}  // namespace

int main(int argc, char **argv) {
    if (argc > 2) {
        std::cerr << "Usage: " << argv[0] << " [port]" << std::endl;
        return 1;
    }

    std::uint16_t port = lab6::kServerPort;
    if (parse_server_port(argc == 2 ? argv[1] : nullptr, port) != 0) {
        std::cerr << "Invalid port number" << std::endl;
        return 1;
    }

    print_server_line("[SRV] Server Building");
    const int listen_fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd < 0) {
        print_server_line(system_error_text("[SRV] Failed to create socket"));
        return 1;
    }

    const int reuse = 1;
    if (setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse)) < 0) {
        print_server_line(system_error_text("[SRV] Failed to configure socket"));
        ::close(listen_fd);
        return 1;
    }

    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_port = htons(port);
    local.sin_addr.s_addr = htonl(INADDR_ANY);
    if (::bind(listen_fd, reinterpret_cast<const sockaddr *>(&local), sizeof(local)) < 0) {
        print_server_line(system_error_text("[SRV] Failed to bind port " + std::to_string(port)));
        ::close(listen_fd);
        return 1;
    }
    if (::listen(listen_fd, kListenBacklog) < 0) {
        print_server_line(system_error_text("[SRV] Failed to listen"));
        ::close(listen_fd);
        return 1;
    }

    struct sigaction action {};
    action.sa_handler = handle_signal;
    sigemptyset(&action.sa_mask);
    sigaction(SIGINT, &action, nullptr);
    sigaction(SIGTERM, &action, nullptr);

    auto state = std::make_shared<ServerState>();
    print_server_line("[SRV] Server Build Successfully.");
    print_server_line("[SRV] Waiting for packs.");

    while (!g_stop_requested && g_running.load()) {
        sockaddr_in peer{};
        socklen_t peer_length = sizeof(peer);
        const int client_fd = ::accept(listen_fd, reinterpret_cast<sockaddr *>(&peer), &peer_length);
        if (client_fd < 0) {
            if (errno == EINTR && !g_stop_requested && g_running.load()) {
                continue;
            }
            if (g_stop_requested || !g_running.load()) {
                break;
            }
            print_server_line(system_error_text("[SRV] Failed to accept client"));
            continue;
        }

        const auto session = std::make_shared<ClientSession>(client_fd, peer);
        std::thread([state, session] { state->serve_client(session); }).detach();
    }

    g_running.store(false);
    ::close(listen_fd);
    state->stop_all();
    state->wait_for_empty(std::chrono::seconds(2));
    return 0;
}
