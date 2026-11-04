#include "tcp_receiver.hh"

// Dummy implementation of a TCP receiver

// For Lab 2, please replace with a real implementation that passes the
// automated checks run by `make check_lab2`.

template <typename... Targs>
void DUMMY_CODE(Targs &&... /* unused */) {}

using namespace std;

void TCPReceiver::segment_received(const TCPSegment &seg) {
    if (!_isn.has_value()) {
        if (!seg.header().syn)
            return;
        _isn = seg.header().seqno;
    }
    auto checkpoint = 1 + stream_out().bytes_written();
    auto absolute_seqno = unwrap(seg.header().seqno, _isn.value(), checkpoint);

    const uint64_t stream_index = absolute_seqno - 1 + (seg.header().syn ? 1 : 0);
    _reassembler.push_substring(seg.payload().copy(), stream_index, seg.header().fin);
}

optional<WrappingInt32> TCPReceiver::ackno() const {
    if (!_isn.has_value()) {
        return nullopt;
    }

    uint64_t absolute_ackno = 1 + stream_out().bytes_written();
    if (stream_out().input_ended()) {
        ++absolute_ackno;
    }

    return wrap(absolute_ackno, _isn.value());
}

size_t TCPReceiver::window_size() const {
    return _capacity - stream_out().buffer_size();
}
