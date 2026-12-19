#include "func.h"

#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <limits>
#include <netinet/in.h>
#include <poll.h>
#include <sstream>
#include <sys/socket.h>
#include <unistd.h>

namespace lab6 {
namespace {

std::mutex g_output_mutex{};

bool connect_with_timeout(const int fd, const sockaddr_in &remote, const int timeout_ms) {
    const int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
        return false;
    }

    int result = ::connect(fd, reinterpret_cast<const sockaddr *>(&remote), sizeof(remote));
    if (result == 0) {
        return fcntl(fd, F_SETFL, flags) == 0;
    }
    if (errno != EINPROGRESS) {
        return false;
    }

    pollfd event{};
    event.fd = fd;
    event.events = POLLOUT;
    do {
        result = ::poll(&event, 1, timeout_ms);
    } while (result < 0 && errno == EINTR);
    if (result <= 0) {
        if (result == 0) {
            errno = ETIMEDOUT;
        }
        return false;
    }

    int socket_error = 0;
    socklen_t error_length = sizeof(socket_error);
    if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &socket_error, &error_length) < 0) {
        return false;
    }
    if (socket_error != 0) {
        errno = socket_error;
        return false;
    }
    return fcntl(fd, F_SETFL, flags) == 0;
}

std::string system_error_text(const std::string &prefix) { return prefix + ": " + std::strerror(errno); }

bool parse_positive_int(const std::string &text, int &value) {
    if (text.empty()) {
        return false;
    }
    try {
        std::size_t parsed = 0;
        const long candidate = std::stol(text, &parsed, 10);
        if (parsed != text.size() || candidate <= 0 || candidate > std::numeric_limits<int>::max()) {
            return false;
        }
        value = static_cast<int>(candidate);
        return true;
    } catch (const std::exception &) {
        return false;
    }
}

}  // namespace

void PrintLine(const std::string &text) {
    std::lock_guard<std::mutex> lock(g_output_mutex);
    std::cout << text << std::endl;
}

void PrintPrompt(const std::string &text) {
    std::lock_guard<std::mutex> lock(g_output_mutex);
    std::cout << text << std::flush;
}

ClientConnection::~ClientConnection() { finish_transport(); }

bool ClientConnection::connect(const std::string &server_ip,
                               const std::uint16_t port,
                               int &client_id,
                               std::string &error,
                               const int timeout_ms) {
    finish_transport();
    client_id = -1;
    if (port == 0) {
        error = "端口必须位于 1 到 65535 之间";
        return false;
    }

    sockaddr_in remote{};
    remote.sin_family = AF_INET;
    remote.sin_port = htons(port);
    if (inet_pton(AF_INET, server_ip.c_str(), &remote.sin_addr) != 1) {
        error = "IPv4 地址格式不正确";
        return false;
    }

    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        error = system_error_text("创建套接字失败");
        return false;
    }
    if (!connect_with_timeout(fd, remote, timeout_ms)) {
        error = system_error_text("连接服务端失败");
        ::close(fd);
        return false;
    }

    _fd.store(fd);
    _client_id.store(-1);
    _stop_requested.store(false);
    _stream_ended.store(false);
    _receiver = std::thread(&ClientConnection::receiver_loop, this, fd);

    Message response{};
    if (!request(MessageType::Connect, "", response, error, timeout_ms)) {
        finish_transport();
        return false;
    }
    if (response.type != MessageType::Connect) {
        error = response.type == MessageType::Invalid ? response.payload : "服务端返回了错误的注册响应";
        finish_transport();
        return false;
    }

    int assigned_id = -1;
    if (!parse_positive_int(response.payload, assigned_id)) {
        error = "服务端返回的客户端编号无效";
        finish_transport();
        return false;
    }

    _client_id.store(assigned_id);
    client_id = assigned_id;
    return true;
}

bool ClientConnection::disconnect() {
    const int fd = _fd.load();
    if (fd < 0 && !_receiver.joinable()) {
        return false;
    }

    if (fd >= 0 && !_stream_ended.load()) {
        std::lock_guard<std::mutex> send_lock(_send_mutex);
        if (!send_message(fd, MessageType::Disconnect, "")) {
            finish_transport();
            return false;
        }
    }

    finish_transport();
    return true;
}

bool ClientConnection::is_connected() const noexcept {
    return _fd.load() >= 0 && !_stream_ended.load() && !_stop_requested.load();
}

bool ClientConnection::request(const MessageType type,
                               const std::string &payload,
                               Message &response,
                               std::string &error,
                               const int timeout_ms) {
    std::lock_guard<std::mutex> request_lock(_request_mutex);
    const int fd = _fd.load();
    if (fd < 0 || _stream_ended.load() || _stop_requested.load()) {
        error = "当前未连接服务端";
        return false;
    }

    {
        std::lock_guard<std::mutex> send_lock(_send_mutex);
        if (!send_message(fd, type, payload)) {
            error = system_error_text("发送请求失败");
            return false;
        }
    }

    std::unique_lock<std::mutex> response_lock(_response_mutex);
    const auto ready = [this] { return !_responses.empty() || _stream_ended.load() || _stop_requested.load(); };
    if (timeout_ms > 0) {
        if (!_response_cv.wait_for(response_lock, std::chrono::milliseconds(timeout_ms), ready)) {
            error = "等待服务端响应超时";
            return false;
        }
    } else {
        _response_cv.wait(response_lock, ready);
    }

    if (_responses.empty()) {
        error = "与服务端的连接已关闭";
        return false;
    }
    response = std::move(_responses.front());
    _responses.pop_front();
    return true;
}

bool ClientConnection::batch_time(const int count,
                                  const int timeout_ms,
                                  int &sent_count,
                                  int &valid_response_count,
                                  int &invalid_response_count,
                                  std::string &error) {
    sent_count = 0;
    valid_response_count = 0;
    invalid_response_count = 0;
    if (count <= 0) {
        error = "批量请求数量必须大于 0";
        return false;
    }

    std::lock_guard<std::mutex> request_lock(_request_mutex);
    const int fd = _fd.load();
    if (fd < 0 || _stream_ended.load() || _stop_requested.load()) {
        error = "当前未连接服务端";
        return false;
    }

    discard_responses();
    {
        std::lock_guard<std::mutex> send_lock(_send_mutex);
        for (int index = 0; index < count; ++index) {
            if (!send_message(fd, MessageType::Time, "")) {
                error = system_error_text("批量发送 TIME 请求失败");
                return false;
            }
            ++sent_count;
        }
    }

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    std::unique_lock<std::mutex> response_lock(_response_mutex);
    while (valid_response_count + invalid_response_count < count) {
        const auto ready = [this] { return !_responses.empty() || _stream_ended.load() || _stop_requested.load(); };
        if (!_response_cv.wait_until(response_lock, deadline, ready)) {
            error = "等待批量 TIME 响应超时";
            return false;
        }
        if (_responses.empty()) {
            error = "批量请求期间连接已关闭";
            return false;
        }

        Message response = std::move(_responses.front());
        _responses.pop_front();
        if (response.type == MessageType::Time && !response.payload.empty()) {
            ++valid_response_count;
        } else {
            ++invalid_response_count;
        }
    }

    return valid_response_count == count && invalid_response_count == 0;
}

void ClientConnection::receiver_loop(const int fd) {
    MessageParser parser{};
    char buffer[4096];
    while (!_stop_requested.load()) {
        const ssize_t received = ::recv(fd, buffer, sizeof(buffer), 0);
        if (received > 0) {
            parser.append(buffer, static_cast<std::size_t>(received));
            Message message{};
            while (parser.pop_message(message)) {
                if (message.type == MessageType::Signal) {
                    const std::size_t separator = message.payload.find('$');
                    if (separator == std::string::npos) {
                        PrintLine("[RECEIVE MESSAGE]");
                        PrintLine("[SYS] Received a malformed signal from the server.");
                    } else {
                        std::ostringstream output{};
                        output << "[RECEIVE MESSAGE]\n";
                        output << "[SYS] Client " << message.payload.substr(0, separator)
                               << " Just Sent A Message to you:\n";
                        output << message.payload.substr(separator + 1);
                        PrintLine(output.str());
                    }
                    continue;
                }

                std::lock_guard<std::mutex> lock(_response_mutex);
                _responses.push_back(std::move(message));
                _response_cv.notify_one();
            }
            continue;
        }
        if (received == 0) {
            break;
        }
        if (errno == EINTR) {
            continue;
        }
        break;
    }

    {
        std::lock_guard<std::mutex> lock(_response_mutex);
        _stream_ended.store(true);
    }
    _response_cv.notify_all();
}

void ClientConnection::discard_responses() {
    std::lock_guard<std::mutex> lock(_response_mutex);
    _responses.clear();
}

void ClientConnection::finish_transport() {
    _stop_requested.store(true);
    const int fd = _fd.exchange(-1);
    if (fd >= 0) {
        ::shutdown(fd, SHUT_RDWR);
    }
    if (_receiver.joinable()) {
        _receiver.join();
    }
    if (fd >= 0) {
        ::close(fd);
    }

    _client_id.store(-1);
    _stream_ended.store(false);
    _stop_requested.store(false);
    discard_responses();
    _response_cv.notify_all();
}

}  // namespace lab6
