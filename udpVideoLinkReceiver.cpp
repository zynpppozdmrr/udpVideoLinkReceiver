// main.cpp : UDP Receiver (parça birleþtirme + OpenCV decode + gösterim)
// Çalýþtýr: receiver.exe [port]   -> örn: receiver.exe 5000

#include <opencv2/opencv.hpp>
#include <cstdint>
#include <vector>
#include <string>
#include <unordered_map>
#include <iostream>
#include <chrono>
#include <cstring>

#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "Ws2_32.lib")

#pragma pack(push, 1)
struct UdpHeader {
    uint32_t magic;        // 'VID0' = 0x56494430 (network order)
    uint32_t frame_id;     // htonl / ntohl
    uint16_t total_chunks; // htons / ntohs
    uint16_t chunk_idx;    // htons / ntohs
    uint16_t payload_size; // htons / ntohs
    uint8_t  codec;        // 1=JPEG, 2=PNG
    uint8_t  reserved[3];
};
#pragma pack(pop)

static constexpr uint32_t MAGIC = 0x56494430; // 'VID0'
static constexpr size_t   HEADER_SIZE = sizeof(UdpHeader);

// Parça birleþtirme için basit yapý
struct FrameAsm {
    uint32_t frame_id = 0;
    uint16_t total_chunks = 0;
    uint8_t  codec = 0;
    std::vector<std::vector<uint8_t>> chunks; // idx->bytes
    std::vector<uint8_t> received;            // idx->1/0
    int received_count = 0;
    std::chrono::steady_clock::time_point last_update;
};

int main(int argc, char** argv) {
    // Gürültüyü kapat (isteðe baðlý)
    cv::utils::logging::setLogLevel(cv::utils::logging::LOG_LEVEL_ERROR);

    // ---- Argümanlar
    uint16_t port = 5000;
    if (argc >= 2) port = static_cast<uint16_t>(std::stoi(argv[1]));

    // ---- Winsock
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        std::cerr << "WSAStartup failed\n"; return 1;
    }
    SOCKET sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock == INVALID_SOCKET) {
        std::cerr << "socket() failed: " << WSAGetLastError() << "\n";
        WSACleanup(); return 1;
    }
    // recv buffer'i biraz büyüt
    int rcvbuf = 1 << 20; // 1 MB
    setsockopt(sock, SOL_SOCKET, SO_RCVBUF, (const char*)&rcvbuf, sizeof(rcvbuf));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
        std::cerr << "bind() failed: " << WSAGetLastError() << "\n";
        closesocket(sock); WSACleanup(); return 1;
    }
    std::cout << "Listening on UDP port " << port << " ... (q/ESC to quit)\n";

    // ---- Resepsiyon döngüsü
    std::unordered_map<uint32_t, FrameAsm> frames;
    char rxbuf[2048]; // bir UDP datagram için yeterli (header + payload ~<=1500B varsayiyoruz)

    uint32_t shown_frames = 0, dropped_frames = 0;
    auto t0 = std::chrono::steady_clock::now();

    while (true) {
        sockaddr_in peer{};
        int peerlen = sizeof(peer);
        int n = recvfrom(sock, rxbuf, (int)sizeof(rxbuf), 0,
            reinterpret_cast<sockaddr*>(&peer), &peerlen);
        if (n == SOCKET_ERROR) {
            int e = WSAGetLastError();
            if (e == WSAEINTR) break;
            std::cerr << "recvfrom error: " << e << "\n";
            continue;
        }
        if (n < (int)HEADER_SIZE) continue;

        // ---- Header'i çöz
        UdpHeader hdr{};
        std::memcpy(&hdr, rxbuf, HEADER_SIZE);

        uint32_t magic = ntohl(hdr.magic);
        uint32_t frame_id = ntohl(hdr.frame_id);
        uint16_t total_chunks = ntohs(hdr.total_chunks);
        uint16_t chunk_idx = ntohs(hdr.chunk_idx);
        uint16_t payload_size = ntohs(hdr.payload_size);
        uint8_t  codec = hdr.codec;

        if (magic != MAGIC) continue;                 // tanimadigimiz paket
        if (HEADER_SIZE + payload_size != (size_t)n)  // bütün payload geldi mi?
            continue;
        if (chunk_idx >= total_chunks || total_chunks == 0) continue;

        // ---- Frame kaydini al/olustur
        auto& rec = frames[frame_id];
        if (rec.received.empty()) {
            rec.frame_id = frame_id;
            rec.total_chunks = total_chunks;
            rec.codec = codec;
            rec.chunks.resize(total_chunks);
            rec.received.assign(total_chunks, 0);
            rec.received_count = 0;
        }
        // Farkli total_chunks ile gelmisse (sender degismisse) eskiyi at
        if (rec.total_chunks != total_chunks) {
            rec = FrameAsm{};
            rec.frame_id = frame_id;
            rec.total_chunks = total_chunks;
            rec.codec = codec;
            rec.chunks.resize(total_chunks);
            rec.received.assign(total_chunks, 0);
        }

        // ---- Chunk'i yerlestir
        if (!rec.received[chunk_idx]) {
            const uint8_t* p = reinterpret_cast<const uint8_t*>(rxbuf) + HEADER_SIZE;
            rec.chunks[chunk_idx].assign(p, p + payload_size);
            rec.received[chunk_idx] = 1;
            rec.received_count++;
            rec.last_update = std::chrono::steady_clock::now();
        }

        // ---- Tamamlaniyorsa birlestir + decode et
        if (rec.received_count == rec.total_chunks) {
            size_t total_bytes = 0;
            for (auto& c : rec.chunks) total_bytes += c.size();

            std::vector<uint8_t> encoded;
            encoded.reserve(total_bytes);
            for (auto& c : rec.chunks) encoded.insert(encoded.end(), c.begin(), c.end());

            int imread_flag = cv::IMREAD_COLOR;
            cv::Mat img = cv::imdecode(encoded, imread_flag);

            if (!img.empty()) {
                cv::imshow("Receiver", img);
                int k = cv::waitKey(1);
                if ((k & 0xFF) == 27 || (k & 0xFF) == 'q') break;

                shown_frames++;
                // FPS logu (2 sn'de bir)
                auto t1 = std::chrono::steady_clock::now();
                auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();
                if (ms >= 2000) {
                    double fps = shown_frames * 1000.0 / ms;
                    std::cout << "RX FPS ~ " << fps
                        << "  (frames=" << shown_frames
                        << ", dropped=" << dropped_frames << ")\n";
                    shown_frames = 0; t0 = t1;
                }
            }
            else {
                dropped_frames++;
            }

            // Bu frame'i temizle
            frames.erase(frame_id);

            // Çok eski kalan eksik frameleri süpür (basit politika)
            auto now = std::chrono::steady_clock::now();
            for (auto it = frames.begin(); it != frames.end(); ) {
                auto age = std::chrono::duration_cast<std::chrono::milliseconds>(now - it->second.last_update).count();
                if (age > 1000) { it = frames.erase(it); dropped_frames++; }
                else ++it;
            }
        }
    }

    closesocket(sock);
    WSACleanup();
    return 0;
}
