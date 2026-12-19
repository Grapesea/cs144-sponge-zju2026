#ifndef LAB6_CLIENT_FUNC_H
#define LAB6_CLIENT_FUNC_H

#include "../common/protocol.hpp"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <thread>

namespace lab6 {

void PrintLine(const std::string &text);
void PrintPrompt(const std::string &text);

class ClientConnection {
  public:
    ClientConnection() = default;
    ClientConnection(const ClientConnection &) = delete;
    ClientConnection &operator=(const ClientConnection &) = delete;
    ~ClientConnection();

    bool connect(const std::string &server_ip,
                 std::uint16_t port,
                 int &client_id,
                 std::string &error,
                 int timeout_ms = 5000);
    bool disconnect();

    [[nodiscard]] bool is_connected() const noexcept;
    [[nodiscard]] int client_id() const noexcept { return _client_id.load(); }

    bool request(MessageType type,
                 const std::string &payload,
                 Message &response,
                 std::string &error,
                 int timeout_ms = 5000);

    bool batch_time(int count,
                    int timeout_ms,
                    int &sent_count,
                    int &valid_response_count,
                    int &invalid_response_count,
                    std::string &error);

  private:
    void receiver_loop(int fd);
    void discard_responses();
    void finish_transport();

    std::atomic<int> _fd{-1};
    std::atomic<int> _client_id{-1};
    std::atomic<bool> _stop_requested{false};
    std::atomic<bool> _stream_ended{false};
    std::thread _receiver{};

    std::mutex _request_mutex{};
    std::mutex _send_mutex{};
    std::mutex _response_mutex{};
    std::condition_variable _response_cv{};
    std::deque<Message> _responses{};
};

}  // namespace lab6

#endif
