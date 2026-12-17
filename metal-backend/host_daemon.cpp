#include "metal_backend.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

namespace xmtl {

namespace {

bool read_exact(int fd, void* dst, size_t n) {
    uint8_t* p = static_cast<uint8_t*>(dst);
    size_t got = 0;
    while (got < n) {
        ssize_t r = ::recv(fd, p + got, n - got, 0);
        if (r <= 0) return false;
        got += static_cast<size_t>(r);
    }
    return true;
}

bool write_exact(int fd, const void* src, size_t n) {
    const uint8_t* p = static_cast<const uint8_t*>(src);
    size_t sent = 0;
    while (sent < n) {
        ssize_t r = ::send(fd, p + sent, n - sent, 0);
        if (r <= 0) return false;
        sent += static_cast<size_t>(r);
    }
    return true;
}

bool send_reply(int fd, uint16_t opcode, uint32_t seq_id, int32_t status, const void* payload, uint32_t len) {
    XmtlMsgHeader hdr{};
    hdr.magic = XMTL_MAGIC;
    hdr.version = XMTL_PROTOCOL_VER;
    hdr.opcode = opcode;
    hdr.seq_id = seq_id;
    hdr.status = status;
    hdr.payload_len = len;
    if (!write_exact(fd, &hdr, sizeof(hdr))) return false;
    if (len > 0 && payload && !write_exact(fd, payload, len)) return false;
    return true;
}

void handle_client(int client_fd, MetalBackend& backend, bool allow_gui_window, std::atomic<bool>& running) {
    int one = 1;
    setsockopt(client_fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));

    std::vector<uint8_t> payload;
    while (running.load()) {
        XmtlMsgHeader hdr{};
        if (!read_exact(client_fd, &hdr, sizeof(hdr))) break;
        if (hdr.magic != XMTL_MAGIC || hdr.payload_len > (64u * 1024u * 1024u)) {
            send_reply(client_fd, hdr.opcode, hdr.seq_id, XMTL_ERR_INVALID_ARG, nullptr, 0);
            break;
        }
        payload.resize(hdr.payload_len);
        if (hdr.payload_len > 0 && !read_exact(client_fd, payload.data(), hdr.payload_len)) {
            break;
        }

        switch (hdr.opcode) {
            case OP_HELLO:
            case OP_GET_ADAPTER_INFO: {
                XmtlAdapterInfo info = backend.adapter_info();
                send_reply(client_fd, hdr.opcode, hdr.seq_id, XMTL_OK, &info, sizeof(info));
                break;
            }
            case OP_CREATE_DEVICE: {
                send_reply(client_fd, hdr.opcode, hdr.seq_id, XMTL_OK, nullptr, 0);
                break;
            }
            case OP_DESTROY_DEVICE: {
                send_reply(client_fd, hdr.opcode, hdr.seq_id, XMTL_OK, nullptr, 0);
                break;
            }
            case OP_CREATE_SWAPCHAIN: {
                if (payload.size() < sizeof(XmtlCreateSwapchainReq)) {
                    send_reply(client_fd, hdr.opcode, hdr.seq_id, XMTL_ERR_INVALID_ARG, nullptr, 0);
                    break;
                }
                XmtlCreateSwapchainReq req{};
                std::memcpy(&req, payload.data(), sizeof(req));
                if (!allow_gui_window) req.headless = 1;
                XmtlCreateSwapchainResp resp{};
                XmtlStatus st = backend.create_swapchain(req, resp);
                send_reply(client_fd, hdr.opcode, hdr.seq_id, st, &resp, st == XMTL_OK ? sizeof(resp) : 0);
                break;
            }
            case OP_PRESENT: {
                if (payload.size() < sizeof(uint64_t)) {
                    send_reply(client_fd, hdr.opcode, hdr.seq_id, XMTL_ERR_INVALID_ARG, nullptr, 0);
                    break;
                }
                uint64_t sc_id = 0;
                std::memcpy(&sc_id, payload.data(), sizeof(sc_id));
                XmtlStatus st = backend.present(sc_id);
                send_reply(client_fd, hdr.opcode, hdr.seq_id, st, nullptr, 0);
                break;
            }
            case OP_CREATE_RESOURCE: {
                if (payload.size() < sizeof(XmtlCreateResourceReq)) {
                    send_reply(client_fd, hdr.opcode, hdr.seq_id, XMTL_ERR_INVALID_ARG, nullptr, 0);
                    break;
                }
                XmtlCreateResourceReq req{};
                std::memcpy(&req, payload.data(), sizeof(req));
                uint64_t res_id = 0;
                XmtlStatus st = backend.create_resource(req, res_id);
                send_reply(client_fd, hdr.opcode, hdr.seq_id, st, &res_id, st == XMTL_OK ? sizeof(res_id) : 0);
                break;
            }
            case OP_DESTROY_RESOURCE: {
                if (payload.size() < sizeof(uint64_t)) {
                    send_reply(client_fd, hdr.opcode, hdr.seq_id, XMTL_ERR_INVALID_ARG, nullptr, 0);
                    break;
                }
                uint64_t res_id = 0;
                std::memcpy(&res_id, payload.data(), sizeof(res_id));
                XmtlStatus st = backend.destroy_resource(res_id);
                send_reply(client_fd, hdr.opcode, hdr.seq_id, st, nullptr, 0);
                break;
            }
            case OP_UPLOAD_BUFFER: {
                if (payload.size() < sizeof(XmtlUploadBufferReq)) {
                    send_reply(client_fd, hdr.opcode, hdr.seq_id, XMTL_ERR_INVALID_ARG, nullptr, 0);
                    break;
                }
                XmtlUploadBufferReq req{};
                std::memcpy(&req, payload.data(), sizeof(req));
                if (payload.size() < sizeof(req) + req.size) {
                    send_reply(client_fd, hdr.opcode, hdr.seq_id, XMTL_ERR_INVALID_ARG, nullptr, 0);
                    break;
                }
                XmtlStatus st = backend.upload_buffer(req.res_id, req.offset, payload.data() + sizeof(req), req.size);
                send_reply(client_fd, hdr.opcode, hdr.seq_id, st, nullptr, 0);
                break;
            }
            case OP_READBACK_RESOURCE: {
                if (payload.size() < sizeof(XmtlReadbackReq)) {
                    send_reply(client_fd, hdr.opcode, hdr.seq_id, XMTL_ERR_INVALID_ARG, nullptr, 0);
                    break;
                }
                XmtlReadbackReq req{};
                std::memcpy(&req, payload.data(), sizeof(req));
                std::vector<uint8_t> out;
                XmtlStatus st = backend.readback_resource(req.res_id, req.offset, req.size, out);
                send_reply(
                    client_fd, hdr.opcode, hdr.seq_id, st,
                    st == XMTL_OK ? out.data() : nullptr,
                    st == XMTL_OK ? static_cast<uint32_t>(out.size()) : 0
                );
                break;
            }
            case OP_CREATE_FENCE: {
                uint64_t init_val = 0;
                if (payload.size() >= sizeof(uint64_t)) std::memcpy(&init_val, payload.data(), sizeof(init_val));
                uint64_t fid = 0;
                XmtlStatus st = backend.create_fence(init_val, fid);
                send_reply(client_fd, hdr.opcode, hdr.seq_id, st, &fid, st == XMTL_OK ? sizeof(fid) : 0);
                break;
            }
            case OP_SIGNAL_FENCE: {
                if (payload.size() < sizeof(XmtlSignalWaitFenceReq)) {
                    send_reply(client_fd, hdr.opcode, hdr.seq_id, XMTL_ERR_INVALID_ARG, nullptr, 0);
                    break;
                }
                XmtlSignalWaitFenceReq req{};
                std::memcpy(&req, payload.data(), sizeof(req));
                XmtlStatus st = backend.signal_fence(req.fence_id, req.value);
                send_reply(client_fd, hdr.opcode, hdr.seq_id, st, nullptr, 0);
                break;
            }
            case OP_WAIT_FENCE: {
                if (payload.size() < sizeof(XmtlSignalWaitFenceReq)) {
                    send_reply(client_fd, hdr.opcode, hdr.seq_id, XMTL_ERR_INVALID_ARG, nullptr, 0);
                    break;
                }
                XmtlSignalWaitFenceReq req{};
                std::memcpy(&req, payload.data(), sizeof(req));
                XmtlStatus st = backend.wait_fence(req.fence_id, req.value, req.timeout_ms);
                send_reply(client_fd, hdr.opcode, hdr.seq_id, st, nullptr, 0);
                break;
            }
            case OP_COMPILE_SHADER: {
                if (payload.size() < sizeof(XmtlCompileShaderReq)) {
                    send_reply(client_fd, hdr.opcode, hdr.seq_id, XMTL_ERR_INVALID_ARG, nullptr, 0);
                    break;
                }
                XmtlCompileShaderReq req{};
                std::memcpy(&req, payload.data(), sizeof(req));
                if (payload.size() < sizeof(req) + req.code_size) {
                    send_reply(client_fd, hdr.opcode, hdr.seq_id, XMTL_ERR_INVALID_ARG, nullptr, 0);
                    break;
                }
                req.entry_point[sizeof(req.entry_point) - 1] = '\0';
                uint64_t sid = 0;
                std::string err;
                XmtlStatus st = backend.compile_shader(
                    static_cast<XmtlShaderFormat>(req.format),
                    static_cast<XmtlShaderStage>(req.stage),
                    payload.data() + sizeof(req),
                    req.code_size,
                    req.entry_point,
                    sid,
                    err
                );
                if (st == XMTL_OK) {
                    send_reply(client_fd, hdr.opcode, hdr.seq_id, st, &sid, sizeof(sid));
                } else {
                    send_reply(client_fd, hdr.opcode, hdr.seq_id, st, err.data(), static_cast<uint32_t>(err.size()));
                }
                break;
            }
            case OP_CREATE_PSO: {
                if (payload.size() < sizeof(XmtlCreatePsoReq)) {
                    send_reply(client_fd, hdr.opcode, hdr.seq_id, XMTL_ERR_INVALID_ARG, nullptr, 0);
                    break;
                }
                XmtlCreatePsoReq req{};
                std::memcpy(&req, payload.data(), sizeof(req));
                uint64_t pid = 0;
                std::string err;
                XmtlStatus st = backend.create_pso(req, pid, err);
                if (st == XMTL_OK) {
                    send_reply(client_fd, hdr.opcode, hdr.seq_id, st, &pid, sizeof(pid));
                } else {
                    send_reply(client_fd, hdr.opcode, hdr.seq_id, st, err.data(), static_cast<uint32_t>(err.size()));
                }
                break;
            }
            case OP_SUBMIT_CMDS: {
                XmtlStatus st = backend.submit_commands(payload.data(), static_cast<uint32_t>(payload.size()));
                send_reply(client_fd, hdr.opcode, hdr.seq_id, st, nullptr, 0);
                break;
            }
            case OP_DSTORAGE_READ: {
                if (payload.size() < sizeof(XmtlDStorageReadReq)) {
                    send_reply(client_fd, hdr.opcode, hdr.seq_id, XMTL_ERR_INVALID_ARG, nullptr, 0);
                    break;
                }
                XmtlDStorageReadReq req{};
                std::memcpy(&req, payload.data(), sizeof(req));
                req.unix_path[sizeof(req.unix_path) - 1] = '\0';
                XmtlStatus st = backend.dstorage_read(req);
                send_reply(client_fd, hdr.opcode, hdr.seq_id, st, nullptr, 0);
                break;
            }
            case OP_POLL_GAMEINPUT: {
                XmtlGameInputState st = backend.poll_gameinput();
                send_reply(client_fd, hdr.opcode, hdr.seq_id, XMTL_OK, &st, sizeof(st));
                break;
            }
            case OP_MEMORY_STATS: {
                XmtlMemoryStats st = backend.memory_stats();
                send_reply(client_fd, hdr.opcode, hdr.seq_id, XMTL_OK, &st, sizeof(st));
                break;
            }
            case OP_UPLOAD_TEXTURE: {
                if (payload.size() < sizeof(XmtlUploadTextureReq)) {
                    send_reply(client_fd, hdr.opcode, hdr.seq_id, XMTL_ERR_INVALID_ARG, nullptr, 0);
                    break;
                }
                XmtlUploadTextureReq req{};
                std::memcpy(&req, payload.data(), sizeof(req));
                if (payload.size() < sizeof(req) + req.data_size) {
                    send_reply(client_fd, hdr.opcode, hdr.seq_id, XMTL_ERR_INVALID_ARG, nullptr, 0);
                    break;
                }
                XmtlStatus st = backend.upload_texture(req, payload.data() + sizeof(req));
                send_reply(client_fd, hdr.opcode, hdr.seq_id, st, nullptr, 0);
                break;
            }
            case OP_TOUCH_RESOURCE: {
                if (payload.size() < sizeof(uint64_t)) {
                    send_reply(client_fd, hdr.opcode, hdr.seq_id, XMTL_ERR_INVALID_ARG, nullptr, 0);
                    break;
                }
                uint64_t res_id = 0;
                std::memcpy(&res_id, payload.data(), sizeof(res_id));
                XmtlStatus st = backend.touch_resource(res_id);
                send_reply(client_fd, hdr.opcode, hdr.seq_id, st, nullptr, 0);
                break;
            }
            case OP_AUDIO_SUBMIT_PCM: {
                if (payload.size() < sizeof(XmtlAudioPcmReq)) {
                    send_reply(client_fd, hdr.opcode, hdr.seq_id, XMTL_ERR_INVALID_ARG, nullptr, 0);
                    break;
                }
                XmtlAudioPcmReq req{};
                std::memcpy(&req, payload.data(), sizeof(req));
                if (payload.size() < sizeof(req) + req.data_size) {
                    send_reply(client_fd, hdr.opcode, hdr.seq_id, XMTL_ERR_INVALID_ARG, nullptr, 0);
                    break;
                }
                XmtlStatus st = backend.submit_audio_pcm(req, payload.data() + sizeof(req));
                send_reply(client_fd, hdr.opcode, hdr.seq_id, st, nullptr, 0);
                break;
            }
            case OP_ATTACH_SHM: {
                if (payload.size() < sizeof(XmtlAttachShmReq)) {
                    send_reply(client_fd, hdr.opcode, hdr.seq_id, XMTL_ERR_INVALID_ARG, nullptr, 0);
                    break;
                }
                XmtlAttachShmReq req{};
                std::memcpy(&req, payload.data(), sizeof(req));
                req.unix_path[sizeof(req.unix_path) - 1] = '\0';
                XmtlStatus st = backend.attach_shm(req.unix_path, req.size);
                send_reply(client_fd, hdr.opcode, hdr.seq_id, st, nullptr, 0);
                break;
            }
            case OP_DRAIN_SHM: {
                uint32_t count = 0;
                XmtlStatus st = backend.drain_shm(count);
                send_reply(client_fd, hdr.opcode, hdr.seq_id, st, &count, st == XMTL_OK ? sizeof(count) : 0);
                break;
            }
            case OP_BUILD_BLAS: {
                if (payload.size() < sizeof(XmtlBuildBlasReq)) {
                    send_reply(client_fd, hdr.opcode, hdr.seq_id, XMTL_ERR_INVALID_ARG, nullptr, 0);
                    break;
                }
                XmtlBuildBlasReq req{};
                std::memcpy(&req, payload.data(), sizeof(req));
                uint64_t blas_id = 0;
                XmtlStatus st = backend.build_blas(req, blas_id);
                send_reply(client_fd, hdr.opcode, hdr.seq_id, st, &blas_id, st == XMTL_OK ? sizeof(blas_id) : 0);
                break;
            }
            case OP_TRACE_RAYS_TEST: {
                if (payload.size() < sizeof(uint64_t)) {
                    send_reply(client_fd, hdr.opcode, hdr.seq_id, XMTL_ERR_INVALID_ARG, nullptr, 0);
                    break;
                }
                uint64_t blas_id = 0;
                std::memcpy(&blas_id, payload.data(), sizeof(blas_id));
                float dist = -1.0f;
                XmtlStatus st = backend.trace_rays_test(blas_id, dist);
                send_reply(client_fd, hdr.opcode, hdr.seq_id, st, &dist, st == XMTL_OK ? sizeof(dist) : 0);
                break;
            }
            case OP_BIND_DESC_TABLE: {
                if (payload.size() < sizeof(XmtlBindDescTableReq)) {
                    send_reply(client_fd, hdr.opcode, hdr.seq_id, XMTL_ERR_INVALID_ARG, nullptr, 0);
                    break;
                }
                XmtlBindDescTableReq req{};
                std::memcpy(&req, payload.data(), sizeof(req));
                uint64_t tid = 0;
                XmtlStatus st = backend.bind_descriptor_table(req, tid);
                send_reply(client_fd, hdr.opcode, hdr.seq_id, st, &tid, st == XMTL_OK ? sizeof(tid) : 0);
                break;
            }
            case OP_SHUTDOWN: {
                running.store(false);
                send_reply(client_fd, hdr.opcode, hdr.seq_id, XMTL_OK, nullptr, 0);
                break;
            }
            default:
                send_reply(client_fd, hdr.opcode, hdr.seq_id, XMTL_ERR_INVALID_ARG, nullptr, 0);
                break;
        }
    }
    ::close(client_fd);
}

} // namespace

int run_host_daemon(uint16_t port, bool allow_gui_window) {
    uint64_t budget_mb = 0;
    if (const char* env = std::getenv("XMTL_VRAM_BUDGET_MB")) {
        budget_mb = static_cast<uint64_t>(std::strtoull(env, nullptr, 10));
    }
    MetalBackend backend;
    if (!backend.initialize(budget_mb)) {
        std::fprintf(stderr, "[xbox-metal-host] Failed to initialize Metal device\n");
        return 1;
    }

    XmtlAdapterInfo info = backend.adapter_info();
    std::fprintf(
        stderr,
        "[xbox-metal-host] GPU: %s | Metal %u | Unified RAM: %.2f GiB | Budget: %.2f GiB | Mesh=%u RT=%u FastIO=%u\n",
        info.device_name,
        info.metal_major_version,
        info.unified_memory_bytes / (1024.0 * 1024.0 * 1024.0),
        info.recommended_vram_budget / (1024.0 * 1024.0 * 1024.0),
        info.supports_mesh_shaders,
        info.supports_raytracing,
        info.supports_fast_io
    );

    int srv = ::socket(AF_INET, SOCK_STREAM, 0);
    if (srv < 0) return 1;
    int reuse = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::bind(srv, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        std::perror("bind");
        ::close(srv);
        return 1;
    }
    if (::listen(srv, 16) != 0) {
        std::perror("listen");
        ::close(srv);
        return 1;
    }

    std::fprintf(stderr, "[xbox-metal-host] Listening on 127.0.0.1:%u\n", port);
    std::atomic<bool> running{true};

    while (running.load()) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(srv, &rfds);
        timeval tv{0, 200000};
        int sel = ::select(srv + 1, &rfds, nullptr, nullptr, &tv);
        if (sel > 0 && FD_ISSET(srv, &rfds)) {
            int cli = ::accept(srv, nullptr, nullptr);
            if (cli >= 0) {
                std::thread([cli, &backend, allow_gui_window, &running]() {
                    handle_client(cli, backend, allow_gui_window, running);
                }).detach();
            }
        }
    }

    ::close(srv);
    return 0;
}

} // namespace xmtl

int main(int argc, char** argv) {
    uint16_t port = XMTL_DEFAULT_PORT;
    bool gui = true;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--headless") == 0) {
            gui = false;
        } else if (std::strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            port = static_cast<uint16_t>(std::atoi(argv[++i]));
        }
    }
    if (const char* env = std::getenv("XMTL_HEADLESS")) {
        if (std::strcmp(env, "1") == 0) gui = false;
    }
    return xmtl::run_host_daemon(port, gui);
}
