#include <core/profiles_db/profiles_db.h>
#include <core/dto/password_item_dto.h>
#include <core/password_storage.h>
#include <common/src/string_util.h>
#include <common/src/csv_util.h>
#include <common/src/uri.h>
#include <common/src/crypto.h>

#include <format>
#include <regex>
#include <string_view>

namespace orion {

namespace {

std::string
normalize_authority_host(std::string host)
{
    for (char& ch : host) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
    if (!host.empty() && host.front() == '[') {
        const auto close = host.find(']');
        if (close != std::string::npos) {
            host.resize(close + 1);
        }
    } else {
        const auto first_colon = host.find(':');
        if (first_colon != std::string::npos && host.rfind(':') == first_colon) {
            host.resize(first_colon);
        }
    }
    while (!host.empty() && host.back() == '.') {
        host.pop_back();
    }
    return host;
}

bool
is_ip_or_localhost_host(std::string_view host)
{
    if (host.empty() || host == "localhost") {
        return true;
    }
    if (host.size() > 10 && host.compare(host.size() - 10, 10, ".localhost") == 0) {
        return true;
    }
    if (host.find(':') != std::string_view::npos || host.find('[') != std::string_view::npos) {
        return true;
    }
    bool all_ipv4_chars = true;
    for (char ch : host) {
        if (!((ch >= '0' && ch <= '9') || ch == '.')) {
            all_ipv4_chars = false;
            break;
        }
    }
    return all_ipv4_chars;
}

bool
is_multitenant_public_suffix(std::string_view domain)
{
    static constexpr std::string_view kMultiTenantSuffixes[] = {
        "github.io", "gitlab.io", "pages.dev", "workers.dev",
        "vercel.app", "now.sh", "netlify.app", "netlify.com",
        "herokuapp.com", "herokudns.com", "appspot.com", "web.app",
        "firebaseapp.com", "cloudfront.net", "s3.amazonaws.com", "amazonaws.com",
        "azurewebsites.net", "azurestaticapps.net", "blob.core.windows.net", "cloudapp.net",
        "fly.dev", "onrender.com", "railway.app", "surge.sh",
        "glitch.me", "repl.co", "replit.dev", "ngrok.io",
        "ngrok-free.app", "trycloudflare.com", "blogspot.com", "wordpress.com",
        "tumblr.com", "medium.com", "substack.com", "notion.site",
        "carrd.co", "webflow.io", "wixsite.com", "squarespace.com",
        "myshopify.com", "github.dev", "codespaces.new", "r2.dev",
        "b-cdn.net", "fastly.net", "akamaized.net", "edgekey.net",
        "storage.googleapis.com", "googleapis.com", "googleusercontent.com",
        "duckdns.org", "ddns.net", "no-ip.org", "eu.org", "us.org",
        "uk.com", "de.com", "eu.com", "cn.com", "co.com", "priv.at",
        "run.app", "cloudfunctions.net", "deno.dev", "val.run",
        "hf.space", "streamlit.app", "gradio.live", "pythonanywhere.com",
        "bitbucket.io", "codeberg.page", "neocities.org", "itch.io",
        "sourceforge.io", "readthedocs.io", "gitbook.io",
    };
    for (std::string_view suffix : kMultiTenantSuffixes) {
        if (domain == suffix) {
            return true;
        }
    }
    return false;
}

bool
is_cc_public_suffix(std::string_view domain)
{
    static constexpr std::string_view kCcPublicSuffixes[] = {
        "co.uk", "org.uk", "ac.uk", "gov.uk", "me.uk", "net.uk", "ltd.uk", "plc.uk", "sch.uk", "nhs.uk", "police.uk",
        "com.au", "net.au", "org.au", "edu.au", "gov.au", "asn.au", "id.au",
        "co.jp", "or.jp", "ne.jp", "ac.jp", "ad.jp", "ed.jp", "go.jp", "gr.jp", "lg.jp",
        "com.br", "net.br", "org.br", "gov.br", "edu.br", "mil.br",
        "co.nz", "net.nz", "org.nz", "govt.nz", "ac.nz", "school.nz",
        "co.in", "net.in", "org.in", "ac.in", "edu.in", "gov.in", "nic.in",
        "co.za", "org.za", "net.za", "gov.za", "edu.za", "ac.za",
        "co.kr", "or.kr", "ne.kr", "go.kr", "ac.kr",
        "com.cn", "net.cn", "org.cn", "gov.cn", "edu.cn",
        "com.hk", "org.hk", "edu.hk", "gov.hk", "net.hk",
        "com.tw", "org.tw", "edu.tw", "gov.tw", "net.tw",
        "com.sg", "org.sg", "edu.sg", "gov.sg", "net.sg",
        "com.my", "org.my", "net.my", "edu.my", "gov.my",
        "com.mx", "org.mx", "gob.mx", "edu.mx", "net.mx",
        "com.ar", "org.ar", "gov.ar", "gob.ar", "edu.ar",
        "com.co", "org.co", "gov.co", "edu.co",
        "com.pe", "org.pe", "gob.pe", "edu.pe",
        "co.il", "org.il", "ac.il", "gov.il", "net.il",
        "com.tr", "org.tr", "net.tr", "gov.tr", "edu.tr",
        "com.ua", "org.ua", "net.ua", "gov.ua", "edu.ua",
        "com.pl", "net.pl", "org.pl", "gov.pl", "edu.pl",
        "co.id", "or.id", "ac.id", "go.id", "web.id", "my.id",
        "co.th", "or.th", "ac.th", "go.th",
        "com.vn", "org.vn", "net.vn", "gov.vn", "edu.vn",
        "com.ph", "org.ph", "net.ph", "gov.ph", "edu.ph",
        "com.pk", "org.pk", "net.pk", "gov.pk", "edu.pk",
        "com.eg", "org.eg", "net.eg", "gov.eg", "edu.eg",
        "com.ng", "org.ng", "net.ng", "gov.ng", "edu.ng",
        "co.ke", "or.ke", "go.ke", "ac.ke",
        "com.sa", "org.sa", "net.sa", "gov.sa", "edu.sa",
        "co.ae", "net.ae", "org.ae", "ac.ae",
        "co.at", "or.at", "gv.at", "ac.at",
        "asso.fr", "gouv.fr",
        "com.es", "org.es", "gob.es", "edu.es",
        "com.pt", "org.pt", "edu.pt", "gov.pt",
        "com.ru", "net.ru", "org.ru",
        "com.gr", "org.gr", "net.gr", "edu.gr", "gov.gr",
        "co.rs", "org.rs", "edu.rs", "gov.rs",
        "com.ro", "com.hr", "com.bg", "com.cy", "com.mt",
        "com.bd", "com.lk", "com.np", "com.jm", "com.tt",
        "co.cr", "co.ve", "co.tz", "co.ug", "co.zw", "co.ma",
        "co.im", "co.je", "co.gg",
    };
    for (std::string_view suffix : kCcPublicSuffixes) {
        if (domain == suffix) {
            return true;
        }
    }
    return false;
}

bool
is_public_suffix(std::string_view domain)
{
    if (domain.empty() || domain.find('.') == std::string_view::npos) {
        return true;
    }
    return is_multitenant_public_suffix(domain) || is_cc_public_suffix(domain);
}

bool
has_multitenant_suffix(std::string_view host)
{
    std::string_view cur = host;
    while (!cur.empty()) {
        if (is_multitenant_public_suffix(cur)) {
            return true;
        }
        const auto dot = cur.find('.');
        if (dot == std::string_view::npos) {
            break;
        }
        cur.remove_prefix(dot + 1);
    }
    return false;
}

std::string
strip_www_if_safe(const std::string& host)
{
    if (host.rfind("www.", 0) == 0 && host.size() > 4) {
        std::string_view rest(host.data() + 4, host.size() - 4);
        if (!is_public_suffix(rest)) {
            return std::string(rest);
        }
    }
    return host;
}

bool
authority_hosts_match(const std::string& item_authority, const std::string& query_authority)
{
    const std::string item_raw = normalize_authority_host(item_authority);
    const std::string query_raw = normalize_authority_host(query_authority);
    if (item_raw.empty() || query_raw.empty()) {
        return false;
    }
    if (item_raw == query_raw) {
        return true;
    }
    // IP addresses, localhost, and multi-tenant hosting domains require exact host match.
    if (is_ip_or_localhost_host(item_raw) || is_ip_or_localhost_host(query_raw)) {
        return false;
    }
    if (has_multitenant_suffix(item_raw) || has_multitenant_suffix(query_raw)) {
        return false;
    }

    const std::string item_host = strip_www_if_safe(item_raw);
    const std::string query_host = strip_www_if_safe(query_raw);
    if (is_public_suffix(item_host) || is_public_suffix(query_host)) {
        return false;
    }
    if (item_host == query_host) {
        return true;
    }

    // Subdomain match only when the parent domain is not itself a public suffix.
    const std::string item_suffix = "." + item_host;
    if (query_host.size() > item_suffix.size() &&
        query_host.compare(query_host.size() - item_suffix.size(), item_suffix.size(), item_suffix) == 0) {
        return true;
    }
    const std::string query_suffix = "." + query_host;
    if (item_host.size() > query_suffix.size() &&
        item_host.compare(item_host.size() - query_suffix.size(), query_suffix.size(), query_suffix) == 0) {
        return true;
    }
    return false;
}

} // namespace

//-------------------------------------------------------------------------
// Password Items
//-------------------------------------------------------------------------

// Returns empty string if parsing fails or secret key is missing
std::string
parse_verification_key_from_otp_auth(const std::string& otp_auth)
{
    std::regex pattern(R"((?:\?|&)secret=([^&]+))");
    std::smatch match;

    if (std::regex_search(otp_auth, match, pattern)) {
        return match[1].str();
    }

    return "";
}

Error
ProfilesDb::fill_verification_code(PasswordItemDto* item)
{
    RAISE_CHECK(item);

    if (item->verification_key.empty()) {
        // Preserve pre-computed live verification_code supplied by an external keychain daemon.
        SUCCEED();
    }

    GenerateTotpVerificationCodeQuery query{
        .verification_key = item->verification_key,
    };

    Error totp_err = generate_totp_verification_code(query, &item->verification_code);
    if (totp_err) {
        log_warning("fill_verification_code failed for %s: %s", item->url.c_str(), totp_err.to_string().c_str());
        item->verification_code = "";
    }
    SUCCEED();
}

Error
ProfilesDb::create_password_item(
    CreatePasswordItemQuery query, PasswordItemId* id, PasswordItemsChange* change, bool* already_exists)
{
    if (query.profile_id == ProfileId(0)) {
        RAISE(ErrorCode::argument, "profile_id is not set");
    }

    std::vector<PasswordItemDto> items;

    // load existing items
    VERIFY(m_password_storage->get_password_items(m_app_id.c_str(), &items));

    // check for existing url-username item
    auto it = std::find_if(items.begin(), items.end(), [&query](const PasswordItemDto& item) {
        return item.profile_id == query.profile_id &&
            item.url == query.url &&
            item.username == query.username;
    });

    if (id && it != items.end()) {
        *id = it->id;
    }

    if (already_exists) {
        *already_exists = (it != items.end());
    }

    if (!query.update_existing && it != items.end()) {
        // do not change anything
        SUCCEED();
    }

    int64_t max_id = 0;
    for (const auto& it : items) {
        if (it.id.value < 1'000'000'000LL && max_id < it.id.value) {
            max_id = it.id.value;
        }
    }

    PasswordItemId new_id(max_id + 1);

    if (id) {
        *id = new_id;
    }

    PasswordItemDto dto{
        .id = new_id,
        .profile_id = query.profile_id,
        .url = query.url,
        .username = query.username,
        .password = query.password,
        .verification_key = query.verification_key,
        .verification_code = query.verification_code,
    };

    items.push_back(dto);

    // store modified items
    VERIFY(m_password_storage->upsert_password_items(m_app_id.c_str(), items));

    fill_verification_code(&dto);

    if (change) {
        change->created.push_back(dto);
    }
    SUCCEED();
}

Error
ProfilesDb::get_password_item_ids(GetPasswordItemIdsQuery query, std::vector<PasswordItemId>* ids)
{
    RAISE_CHECK(ids);

    if (query.profile_id == ProfileId(0)) {
        RAISE(ErrorCode::argument, "profile_id is not set");
    }

    std::vector<PasswordItemDto> items;
    if (!query.authority.empty()) {
        VERIFY(m_password_storage->get_password_items_by_authority(
            m_app_id.c_str(), query.authority, &items));
    } else {
        VERIFY(m_password_storage->get_password_items(m_app_id.c_str(), &items));
    }

    // sort by: profile_id ASC, id ASC
    std::sort(items.begin(), items.end(), [](const PasswordItemDto& a, const PasswordItemDto& b) {
        if (a.profile_id != b.profile_id) {
            return a.profile_id.value < b.profile_id.value;
        }
        return a.id.value < b.id.value;
    });

    for (const auto& item : items) {
        if (item.profile_id != query.profile_id) {
            continue;
        }

        // filter by search text
        if (!query.search_text.empty()) {
            if (!orion::str::contains_case_insensitive(item.url, query.search_text) &&
                !orion::str::contains_case_insensitive(item.username, query.search_text)) {
                continue;
            }
        }

        // filter by authority (supports exact match, www. alias, and safe subdomain match)
        if (!query.authority.empty()) {
            Uri uri = Uri::parse_strict(item.url.c_str());
            std::string item_authority = uri.authority();
            if (item_authority.empty() && !item.url.empty() && item.url.find("://") == std::string::npos) {
                Uri synthesized = Uri::parse_strict(("https://" + item.url).c_str());
                item_authority = synthesized.authority();
            }
            if (!authority_hosts_match(item_authority, query.authority)) {
                continue;
            }
        }

        // filter by username
        if (!query.username.empty()) {
            if (item.username != query.username) {
                continue;
            }
        }

        ids->push_back(item.id);
    }

    SUCCEED();
}

Error
ProfilesDb::get_password_items(const std::vector<PasswordItemId>& ids, std::vector<PasswordItemDto>* items)
{
    RAISE_CHECK(items);

    std::vector<PasswordItemDto> all_items;
    VERIFY(m_password_storage->get_password_items_by_ids(m_app_id.c_str(), ids, &all_items));

    std::set<PasswordItemId> id_set(ids.begin(), ids.end());

    // temporary buffer
    std::vector<PasswordItemDto> result;

    for (auto& item : all_items) {
        if (id_set.find(item.id) != id_set.end()) {
            VERIFY(fill_verification_code(&item));
            result.push_back(item);
        }
    }

    // sort temporary buffer by: profile_id ASC, id ASC
    std::sort(result.begin(), result.end(), [](const PasswordItemDto& a, const PasswordItemDto& b) {
        if (a.profile_id != b.profile_id) {
            return a.profile_id.value < b.profile_id.value;
        }
        return a.id.value < b.id.value;
    });

    // append to output vector
    items->insert(items->end(), result.begin(), result.end());

    SUCCEED();
}

Error
ProfilesDb::update_password_item(UpdatePasswordItemQuery query, PasswordItemsChange* change)
{
    if (query.id == PasswordItemId(0)) {
        RAISE(ErrorCode::argument, "id is not set");
    }

    std::vector<PasswordItemDto> all_items;
    VERIFY(m_password_storage->get_password_items(m_app_id.c_str(), &all_items));

    // find the item to update
    auto it = std::find_if(all_items.begin(), all_items.end(), [&query](const PasswordItemDto& item) {
        return item.id == query.id;
    });

    if (it == all_items.end()) {
        RAISE(ErrorCode::not_found, "password item with id %lld not found", query.id.value);
    }

    // update fields
    PasswordItemDto& item = *it;
    
    if (query.update_url) {
        item.url = query.url;
    }
    
    if (query.update_username) {
        item.username = query.username;
    }

    if (query.update_password) {
        item.password = query.password;
    }

    if (query.update_verification_key) {
        item.verification_key = query.verification_key;
        if (item.verification_key.empty()) {
            item.verification_code.clear();
        }
    }

    if (query.update_verification_code) {
        item.verification_code = query.verification_code;
    }

    // store modified items
    VERIFY(m_password_storage->upsert_password_items(m_app_id.c_str(), all_items));

    VERIFY(fill_verification_code(&item));

    if (change) {
        change->updated.push_back(item);
    }
    SUCCEED();
}

Error
ProfilesDb::delete_password_items(const std::vector<PasswordItemId>& ids, PasswordItemsChange* change)
{
    if (ids.empty()) {
        log_warning("delete_password_items: called with empty ids vector");
        SUCCEED();
    }

    std::vector<PasswordItemDto> all_items;
    VERIFY(m_password_storage->get_password_items(m_app_id.c_str(), &all_items));

    // check that all ids exist
    for (const auto& id : ids) {
        auto it = std::find_if(all_items.begin(), all_items.end(), [&id](const PasswordItemDto& item) {
            return item.id == id;
        });
        if (it == all_items.end()) {
            log_warning("delete_password_items: password item with id %lld not found", id.value);
        }
    }

    std::set<PasswordItemId> id_set(ids.begin(), ids.end());
    std::vector<PasswordItemDto> remaining_items;

    for (const auto& item : all_items) {
        if (id_set.find(item.id) != id_set.end()) {
            // item to delete
            if (change) {
                change->deleted.push_back(item.id);
            }
        } else {
            // keep this item
            remaining_items.push_back(item);
        }
    }

    // store remaining items
    VERIFY(m_password_storage->upsert_password_items(m_app_id.c_str(), remaining_items));
    
    SUCCEED();
}

static std::string
get_otp_auth_csv_field(const PasswordItemDto& item)
{
    if (item.verification_key.empty()) {
        return "";
    }

    return std::format(
        "otpauth://totp/{}:{}?secret={}",
        item.url,
        item.username,
        item.verification_key
    );
}

Error
ProfilesDb::get_password_items_csv_export(const std::vector<PasswordItemId>& ids, std::string* out_csv)
{
    RAISE_CHECK(out_csv);

    std::vector<PasswordItemDto> items;
    VERIFY(get_password_items(ids, &items));

    std::vector<std::vector<std::string>> csv_rows;

    // header
    csv_rows.push_back({
        "Title", "URL", "Username", "Password", "OTPAuth"
    });

    for (const PasswordItemDto& item : items) {
        std::vector<std::string> fields;

        Uri uri = Uri::parse_strict(item.url.c_str());
        std::string website = item.url;
        if (!uri.authority().empty()) {
            website = uri.authority();
        }

        std::string otp_auth = get_otp_auth_csv_field(item);

        fields.push_back(website + " (" + item.username + ")");
        fields.push_back(item.url);
        fields.push_back(item.username);
        fields.push_back(item.password);
        fields.push_back(otp_auth);

        csv_rows.push_back(fields);
    }

    char delimiter = ',';
    std::string newline = "\n";    
    for (const std::vector<std::string>& row : csv_rows) {
        size_t n = 0;
        for (const std::string& field : row) {
            *out_csv += escape_csv_field(field, delimiter);
            n++;
            if (n < row.size()) {
                *out_csv += std::string(1, delimiter);
            }
        }
        *out_csv += newline;
    }
    SUCCEED();
}

// enum class CsvType {
//     unknown,
//     orion,
//     firefox,
//     chrome,
//     opera,
// };

static Error
parse_csv_row(
    const std::vector<std::string>& header, const std::vector<std::string>& row, PasswordItemDto* out_item)
{
    RAISE_CHECK(out_item);

    // std::map<CsvType, std::vector<std::string>> known_headers = {
    //     { CsvType::orion,   { "Title", "URL", "Username", "Password", "OTPAuth" } },
    //     { CsvType::firefox, { "url", "username", "password" } },
    //     { CsvType::chrome,  { "name", "url", "username", "password" } },
    //     { CsvType::opera,   { "name", "url", "username", "password" } },
    // };

    {
        auto it = std::find_if(header.begin(), header.end(), [](const std::string& col) {
            return orion::str::equals_case_insensitive(col, "title");
        });

        if (it != header.end()) {
            std::size_t idx = std::distance(header.begin(), it);
            if (idx < row.size()) {
                std::string title = row[idx];

                // Strip " (Passwords not saved)" suffix if present (used in Orion CSV export)
                std::string suffix = " (Passwords not saved)";
                if (title.size() >= suffix.size() &&
                    title.compare(title.size() - suffix.size(), suffix.size(), suffix) == 0)
                {
                    // No special field is needed at the moment:
                    //out_item->never_for_this_website = true;
                }
            }
        }
    }
    {
        auto it = std::find_if(header.begin(), header.end(), [](const std::string& col) {
            return orion::str::equals_case_insensitive(col, "url");
        });

        if (it != header.end()) {
            std::size_t idx = std::distance(header.begin(), it);
            if (idx < row.size()) {
                std::string url = row[idx];
                out_item->url = url;
            }
        }
    }
    {
        auto it = std::find_if(header.begin(), header.end(), [](const std::string& col) {
            return orion::str::equals_case_insensitive(col, "username");
        });

        if (it != header.end()) {
            std::size_t idx = std::distance(header.begin(), it);
            if (idx < row.size()) {
                out_item->username = row[idx];

                // If the username is "Passwords not saved", we should not offer to save passwords for this website
            }
        }
    }
    {
        auto it = std::find_if(header.begin(), header.end(), [](const std::string& col) {
            return orion::str::equals_case_insensitive(col, "password");
        });

        if (it != header.end()) {
            std::size_t idx = std::distance(header.begin(), it);
            if (idx < row.size()) {
                out_item->password = row[idx];
            }
        }
    }
    {
        auto it = std::find_if(header.begin(), header.end(), [](const std::string& col) {
            return orion::str::equals_case_insensitive(col, "otpauth");
        });

        if (it != header.end()) {
            std::size_t idx = std::distance(header.begin(), it);
            if (idx < row.size()) {
                std::string otp_auth = row[idx];
                std::string verification_key = parse_verification_key_from_otp_auth(otp_auth);
                out_item->verification_key = verification_key;
            }
        }
    }
    SUCCEED();
}

Error
ProfilesDb::import_password_items_from_csv(
    ImportPasswordItemsFromCsvQuery query, std::vector<PasswordItemDto>* out_imported,
    std::vector<PasswordItemDto>* out_not_imported, PasswordItemsChange* change)
{
    RAISE_CHECK(out_imported);
    RAISE_CHECK(out_not_imported);

    std::vector<std::vector<std::string>> csv_rows;
    VERIFY(parse_csv(query.csv_text, ',', &csv_rows));

    std::vector<PasswordItemDto> csv_items;
    std::vector<std::string> header;

    for (size_t i = 0; i < csv_rows.size(); i++) {
        if (i == 0) {
            header = csv_rows[i];
            continue;
        }

        const std::vector<std::string>& row = csv_rows[i];

        PasswordItemDto item{};
        VERIFY(parse_csv_row(header, row, &item));

        if (item.url.empty() || item.username.empty()) {
            size_t line_num = i + 1;
            log_warning("import_password_items_from_csv: skipping row %zu with empty url or username", line_num);
            continue;
        }
    
        csv_items.push_back(PasswordItemDto{
            .id = PasswordItemId(0), // will be assigned later
            .profile_id = query.profile_id,
            .url = item.url,
            .username = item.username,
            .password = item.password,
            .verification_key = item.verification_key,
            .verification_code = "",
        });
    }

    std::vector<PasswordItemId> existing_ids;
    VERIFY(get_password_item_ids({.profile_id = query.profile_id}, &existing_ids));
    std::vector<PasswordItemDto> existing_items;
    VERIFY(get_password_items(existing_ids, &existing_items));

    for (const PasswordItemDto& csv_item : csv_items) {
        // check for duplicates
        auto it = std::find_if(
            existing_items.begin(), existing_items.end(),
            [&csv_item](const PasswordItemDto& existing_item) {
                return existing_item.url == csv_item.url && existing_item.username == csv_item.username;
            });

        if (it != existing_items.end()) {
            // duplicate found
            if (it->password != csv_item.password) {
                // mark as not imported if password differs
                out_not_imported->push_back(csv_item);
            } else {
                // treat as already imported
                out_imported->push_back(*it);
            }
            continue;
        }

        // assign new id
        PasswordItemDto new_item = csv_item;
        new_item.id = PasswordItemId(0); // will be assigned in create_password_item

        // create the new password item
        PasswordItemId new_id;
        VERIFY(create_password_item(
            CreatePasswordItemQuery{
                .profile_id = new_item.profile_id,
                .url = new_item.url,
                .username = new_item.username,
                .password = new_item.password,
                .verification_key = new_item.verification_key,
                .verification_code = new_item.verification_code,
                .update_existing = true,
            },
            &new_id,
            change,
            nullptr /* already_exists */
        ));

        new_item.id = new_id;
        out_imported->push_back(new_item);
    }
    SUCCEED();
}

Error
ProfilesDb::generate_totp_verification_code(GenerateTotpVerificationCodeQuery query, std::string* out_code)
{
    uint64_t timestamp = query.timestamp;
    if (timestamp == 0) {
        timestamp = time(NULL);
    }

    std::string code;
    VERIFY(crypto::totp(
        query.verification_key.c_str(), query.digits, timestamp, query.period_seconds, query.algo, &code
    ));
    if (out_code) {
        *out_code = code;
    }
    SUCCEED();
}

} // namespace orion
