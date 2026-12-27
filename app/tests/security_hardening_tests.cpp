#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

#include <common/src/zipper.h>
#include <core/password_storage.h>
#include <core/profiles_db/profiles_db.h>
#include "util/downloads_util.h"

#define CHECK(cond)                                                                      \
    do {                                                                                 \
        if (!(cond)) {                                                                   \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);         \
            std::abort();                                                                \
        }                                                                                \
    } while (0)

namespace {

struct TempDir {
    std::filesystem::path path;

    TempDir()
    {
        std::string tmpl = "/tmp/cirrus-sec-test-XXXXXX";
        char* created = mkdtemp(tmpl.data());
        CHECK(created != nullptr);
        path = created;
    }

    ~TempDir()
    {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

// Minimal ZIP archive builder (store or raw deflate) for deterministic zip-bomb regression tests.
struct ZipEntrySpec {
    std::string name;
    std::vector<uint8_t> uncompressed;
    bool deflate_compress = false;
};

static void
append_u16(std::vector<uint8_t>& out, uint16_t v)
{
    out.push_back(static_cast<uint8_t>(v & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
}

static void
append_u32(std::vector<uint8_t>& out, uint32_t v)
{
    out.push_back(static_cast<uint8_t>(v & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
}

static std::vector<uint8_t>
raw_deflate(const std::vector<uint8_t>& input)
{
    z_stream zs{};
    int rc = deflateInit2(&zs, Z_BEST_COMPRESSION, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY);
    CHECK(rc == Z_OK);

    std::vector<uint8_t> out(deflateBound(&zs, static_cast<uLong>(input.size())) + 64);
    zs.next_in = const_cast<Bytef*>(input.data());
    zs.avail_in = static_cast<uInt>(input.size());
    zs.next_out = out.data();
    zs.avail_out = static_cast<uInt>(out.size());

    rc = deflate(&zs, Z_FINISH);
    CHECK(rc == Z_STREAM_END);
    out.resize(zs.total_out);
    deflateEnd(&zs);
    return out;
}

static void
write_test_zip(const std::filesystem::path& zip_path, const std::vector<ZipEntrySpec>& entries)
{
    std::vector<uint8_t> buf;
    struct CentralRecord {
        std::string name;
        uint16_t method;
        uint32_t crc;
        uint32_t comp_size;
        uint32_t uncomp_size;
        uint32_t local_offset;
    };
    std::vector<CentralRecord> records;
    records.reserve(entries.size());

    for (const auto& e : entries) {
        const uint32_t offset = static_cast<uint32_t>(buf.size());
        const uint32_t crc = static_cast<uint32_t>(
            crc32(0L, e.uncompressed.data(), static_cast<uInt>(e.uncompressed.size())));
        const std::vector<uint8_t> payload = e.deflate_compress ? raw_deflate(e.uncompressed) : e.uncompressed;
        const uint16_t method = e.deflate_compress ? 8 : 0;

        // Local file header
        append_u32(buf, 0x04034b50);
        append_u16(buf, 20);
        append_u16(buf, 0);
        append_u16(buf, method);
        append_u16(buf, 0);
        append_u16(buf, 0);
        append_u32(buf, crc);
        append_u32(buf, static_cast<uint32_t>(payload.size()));
        append_u32(buf, static_cast<uint32_t>(e.uncompressed.size()));
        append_u16(buf, static_cast<uint16_t>(e.name.size()));
        append_u16(buf, 0);
        buf.insert(buf.end(), e.name.begin(), e.name.end());
        buf.insert(buf.end(), payload.begin(), payload.end());

        records.push_back(CentralRecord{
            e.name,
            method,
            crc,
            static_cast<uint32_t>(payload.size()),
            static_cast<uint32_t>(e.uncompressed.size()),
            offset,
        });
    }

    const uint32_t cd_offset = static_cast<uint32_t>(buf.size());
    for (const auto& r : records) {
        append_u32(buf, 0x02014b50);
        append_u16(buf, 20);
        append_u16(buf, 20);
        append_u16(buf, 0);
        append_u16(buf, r.method);
        append_u16(buf, 0);
        append_u16(buf, 0);
        append_u32(buf, r.crc);
        append_u32(buf, r.comp_size);
        append_u32(buf, r.uncomp_size);
        append_u16(buf, static_cast<uint16_t>(r.name.size()));
        append_u16(buf, 0);
        append_u16(buf, 0);
        append_u16(buf, 0);
        append_u16(buf, 0);
        append_u32(buf, 0);
        append_u32(buf, r.local_offset);
        buf.insert(buf.end(), r.name.begin(), r.name.end());
    }
    const uint32_t cd_size = static_cast<uint32_t>(buf.size()) - cd_offset;

    // End of central directory
    append_u32(buf, 0x06054b50);
    append_u16(buf, 0);
    append_u16(buf, 0);
    append_u16(buf, static_cast<uint16_t>(records.size()));
    append_u16(buf, static_cast<uint16_t>(records.size()));
    append_u32(buf, cd_size);
    append_u32(buf, cd_offset);
    append_u16(buf, 0);

    std::ofstream ofs(zip_path, std::ios::binary);
    CHECK(ofs.is_open());
    ofs.write(reinterpret_cast<const char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
    CHECK(ofs.good());
}

void
test_download_filename_sanitization()
{
    CHECK(orion::sanitize_download_filename("../../.config/autostart/evil.desktop") == "evil.desktop");
    CHECK(orion::sanitize_download_filename("/etc/passwd") == "passwd");
    CHECK(orion::sanitize_download_filename("..\\..\\evil.sh") == "evil.sh");
    CHECK(orion::sanitize_download_filename(".bashrc") == "bashrc");
    CHECK(orion::sanitize_download_filename("...hidden") == "hidden");
    CHECK(orion::sanitize_download_filename(".") == "download");
    CHECK(orion::sanitize_download_filename("..") == "download");
    CHECK(orion::sanitize_download_filename("") == "download");
    CHECK(orion::sanitize_download_filename("///") == "download");

    std::string with_controls("foo\x01\r\nbar.txt");
    with_controls.insert(3, 1, '\0');
    CHECK(orion::sanitize_download_filename(with_controls) == "foobar.txt");

    // Overlong UTF-8 filename should stay <= 200 bytes, preserve extension, and not split multibyte chars.
    std::string long_utf8;
    for (int i = 0; i < 80; ++i) {
        long_utf8 += "\xC3\xA9"; // 2-byte UTF-8 'é'
    }
    long_utf8 += ".pdf";
    const std::string sanitized = orion::sanitize_download_filename(long_utf8);
    CHECK(sanitized.size() <= 200);
    CHECK(sanitized.size() > 4 && sanitized.substr(sanitized.size() - 4) == ".pdf");
    // Ensure valid UTF-8 (no dangling lead byte before .pdf)
    const size_t stem_len = sanitized.size() - 4;
    CHECK(stem_len % 2 == 0);
}

void
test_download_target_containment()
{
    TempDir tmp;
    const auto downloads_dir = tmp.path / "downloads";
    const auto outside_dir = tmp.path / "outside";
    std::filesystem::create_directories(downloads_dir);
    std::filesystem::create_directories(outside_dir);

    CHECK(orion::is_download_target_contained(downloads_dir, downloads_dir / "report.pdf"));
    CHECK(!orion::is_download_target_contained(downloads_dir, downloads_dir / ".." / "outside" / "evil.sh"));
    CHECK(!orion::is_download_target_contained(downloads_dir, downloads_dir));
    CHECK(!orion::is_download_target_contained(downloads_dir, downloads_dir / "sub" / "nested.txt"));

    // Symlink pointing outside downloads_dir must be rejected.
    const auto outside_file = outside_dir / "target.txt";
    {
        std::ofstream ofs(outside_file);
        ofs << "secret";
    }
    const auto escape_link = downloads_dir / "escape.txt";
    std::filesystem::create_symlink(outside_file, escape_link);
    CHECK(!orion::is_download_target_contained(downloads_dir, escape_link));

    // Even a symlink pointing inside downloads_dir must be rejected.
    const auto inside_file = downloads_dir / "real.txt";
    {
        std::ofstream ofs(inside_file);
        ofs << "ok";
    }
    const auto local_link = downloads_dir / "local_link.txt";
    std::filesystem::create_symlink(inside_file, local_link);
    CHECK(!orion::is_download_target_contained(downloads_dir, local_link));
}

void
test_filter_list_url_ssrf_validation()
{
    CHECK(orion::is_allowed_filter_list_url("https://easylist.to/easylist/easylist.txt"));
    CHECK(orion::is_allowed_filter_list_url("http://filters.example.com/list.txt"));

    CHECK(!orion::is_allowed_filter_list_url(""));
    CHECK(!orion::is_allowed_filter_list_url("file:///etc/passwd"));
    CHECK(!orion::is_allowed_filter_list_url("javascript:alert(1)"));
    CHECK(!orion::is_allowed_filter_list_url("ftp://example.com/list.txt"));
    CHECK(!orion::is_allowed_filter_list_url("data:text/plain,hello"));
    CHECK(!orion::is_allowed_filter_list_url("https://example.com/list.txt\nX-Injected: 1"));

    CHECK(!orion::is_allowed_filter_list_url("http://localhost/list.txt"));
    CHECK(!orion::is_allowed_filter_list_url("http://sub.localhost/list.txt"));
    CHECK(!orion::is_allowed_filter_list_url("http://127.0.0.1/list.txt"));
    CHECK(!orion::is_allowed_filter_list_url("http://127.0.0.2:8080/list.txt"));
    CHECK(!orion::is_allowed_filter_list_url("http://0.0.0.0/list.txt"));
    CHECK(!orion::is_allowed_filter_list_url("http://169.254.169.254/latest/meta-data/"));
    CHECK(!orion::is_allowed_filter_list_url("http://[::1]/list.txt"));
    CHECK(!orion::is_allowed_filter_list_url("http://[fe80::1]/list.txt"));
    CHECK(!orion::is_allowed_filter_list_url("http://[::ffff:127.0.0.1]/list.txt"));
    CHECK(!orion::is_allowed_filter_list_url("http://[::ffff:169.254.169.254]/latest"));
}

void
test_private_temp_dir_permissions()
{
    TempDir tmp;
    const char* prev_cache = std::getenv("XDG_CACHE_HOME");
    std::string saved_cache = prev_cache ? prev_cache : "";
    setenv("XDG_CACHE_HOME", tmp.path.c_str(), 1);

    const auto priv_dir = orion::get_private_temp_dir();
    struct stat st{};
    CHECK(stat(priv_dir.c_str(), &st) == 0);
    CHECK((st.st_mode & 0777) == 0700);

    if (prev_cache) {
        setenv("XDG_CACHE_HOME", saved_cache.c_str(), 1);
    } else {
        unsetenv("XDG_CACHE_HOME");
    }
}

void
test_zipper_bomb_protections()
{
    TempDir tmp;
    auto zipper = orion::Zipper::create();
    CHECK(zipper != nullptr);

    // 1) Normal small ZIP succeeds.
    const auto good_zip = tmp.path / "good.zip";
    const std::string hello = "hello cirrus";
    write_test_zip(good_zip, {
        ZipEntrySpec{"manifest.json", std::vector<uint8_t>(hello.begin(), hello.end()), true},
    });
    orion::Zipper::Node good_root;
    CHECK(!zipper->extract_to_memory(good_zip.string(), &good_root));
    CHECK(good_root.children.count("manifest.json") == 1);

    // 2) High-compression-ratio bomb (10 MiB zeros -> ~10 KiB deflated, >1000:1 ratio) must be rejected.
    const auto ratio_bomb = tmp.path / "ratio_bomb.zip";
    write_test_zip(ratio_bomb, {
        ZipEntrySpec{"zeros.bin", std::vector<uint8_t>(10U * 1024U * 1024U, 0), true},
    });
    orion::Zipper::Node ratio_root;
    CHECK(static_cast<bool>(zipper->extract_to_memory(ratio_bomb.string(), &ratio_root)));

    // 3) Entry-count bomb (> 4096 entries) must be rejected.
    const auto count_bomb = tmp.path / "count_bomb.zip";
    std::vector<ZipEntrySpec> many_entries;
    many_entries.reserve(4100);
    for (int i = 0; i < 4100; ++i) {
        many_entries.push_back(ZipEntrySpec{"f" + std::to_string(i) + ".txt", {'a'}, false});
    }
    write_test_zip(count_bomb, many_entries);
    orion::Zipper::Node count_root;
    CHECK(static_cast<bool>(zipper->extract_to_memory(count_bomb.string(), &count_root)));
}

class InMemoryPasswordStorage final : public orion::PasswordStorage {
public:
    orion::Error upsert_password_items(
        const char*, const std::vector<orion::PasswordItemDto>& items) override
    {
        for (const auto& item : items) {
            bool updated = false;
            for (auto& existing : m_items) {
                if (existing.id == item.id) {
                    existing = item;
                    updated = true;
                    break;
                }
            }
            if (!updated) {
                m_items.push_back(item);
            }
        }
        return OK;
    }

    orion::Error get_password_items(
        const char*, std::vector<orion::PasswordItemDto>* out_items) override
    {
        *out_items = m_items;
        return OK;
    }

private:
    std::vector<orion::PasswordItemDto> m_items;
};

void
test_profiles_db_permissions_and_password_host_isolation()
{
    TempDir tmp;
    const auto db_path = tmp.path / "profiles.db";

    InMemoryPasswordStorage storage;
    auto db = orion::ProfilesDb::create("dev.djdeveloperr.Cirrus.test", &storage);
    CHECK(db != nullptr);
    CHECK(!db->open(db_path.string()));
    CHECK(!db->migrate());

    // Verify 0600 permissions on SQLite database file (M-5).
    struct stat st{};
    CHECK(stat(db_path.c_str(), &st) == 0);
    CHECK((st.st_mode & 0777) == 0600);

    // Create a test profile.
    orion::CreateProfileQuery p_query{};
    p_query.name = "Default";
    orion::ProfileId profile_id{};
    orion::BookmarkFoldersChange bf_change{};
    orion::ProfilesChange p_change{};
    orion::OverflowMenuItemsChange om_change{};
    orion::ToolbarItemsChange ti_change{};
    orion::ProgrammableButtonsChange pb_change{};
    CHECK(!db->create_profile(
        p_query, &profile_id, &bf_change, &p_change, &om_change, &ti_change, &pb_change));

    auto add_pw = [&](const std::string& url, const std::string& user) {
        orion::CreatePasswordItemQuery q{};
        q.profile_id = profile_id;
        q.url = url;
        q.username = user;
        q.password = "s3cr3t";
        q.update_existing = false;
        orion::PasswordItemId id{};
        orion::PasswordItemsChange change{};
        bool exists = false;
        CHECK(!db->create_password_item(q, &id, &change, &exists));
    };

    auto count_matches = [&](const std::string& authority) -> size_t {
        orion::GetPasswordItemIdsQuery q{};
        q.profile_id = profile_id;
        q.authority = authority;
        std::vector<orion::PasswordItemId> ids;
        CHECK(!db->get_password_item_ids(q, &ids));
        return ids.size();
    };

    // Multi-tenant isolation: alice.github.io must NOT match bob.github.io or github.io.
    add_pw("https://alice.github.io/login", "alice");
    CHECK(count_matches("alice.github.io") == 1);
    CHECK(count_matches("bob.github.io") == 0);
    CHECK(count_matches("github.io") == 0);

    // Public suffix isolation: bank.co.uk must NOT match evil.co.uk or co.uk.
    add_pw("https://bank.co.uk/signin", "banker");
    CHECK(count_matches("bank.co.uk") == 1);
    CHECK(count_matches("evil.co.uk") == 0);
    CHECK(count_matches("co.uk") == 0);

    // Normal domain: subdomain matches parent, unrelated suffix does NOT.
    add_pw("https://example.com/auth", "user1");
    CHECK(count_matches("example.com") == 1);
    CHECK(count_matches("www.example.com") == 1);
    CHECK(count_matches("login.example.com") == 1);
    CHECK(count_matches("notexample.com") == 0);
}

} // namespace

int
main()
{
    test_download_filename_sanitization();
    test_download_target_containment();
    test_filter_list_url_ssrf_validation();
    test_private_temp_dir_permissions();
    test_zipper_bomb_protections();
    test_profiles_db_permissions_and_password_host_isolation();
    std::printf("All Cirrus security hardening regression tests passed!\n");
    return 0;
}
