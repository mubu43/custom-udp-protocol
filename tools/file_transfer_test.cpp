/// File Transfer Test with MD5 Verification
/// Runs both sender and receiver in one process using threads to verify
/// end-to-end reliability of the RUDP protocol.
///
/// Usage: rudp_file_transfer --send FILE | --loopback FILE

#include "rudp_connection.h"
#include "protocol.h"
#include "common.h"

#include <arpa/inet.h>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <getopt.h>
#include <netinet/in.h>
#include <signal.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>
#include <mutex>
#include <atomic>

// Simple MD5 implementation for verification
// (Using a basic checksum for portability; replace with OpenSSL MD5 in production)
namespace {

struct SimpleHash {
    uint64_t h1 = 0xcbf29ce484222325ULL;  // FNV-1a offset basis
    uint64_t h2 = 0x100000001b3ULL;

    void update(const uint8_t* data, size_t len) {
        for (size_t i = 0; i < len; i++) {
            h1 ^= data[i];
            h1 *= 0x100000001b3ULL;
            h2 ^= data[i];
            h2 *= 0xcbf29ce484222325ULL;
        }
    }

    bool operator==(const SimpleHash& other) const {
        return h1 == other.h1 && h2 == other.h2;
    }

    void print(const char* label) const {
        std::fprintf(stderr, "  %s: %016lx%016lx\n", label, h1, h2);
    }
};

} // anonymous namespace

static volatile bool g_running = true;

static void signal_handler(int) {
    g_running = false;
}

static void print_usage(const char* prog) {
    std::fprintf(stderr,
        "RUDP File Transfer Test\n"
        "Usage: %s [OPTIONS]\n\n"
        "Modes:\n"
        "  --loopback FILE     Full loopback test (sender+receiver in one process)\n"
        "  --generate SIZE     Generate random data of SIZE bytes for loopback\n\n"
        "Options:\n"
        "  -p, --port PORT     Base port (default: 9500)\n"
        "  --loss PCT          Simulated packet loss percentage (default: 0)\n"
        "  --delay US          Simulated one-way delay in microseconds (default: 0)\n"
        "  -h, --help          Show this help\n\n"
        "Examples:\n"
        "  %s --loopback testfile.bin\n"
        "  %s --generate 10485760 --loss 5\n",
        prog, prog, prog);
}

/// Simulated lossy channel between sender and receiver
class LossyChannel {
public:
    LossyChannel(int loss_pct, int delay_us)
        : loss_pct_(loss_pct), delay_us_(delay_us)
    {
        srand(static_cast<unsigned>(time(nullptr)));
    }

    bool should_drop() const {
        if (loss_pct_ <= 0) return false;
        return (rand() % 100) < loss_pct_;
    }

    void maybe_delay() const {
        if (delay_us_ > 0) {
            std::this_thread::sleep_for(std::chrono::microseconds(delay_us_));
        }
    }

private:
    int loss_pct_;
    int delay_us_;
};

int main(int argc, char* argv[]) {
    const char* loopback_file = nullptr;
    size_t generate_size = 0;
    uint16_t base_port = 9500;
    int loss_pct = 0;
    int delay_us = 0;

    static struct option long_options[] = {
        {"loopback", required_argument, nullptr, 'L'},
        {"generate", required_argument, nullptr, 'G'},
        {"port",     required_argument, nullptr, 'p'},
        {"loss",     required_argument, nullptr, 'l'},
        {"delay",    required_argument, nullptr, 'd'},
        {"help",     no_argument,       nullptr, 'h'},
        {nullptr, 0, nullptr, 0}
    };

    int opt;
    while ((opt = getopt_long(argc, argv, "p:l:d:h", long_options, nullptr)) != -1) {
        switch (opt) {
        case 'L': loopback_file = optarg; break;
        case 'G': generate_size = static_cast<size_t>(atol(optarg)); break;
        case 'p': base_port = static_cast<uint16_t>(atoi(optarg)); break;
        case 'l': loss_pct = atoi(optarg); break;
        case 'd': delay_us = atoi(optarg); break;
        case 'h': print_usage(argv[0]); return 0;
        default:  print_usage(argv[0]); return 1;
        }
    }

    if (!loopback_file && generate_size == 0) {
        print_usage(argv[0]);
        return 1;
    }

    signal(SIGINT, signal_handler);
    signal(SIGTERM, signal_handler);

    // Prepare source data
    std::vector<uint8_t> source_data;

    if (loopback_file) {
        // Read file into memory
        int fd = open(loopback_file, O_RDONLY);
        if (fd < 0) {
            perror("open source file");
            return 1;
        }
        off_t file_size = lseek(fd, 0, SEEK_END);
        lseek(fd, 0, SEEK_SET);
        source_data.resize(static_cast<size_t>(file_size));
        ssize_t bytes_read = read(fd, source_data.data(), source_data.size());
        close(fd);
        if (bytes_read != file_size) {
            std::fprintf(stderr, "Failed to read entire file\n");
            return 1;
        }
        std::fprintf(stderr, "[Test] Loaded file: %s (%zu bytes)\n",
                     loopback_file, source_data.size());
    } else {
        // Generate random data
        source_data.resize(generate_size);
        srand(42);  // Deterministic for reproducibility
        for (size_t i = 0; i < generate_size; i++) {
            source_data[i] = static_cast<uint8_t>(rand() % 256);
        }
        std::fprintf(stderr, "[Test] Generated %zu bytes of random data\n", generate_size);
    }

    // Compute hash of source data
    SimpleHash source_hash;
    source_hash.update(source_data.data(), source_data.size());

    std::fprintf(stderr, "[Test] Source data hash:\n");
    source_hash.print("Source");
    std::fprintf(stderr, "[Test] Simulated loss: %d%%, delay: %d μs\n", loss_pct, delay_us);

    // Create UDP sockets for sender and receiver (loopback)
    int sender_sock = socket(AF_INET, SOCK_DGRAM, 0);
    int receiver_sock = socket(AF_INET, SOCK_DGRAM, 0);

    struct sockaddr_in sender_addr{}, receiver_addr{};
    sender_addr.sin_family = AF_INET;
    sender_addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sender_addr.sin_port = htons(base_port);

    receiver_addr.sin_family = AF_INET;
    receiver_addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    receiver_addr.sin_port = htons(base_port + 1);

    bind(sender_sock, reinterpret_cast<struct sockaddr*>(&sender_addr), sizeof(sender_addr));
    bind(receiver_sock, reinterpret_cast<struct sockaddr*>(&receiver_addr), sizeof(receiver_addr));

    // Set non-blocking
    fcntl(sender_sock, F_SETFL, fcntl(sender_sock, F_GETFL, 0) | O_NONBLOCK);
    fcntl(receiver_sock, F_SETFL, fcntl(receiver_sock, F_GETFL, 0) | O_NONBLOCK);

    // Lossy channel
    LossyChannel channel(loss_pct, delay_us);

    // Received data buffer
    std::vector<uint8_t> received_data;
    std::mutex received_mutex;
    std::atomic<bool> transfer_done{false};

    // Create connections
    rudp::RUDPConnection sender_conn(
        [&](const uint8_t* data, size_t len) {
            if (channel.should_drop()) return;  // Simulate loss
            channel.maybe_delay();
            sendto(sender_sock, data, len, 0,
                   reinterpret_cast<struct sockaddr*>(&receiver_addr), sizeof(receiver_addr));
        },
        [](const uint8_t*, size_t) {}  // Sender doesn't receive data
    );

    rudp::RUDPConnection receiver_conn(
        [&](const uint8_t* data, size_t len) {
            if (channel.should_drop()) return;  // Simulate loss on ACKs too
            channel.maybe_delay();
            sendto(receiver_sock, data, len, 0,
                   reinterpret_cast<struct sockaddr*>(&sender_addr), sizeof(sender_addr));
        },
        [&](const uint8_t* data, size_t len) {
            std::lock_guard<std::mutex> lock(received_mutex);
            received_data.insert(received_data.end(), data, data + len);
        }
    );

    // Start receiver in listen mode
    receiver_conn.listen();

    // Start sender - initiate connection
    sender_conn.connect();

    auto start_time = rudp::Clock::now();

    // Receiver thread
    std::thread receiver_thread([&]() {
        uint8_t buf[rudp::MAX_PACKET_SIZE];
        while (g_running && !transfer_done.load()) {
            ssize_t n = recvfrom(receiver_sock, buf, sizeof(buf), 0, nullptr, nullptr);
            if (n > 0) {
                receiver_conn.on_packet_received(buf, static_cast<size_t>(n));
            }
            receiver_conn.tick(rudp::Clock::now());

            if (receiver_conn.is_closed() && receiver_conn.state() == rudp::ConnectionState::TERMINATED) {
                transfer_done.store(true);
                break;
            }

            if (n <= 0) {
                std::this_thread::sleep_for(std::chrono::microseconds(50));
            }
        }
    });

    // Sender: establish connection
    uint8_t buf[rudp::MAX_PACKET_SIZE];
    while (g_running && !sender_conn.is_established()) {
        ssize_t n = recvfrom(sender_sock, buf, sizeof(buf), 0, nullptr, nullptr);
        if (n > 0) {
            sender_conn.on_packet_received(buf, static_cast<size_t>(n));
        }
        sender_conn.tick(rudp::Clock::now());
        std::this_thread::sleep_for(std::chrono::microseconds(100));
    }

    if (!sender_conn.is_established()) {
        std::fprintf(stderr, "[Test] Failed to establish connection\n");
        g_running = false;
        transfer_done.store(true);
        receiver_thread.join();
        close(sender_sock);
        close(receiver_sock);
        return 1;
    }

    std::fprintf(stderr, "[Test] Connection established. Sending %zu bytes...\n",
                 source_data.size());

    // Send all data
    size_t offset = 0;
    auto last_stats = rudp::Clock::now();

    while (g_running && offset < source_data.size()) {
        size_t remaining = source_data.size() - offset;
        size_t sent = sender_conn.send_data(source_data.data() + offset, remaining);
        offset += sent;

        // Process ACKs
        ssize_t n = recvfrom(sender_sock, buf, sizeof(buf), 0, nullptr, nullptr);
        if (n > 0) {
            sender_conn.on_packet_received(buf, static_cast<size_t>(n));
        }
        sender_conn.tick(rudp::Clock::now());

        if (sent == 0) {
            std::this_thread::sleep_for(std::chrono::microseconds(50));
        }

        // Progress
        auto now = rudp::Clock::now();
        auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(now - last_stats).count();
        if (elapsed >= 2) {
            auto stats = sender_conn.stats();
            double pct = (offset * 100.0) / source_data.size();
            std::fprintf(stderr,
                "[Test] Progress: %.1f%% | RTT: %u μs | cwnd: %u | retx: %lu\n",
                pct, stats.current_rtt_us, stats.current_cwnd, stats.retransmissions);
            last_stats = now;
        }
    }

    // Close connection (send FIN)
    sender_conn.close();

    // Wait for FIN-ACK exchange
    auto close_start = rudp::Clock::now();
    while (g_running && !transfer_done.load()) {
        ssize_t n = recvfrom(sender_sock, buf, sizeof(buf), 0, nullptr, nullptr);
        if (n > 0) {
            sender_conn.on_packet_received(buf, static_cast<size_t>(n));
        }
        sender_conn.tick(rudp::Clock::now());

        auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
            rudp::Clock::now() - close_start).count();
        if (elapsed > 10) {
            std::fprintf(stderr, "[Test] Close timeout, proceeding with verification\n");
            break;
        }
        std::this_thread::sleep_for(std::chrono::microseconds(100));
    }

    transfer_done.store(true);
    receiver_thread.join();

    auto end_time = rudp::Clock::now();
    auto duration_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        end_time - start_time).count();

    // Verification
    std::fprintf(stderr, "\n=== Transfer Results ===\n");
    std::fprintf(stderr, "  Duration:        %ld ms\n", duration_ms);
    std::fprintf(stderr, "  Bytes sent:      %zu\n", source_data.size());
    std::fprintf(stderr, "  Bytes received:  %zu\n", received_data.size());

    if (duration_ms > 0) {
        double throughput_mbps = (source_data.size() * 8.0) / (duration_ms * 1000.0);
        std::fprintf(stderr, "  Throughput:      %.2f Mbps\n", throughput_mbps);
    }

    auto sender_stats = sender_conn.stats();
    std::fprintf(stderr, "  Retransmissions: %lu\n", sender_stats.retransmissions);
    std::fprintf(stderr, "  Timeouts:        %lu\n", sender_stats.timeouts);
    std::fprintf(stderr, "  Final RTT:       %u μs\n", sender_stats.current_rtt_us);

    // Hash verification
    SimpleHash received_hash;
    {
        std::lock_guard<std::mutex> lock(received_mutex);
        received_hash.update(received_data.data(), received_data.size());
    }

    std::fprintf(stderr, "\n=== Integrity Check ===\n");
    source_hash.print("Source hash ");
    received_hash.print("Received hash");

    if (source_data.size() == received_data.size() && source_hash == received_hash) {
        std::fprintf(stderr, "\n  ✓ PASS: Data integrity verified!\n\n");
    } else {
        std::fprintf(stderr, "\n  ✗ FAIL: Data mismatch!\n");
        std::fprintf(stderr, "    Size difference: %ld bytes\n",
                     static_cast<long>(received_data.size()) - static_cast<long>(source_data.size()));

        // Find first difference
        size_t min_len = std::min(source_data.size(), received_data.size());
        for (size_t i = 0; i < min_len; i++) {
            if (source_data[i] != received_data[i]) {
                std::fprintf(stderr, "    First difference at byte %zu: "
                             "expected 0x%02x, got 0x%02x\n",
                             i, source_data[i], received_data[i]);
                break;
            }
        }
        std::fprintf(stderr, "\n");
    }

    close(sender_sock);
    close(receiver_sock);
    return (source_hash == received_hash) ? 0 : 1;
}
