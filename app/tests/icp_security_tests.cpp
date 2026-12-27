#include "platform/icp/icp_client.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>

namespace {

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            std::abort();                                                        \
        }                                                                        \
    } while (0)

void
test_format_security_summary()
{
    orion::icp::Status st;
    CHECK(orion::icp::format_security_summary(st) == "Keychain helper not running");

    st.connected = true;
    st.security_backend = "tpm2";
    st.hardware_backed = true;
    st.tpm_available = true;
    CHECK(orion::icp::format_security_summary(st).find("TPM 2.0") != std::string::npos);

    st.security_backend = "apple_sep";
    st.hardware_backed = true;
    st.sep_available = true;
    CHECK(orion::icp::format_security_summary(st).find("Apple Secure Enclave") != std::string::npos);

    st.security_backend = "secret_service";
    st.hardware_backed = false;
    st.tpm_available = false;
    st.sep_available = false;
    CHECK(orion::icp::format_security_summary(st).find("OS Login Keyring") != std::string::npos);

    st.tpm_available = true;
    CHECK(orion::icp::format_security_summary(st).find("TPM 2.0 detected") != std::string::npos);

    st.security_backend = "keyctl";
    CHECK(orion::icp::format_security_summary(st).find("Linux Kernel Keyring") != std::string::npos);
}

void
test_status_rpc_hardware_security_fields()
{
    const std::string sock_path = "/tmp/cirrus-icp-test-" + std::to_string(::getpid()) + ".sock";
    ::unlink(sock_path.c_str());

    int server_fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    CHECK(server_fd >= 0);

    struct sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", sock_path.c_str());
    CHECK(::bind(server_fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) == 0);
    CHECK(::chmod(sock_path.c_str(), 0600) == 0);
    CHECK(::listen(server_fd, 4) == 0);

    std::atomic<bool> ready{false};
    std::thread srv([&]() {
        ready.store(true);
        int client_fd = ::accept(server_fd, nullptr, nullptr);
        CHECK(client_fd >= 0);
        char req_buf[256];
        const ssize_t n = ::recv(client_fd, req_buf, sizeof(req_buf) - 1, 0);
        CHECK(n > 0);
        const char* resp =
            "{\"ok\":true,\"logged_in\":true,\"joined\":true,\"account\":\"dj@icloud.com\","
            "\"password_count\":42,\"totp_count\":7,\"passkey_count\":3,"
            "\"require_auth\":true,\"auto_sync_minutes\":15,\"idle_lock_minutes\":30,"
            "\"security_backend\":\"tpm2\",\"hardware_backed\":true,"
            "\"tpm_available\":true,\"sep_available\":false,"
            "\"security_detail\":\"TPM 2.0 sealed master key\"}\n";
        const ssize_t sent = ::send(client_fd, resp, std::strlen(resp), 0);
        CHECK(sent == static_cast<ssize_t>(std::strlen(resp)));
        ::close(client_fd);
    });

    while (!ready.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    const orion::icp::Status st = orion::icp::get_status(sock_path);
    srv.join();
    ::close(server_fd);
    ::unlink(sock_path.c_str());

    CHECK(st.connected);
    CHECK(st.ok);
    CHECK(st.logged_in);
    CHECK(st.account == "dj@icloud.com");
    CHECK(st.password_count == 42);
    CHECK(st.security_backend == "tpm2");
    CHECK(st.hardware_backed);
    CHECK(st.tpm_available);
    CHECK(!st.sep_available);
    CHECK(st.security_detail == "TPM 2.0 sealed master key");
    CHECK(orion::icp::format_security_summary(st) == "Protected by TPM 2.0 hardware enclave");
}

} // namespace

int
main()
{
    test_format_security_summary();
    test_status_rpc_hardware_security_fields();
    return 0;
}
