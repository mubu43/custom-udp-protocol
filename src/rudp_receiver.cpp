/// RUDP Receiver Application
/// Receives data reliably over UDP and writes to stdout or a file.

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

struct ReceiverConfig {
    const char* bind_address = "0.0.0.0";
    uint16_t port = 8000;
    const char* output_file = nullptr;  // nullptr = stdout
    int cpu_affinity = -1;
    int stats_interval_sec = 2;
};

static void print_usage(const char* prog) {
    std::fprintf(stderr,
        "RUDP Receiver - Reliable UDP data receiver\n"
        "Usage: %s [OPTIONS]\n\n"
        "Options:\n"
        "  -a, --address ADDR  Bind address (default: 0.0.0.0)\n"
        "  -p, --port PORT     Listen port (default: 8000)\n"
        "  -o, --output PATH   Output file (default: stdout)\n"
        "  -c, --cpu CPU       Pin to CPU core\n"
        "  -h, --help          Show this help\n\n"
        "Example:\n"
        "  %s -p 8000 -o received.bin\n"
        "  %s -p 8000 > received.bin\n",
        prog, prog, prog);
}

int main(int argc, char* argv[]) {
    ReceiverConfig config;

    static struct option long_options[] = {
        {"address", required_argument, nullptr, 'a'},
        {"port",    required_argument, nullptr, 'p'},
        {"output",  required_argument, nullptr, 'o'},
        {"cpu",     required_argument, nullptr, 'c'},
        {"help",    no_argument,       nullptr, 'h'},
        {nullptr, 0, nullptr, 0}
    };

    int opt;
    while ((opt = getopt_long(argc, argv, "a:p:o:c:h", long_options, nullptr)) != -1) {
        switch (opt) {
        case 'a': config.bind_address = optarg; break;
        case 'p': config.port = static_cast<uint16_t>(atoi(optarg)); break;
        case 'o': config.output_file = optarg; break;
        case 'c': config.cpu_affinity = atoi(optarg); break;
        case 'h': print_usage(argv[0]); return 0;
        default:  print_usage(argv[0]); return 1;
        }
    }

    signal(SIGINT, signal_handler);
    signal(SIGTERM, signal_handler);

    // Create UDP socket
    int sockfd = socket(AF_INET, SOCK_DGRAM, 0);
    if (sockfd < 0) {
        perror("socket");
        return 1;
    }

    // Bind to listen port
    struct sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_port = htons(config.port);
    if (inet_pton(AF_INET, config.bind_address, &local.sin_addr) <= 0) {
        std::fprintf(stderr, "Invalid bind address: %s\n", config.bind_address);
        close(sockfd);
        return 1;
    }

    if (bind(sockfd, reinterpret_cast<struct sockaddr*>(&local), sizeof(local)) < 0) {
        perror("bind");
        close(sockfd);
        return 1;
    }

    std::fprintf(stderr, "[Receiver] Listening on %s:%u\n",
                 config.bind_address, config.port);

    // Open output
    int output_fd = STDOUT_FILENO;
    if (config.output_file) {
        output_fd = open(config.output_file, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (output_fd < 0) {
            perror("open output file");
            close(sockfd);
            return 1;
        }
    }

    // Peer address (learned from first packet)
    struct sockaddr_in peer_addr{};
    socklen_t peer_len = sizeof(peer_addr);
    bool peer_known = false;

    // Received byte counter
    size_t total_bytes_received = 0;

    // Create RUDP connection
    rudp::RUDPConnection conn(
        // Send callback: transmit ACKs back to sender
        [&](const uint8_t* data, size_t len) {
            if (peer_known) {
                sendto(sockfd, data, len, 0,
                       reinterpret_cast<struct sockaddr*>(&peer_addr), peer_len);
            }
        },
        // Data callback: write received data to output
        [&](const uint8_t* data, size_t len) {
            ssize_t written = write(output_fd, data, len);
            if (written > 0) {
                total_bytes_received += static_cast<size_t>(written);
            }
        }
    );

    // Set to listening mode
    conn.listen();

    // Main receive loop
    uint8_t recv_buf[rudp::MAX_PACKET_SIZE];
    auto start_time = rudp::Clock::now();
    auto last_stats = start_time;
    bool transfer_started = false;

    while (g_running) {
        // Receive packets
        peer_len = sizeof(peer_addr);
        ssize_t n = recvfrom(sockfd, recv_buf, sizeof(recv_buf), 0,
                            reinterpret_cast<struct sockaddr*>(&peer_addr), &peer_len);

        if (n > 0) {
            if (!peer_known) {
                peer_known = true;
                char ip_str[INET_ADDRSTRLEN];
                inet_ntop(AF_INET, &peer_addr.sin_addr, ip_str, sizeof(ip_str));
                std::fprintf(stderr, "[Receiver] Peer connected from %s:%u\n",
                             ip_str, ntohs(peer_addr.sin_port));
            }

            if (!transfer_started) {
                transfer_started = true;
                start_time = rudp::Clock::now();
            }

            conn.on_packet_received(recv_buf, static_cast<size_t>(n));
        }

        // Advance timers
        conn.tick(rudp::Clock::now());

        // Check if connection was terminated (FIN received)
        if (conn.is_closed() && transfer_started) {
            std::fprintf(stderr, "[Receiver] Transfer complete.\n");
            break;
        }

        // Stats
        auto now = rudp::Clock::now();
        auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(now - last_stats).count();
        if (elapsed >= config.stats_interval_sec && transfer_started) {
            auto stats = conn.stats();
            std::fprintf(stderr,
                "[Receiver] Received: %zu bytes | Pkts: %lu | ACKs sent: %lu\n",
                total_bytes_received, stats.packets_received, stats.acks_sent);
            last_stats = now;
        }

        // Small sleep to avoid busy-waiting when no packets
        if (n <= 0) {
            std::this_thread::sleep_for(std::chrono::microseconds(100));
        }
    }

    // Final stats
    auto end_time = rudp::Clock::now();
    auto duration_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        end_time - start_time).count();
    auto stats = conn.stats();

    std::fprintf(stderr, "\n[Receiver] Summary:\n");
    std::fprintf(stderr, "  Total bytes received: %zu\n", total_bytes_received);
    std::fprintf(stderr, "  Duration:             %ld ms\n", duration_ms);
    std::fprintf(stderr, "  Throughput:           %.2f MB/s\n",
                 duration_ms > 0 ? total_bytes_received / (duration_ms * 1000.0) : 0.0);
    std::fprintf(stderr, "  Packets received:     %lu\n", stats.packets_received);
    std::fprintf(stderr, "  ACKs sent:            %lu\n", stats.acks_sent);

    // Cleanup
    if (config.output_file && output_fd != STDOUT_FILENO) {
        close(output_fd);
    }
    close(sockfd);
    return 0;
}
