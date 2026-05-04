#include "rudp_connection.h"

#include <cstdio>
#include <random>

namespace rudp {

RUDPConnection::RUDPConnection(SendCallback send_fn, DataCallback data_fn)
    : send_fn_(std::move(send_fn))
    , data_fn_(std::move(data_fn))
{
    // Generate random initial sequence number (like TCP ISN)
    std::random_device rd;
    std::mt19937 gen(rd());
    std::uniform_int_distribution<uint32_t> dist(0, 1000000);
    local_seq_ = dist(gen);
}

RUDPConnection::~RUDPConnection() = default;

void RUDPConnection::connect() {
    std::lock_guard<std::mutex> lock(mutex_);

    // Send SYN to initiate connection
    auto syn = Packet::make_syn(local_seq_);
    state_ = ConnectionState::SYN_SENT;
    transmit_packet(syn);
    schedule_retransmit(local_seq_);
    local_seq_++;
}

void RUDPConnection::listen() {
    std::lock_guard<std::mutex> lock(mutex_);
    state_ = ConnectionState::CLOSED;
    // Will transition to SYN_RECEIVED when SYN arrives
}

size_t RUDPConnection::send_data(const uint8_t* data, size_t len) {
    std::lock_guard<std::mutex> lock(mutex_);

    if (state_ != ConnectionState::ESTABLISHED) {
        return 0;
    }

    size_t total_sent = 0;

    while (total_sent < len) {
        // Check if window allows sending
        uint32_t effective_win = congestion_.effective_window();
        send_window_.set_window_size(effective_win);

        if (!send_window_.has_space()) {
            // Window full - queue remaining data
            send_queue_.insert(send_queue_.end(),
                             data + total_sent, data + len);
            break;
        }

        // Calculate chunk size
        size_t remaining = len - total_sent;
        size_t chunk_size = std::min(remaining, MAX_PAYLOAD_SIZE);

        // Create and send DATA packet
        auto pkt = Packet::make_data(local_seq_, data + total_sent, chunk_size);
        pkt.header.ack_num = expected_seq_;  // Piggyback ACK

        transmit_packet(pkt);
        send_window_.packet_sent(pkt);
        schedule_retransmit(local_seq_);

        local_seq_++;
        total_sent += chunk_size;
    }

    return total_sent;
}

void RUDPConnection::on_packet_received(const uint8_t* data, size_t len) {
    std::lock_guard<std::mutex> lock(mutex_);

    Packet pkt;
    if (!Packet::deserialize(data, len, pkt)) {
        return;  // Malformed packet, drop silently
    }

    PacketFlags flags = static_cast<PacketFlags>(pkt.header.flags);
    stats_.packets_received++;

    if (has_flag(flags, PacketFlags::SYN) && has_flag(flags, PacketFlags::ACK)) {
        handle_syn_ack(pkt);
    } else if (has_flag(flags, PacketFlags::SYN)) {
        handle_syn(pkt);
    } else if (has_flag(flags, PacketFlags::FIN)) {
        handle_fin(pkt);
    } else if (has_flag(flags, PacketFlags::DATA)) {
        handle_data(pkt);
    } else if (has_flag(flags, PacketFlags::ACK)) {
        handle_ack(pkt);
    }
}

void RUDPConnection::tick(TimePoint now) {
    std::lock_guard<std::mutex> lock(mutex_);

    // Advance timer wheel - fires retransmit callbacks for expired timers
    timer_wheel_.advance(now);

    // Try to drain send queue if window has space
    if (!send_queue_.empty() && send_window_.has_space()) {
        size_t effective_win = congestion_.effective_window();
        send_window_.set_window_size(effective_win);

        while (!send_queue_.empty() && send_window_.has_space()) {
            size_t chunk_size = std::min(send_queue_.size(), MAX_PAYLOAD_SIZE);

            auto pkt = Packet::make_data(local_seq_, send_queue_.data(), chunk_size);
            pkt.header.ack_num = expected_seq_;

            transmit_packet(pkt);
            send_window_.packet_sent(pkt);
            schedule_retransmit(local_seq_);

            local_seq_++;
            send_queue_.erase(send_queue_.begin(),
                            send_queue_.begin() + static_cast<long>(chunk_size));
        }
    }
}

void RUDPConnection::close() {
    std::lock_guard<std::mutex> lock(mutex_);

    if (state_ == ConnectionState::ESTABLISHED) {
        auto fin = Packet::make_fin(local_seq_);
        state_ = ConnectionState::FIN_SENT;
        transmit_packet(fin);
        schedule_retransmit(local_seq_);
        local_seq_++;
    }
}

ConnectionStats RUDPConnection::stats() const {
    std::lock_guard<std::mutex> lock(mutex_);
    ConnectionStats s = stats_;
    s.current_rtt_us = rtt_estimator_.srtt_us();
    s.current_rto_us = rtt_estimator_.rto_us();
    s.current_cwnd = congestion_.effective_window();
    return s;
}

// --- Private methods ---

void RUDPConnection::transmit_packet(Packet& pkt) {
    pkt.send_time = Clock::now();

    auto wire_data = pkt.serialize();
    send_fn_(wire_data.data(), wire_data.size());

    stats_.packets_sent++;
    stats_.bytes_sent += pkt.payload.size();
}

void RUDPConnection::schedule_retransmit(uint32_t seq_num) {
    uint32_t rto = rtt_estimator_.rto_us();
    auto delay = Microseconds(rto);

    timer_wheel_.cancel(seq_num);  // Cancel existing timer if any
    timer_wheel_.schedule(seq_num, delay,
        [this](uint32_t id) { handle_retransmit(id); });
}

void RUDPConnection::handle_retransmit(uint32_t seq_num) {
    auto pkt_opt = send_window_.get_packet(seq_num);
    if (!pkt_opt.has_value()) {
        return;  // Already acknowledged
    }

    Packet& pkt = *pkt_opt;

    if (pkt.retransmit_count >= MAX_RETRANSMISSIONS) {
        // Connection failed
        std::fprintf(stderr, "[RUDP] Max retransmissions reached for seq %u. Connection failed.\n",
                     seq_num);
        state_ = ConnectionState::TERMINATED;
        return;
    }

    // Retransmit
    stats_.retransmissions++;
    stats_.timeouts++;
    send_window_.mark_retransmitted(seq_num, Clock::now());

    // Congestion control: timeout indicates severe loss
    congestion_.on_timeout();
    send_window_.set_window_size(congestion_.effective_window());

    // RTT: exponential backoff
    rtt_estimator_.on_timeout();

    // Re-send the packet
    auto wire_data = pkt.serialize();
    send_fn_(wire_data.data(), wire_data.size());
    stats_.packets_sent++;

    // Reschedule timer with backed-off RTO
    schedule_retransmit(seq_num);
}

void RUDPConnection::send_ack() {
    auto ack = Packet::make_ack(expected_seq_);
    auto wire_data = ack.serialize();
    send_fn_(wire_data.data(), wire_data.size());
    stats_.acks_sent++;
    stats_.packets_sent++;
}

void RUDPConnection::handle_syn(const Packet& pkt) {
    if (state_ != ConnectionState::CLOSED) {
        return;
    }

    // Remember peer's initial sequence
    expected_seq_ = pkt.header.seq_num + 1;

    // Send SYN-ACK
    auto syn_ack = Packet::make_syn_ack(local_seq_, expected_seq_);
    state_ = ConnectionState::SYN_RECEIVED;
    transmit_packet(syn_ack);
    schedule_retransmit(local_seq_);
    local_seq_++;
}

void RUDPConnection::handle_syn_ack(const Packet& pkt) {
    if (state_ != ConnectionState::SYN_SENT) {
        return;
    }

    // Connection established
    expected_seq_ = pkt.header.seq_num + 1;
    state_ = ConnectionState::ESTABLISHED;

    // Cancel SYN retransmit timer
    timer_wheel_.cancel(local_seq_ - 1);

    // ACK the SYN-ACK
    send_ack();

    // Measure RTT from SYN
    auto acked = send_window_.process_ack(pkt.header.ack_num);
    if (!acked.empty()) {
        auto rtt = Clock::now() - acked[0].send_time;
        auto rtt_us = std::chrono::duration_cast<Microseconds>(rtt).count();
        if (rtt_us > 0) {
            rtt_estimator_.add_sample(static_cast<uint32_t>(rtt_us));
        }
    }

    std::fprintf(stderr, "[RUDP] Connection established (sender)\n");
}

void RUDPConnection::handle_data(const Packet& pkt) {
    uint32_t seq = pkt.header.seq_num;

    // Also handle piggybacked ACK
    if (pkt.header.ack_num > 0) {
        // Process the ACK portion
        auto acked = send_window_.process_ack(pkt.header.ack_num);
        for (auto& acked_pkt : acked) {
            timer_wheel_.cancel(acked_pkt.header.seq_num);
            // Measure RTT (only for non-retransmitted packets)
            if (acked_pkt.retransmit_count == 0) {
                auto rtt = Clock::now() - acked_pkt.send_time;
                auto rtt_us = std::chrono::duration_cast<Microseconds>(rtt).count();
                if (rtt_us > 0) {
                    rtt_estimator_.add_sample(static_cast<uint32_t>(rtt_us));
                }
            }
            congestion_.on_ack_received();
        }
    }

    if (seq == expected_seq_) {
        // In-order delivery
        if (data_fn_ && !pkt.payload.empty()) {
            data_fn_(pkt.payload.data(), pkt.payload.size());
        }
        expected_seq_ = seq + 1;
        stats_.bytes_received += pkt.payload.size();

        // If this was from SYN_RECEIVED, transition to ESTABLISHED
        if (state_ == ConnectionState::SYN_RECEIVED) {
            state_ = ConnectionState::ESTABLISHED;
            timer_wheel_.cancel(local_seq_ - 1);  // Cancel SYN-ACK retransmit
            std::fprintf(stderr, "[RUDP] Connection established (receiver)\n");
        }

        // Send ACK
        send_ack();
    } else if (seq > expected_seq_) {
        // Out-of-order: send duplicate ACK (signals gap to sender)
        stats_.duplicate_acks++;
        send_ack();
    }
    // else: seq < expected_seq_ means duplicate, just ACK
    else {
        send_ack();
    }
}

void RUDPConnection::handle_ack(const Packet& pkt) {
    uint32_t ack_num = pkt.header.ack_num;

    if (state_ == ConnectionState::SYN_RECEIVED) {
        // ACK of our SYN-ACK → connection established
        state_ = ConnectionState::ESTABLISHED;
        timer_wheel_.cancel(local_seq_ - 1);
        std::fprintf(stderr, "[RUDP] Connection established (receiver)\n");
        return;
    }

    if (state_ == ConnectionState::FIN_SENT) {
        // ACK of our FIN → connection terminated
        state_ = ConnectionState::TERMINATED;
        timer_wheel_.cancel(local_seq_ - 1);
        std::fprintf(stderr, "[RUDP] Connection terminated\n");
        return;
    }

    // Check for duplicate ACK
    uint32_t dup_count = send_window_.record_duplicate_ack(ack_num);

    if (dup_count >= DUPLICATE_ACK_THRESHOLD) {
        // Fast retransmit: immediately resend the lost packet
        stats_.duplicate_acks++;
        congestion_.on_duplicate_acks();
        send_window_.set_window_size(congestion_.effective_window());

        // Retransmit the packet at ack_num (first unacknowledged)
        auto pkt_opt = send_window_.get_packet(ack_num);
        if (pkt_opt.has_value()) {
            auto& retransmit_pkt = *pkt_opt;
            send_window_.mark_retransmitted(ack_num, Clock::now());
            auto wire_data = retransmit_pkt.serialize();
            send_fn_(wire_data.data(), wire_data.size());
            stats_.retransmissions++;
            stats_.packets_sent++;
            schedule_retransmit(ack_num);
        }
        return;
    }

    // Process cumulative ACK
    auto acked = send_window_.process_ack(ack_num);

    for (auto& acked_pkt : acked) {
        // Cancel retransmit timer
        timer_wheel_.cancel(acked_pkt.header.seq_num);

        // Measure RTT (Karn's algorithm: don't measure retransmitted packets)
        if (acked_pkt.retransmit_count == 0) {
            auto rtt = Clock::now() - acked_pkt.send_time;
            auto rtt_us = std::chrono::duration_cast<Microseconds>(rtt).count();
            if (rtt_us > 0) {
                rtt_estimator_.add_sample(static_cast<uint32_t>(rtt_us));
            }
        }

        // Notify congestion control
        congestion_.on_ack_received();
    }

    // Update window size from congestion control
    send_window_.set_window_size(congestion_.effective_window());
}

void RUDPConnection::handle_fin(const Packet& pkt) {
    expected_seq_ = pkt.header.seq_num + 1;
    state_ = ConnectionState::FIN_RECEIVED;

    // ACK the FIN
    send_ack();
    state_ = ConnectionState::TERMINATED;
    std::fprintf(stderr, "[RUDP] Received FIN. Connection terminated.\n");
}

} // namespace rudp
