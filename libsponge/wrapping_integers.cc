#include "wrapping_integers.hh"

// Dummy implementation of a 32-bit wrapping integer

// For Lab 2, please replace with a real implementation that passes the
// automated checks run by `make check_lab2`.

template <typename... Targs>
void DUMMY_CODE(Targs &&... /* unused */) {}

using namespace std;

//! Transform an "absolute" 64-bit sequence number (zero-indexed) into a WrappingInt32
//! \param n The input absolute 64-bit sequence number
//! \param isn The initial sequence number
WrappingInt32 wrap(uint64_t n, WrappingInt32 isn) {
    return WrappingInt32{isn.raw_value() + static_cast<uint32_t>(n)};
}

//! Transform a WrappingInt32 into an "absolute" 64-bit sequence number (zero-indexed)
//! \param n The relative sequence number
//! \param isn The initial sequence number
//! \param checkpoint A recent absolute 64-bit sequence number
//! \returns the 64-bit sequence number that wraps to `n` and is closest to `checkpoint`
//!
//! \note Each of the two streams of the TCP connection has its own ISN. One stream
//! runs from the local TCPSender to the remote TCPReceiver and has one ISN,
//! and the other stream runs from the remote TCPSender to the local TCPReceiver and
//! has a different ISN.
uint64_t the_nearest(uint64_t c0, uint64_t c1, uint64_t c2, uint64_t checkpoint) {
    const auto distance = [checkpoint](uint64_t candidate) {
        return candidate > checkpoint ? candidate - checkpoint : checkpoint - candidate;
    }; // 用一个lambda函数来优化这个问题

    uint64_t nearest = c0;
    uint64_t nearest_distance = distance(c0);

    if (distance(c1) < nearest_distance) {
        nearest = c1;
        nearest_distance = distance(c1);
    }

    if (distance(c2) < nearest_distance) {
        nearest = c2;
    }

    return nearest;
}

uint64_t unwrap(WrappingInt32 n, WrappingInt32 isn, uint64_t checkpoint) {
    uint32_t remain = n.raw_value() - isn.raw_value();
    const uint64_t div  = 1ULL << 32;
    const uint64_t base = checkpoint - checkpoint % div;

    const uint64_t c0 = base + remain;
    const uint64_t c1 = (c0 + div > UINT64_MAX) ? c0 : (c0 + div);
    const uint64_t c2 = c0 >= div ? c0 - div : c0;

    return the_nearest(c0, c1, c2, checkpoint);
}
