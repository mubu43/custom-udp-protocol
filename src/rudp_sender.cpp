/// RUDP Sender Application
/// Reads data from stdin or a file and sends it reliably over UDP.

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

static volatile bool g_running = true;

static void signal_handler(int) {
    g_running = false;
}

struct SenderConfig {
    const char* target_ip = "127.0.0.1";
    uint16_t target_port = 8000;
    const char* input_file = nullptr;  // nullptr = stdin
    int cpu_affinity = -1;
    int stats_interval_sec = 2;
};

static void print_usage(const char* prog) {
    std::fprintf(stderr,
        "RUDP Sender - Reliable UDP data sender\n"
        "Usage: %s [OPTIONS]\n\n"
        "Options:\n"
        "  -t, --target IP     Target IP (default: 127.0.0.1)\n"
        "  -p, --port PORT     Target port (default: 8000)\n"
        "  -f, --file PATH     Input file (default: stdin)\n"
        "  -c, --cpu CPU       Pin to CPU core\n"
        "  -h, --help          Show this help\n\n"
        "Example:\n"
        "  %s -t 127.0.0.1 -p 8000 -f data.bin\n"
        "  cat largefile | %s -t 127.0.0.1 -p 8000\n",
        prog, prog, prog);
}

int main(int argc, char* argv[]) {
    SenderConfig config;

    static struct option long_options[] = {
        {"target", required_argument, nullptr, 't'},
        {"port",   required_argument, nullptr, 'p'},
        {"file",   required_argument, nullptr, 'f'},
        {"cpu",    required_argument, nullptr, 'c'},
        {"help",   no_argument,       nullptr, 'h'},
        {nullptr, 0, nullptr, 0}
    };

    int opt;
    while ((opt = getopt_long(argc, argv, "t:p:f:c:h", long_options, nullptr)) != -1) {
        switch (opt) {
        case 't': config.target_ip = optarg; break;
        case 'p': config.target_port = static_cast<uint16_t>(atoi(optarg)); break;
        case 'f': config.input_file = optarg; break;
        case 'c': config.cpu_affinity = atoi(optarg); break;
        case 'h': print_usage(argv[0]); return 0;
        default:  print_usage(argv[0]); return 1;
        }
    }

    signal(SIGINT, signal_handler);
    signal(SIGTERM, signal_handler);

    // Create UDP socket for sending
    int sockfd = socket(AF_INET, SOCK_DGRAM, 0);
    if (sockfd < 0) {
        perror("socket");
        return 1;
    }

    struct sockaddr_in dest{};
    dest.sin_family = AF_INET;
    dest.sin_port = htons(config.target_port);
    if (inet_pton(AF_INET, config.target_ip, &dest.sin_addr) <= 0) {
        std::fprintf(stderr, "Invalid target IP: %s\n", config.target_ip);
        return 1;
    }

    // Also bind to receive ACKs (ephemeral port)
    struct sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = INADDR_ANY;
    local.sin_port = 0;  // Let OS assign
    if (bind(sockfd, reinterpret_cast<struct sockaddr*>(&local), sizeof(local)) < 0) {
        perror("bind");
        close(sockfd);
        return 1;
    }

    // Get assigned port for display
    socklen_t local_len = sizeof(local);
    getsockname(sockfd, reinterpret_cast<struct sockaddr*>(&local), &local_len);
    std::fprintf(stderr, "[Sender] Bound to port %u, sending to %s:%u\n",
                 ntohs(local.sin_port), config.target_ip, config.target_port);

    // Set non-blocking for receive
    int flags = fcntl(sockfd, F_GETFL, 0);
    fcntl(sockfd, F_SETFL, flags | O_NONBLOCK);

    // Create RUDP connection
    rudp::RUDPConnection conn(
        // Send callback: transmit bytes over UDP
        [&](const uint8_t* data, size_t len) {
            sendto(sockfd, data, len, 0,
                   reinterpret_cast<struct sockaddr*>(&dest), sizeof(dest));
        },
        // Data callback: not used on sender side
        [](const uint8_t*, size_t) {}
    );

    // Initiate handshake
    conn.connect();

    // Wait for connection to establish
    uint8_t recv_buf[rudp::MAX_PACKET_SIZE];
    auto handshake_start = rudp::Clock::now();
    while (g_running && !conn.is_established()) {
        ssize_t n = recvfrom(sockfd, recv_buf, sizeof(recv_buf), 0, nullptr, nullptr);
        if (n > 0) {
            conn.on_packet_received(recv_buf, static_cast<size_t>(n));
        }
        conn.tick(rudp::Clock::now());

        auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
            rudp::Clock::now() - handshake_start).count();
        if (elapsed > 10) {
            std::fprintf(stderr, "[Sender] Handshake timeout\n");
            close(sockfd);
            return 1;
        }
        std::this_thread::sleep_for(std::chrono::microseconds(100));
    }

    if (!conn.is_established()) {
        std::fprintf(stderr, "[Sender] Failed to establish connection\n");
        close(sockfd);
        return 1;
    }

    // Open input
    int input_fd = STDIN_FILENO;
    if (config.input_file) {
        input_fd = open(config.input_file, O_RDONLY);
        if (input_fd < 0) {
            perror("open input file");
            close(sockfd);
            return 1;
        }
    }

    // Main send loop
    uint8_t file_buf[rudp::MAX_PAYLOAD_SIZE];
    size_t total_bytes_sent = 0;
    auto start_time = rudp::Clock::now();
    auto last_stats = start_time;
    bool input_done = false;

    std::fprintf(stderr, "[Sender] Starting data transfer...\n");

    while (g_running && (!input_done || !conn.is_closed())) {
        // Read input data and send
        if (!input_done) {
            ssize_t bytes_read = read(input_fd, file_buf, sizeof(file_buf));
            if (bytes_read > 0) {
                size_t sent = 0;
                while (sent < static_cast<size_t>(bytes_read) && g_running) {
                    size_t s = conn.send_data(file_buf + sent,
                                             static_cast<size_t>(bytes_read) - sent);
                    sent += s;
                    if (s == 0) {
                        // Window full, process ACKs
                        ssize_t n = recvfrom(sockfd, recv_buf, sizeof(recv_buf), 0, nullptr, nullptr);
                        if (n > 0) {
                            conn.on_packet_received(recv_buf, static_cast<size_t>(n));
                        }
                        conn.tick(rudp::Clock::now());
                        std::this_thread::sleep_for(std::chrono::microseconds(50));
                    }
                }
                total_bytes_sent += static_cast<size_t>(bytes_read);
            } else {
                // EOF or error
                input_done = true;
                conn.close();
                std::fprintf(stderr, "[Sender] Input complete. Sent %zu bytes. Closing...\n",
                             total_bytes_sent);
            }
        }

        // Process incoming ACKs
        ssize_t n = recvfrom(sockfd, recv_buf, sizeof(recv_buf), 0, nullptr, nullptr);
        if (n > 0) {
            conn.on_packet_received(recv_buf, static_cast<size_t>(n));
        }

        // Advance timers
        conn.tick(rudp::Clock::now());

        // Check if FIN was acked
        if (input_done && conn.is_closed()) {
            break;
        }

        // Stats
        auto now = rudp::Clock::now();
        auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(now - last_stats).count();
        if (elapsed >= config.stats_interval_sec) {
            auto stats = conn.stats();
            std::fprintf(stderr,
                "[Sender] Sent: %zu bytes | Pkts: %lu | Retx: %lu | RTT: %u μs | cwnd: %u\n",
                total_bytes_sent, stats.packets_sent, stats.retransmissions,
                stats.current_rtt_us, stats.current_cwnd);
            last_stats = now;
        }

        if (!input_done) {
            std::this_thread::sleep_for(std::chrono::microseconds(10));
        } else {
            std::this_thread::sleep_for(std::chrono::microseconds(100));
        }
    }

    // Final stats
    auto end_time = rudp::Clock::now();
    auto duration_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        end_time - start_time).count();
    auto stats = conn.stats();

    std::fprintf(stderr, "\n[Sender] Transfer complete.\n");
    std::fprintf(stderr, "  Total bytes sent:    %zu\n", total_bytes_sent);
    std::fprintf(stderr, "  Duration:            %ld ms\n", duration_ms);
    std::fprintf(stderr, "  Throughput:          %.2f MB/s\n",
                 duration_ms > 0 ? total_bytes_sent / (duration_ms * 1000.0) : 0.0);
    std::fprintf(stderr, "  Packets sent:        %lu\n", stats.packets_sent);
    std::fprintf(stderr, "  Retransmissions:     %lu\n", stats.retransmissions);
    std::fprintf(stderr, "  Final RTT:           %u μs\n", stats.current_rtt_us);
    std::fprintf(stderr, "  Final RTO:           %u μs\n", stats.current_rto_us);

    if (config.input_file && input_fd != STDIN_FILENO) {
        close(input_fd);
    }
    close(sockfd);
    return 0;
}
