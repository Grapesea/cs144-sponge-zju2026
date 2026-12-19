#include "func.h"

#include <algorithm>
#include <cctype>
#include <iostream>
#include <limits>
#include <sstream>
#include <string>

namespace {

using lab6::ClientConnection;
using lab6::Message;
using lab6::MessageType;

std::string trim(const std::string &text) {
    const auto first =
        std::find_if_not(text.begin(), text.end(), [](const unsigned char ch) { return std::isspace(ch) != 0; });
    const auto last = std::find_if_not(text.rbegin(), text.rend(), [](const unsigned char ch) {
                          return std::isspace(ch) != 0;
                      }).base();
    if (first >= last) {
        return {};
    }
    return std::string(first, last);
}

bool read_line(const std::string &prompt, std::string &value, const bool trim_result = true) {
    lab6::PrintPrompt(prompt);
    if (!std::getline(std::cin, value)) {
        return false;
    }
    if (trim_result) {
        value = trim(value);
    } else if (!value.empty() && value.back() == '\r') {
        value.pop_back();
    }
    return true;
}

bool parse_integer(const std::string &text, const int minimum, const int maximum, int &value) {
    if (text.empty()) {
        return false;
    }
    try {
        std::size_t parsed = 0;
        const long candidate = std::stol(text, &parsed, 10);
        if (parsed != text.size() || candidate < minimum || candidate > maximum) {
            return false;
        }
        value = static_cast<int>(candidate);
        return true;
    } catch (const std::exception &) {
        return false;
    }
}

void print_menu() {
    lab6::PrintLine("[SYS] Nice to meet you, dear client! (^_~)");
    lab6::PrintLine("[SYS] Welcome to use my communication service.");
    lab6::PrintLine("[SYS] Please choose one from the following services:");
    lab6::PrintLine("");
    lab6::PrintLine("[HELP]");
    lab6::PrintLine("connect     Try to connect to the server.");
    lab6::PrintLine("time        Get the server time.");
    lab6::PrintLine("name        Get the server host name.");
    lab6::PrintLine("list        List connected clients.");
    lab6::PrintLine("message     Send a message to another client.");
    lab6::PrintLine("disconnect  Disconnect from the server.");
    lab6::PrintLine("exit        Exit from this communication.");
    lab6::PrintLine("");
}

bool require_connection(const ClientConnection &connection) {
    if (connection.is_connected()) {
        return true;
    }
    lab6::PrintLine("[SYS] You are not connected to a server.");
    return false;
}

bool print_response_error(const Message &response, const std::string &fallback) {
    if (response.type == MessageType::Invalid) {
        lab6::PrintLine("[SYS] " + (response.payload.empty() ? fallback : response.payload));
        return true;
    }
    return false;
}

void handle_connect(ClientConnection &connection) {
    if (connection.is_connected()) {
        lab6::PrintLine("[SYS] You have already connected as client " + std::to_string(connection.client_id()) + ".");
        return;
    }

    std::string server_ip{};
    std::string port_text{};
    lab6::PrintLine("[CONNECT]");
    lab6::PrintLine("[SYS] Please enter the IP address and port you want to connect to.");
    if (!read_line("[CLI] IP address [127.0.0.1]: ", server_ip)) {
        return;
    }
    if (server_ip.empty()) {
        server_ip = "127.0.0.1";
    }
    if (!read_line("[CLI] Port number [" + std::to_string(lab6::kServerPort) + "]: ", port_text)) {
        return;
    }

    int port = lab6::kServerPort;
    if (!port_text.empty() && !parse_integer(port_text, 1, 65535, port)) {
        lab6::PrintLine("[SYS] Port number must be between 1 and 65535.");
        return;
    }

    lab6::PrintLine("[SYS] Connecting ...");
    int client_id = -1;
    std::string error{};
    if (!connection.connect(server_ip, static_cast<std::uint16_t>(port), client_id, error)) {
        lab6::PrintLine("[SYS] Connection Failed: " + error);
        return;
    }
    lab6::PrintLine("[SYS] Connection Success!");
    lab6::PrintLine("[SYS] Your Client ID is " + std::to_string(client_id));
}

void handle_time(ClientConnection &connection) {
    if (!require_connection(connection)) {
        return;
    }
    lab6::PrintLine("[TIME]");
    Message response{};
    std::string error{};
    if (!connection.request(MessageType::Time, "", response, error)) {
        lab6::PrintLine("[SYS] Failed to get time: " + error);
        return;
    }
    if (print_response_error(response, "The server rejected the TIME request.")) {
        return;
    }
    if (response.type != MessageType::Time || response.payload.empty()) {
        lab6::PrintLine("[SYS] Failed to get time: unexpected response type.");
        return;
    }
    lab6::PrintLine("[SYS] Request Sending Success");
    lab6::PrintLine("[SYS] Current Time is: " + response.payload);
}

void handle_name(ClientConnection &connection) {
    if (!require_connection(connection)) {
        return;
    }
    lab6::PrintLine("[NAME]");
    Message response{};
    std::string error{};
    if (!connection.request(MessageType::Name, "", response, error)) {
        lab6::PrintLine("[SYS] Failed to get host name: " + error);
        return;
    }
    if (print_response_error(response, "The server rejected the NAME request.")) {
        return;
    }
    if (response.type != MessageType::Name || response.payload.empty()) {
        lab6::PrintLine("[SYS] Failed to get host name: unexpected response type.");
        return;
    }
    lab6::PrintLine("[SYS] Request Sending Success");
    lab6::PrintLine("[SYS] Server Host Name is: " + response.payload);
}

void handle_list(ClientConnection &connection) {
    if (!require_connection(connection)) {
        return;
    }
    lab6::PrintLine("[LIST]");
    Message response{};
    std::string error{};
    if (!connection.request(MessageType::List, "", response, error)) {
        lab6::PrintLine("[SYS] Failed to get client list: " + error);
        return;
    }
    if (print_response_error(response, "The server rejected the LIST request.")) {
        return;
    }
    if (response.type != MessageType::List) {
        lab6::PrintLine("[SYS] Failed to get client list: unexpected response type.");
        return;
    }

    lab6::PrintLine("[SYS] Request Sending Success");
    lab6::PrintLine("[SYS] Online clients (ID / IPv4 Address / Port):");
    if (response.payload.empty()) {
        lab6::PrintLine("(none)");
        return;
    }

    std::istringstream rows(response.payload);
    std::string row{};
    bool parsed_any = false;
    while (std::getline(rows, row)) {
        const std::size_t first = row.find('$');
        const std::size_t second = first == std::string::npos ? std::string::npos : row.find('$', first + 1);
        if (first == std::string::npos || second == std::string::npos ||
            row.find('$', second + 1) != std::string::npos) {
            lab6::PrintLine("[SYS] Warning: malformed client record received.");
            continue;
        }
        lab6::PrintLine(row.substr(0, first) + "  " + row.substr(first + 1, second - first - 1) + "  " +
                        row.substr(second + 1));
        parsed_any = true;
    }
    if (!parsed_any) {
        lab6::PrintLine("(none)");
    }
}

void handle_message(ClientConnection &connection) {
    if (!require_connection(connection)) {
        return;
    }
    lab6::PrintLine("[MESSAGE]");
    lab6::PrintLine("[SYS] Please enter another client's ID and the message (only one line).");

    std::string target_text{};
    std::string content{};
    if (!read_line("[CLI] Client ID: ", target_text) || !read_line("[CLI] Message: ", content, false)) {
        return;
    }
    int target_id = 0;
    if (!parse_integer(target_text, 1, std::numeric_limits<int>::max(), target_id)) {
        lab6::PrintLine("[SYS] Client ID must be a positive integer.");
        return;
    }

    Message response{};
    std::string error{};
    if (!connection.request(MessageType::Message, std::to_string(target_id) + "$" + content, response, error)) {
        lab6::PrintLine("[SYS] Message Sending Failed: " + error);
        return;
    }
    if (print_response_error(response, "Message Sending Failed")) {
        return;
    }
    if (response.type != MessageType::Message || !response.payload.empty()) {
        lab6::PrintLine("[SYS] Message Sending Failed: unexpected response.");
        return;
    }
    lab6::PrintLine("[SYS] Message Sending Success.");
}

void handle_disconnect(ClientConnection &connection, const bool quiet = false) {
    if (!quiet) {
        lab6::PrintLine("[DISCONNECT]");
    }
    if (!connection.is_connected() && connection.client_id() < 0) {
        if (!quiet) {
            lab6::PrintLine("[SYS] You are not connected to a server.");
        }
        return;
    }
    if (connection.disconnect()) {
        if (!quiet) {
            lab6::PrintLine("[SYS] Disconnection Success");
        }
    } else if (!quiet) {
        lab6::PrintLine("[SYS] Disconnection Failed");
    }
}

void handle_batch(ClientConnection &connection) {
    if (!require_connection(connection)) {
        return;
    }
    lab6::PrintLine("[BATCH TIME]");
    std::string count_text{};
    if (!read_line("[CLI] Request count [100]: ", count_text)) {
        return;
    }
    int count = 100;
    if (!count_text.empty() && !parse_integer(count_text, 1, 100000, count)) {
        lab6::PrintLine("[SYS] Request count must be between 1 and 100000.");
        return;
    }

    int sent = 0;
    int valid = 0;
    int invalid = 0;
    std::string error{};
    if (!connection.batch_time(count, 10000, sent, valid, invalid, error)) {
        lab6::PrintLine("[SYS] Batch test failed: " + error);
    }
    lab6::PrintLine("[SYS] Sent TIME requests: " + std::to_string(sent));
    lab6::PrintLine("[SYS] Valid TIME responses: " + std::to_string(valid));
    lab6::PrintLine("[SYS] Invalid responses: " + std::to_string(invalid));
}

}  // namespace

int main() {
    ClientConnection connection{};
    print_menu();

    std::string command{};
    while (true) {
        if (!read_line("[CLI] Your command: ", command)) {
            lab6::PrintLine("");
            if (connection.is_connected()) {
                handle_disconnect(connection, true);
            }
            break;
        }

        if (command.empty()) {
            continue;
        }
        if (command == "connect") {
            handle_connect(connection);
        } else if (command == "time") {
            handle_time(connection);
        } else if (command == "name") {
            handle_name(connection);
        } else if (command == "list") {
            handle_list(connection);
        } else if (command == "message") {
            handle_message(connection);
        } else if (command == "disconnect") {
            handle_disconnect(connection);
        } else if (command == "batch") {
            handle_batch(connection);
        } else if (command == "help") {
            print_menu();
        } else if (command == "exit" || command == "quit") {
            if (connection.is_connected()) {
                handle_disconnect(connection, true);
            }
            lab6::PrintLine("[SYS] Exit Successfully.");
            break;
        } else {
            lab6::PrintLine("[SYS] Unknown command. Type help to see the available commands.");
        }
    }
    return 0;
}
