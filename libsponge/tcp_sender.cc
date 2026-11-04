#include "tcp_sender.hh"

#include "tcp_config.hh"

#include <algorithm>
#include <random>

using namespace std;

//! \param[in] capacity the capacity of the outgoing byte stream
//! \param[in] retx_timeout the initial amount of time to wait before retransmitting the oldest outstanding segment
//! \param[in] fixed_isn the Initial Sequence Number to use, if set (otherwise uses a random ISN)
TCPSender::TCPSender(const size_t capacity, const uint16_t retx_timeout, const std::optional<WrappingInt32> fixed_isn)
    : _isn(fixed_isn.value_or(WrappingInt32{random_device()()}))
    , _initial_retransmission_timeout{retx_timeout}
    , _stream(capacity)
    , _retransmission_timeout{retx_timeout} {}


//! \brief create and send segments to fill as much of the window as possible
void TCPSender::fill_window() {
    while (true) {
        // A zero window is treated as one byte of space only while probing.
        const size_t effective_window = _window_size == 0 ? 1 : _window_size;
        if (_bytes_in_flight >= effective_window) {
            return;
        }

        const size_t available = effective_window - _bytes_in_flight;
        const bool send_syn = !_syn_sent;
        const size_t syn_space = send_syn ? 1 : 0;

        size_t payload_size = std::min(available - syn_space, TCPConfig::MAX_PAYLOAD_SIZE);
        payload_size = std::min(payload_size, _stream.buffer_size());

        std::string payload = _stream.read(payload_size);
        const bool send_fin = !_fin_sent && _stream.eof() && syn_space + payload.size() < available;

        if (!send_syn && payload.empty() && !send_fin) {
            return;
        }

        TCPSegment segment;
        segment.header().seqno = next_seqno();
        segment.header().syn = send_syn;
        segment.header().fin = send_fin;
        segment.payload() = Buffer{std::move(payload)};

        const size_t length = segment.length_in_sequence_space();
        _outstanding_segments.push(OutstandingSegment{_next_seqno, segment});
        _bytes_in_flight += length;
        _next_seqno += length;
        _syn_sent = _syn_sent || send_syn;
        _fin_sent = _fin_sent || send_fin;

        if (!_timer_running) {
            _timer_running = true;
            _time_since_last_tick = 0;
        }

        _segments_out.push(std::move(segment));
    }
}

size_t TCPSender::bytes_in_flight() const { 
    return _bytes_in_flight; 
}

unsigned int TCPSender::consecutive_retransmissions() const { 
    return _consecutive_retransmissions; 
}

//! \param[in] ms_since_last_tick the number of milliseconds since the last call to this method
void TCPSender::tick(const size_t ms_since_last_tick) {
    if (!_timer_running || _outstanding_segments.empty()) {
        return;
    }

    _time_since_last_tick += ms_since_last_tick;
    if (_time_since_last_tick < _retransmission_timeout) {
        return;
    }

    _segments_out.push(_outstanding_segments.front().segment);
    _time_since_last_tick = 0;

    if (_window_size > 0) {
        ++_consecutive_retransmissions;
        _retransmission_timeout *= 2;
    }
}

//! \param ackno The remote receiver's ackno (acknowledgment number)
//! \param window_size The remote receiver's advertised window size
void TCPSender::ack_received(const WrappingInt32 ackno, const uint16_t window_size) {
    const uint64_t absolute_ackno = unwrap(ackno, _isn, _next_seqno);
    if (absolute_ackno > _next_seqno) {
        return;
    }

    const bool acknowledged_new_data = absolute_ackno > _last_ack_absolute;
    _last_ack_absolute = std::max(_last_ack_absolute, absolute_ackno);
    _window_size = window_size;

    while (!_outstanding_segments.empty()) {
        const OutstandingSegment &oldest = _outstanding_segments.front();
        const size_t length = oldest.segment.length_in_sequence_space();
        if (absolute_ackno < oldest.absolute_seqno || absolute_ackno - oldest.absolute_seqno < length) {
            break;
        }

        _bytes_in_flight -= length;
        _outstanding_segments.pop();
    }

    if (acknowledged_new_data) {
        _consecutive_retransmissions = 0;
        _retransmission_timeout = _initial_retransmission_timeout;
        _time_since_last_tick = 0;
        _timer_running = !_outstanding_segments.empty();
    }

    fill_window();
}

void TCPSender::send_empty_segment() {
    TCPSegment segment;
    segment.header().seqno = next_seqno();
    _segments_out.push(std::move(segment));
}
