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

void
test_write_rpcs_and_record_metadata()
{
    const std::string sock_path = "/tmp/cirrus-icp-write-test-" + std::to_string(::getpid()) + ".sock";
    ::unlink(sock_path.c_str());

    int server_fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    CHECK(server_fd >= 0);

    struct sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", sock_path.c_str());
    CHECK(::bind(server_fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) == 0);
    CHECK(::chmod(sock_path.c_str(), 0600) == 0);
    CHECK(::listen(server_fd, 8) == 0);

    std::atomic<bool> ready{false};
    std::string last_reqs[5];
    std::thread srv([&]() {
        ready.store(true);
        const char* responses[5] = {
            "{\"ok\":true,\"credentials\":[{\"url\":\"https://example.com\",\"domain\":\"example.com\","
            "\"username\":\"alice\",\"password\":\"pw1\",\"title\":\"Example\",\"group\":\"\","
            "\"record_uuid\":\"11111111-1111-4111-8111-111111111111\",\"etag\":\"etag-1\"}]}\n",

            "{\"ok\":true,\"uuid\":\"22222222-2222-4222-8222-222222222222\",\"etag\":\"etag-2\","
            "\"credential\":{\"url\":\"https://new.example\",\"domain\":\"new.example\","
            "\"username\":\"bob\",\"password\":\"pw2\",\"title\":\"New\",\"group\":\"\","
            "\"record_uuid\":\"22222222-2222-4222-8222-222222222222\",\"etag\":\"etag-2\"}}\n",

            "{\"ok\":true,\"uuid\":\"22222222-2222-4222-8222-222222222222\",\"etag\":\"etag-3\","
            "\"credential\":{\"url\":\"https://new.example\",\"domain\":\"new.example\","
            "\"username\":\"bob\",\"password\":\"pw3\",\"title\":\"New\",\"group\":\"\","
            "\"record_uuid\":\"22222222-2222-4222-8222-222222222222\",\"etag\":\"etag-3\"}}\n",

            "{\"ok\":true,\"uuid\":\"22222222-2222-4222-8222-222222222222\"}\n",

            "{\"ok\":true,\"uuid\":\"33333333-3333-4333-8333-333333333333\",\"etag\":\"pk-etag-1\","
            "\"registration\":{\"credentialId\":\"Y3JlZDE\",\"attestationObject\":\"YXR0MQ\","
            "\"authenticatorData\":\"YXV0aDE\",\"publicKey\":\"cHViMQ\","
            "\"publicKeyAlgorithm\":-7,\"transports\":[\"internal\",\"hybrid\"]}}\n",
        };
        for (int i = 0; i < 5; ++i) {
            int client_fd = ::accept(server_fd, nullptr, nullptr);
            CHECK(client_fd >= 0);
            char req_buf[1024];
            const ssize_t n = ::recv(client_fd, req_buf, sizeof(req_buf) - 1, 0);
            CHECK(n > 0);
            req_buf[n] = '\0';
            last_reqs[i] = req_buf;
            const ssize_t sent = ::send(client_fd, responses[i], std::strlen(responses[i]), 0);
            CHECK(sent == static_cast<ssize_t>(std::strlen(responses[i])));
            ::close(client_fd);
        }
    });

    while (!ready.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    const auto listed = orion::icp::list_all(sock_path);
    const auto created = orion::icp::create_password("new.example", "bob", "pw2", "New", sock_path);
    const auto updated = orion::icp::update_password(
        "22222222-2222-4222-8222-222222222222", "etag-2", "new.example", "bob", "pw3", "New", sock_path);
    const auto deleted = orion::icp::delete_password(
        "22222222-2222-4222-8222-222222222222", "new.example", sock_path);
    const auto pk = orion::icp::create_passkey(
        "example.com", "dXNlcg", "alice@example.com", "Alice", sock_path);

    srv.join();
    ::close(server_fd);
    ::unlink(sock_path.c_str());

    CHECK(listed.connected && listed.ok && listed.credentials.size() == 1);
    CHECK(listed.credentials[0].record_uuid == "11111111-1111-4111-8111-111111111111");
    CHECK(listed.credentials[0].etag == "etag-1");
    CHECK(listed.credentials[0].group.empty());

    CHECK(last_reqs[1].find("\"op\":\"create_password\"") != std::string::npos);
    CHECK(created.connected && created.ok);
    CHECK(created.uuid == "22222222-2222-4222-8222-222222222222");
    CHECK(created.etag == "etag-2");
    CHECK(created.credential.username == "bob");

    CHECK(last_reqs[2].find("\"op\":\"update_password\"") != std::string::npos);
    CHECK(last_reqs[2].find("\"expected_etag\":\"etag-2\"") != std::string::npos);
    CHECK(updated.connected && updated.ok && updated.etag == "etag-3");

    CHECK(last_reqs[3].find("\"op\":\"delete_password\"") != std::string::npos);
    CHECK(last_reqs[3].find("\"expected_domain\":\"new.example\"") != std::string::npos);
    CHECK(deleted.connected && deleted.ok);

    CHECK(last_reqs[4].find("\"op\":\"create_passkey\"") != std::string::npos);
    CHECK(last_reqs[4].find("\"rp_id\":\"example.com\"") != std::string::npos);
    CHECK(pk.connected && pk.ok);
    CHECK(pk.uuid == "33333333-3333-4333-8333-333333333333");
    CHECK(pk.credential_id == "Y3JlZDE");
    CHECK(pk.attestation_object == "YXR0MQ");
    CHECK(pk.authenticator_data == "YXV0aDE");
    CHECK(pk.public_key == "cHViMQ");
    CHECK(pk.public_key_algorithm == -7);
    CHECK(pk.transports.size() == 2 && pk.transports[0] == "internal" && pk.transports[1] == "hybrid");
}

void
test_query_rpc_sends_domain_and_normalizes_urls()
{
    const std::string sock_path = "/tmp/cirrus-icp-query-test-" + std::to_string(::getpid()) + ".sock";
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
    std::string received_req;
    std::thread srv([&]() {
        ready.store(true);
        int client_fd = ::accept(server_fd, nullptr, nullptr);
        CHECK(client_fd >= 0);
        char req_buf[1024];
        const ssize_t n = ::recv(client_fd, req_buf, sizeof(req_buf) - 1, 0);
        CHECK(n > 0);
        req_buf[n] = '\0';
        received_req = req_buf;
        const char* resp =
            "{\"ok\":true,\"credentials\":["
            "{\"url\":\"https://github.com\",\"domain\":\"github.com\",\"username\":\"octocat\",\"password\":\"secret1\"},"
            "{\"url\":\"\",\"domain\":\"github.com\",\"username\":\"alt\",\"password\":\"secret2\"}"
            "]}\n";
        const ssize_t sent = ::send(client_fd, resp, std::strlen(resp), 0);
        CHECK(sent == static_cast<ssize_t>(std::strlen(resp)));
        ::close(client_fd);
    });

    while (!ready.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    const auto reply = orion::icp::query("GitHub.com:443", sock_path);
    srv.join();
    ::close(server_fd);
    ::unlink(sock_path.c_str());

    CHECK(received_req.find("\"op\":\"query\"") != std::string::npos);
    CHECK(received_req.find("\"domain\":\"github.com\"") != std::string::npos);
    CHECK(received_req.find("\"authority\":\"GitHub.com:443\"") != std::string::npos);
    CHECK(reply.connected && reply.ok && reply.credentials.size() == 2);
    CHECK(reply.credentials[0].url == "https://github.com");
    CHECK(reply.credentials[1].url == "https://github.com");
}

} // namespace

int
main()
{
    test_format_security_summary();
    test_status_rpc_hardware_security_fields();
    test_write_rpcs_and_record_metadata();
    test_query_rpc_sends_domain_and_normalizes_urls();
    return 0;
}
