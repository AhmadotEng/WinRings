#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cwctype>
#include <string>
#include <string_view>

namespace winrings
{
    inline constexpr wchar_t kUpdateGitHubApiHost[] = L"api.github.com";
    inline constexpr wchar_t kUpdateGitHubLatestPath[] = L"/repos/AhmadotEng/WinRings/releases/latest";
    inline constexpr wchar_t kUpdateAssetFileName[] = L"WinRingsSetup.exe";

    enum class UpdateUiState : uint8_t
    {
        Idle = 0,
        Checking,
        UpToDate,
        UpdateAvailable,
        Downloading,
        Installing,
        Error
    };

    struct ParsedSemVer
    {
        bool valid = false;
        std::array<uint32_t, 4> parts{ 0, 0, 0, 0 };
        bool isPrerelease = false;
    };

    inline ParsedSemVer ParseVersionString(std::wstring_view raw) noexcept
    {
        ParsedSemVer out{};
        size_t i = 0;
        while (i < raw.size() && std::iswspace(raw[i]))
            ++i;
        if (i < raw.size() && (raw[i] == L'v' || raw[i] == L'V'))
            ++i;
        if (i >= raw.size() || !std::iswdigit(raw[i]))
            return out;

        size_t partIdx = 0;
        while (i < raw.size() && partIdx < 4)
        {
            if (!std::iswdigit(raw[i]))
                return {};
            uint64_t val = 0;
            while (i < raw.size() && std::iswdigit(raw[i]))
            {
                val = val * 10ull + static_cast<uint64_t>(raw[i] - L'0');
                if (val > 0xFFFFFFFFull)
                    return {};
                ++i;
            }
            out.parts[partIdx++] = static_cast<uint32_t>(val);
            if (i < raw.size() && raw[i] == L'.')
            {
                ++i;
                if (i >= raw.size() || !std::iswdigit(raw[i]))
                    return {};
            }
            else
            {
                break;
            }
        }

        if (i < raw.size())
        {
            if (raw[i] == L'-')
            {
                out.isPrerelease = true;
            }
            else if (raw[i] != L'+' && !std::iswspace(raw[i]))
            {
                return {};
            }
        }

        out.valid = (partIdx > 0);
        return out;
    }

    inline int CompareVersions(const ParsedSemVer& a, const ParsedSemVer& b) noexcept
    {
        for (size_t i = 0; i < 4; ++i)
        {
            if (a.parts[i] < b.parts[i]) return -1;
            if (a.parts[i] > b.parts[i]) return 1;
        }
        if (a.isPrerelease != b.isPrerelease)
            return a.isPrerelease ? -1 : 1;
        return 0;
    }

    inline bool IsUpdateNewer(std::wstring_view currentVer, std::wstring_view latestTag) noexcept
    {
        const ParsedSemVer cur = ParseVersionString(currentVer);
        const ParsedSemVer lat = ParseVersionString(latestTag);
        if (!cur.valid || !lat.valid)
            return false;
        return CompareVersions(lat, cur) > 0;
    }

    inline std::wstring FormatDisplayVersionTag(std::wstring_view rawTag)
    {
        size_t start = 0;
        while (start < rawTag.size() && std::iswspace(rawTag[start]))
            ++start;
        size_t end = rawTag.size();
        while (end > start && std::iswspace(rawTag[end - 1]))
            --end;
        const std::wstring_view trimmed = rawTag.substr(start, end - start);
        if (trimmed.empty())
            return {};
        if (trimmed[0] == L'v' || trimmed[0] == L'V')
            return std::wstring(L"v") + std::wstring(trimmed.substr(1));
        return std::wstring(L"v") + std::wstring(trimmed);
    }

    struct ParsedHttpsUrl
    {
        bool valid = false;
        std::wstring host;
        uint16_t port = 443;
        std::wstring pathAndQuery;
    };

    inline ParsedHttpsUrl ParseHttpsUrl(std::wstring_view url)
    {
        ParsedHttpsUrl out{};
        constexpr std::wstring_view kPrefix = L"https://";
        if (url.size() <= kPrefix.size())
            return out;
        for (size_t i = 0; i < kPrefix.size(); ++i)
        {
            if (std::towlower(url[i]) != kPrefix[i])
                return out;
        }
        for (wchar_t ch : url)
        {
            if (ch <= 0x20 || ch == 0x7F)
                return out;
        }

        const std::wstring_view rest = url.substr(kPrefix.size());
        const size_t slashPos = rest.find(L'/');
        const std::wstring_view authority = (slashPos == std::wstring_view::npos) ? rest : rest.substr(0, slashPos);
        const std::wstring_view path = (slashPos == std::wstring_view::npos) ? std::wstring_view(L"/") : rest.substr(slashPos);
        if (authority.empty() || authority.find(L'@') != std::wstring_view::npos)
            return out;

        std::wstring_view hostView = authority;
        uint16_t port = 443;
        const size_t colonPos = authority.rfind(L':');
        if (colonPos != std::wstring_view::npos)
        {
            hostView = authority.substr(0, colonPos);
            const std::wstring_view portView = authority.substr(colonPos + 1);
            if (portView.empty() || portView.size() > 5)
                return out;
            uint32_t p = 0;
            for (wchar_t ch : portView)
            {
                if (!std::iswdigit(ch))
                    return out;
                p = p * 10u + static_cast<uint32_t>(ch - L'0');
            }
            if (p == 0 || p > 65535u)
                return out;
            port = static_cast<uint16_t>(p);
        }

        if (hostView.empty() || hostView.front() == L'.' || hostView.back() == L'.')
            return out;

        out.host.reserve(hostView.size());
        for (wchar_t ch : hostView)
            out.host.push_back(static_cast<wchar_t>(std::towlower(ch)));
        out.port = port;
        out.pathAndQuery.assign(path.begin(), path.end());
        out.valid = true;
        return out;
    }

    inline bool IsTrustedUpdateDownloadUrl(std::wstring_view url) noexcept
    {
        const ParsedHttpsUrl parsed = ParseHttpsUrl(url);
        if (!parsed.valid || parsed.port != 443)
            return false;
        const std::wstring& h = parsed.host;
        if (h == L"github.com" || h == L"api.github.com" ||
            h == L"objects.githubusercontent.com" ||
            h == L"release-assets.githubusercontent.com")
        {
            return true;
        }
        constexpr std::wstring_view kSuffix = L".githubusercontent.com";
        if (h.size() > kSuffix.size() &&
            h.compare(h.size() - kSuffix.size(), kSuffix.size(), kSuffix) == 0)
        {
            return true;
        }
        return false;
    }

    struct GitHubReleaseInfo
    {
        bool valid = false;
        bool isDraft = false;
        bool isPrerelease = false;
        std::wstring tagName;
        std::wstring htmlUrl;
        std::wstring assetName;
        std::wstring downloadUrl;
        uint64_t assetSize = 0;
    };

    namespace update_detail
    {
        inline void SkipWs(std::string_view s, size_t& pos) noexcept
        {
            while (pos < s.size() && (s[pos] == ' ' || s[pos] == '\t' || s[pos] == '\r' || s[pos] == '\n'))
                ++pos;
        }

        inline bool ParseJsonStringUtf8(std::string_view s, size_t& pos, std::string& out)
        {
            out.clear();
            if (pos >= s.size() || s[pos] != '"')
                return false;
            ++pos;
            while (pos < s.size())
            {
                const char ch = s[pos++];
                if (ch == '"')
                    return true;
                if (ch == '\\')
                {
                    if (pos >= s.size())
                        return false;
                    const char esc = s[pos++];
                    switch (esc)
                    {
                    case '"':  out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/':  out.push_back('/'); break;
                    case 'b':  out.push_back('\b'); break;
                    case 'f':  out.push_back('\f'); break;
                    case 'n':  out.push_back('\n'); break;
                    case 'r':  out.push_back('\r'); break;
                    case 't':  out.push_back('\t'); break;
                    case 'u':
                    {
                        if (pos + 4 > s.size())
                            return false;
                        uint32_t cp = 0;
                        for (int k = 0; k < 4; ++k)
                        {
                            const char h = s[pos++];
                            cp <<= 4;
                            if (h >= '0' && h <= '9') cp |= static_cast<uint32_t>(h - '0');
                            else if (h >= 'a' && h <= 'f') cp |= static_cast<uint32_t>(10 + h - 'a');
                            else if (h >= 'A' && h <= 'F') cp |= static_cast<uint32_t>(10 + h - 'A');
                            else return false;
                        }
                        if (cp < 0x80u)
                            out.push_back(static_cast<char>(cp));
                        else
                            out.push_back('?');
                        break;
                    }
                    default:
                        out.push_back(esc);
                        break;
                    }
                }
                else
                {
                    out.push_back(ch);
                }
            }
            return false;
        }

        inline bool SkipJsonValue(std::string_view s, size_t& pos) noexcept
        {
            SkipWs(s, pos);
            if (pos >= s.size())
                return false;
            const char c = s[pos];
            if (c == '"')
            {
                std::string dummy;
                return ParseJsonStringUtf8(s, pos, dummy);
            }
            if (c == '{' || c == '[')
            {
                const char openC = c;
                const char closeC = (c == '{') ? '}' : ']';
                int depth = 0;
                while (pos < s.size())
                {
                    const char cur = s[pos];
                    if (cur == '"')
                    {
                        std::string dummy;
                        if (!ParseJsonStringUtf8(s, pos, dummy))
                            return false;
                        continue;
                    }
                    if (cur == openC) ++depth;
                    else if (cur == closeC)
                    {
                        --depth;
                        ++pos;
                        if (depth == 0)
                            return true;
                        continue;
                    }
                    ++pos;
                }
                return false;
            }
            // Number, boolean, or null
            const size_t start = pos;
            while (pos < s.size())
            {
                const char cur = s[pos];
                if (cur == ',' || cur == '}' || cur == ']' || cur == ' ' || cur == '\t' || cur == '\r' || cur == '\n')
                    break;
                ++pos;
            }
            return pos > start;
        }

        inline bool ParseJsonUint64(std::string_view s, size_t& pos, uint64_t& out) noexcept
        {
            SkipWs(s, pos);
            if (pos >= s.size() || s[pos] < '0' || s[pos] > '9')
                return false;
            uint64_t v = 0;
            while (pos < s.size() && s[pos] >= '0' && s[pos] <= '9')
            {
                v = v * 10ull + static_cast<uint64_t>(s[pos] - '0');
                ++pos;
            }
            out = v;
            return true;
        }

        inline bool ParseJsonBool(std::string_view s, size_t& pos, bool& out) noexcept
        {
            SkipWs(s, pos);
            if (s.substr(pos, 4) == "true")
            {
                pos += 4;
                out = true;
                return true;
            }
            if (s.substr(pos, 5) == "false")
            {
                pos += 5;
                out = false;
                return true;
            }
            return false;
        }

        inline std::wstring AsciiUtf8ToWide(std::string_view utf8)
        {
            std::wstring w;
            w.reserve(utf8.size());
            for (unsigned char ch : utf8)
                w.push_back(static_cast<wchar_t>(ch));
            return w;
        }

        inline bool EqualsAsciiCaseInsensitive(std::string_view a, std::string_view b) noexcept
        {
            if (a.size() != b.size())
                return false;
            for (size_t i = 0; i < a.size(); ++i)
            {
                const char ca = (a[i] >= 'A' && a[i] <= 'Z') ? static_cast<char>(a[i] + 32) : a[i];
                const char cb = (b[i] >= 'A' && b[i] <= 'Z') ? static_cast<char>(b[i] + 32) : b[i];
                if (ca != cb)
                    return false;
            }
            return true;
        }

        inline bool EndsWithAsciiCaseInsensitive(std::string_view s, std::string_view suffix) noexcept
        {
            if (s.size() < suffix.size())
                return false;
            return EqualsAsciiCaseInsensitive(s.substr(s.size() - suffix.size()), suffix);
        }

        inline void ParseAssetsArray(std::string_view s, size_t& pos, GitHubReleaseInfo& info)
        {
            SkipWs(s, pos);
            if (pos >= s.size() || s[pos] != '[')
            {
                SkipJsonValue(s, pos);
                return;
            }
            ++pos; // '['

            bool foundExact = false;
            while (pos < s.size())
            {
                SkipWs(s, pos);
                if (pos >= s.size())
                    return;
                if (s[pos] == ']')
                {
                    ++pos;
                    return;
                }
                if (s[pos] == ',')
                {
                    ++pos;
                    continue;
                }
                if (s[pos] != '{')
                {
                    if (!SkipJsonValue(s, pos))
                        return;
                    continue;
                }

                // Parse single asset object
                ++pos; // '{'
                std::string aName;
                std::string aUrl;
                uint64_t aSize = 0;
                while (pos < s.size())
                {
                    SkipWs(s, pos);
                    if (pos >= s.size())
                        return;
                    if (s[pos] == '}')
                    {
                        ++pos;
                        break;
                    }
                    if (s[pos] == ',')
                    {
                        ++pos;
                        continue;
                    }
                    std::string key;
                    if (!ParseJsonStringUtf8(s, pos, key))
                        return;
                    SkipWs(s, pos);
                    if (pos >= s.size() || s[pos] != ':')
                        return;
                    ++pos;
                    SkipWs(s, pos);
                    if (key == "name")
                        ParseJsonStringUtf8(s, pos, aName);
                    else if (key == "browser_download_url")
                        ParseJsonStringUtf8(s, pos, aUrl);
                    else if (key == "size")
                        ParseJsonUint64(s, pos, aSize);
                    else if (!SkipJsonValue(s, pos))
                        return;
                }

                if (!aName.empty() && !aUrl.empty())
                {
                    const bool exact = EqualsAsciiCaseInsensitive(aName, "WinRingsSetup.exe");
                    const bool fallbackExe = (!foundExact && info.downloadUrl.empty() &&
                        EndsWithAsciiCaseInsensitive(aName, ".exe"));
                    if (exact || fallbackExe)
                    {
                        info.assetName = AsciiUtf8ToWide(aName);
                        info.downloadUrl = AsciiUtf8ToWide(aUrl);
                        info.assetSize = aSize;
                        if (exact)
                            foundExact = true;
                    }
                }
            }
        }
    } // namespace update_detail

    inline GitHubReleaseInfo ParseGitHubLatestReleaseJson(std::string_view json)
    {
        GitHubReleaseInfo info{};
        size_t pos = 0;
        update_detail::SkipWs(json, pos);
        if (pos >= json.size() || json[pos] != '{')
            return info;
        ++pos; // '{'

        while (pos < json.size())
        {
            update_detail::SkipWs(json, pos);
            if (pos >= json.size() || json[pos] == '}')
                break;
            if (json[pos] == ',')
            {
                ++pos;
                continue;
            }
            std::string key;
            if (!update_detail::ParseJsonStringUtf8(json, pos, key))
                return {};
            update_detail::SkipWs(json, pos);
            if (pos >= json.size() || json[pos] != ':')
                return {};
            ++pos;
            update_detail::SkipWs(json, pos);

            if (key == "tag_name")
            {
                std::string val;
                if (update_detail::ParseJsonStringUtf8(json, pos, val))
                    info.tagName = update_detail::AsciiUtf8ToWide(val);
            }
            else if (key == "html_url")
            {
                std::string val;
                if (update_detail::ParseJsonStringUtf8(json, pos, val))
                    info.htmlUrl = update_detail::AsciiUtf8ToWide(val);
            }
            else if (key == "draft")
            {
                update_detail::ParseJsonBool(json, pos, info.isDraft);
            }
            else if (key == "prerelease")
            {
                update_detail::ParseJsonBool(json, pos, info.isPrerelease);
            }
            else if (key == "assets")
            {
                update_detail::ParseAssetsArray(json, pos, info);
            }
            else
            {
                if (!update_detail::SkipJsonValue(json, pos))
                    return {};
            }
        }

        info.valid = !info.tagName.empty() && ParseVersionString(info.tagName).valid;
        return info;
    }

    inline bool IsValidPeExecutablePrefix(const uint8_t* data, size_t size) noexcept
    {
        return data != nullptr && size >= 64 && data[0] == 'M' && data[1] == 'Z';
    }

    inline std::wstring BuildSilentUpdateCommandLine(
        std::wstring_view setupExePath,
        bool preserveStartupEnabled,
        bool preserveDesktopShortcut)
    {
        std::wstring cmd;
        cmd.reserve(setupExePath.size() + 64);
        cmd.push_back(L'"');
        cmd.append(setupExePath);
        cmd.append(L"\" --install --silent");
        if (!preserveStartupEnabled)
            cmd.append(L" --no-startup");
        if (preserveDesktopShortcut)
            cmd.append(L" --desktop-shortcut");
        return cmd;
    }

    inline bool IsUpdateFooterActionClickable(UpdateUiState state) noexcept
    {
        return state == UpdateUiState::Idle ||
            state == UpdateUiState::UpToDate ||
            state == UpdateUiState::UpdateAvailable ||
            state == UpdateUiState::Error;
    }

    inline std::wstring FormatUpdateFooterLabel(
        UpdateUiState state,
        std::wstring_view latestTag,
        int downloadPercent,
        std::wstring_view errorLabel = {})
    {
        switch (state)
        {
        case UpdateUiState::Idle:
            return L"Check for updates";
        case UpdateUiState::Checking:
            return L"Checking\u2026";
        case UpdateUiState::UpToDate:
            return L"Up to date";
        case UpdateUiState::UpdateAvailable:
        {
            const std::wstring disp = FormatDisplayVersionTag(latestTag);
            return disp.empty() ? L"Install update" : (L"Update to " + disp);
        }
        case UpdateUiState::Downloading:
        {
            if (downloadPercent >= 0 && downloadPercent <= 100)
                return L"Downloading " + std::to_wstring(downloadPercent) + L"%\u2026";
            return L"Downloading\u2026";
        }
        case UpdateUiState::Installing:
            return L"Installing update\u2026";
        case UpdateUiState::Error:
            return errorLabel.empty() ? L"Update check failed" : std::wstring(errorLabel);
        }
        return L"Check for updates";
    }
} // namespace winrings
