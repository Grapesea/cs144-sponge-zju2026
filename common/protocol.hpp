#ifndef LAB6_COMMON_PROTOCOL_HPP
#define LAB6_COMMON_PROTOCOL_HPP

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <string>
#include <sys/socket.h>

namespace lab6 {

constexpr std::uint16_t kServerPort = 4505;
constexpr std::size_t kHeaderSize = 3;
constexpr std::size_t kMaxPayloadSize = 65535;

enum class MessageType : std::uint8_t {
    Invalid = 0,
    Connect = 1,
    Signal = 2,
    Time = 3,
    Name = 4,
    List = 5,
    Message = 6,
    Disconnect = 7,
};

struct Message {
    MessageType type{MessageType::Invalid};
    std::string payload{};
};

inline bool send_all(const int fd, const char *data, std::size_t length) {
    std::size_t sent = 0;
    while (sent < length) {
        const ssize_t result = ::send(fd, data + sent, length - sent, MSG_NOSIGNAL);
        if (result > 0) {
            sent += static_cast<std::size_t>(result);
            continue;
        }
        if (result < 0 && errno == EINTR) {
            continue;
        }
        return false;
    }
    return true;
}

inline bool send_message(const int fd, const MessageType type, const std::string &payload) {
    if (payload.size() > kMaxPayloadSize) {
        errno = EMSGSIZE;
        return false;
    }

    std::string frame(kHeaderSize + payload.size(), '\0');
    frame[0] = static_cast<char>(static_cast<std::uint8_t>(type));
    frame[1] = static_cast<char>((payload.size() >> 8U) & 0xffU);
    frame[2] = static_cast<char>(payload.size() & 0xffU);
    if (!payload.empty()) {
        frame.replace(kHeaderSize, payload.size(), payload);
    }
    return send_all(fd, frame.data(), frame.size());
}

class MessageParser {
  public:
    void append(const char *data, const std::size_t length) {
        if (length > 0) {
            _buffer.append(data, length);
        }
    }

    bool pop_message(Message &message) {
        if (_buffer.size() < kHeaderSize) {
            return false;
        }

        const auto raw_type = static_cast<std::uint8_t>(_buffer[0]);
        const auto high = static_cast<std::uint8_t>(_buffer[1]);
        const auto low = static_cast<std::uint8_t>(_buffer[2]);
        const std::size_t payload_length = (static_cast<std::size_t>(high) << 8U) | low;
        if (_buffer.size() < kHeaderSize + payload_length) {
            return false;
        }

        message.type = static_cast<MessageType>(raw_type);
        message.payload.assign(_buffer.data() + kHeaderSize, payload_length);
        _buffer.erase(0, kHeaderSize + payload_length);
        return true;
    }

    [[nodiscard]] std::size_t buffered_size() const noexcept { return _buffer.size(); }

  private:
    std::string _buffer{};
};

}  // namespace lab6

#endif
