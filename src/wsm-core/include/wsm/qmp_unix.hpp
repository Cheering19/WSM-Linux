#pragma once
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace wsm::core {

struct QmpKeySpec {
    bool shift = false;
    const char* qcode = nullptr;
};

bool ascii_to_qmp_key(char c, QmpKeySpec& out);
std::string build_input_key_event_cmd(const std::vector<std::pair<std::string, bool>>& events);

// Native Linux AF_UNIX QMP client for reims-ctl / QEMU unix: sockets.
class QmpUnixClient {
public:
    explicit QmpUnixClient(std::string socket_path = {});

    bool execute(const std::string& json_cmd, std::string& response, uint32_t timeout_ms = 3000) const;
    bool capture_screendump_ppm(const std::string& out_ppm_path, std::string& err) const;
    bool send_mouse_click(int32_t abs_x_32k, int32_t abs_y_32k, const std::string& button = "left") const;
    bool send_key_qcode(const std::string& qcode) const;
    bool send_key_combo(const std::vector<std::string>& qcodes, uint32_t hold_ms = 30) const;
    bool type_ascii_text(const std::string& text, uint32_t hold_ms = 20, uint32_t gap_ms = 45) const;

private:
    std::string socket_path_;
};

// Persistent QMP connection kept open for low-latency input & frame capture.
class QmpSession {
public:
    QmpSession(std::string own_socket, std::string fallback_socket = {});
    ~QmpSession();
    QmpSession(const QmpSession&) = delete;
    QmpSession& operator=(const QmpSession&) = delete;

    bool execute(const std::string& json_cmd, std::string& response, uint32_t timeout_ms = 3000);
    bool capture_screendump_ppm(const std::string& out_ppm_path, std::string& err);
    void close();

private:
    bool connect_locked(uint32_t timeout_ms);
    bool read_line_locked(std::string& line);
    std::string own_, fallback_;
    int sock_ = -1;
    std::string buf_;
    int64_t retry_after_ms_ = 0;
    void* mu_ = nullptr;
};

bool ppm_file_to_bmp_bytes(const std::string& ppm_path, std::vector<uint8_t>& out_bmp);

} // namespace wsm::core
