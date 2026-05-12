#include "nlohmann/json.hpp"
#include <boost/asio.hpp>

#include "util/av_util.h"
#include <atomic>
#include <future>
#include <iostream>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>
using boost::asio::ip::tcp;

static constexpr uint32_t MAGIC = 0xA1B2C3D4;
static constexpr uint16_t VERSION = 1;

#pragma pack(push, 1)

struct PacketHeader {
    uint32_t magic;
    uint16_t version;
    uint16_t type;
    uint32_t request_id;
    uint32_t length;
};

struct DataHeader {
    int32_t stream_index;
    int64_t pts;
};

#pragma pack(pop)

enum PacketType : uint16_t {

    CONTROL = 1,
    DATA = 2,
};

class Client {
  public:
    Client() : socket_(io_) {}

    bool connect(const std::string &ip, uint16_t port) {

        try {

            socket_.connect(tcp::endpoint(boost::asio::ip::make_address(ip), port));

            read_thread_ = std::thread([this] { read_loop(); });

            nlohmann::json req;

            req["cmd"] = "connect";

            req["id"] = "2";
            req["index"] = 0;

            auto res = send_request(req);

            std::cout << "CONNECT RESPONSE: " << res.dump() << "\n";
            res = describe();
            std::cout << "DESCRIBE RESPONSE: " << res.dump() << "\n";
            m_pPacket = av_packet_alloc();
            return true;
        } catch (...) {
            return false;
        }
    }

    nlohmann::json describe() {

        nlohmann::json req;

        req["cmd"] = "describe";

        return send_request(req);
    }

    nlohmann::json play() {

        nlohmann::json req;

        req["cmd"] = "play";

        return send_request(req);
    }

    nlohmann::json stop() {
        nlohmann::json req;
        req["cmd"] = "stop";
        return send_request(req);
    }

    nlohmann::json hello() {
        nlohmann::json req;
        req["cmd"] = "hello";
        return send_request(req);
    }

  private:
    nlohmann::json send_request(const nlohmann::json &j) {

        uint32_t req_id = next_request_id_++;

        std::promise<nlohmann::json> promise;

        auto future = promise.get_future();

        {
            std::lock_guard lock(pending_mtx_);

            pending_[req_id] = std::move(promise);
        }

        std::string body = j.dump();

        PacketHeader hdr{};

        hdr.magic = MAGIC;
        hdr.version = VERSION;
        hdr.type = CONTROL;
        hdr.request_id = req_id;
        hdr.length = body.size();

        std::vector<uint8_t> packet(sizeof(hdr) + body.size());

        std::memcpy(packet.data(), &hdr, sizeof(hdr));

        std::memcpy(packet.data() + sizeof(hdr), body.data(), body.size());

        std::lock_guard lock(write_mtx_);

        boost::asio::write(socket_, boost::asio::buffer(packet));

        return future.get();
    }

    void read_loop() {

        try {

            while (running_) {

                PacketHeader hdr{};

                read_exact(&hdr, sizeof(hdr));

                if (hdr.magic != MAGIC) {

                    std::cout << "Bad magic\n";

                    return;
                }

                std::vector<uint8_t> payload(hdr.length);

                read_exact(payload.data(), payload.size());

                handle_packet(hdr, payload);
            }
        } catch (...) {

            std::cout << "Disconnected\n";
        }
    }

    void handle_packet(const PacketHeader &hdr, const std::vector<uint8_t> &payload) {

        if (hdr.type == DATA) {
            if (payload.size() < sizeof(DataHeader)) {
                std::cout << "[DATA] invalid payload size=" << payload.size() << "\n";
                return;
            }

            DataHeader dataHdr{};
            std::memcpy(&dataHdr, payload.data(), sizeof(dataHdr));

            const uint8_t *media = payload.data() + sizeof(dataHdr);
            size_t mediaSize = payload.size() - sizeof(dataHdr);

            if (av_new_packet(m_pPacket, mediaSize) < 0) {

                return;
            }

            memcpy(m_pPacket->data, media, mediaSize);
            m_pPacket->stream_index = dataHdr.stream_index;
            m_pPacket->pts = dataHdr.pts;
            m_pPacket->dts = dataHdr.pts;

            av_packet_unref(m_pPacket);


            std::string hex = AVUtil::hex_dump(media, mediaSize, 32);
            // get nal type, remove 00 00 00 01 prefix if exist
            const uint8_t *media_start = media;
            if (media_start[0] == 0 && media_start[1] == 0 && media_start[2] == 0 && media_start[3] == 1) {
                media_start += 4;
                mediaSize -= 4;
            }
            uint8_t nalType = media_start[0] & 0x1F;
            std::cout << "[DATA] stream_index=" << dataHdr.stream_index << " pts=" << dataHdr.pts
                      << " size=" << mediaSize << " nal_type=" << (int)nalType << " " << hex.data() << "\n";

            size_t i = 0;

            while (i + 4 < mediaSize) {

                size_t start = SIZE_MAX;
                size_t startCodeSize = 0;

                // find start code
                while (i + 4 < mediaSize) {

                    if (media[i] == 0 && media[i + 1] == 0) {

                        if (media[i + 2] == 1) {
                            start = i + 3;
                            startCodeSize = 3;
                            break;
                        }

                        if (i + 3 < mediaSize && media[i + 2] == 0 && media[i + 3] == 1) {

                            start = i + 4;
                            startCodeSize = 4;
                            break;
                        }
                    }

                    ++i;
                }

                if (start == SIZE_MAX)
                    break;

                size_t next = start;

                // find next start code
                while (next + 4 < mediaSize) {

                    if (media[next] == 0 && media[next + 1] == 0 &&
                        (media[next + 2] == 1 || (media[next + 2] == 0 && media[next + 3] == 1))) {
                        break;
                    }

                    ++next;
                }

                size_t nalSize = next - start;

                if (nalSize == 0) {
                    i = next;
                    continue;
                }

                uint8_t nalHeader = media[start];
                uint8_t nalType = nalHeader & 0x1F;

                std::cout << "  NAL type=" << (int)nalType << " size=" << nalSize << "\n";

                i = next;
            }
            return;
        }

        nlohmann::json j = nlohmann::json::parse(payload.begin(), payload.end());

        std::lock_guard lock(pending_mtx_);

        auto it = pending_.find(hdr.request_id);

        if (it != pending_.end()) {

            it->second.set_value(j);

            pending_.erase(it);
        }
    }

    void read_exact(void *data, size_t size) { boost::asio::read(socket_, boost::asio::buffer(data, size)); }

  private:
    boost::asio::io_context io_;

    tcp::socket socket_;

    std::thread read_thread_;

    std::atomic<bool> running_{true};

    std::atomic<uint32_t> next_request_id_{1};

    std::mutex write_mtx_;

    std::mutex pending_mtx_;

    AVPacket *m_pPacket = NULL;

    std::unordered_map<uint32_t, std::promise<nlohmann::json>> pending_;
};

int main() {

    Client client;

    if (!client.connect("192.168.1.212", 9002)) {

        std::cout << "Connect failed\n";

        return 1;
    }

    while (true) {

        auto play_res = client.play();
        std::cout << "PLAY RESPONSE: " << play_res.dump() << "\n";
        std::this_thread::sleep_for(std::chrono::seconds(1));
        // auto start = std::chrono::steady_clock::now();
        // auto stop_res = client.stop();
        // auto end = std::chrono::steady_clock::now();
        // std::cout << "STOP RESPONSE: " << (end - start).count() / 1000000.0 << " ms " << stop_res.dump() << "\n";
        std::this_thread::sleep_for(std::chrono::seconds(1));
    }

    return 0;
}
