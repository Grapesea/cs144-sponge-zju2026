#include "tcp_connection.hh"

#include <algorithm>
#include <iostream>
#include <limits>

using namespace std;

size_t TCPConnection::remaining_outbound_capacity() const { return _sender.stream_in().remaining_capacity(); }

size_t TCPConnection::bytes_in_flight() const { return _sender.bytes_in_flight(); }

size_t TCPConnection::unassembled_bytes() const { return _receiver.unassembled_bytes(); }

size_t TCPConnection::time_since_last_segment_received() const { return _time_since_last_segment_received; }

void TCPConnection::_send_segments() {
    while (!_sender.segments_out().empty()) {
        TCPSegment seg = std::move(_sender.segments_out().front());
        _sender.segments_out().pop();

        if (_receiver.ackno().has_value()) {
            seg.header().ack = true;
            seg.header().ackno = _receiver.ackno().value();
        }

        const size_t max_win = numeric_limits<uint16_t>::max();
        seg.header().win = static_cast<uint16_t>(min(_receiver.window_size(), max_win));
        _segments_out.push(std::move(seg));
    }
}

void TCPConnection::_unclean_shutdown(const bool send_rst) {
    _receiver.stream_out().set_error();
    _sender.stream_in().set_error();
    _linger_after_streams_finish = false;
    _is_active = false;

    if (send_rst) {
        while (!_sender.segments_out().empty()) {
            _sender.segments_out().pop();
        }
        _sender.send_empty_segment();
        TCPSegment rst_seg = std::move(_sender.segments_out().front());
        _sender.segments_out().pop();

        rst_seg.header().rst = true;
        if (_receiver.ackno().has_value()) {
            rst_seg.header().ack = true;
            rst_seg.header().ackno = _receiver.ackno().value();
        }
        const size_t max_win = numeric_limits<uint16_t>::max();
        rst_seg.header().win = static_cast<uint16_t>(min(_receiver.window_size(), max_win));
        _segments_out.push(std::move(rst_seg));
    }
}

void TCPConnection::_check_clean_shutdown() {
    if (!_is_active) {
        return;
    }

    const bool inbound_done = _receiver.stream_out().input_ended();
    const bool outbound_done = _sender.stream_in().eof() &&
                               (_sender.next_seqno_absolute() == _sender.stream_in().bytes_written() + 2) &&
                               (_sender.bytes_in_flight() == 0);

    if (inbound_done && outbound_done) {
        if (!_linger_after_streams_finish || _time_since_last_segment_received >= 10 * _cfg.rt_timeout) {
            _is_active = false;
        }
    }
}

void TCPConnection::segment_received(const TCPSegment &seg) {
    if (!_is_active) {
        return;
    }

    _time_since_last_segment_received = 0;

    if (seg.header().rst) {
        _unclean_shutdown(false);
        return;
    }

    _receiver.segment_received(seg);

    if (seg.header().ack && _receiver.ackno().has_value() && _sender.next_seqno_absolute() > 0) {
        _sender.ack_received(seg.header().ackno, seg.header().win);
    }

    // Passive open: in LISTEN state and just received peer's SYN
    if (_receiver.ackno().has_value() && _sender.next_seqno_absolute() == 0) {
        _sender.fill_window();
    }

    const bool keep_alive = _receiver.ackno().has_value() && seg.length_in_sequence_space() == 0 &&
                            seg.header().seqno == _receiver.ackno().value() - 1;
    const bool need_ack = _receiver.ackno().has_value() && (seg.length_in_sequence_space() > 0 || keep_alive);

    if (need_ack && _sender.segments_out().empty()) {
        _sender.send_empty_segment();
    }

    _send_segments();

    // If inbound stream ended before outbound FIN was sent, no need to linger after streams finish
    const bool outbound_fin_sent =
        _sender.stream_in().eof() && (_sender.next_seqno_absolute() == _sender.stream_in().bytes_written() + 2);
    if (_receiver.stream_out().input_ended() && !outbound_fin_sent) {
        _linger_after_streams_finish = false;
    }

    _check_clean_shutdown();
}

bool TCPConnection::active() const { return _is_active; }

size_t TCPConnection::write(const string &data) {
    if (!_is_active) {
        return 0;
    }

    const size_t written = _sender.stream_in().write(data);
    if (_sender.next_seqno_absolute() > 0) {
        _sender.fill_window();
        _send_segments();
    }
    return written;
}

//! \param[in] ms_since_last_tick number of milliseconds since the last call to this method
void TCPConnection::tick(const size_t ms_since_last_tick) {
    if (!_is_active) {
        return;
    }

    _time_since_last_segment_received += ms_since_last_tick;
    _sender.tick(ms_since_last_tick);

    if (_sender.consecutive_retransmissions() > TCPConfig::MAX_RETX_ATTEMPTS) {
        _unclean_shutdown(true);
        return;
    }

    _send_segments();
    _check_clean_shutdown();
}

void TCPConnection::end_input_stream() {
    if (!_is_active) {
        return;
    }

    _sender.stream_in().end_input();
    if (_sender.next_seqno_absolute() > 0) {
        _sender.fill_window();
        _send_segments();
    }
}

void TCPConnection::connect() {
    if (!_is_active) {
        return;
    }

    _sender.fill_window();
    _send_segments();
}

TCPConnection::~TCPConnection() {
    try {
        if (active()) {
            cerr << "Warning: Unclean shutdown of TCPConnection\n";

            // Your code here: need to send a RST segment to the peer
            _unclean_shutdown(true);
        }
    } catch (const exception &e) {
        std::cerr << "Exception destructing TCP FSM: " << e.what() << std::endl;
    }
}
