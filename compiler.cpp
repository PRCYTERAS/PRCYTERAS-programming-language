#define NOMINMAX
#include <windows.h>
#include <wininet.h>
#include <bcrypt.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cctype>
#include <cstdint>
#include <filesystem>
#include <fcntl.h>
#include <fstream>
#include <functional>
#include <iostream>
#include <io.h>
#include <limits>
#include <optional>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "pcy_optimizer.hpp"

namespace fs = std::filesystem;

// ben yaptim codex - 2026-11-15 - yalnizca stdlibCall icinde gercek runtime yonlendirmesi olan moduller
static const std::unordered_set<std::string>& stdlibNamespaces() {
    static const std::unordered_set<std::string> names = {
        "Json", "Base64", "Regex", "DateTime", "Toml", "Yaml", "Xml", "Dotenv",
        "Uuid", "Logger", "Stats", "Fuzzy",
        "GoogleGenai", "OpenAi", "Anthropic", "Ollama", "Groq", "HuggingFace", "ElevenLabs", "Whisper", "StabilityAi",
        "VectorDb", "NeuralNet", "NeatAi", "Pathfinding", "NavMesh3D", "BehaviorTree", "Discord", "DiscordRpc", "Telegram",
        "WhatsApp", "Twitch", "YouTubeLive", "Slack", "Smtp", "Webhook", "Irc",
        "Http", "Socket", "WebSocket", "WebServer", "Html", "Downloader", "Ftp",
        "Dns", "OAuth2", "Jwt", "RateLimiter", "Upnp", "Steam", "Sqlite",
        "Firebase", "Supabase", "Redis", "MySql", "BinaryPack",
        "Camera2D", "Tween", "Particle2D", "Lighting2D", "Physics2D", "Ecs", "Gamepad",
        "Localization", "Noise", "QrCode", "Crypto", "Argon2", "ZipArchive",
        "FileWatcher", "Clipboard", "WinDialog", "Registry", "Screenshot", "GifRecorder", "FontLoader", "ImageEdit", "TrayIcon", "CliArgs", "TerminalUi", "LinAlg", "FixedPoint",
        "BigInt", "Decimal", "Profiler", "UnitTest", "Scheduler"
    };
    return names;
}
static bool isStdlibNamespace(const std::string& name) { return stdlibNamespaces().count(name) != 0; }
static std::unordered_set<std::string> baseNamespaceRoots() {
    std::unordered_set<std::string> roots{"Engine", "Engine3D", "Physics3D", "UI", "Color", "File", "Dosya", "Console", "Konsol", "Math", "Matematik", "System", "Sistem", "String", "Metin", "Arena", "Scheduler"};
    roots.insert(stdlibNamespaces().begin(), stdlibNamespaces().end());
    return roots;
}

// ben yaptım opencode - 2026-11-14 - yerel paket yoneticisi ve stdlib modulleri
static fs::path prcyterasDataRoot() {
    std::vector<wchar_t> buffer(32768);
    const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", buffer.data(), static_cast<DWORD>(buffer.size()));
    if (length == 0 || length >= buffer.size()) return {};
    return fs::path(std::wstring(buffer.data(), length)) / L"PRCYTERAS";
}

static fs::path installedPackagesRoot() {
    const fs::path root = prcyterasDataRoot();
    return root.empty() ? fs::path{} : root / L"packages";
}

static fs::path bundledPackagesRoot() {
    std::wstring buffer(32768, L'\0');
    const DWORD size = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (size == 0 || size >= buffer.size()) return {};
    buffer.resize(size);
    return fs::path(buffer).parent_path() / L"packages";
}

static std::string trimPackageText(std::string value) {
    std::size_t first = 0;
    while (first < value.size() && std::isspace(static_cast<unsigned char>(value[first]))) ++first;
    std::size_t last = value.size();
    while (last > first && std::isspace(static_cast<unsigned char>(value[last - 1]))) --last;
    return value.substr(first, last - first);
}

struct PtsTomlConfig {
    fs::path file;
    std::optional<std::string> projectName;
    std::optional<bool> windowed;
    std::optional<bool> portable;
    bool hasRelease = false;
    std::optional<fs::path> optTool;
    std::optional<fs::path> compiler;
    std::optional<std::vector<std::string>> passes;
    std::optional<std::vector<std::string>> flags;
    std::optional<fs::path> pgoProfile;
};

static std::string stripTomlComment(const std::string& line) {
    bool quoted = false;
    bool escaped = false;
    for (std::size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (quoted) {
            if (escaped) escaped = false;
            else if (c == '\\') escaped = true;
            else if (c == '"') quoted = false;
        } else if (c == '"') {
            quoted = true;
        } else if (c == '#') {
            return line.substr(0, i);
        }
    }
    return line;
}

static bool tomlArrayIsComplete(const std::string& value) {
    bool quoted = false;
    bool escaped = false;
    int depth = 0;
    for (const char c : value) {
        if (quoted) {
            if (escaped) escaped = false;
            else if (c == '\\') escaped = true;
            else if (c == '"') quoted = false;
        } else if (c == '"') {
            quoted = true;
        } else if (c == '[') {
            ++depth;
        } else if (c == ']') {
            if (--depth == 0) return true;
            if (depth < 0) return true;
        }
    }
    return false;
}

static std::string parseTomlStringAt(const std::string& value, std::size_t& position) {
    if (position >= value.size() || value[position] != '"')
        throw std::runtime_error("TOML dizesi cift tirnak icinde olmali.");
    ++position;
    std::string result;
    while (position < value.size()) {
        const char c = value[position++];
        if (c == '"') return result;
        if (c != '\\') {
            result.push_back(c);
            continue;
        }
        if (position >= value.size()) throw std::runtime_error("TOML dizesinde eksik kacis dizisi.");
        switch (value[position++]) {
        case '"': result.push_back('"'); break;
        case '\\': result.push_back('\\'); break;
        case 'b': result.push_back('\b'); break;
        case 'f': result.push_back('\f'); break;
        case 'n': result.push_back('\n'); break;
        case 'r': result.push_back('\r'); break;
        case 't': result.push_back('\t'); break;
        default: throw std::runtime_error("TOML dizesinde desteklenmeyen kacis dizisi.");
        }
    }
    throw std::runtime_error("TOML dizesi kapatilmamis.");
}

static std::string parseTomlString(const std::string& value) {
    std::size_t position = 0;
    const std::string result = parseTomlStringAt(value, position);
    if (!trimPackageText(value.substr(position)).empty())
        throw std::runtime_error("TOML dizesinden sonra beklenmeyen veri var.");
    return result;
}

static bool parseTomlBoolean(const std::string& value) {
    if (value == "true") return true;
    if (value == "false") return false;
    throw std::runtime_error("TOML boolean degeri true veya false olmali.");
}

static std::vector<std::string> parseTomlStringArray(const std::string& value) {
    std::size_t position = 0;
    while (position < value.size() && std::isspace(static_cast<unsigned char>(value[position]))) ++position;
    if (position >= value.size() || value[position++] != '[')
        throw std::runtime_error("TOML dizi degeri '[' ile baslamali.");
    std::vector<std::string> result;
    for (;;) {
        while (position < value.size() && std::isspace(static_cast<unsigned char>(value[position]))) ++position;
        if (position >= value.size()) throw std::runtime_error("TOML dizisi kapatilmamis.");
        if (value[position] == ']') {
            ++position;
            break;
        }
        result.push_back(parseTomlStringAt(value, position));
        while (position < value.size() && std::isspace(static_cast<unsigned char>(value[position]))) ++position;
        if (position < value.size() && value[position] == ',') {
            ++position;
            continue;
        }
        if (position < value.size() && value[position] == ']') {
            ++position;
            break;
        }
        throw std::runtime_error("TOML dizi elemanlari virgul ile ayrilmali.");
    }
    if (!trimPackageText(value.substr(position)).empty())
        throw std::runtime_error("TOML dizisinden sonra beklenmeyen veri var.");
    return result;
}

static fs::path tomlUtf8Path(const std::string& value) {
    std::u8string encoded;
    encoded.reserve(value.size());
    for (const unsigned char byte : value) encoded.push_back(static_cast<char8_t>(byte));
    return fs::path(encoded);
}

static fs::path resolveTomlPath(const fs::path& configFile, const std::string& value) {
    if (value.empty()) throw std::runtime_error("TOML arac/profil yolu bos olamaz.");
    const fs::path input = tomlUtf8Path(value);
    return fs::absolute(input.is_absolute() ? input : configFile.parent_path() / input).lexically_normal();
}

static PtsTomlConfig readPtsToml(const fs::path& configFile) {
    std::ifstream input(configFile, std::ios::binary);
    if (!input) throw std::runtime_error("pts.toml dosyasi okunamadi: " + configFile.string());
    PtsTomlConfig config;
    config.file = fs::absolute(configFile).lexically_normal();
    std::string section;
    std::unordered_set<std::string> seenKeys;
    std::string line;
    std::size_t lineNumber = 0;
    std::string pendingKey;
    std::string pendingValue;
    std::size_t pendingLine = 0;
    auto applyValue = [&](const std::string& key, const std::string& rawValue, std::size_t sourceLine) {
        const std::string identity = section + "." + key;
        if (!seenKeys.insert(identity).second)
            throw std::runtime_error("pts.toml satir " + std::to_string(sourceLine) + ": yinelenen anahtar " + identity);
        try {
            if (section == "project") {
                if (key == "name") config.projectName = parseTomlString(rawValue);
                else if (key == "windowed") config.windowed = parseTomlBoolean(rawValue);
                else if (key == "portable") config.portable = parseTomlBoolean(rawValue);
                else throw std::runtime_error("desteklenmeyen [project] anahtari: " + key);
            } else if (section == "release") {
                if (key == "opt_tool") config.optTool = resolveTomlPath(config.file, parseTomlString(rawValue));
                else if (key == "compiler") config.compiler = resolveTomlPath(config.file, parseTomlString(rawValue));
                else if (key == "passes") config.passes = parseTomlStringArray(rawValue);
                else if (key == "flags") config.flags = parseTomlStringArray(rawValue);
                else if (key == "pgo_profile") config.pgoProfile = resolveTomlPath(config.file, parseTomlString(rawValue));
                else throw std::runtime_error("desteklenmeyen [release] anahtari: " + key);
            }
        } catch (const std::exception& error) {
            throw std::runtime_error("pts.toml satir " + std::to_string(sourceLine) + ": " + error.what());
        }
    };
    while (std::getline(input, line)) {
        ++lineNumber;
        if (lineNumber == 1 && line.size() >= 3 &&
            static_cast<unsigned char>(line[0]) == 0xef &&
            static_cast<unsigned char>(line[1]) == 0xbb &&
            static_cast<unsigned char>(line[2]) == 0xbf)
            line.erase(0, 3);
        std::string content = trimPackageText(stripTomlComment(line));
        if (content.empty()) continue;
        if (!pendingKey.empty()) {
            pendingValue += " " + content;
            if (!tomlArrayIsComplete(pendingValue)) continue;
            applyValue(pendingKey, pendingValue, pendingLine);
            pendingKey.clear();
            pendingValue.clear();
            continue;
        }
        if (content.front() == '[') {
            if (content.size() < 3 || content.back() != ']' || content[1] == '[')
                throw std::runtime_error("pts.toml satir " + std::to_string(lineNumber) + ": tablo basligi gecersiz.");
            section = trimPackageText(content.substr(1, content.size() - 2));
            if (section == "release") config.hasRelease = true;
            continue;
        }
        const std::size_t equals = content.find('=');
        if (equals == std::string::npos)
            throw std::runtime_error("pts.toml satir " + std::to_string(lineNumber) + ": anahtar = deger bekleniyordu.");
        if (section != "project" && section != "release") continue;
        const std::string key = trimPackageText(content.substr(0, equals));
        const std::string value = trimPackageText(content.substr(equals + 1));
        if (key.empty() || value.empty())
            throw std::runtime_error("pts.toml satir " + std::to_string(lineNumber) + ": anahtar veya deger bos.");
        if (value.front() == '[' && !tomlArrayIsComplete(value)) {
            pendingKey = key;
            pendingValue = value;
            pendingLine = lineNumber;
        } else {
            applyValue(key, value, lineNumber);
        }
    }
    if (!pendingKey.empty())
        throw std::runtime_error("pts.toml satir " + std::to_string(pendingLine) + ": TOML dizisi kapatilmamis.");
    if (input.bad()) throw std::runtime_error("pts.toml okunurken disk hatasi olustu: " + configFile.string());
    if (config.passes && config.passes->empty())
        throw std::runtime_error("pts.toml [release].passes bos olamaz.");
    return config;
}

static std::unordered_map<std::string, std::string> readPackageInfo(const fs::path& directory) {
    std::unordered_map<std::string, std::string> info;
    std::ifstream input(directory / L"package.info", std::ios::binary);
    std::string line;
    while (std::getline(input, line)) {
        line = trimPackageText(line);
        if (line.empty() || line[0] == '#') continue;
        const std::size_t equals = line.find('=');
        if (equals == std::string::npos) continue;
        info[trimPackageText(line.substr(0, equals))] = trimPackageText(line.substr(equals + 1));
    }
    return info;
}

static std::string packageEntryName(const std::unordered_map<std::string, std::string>& info, const std::wstring& name) {
    const auto entry = info.find("entry");
    if (entry != info.end() && !entry->second.empty()) return entry->second;
    return std::string(name.begin(), name.end()) + ".pts";
}

static std::wstring asciiWide(const std::string& text) {
    return std::wstring(text.begin(), text.end());
}

static bool validPackageName(const std::wstring& name) {
    if (name.empty() || name == L"." || name == L"..") return false;
    for (const wchar_t c : name) {
        if (!((c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') ||
              (c >= L'0' && c <= L'9') || c == L'-' || c == L'_' || c == L'.')) return false;
    }
    return name.find(L"..") == std::wstring::npos;
}

static void downloadRegistryFile(const std::wstring& url, const fs::path& destination, std::uint64_t pinnedTotal = 0) {
    constexpr std::uint64_t maximumPackageFile = 16ull * 1024ull * 1024ull;
    HINTERNET session = InternetOpenW(L"PRCYTERAS-Cargo/1.0", INTERNET_OPEN_TYPE_PRECONFIG, nullptr, nullptr, 0);
    if (!session) throw std::runtime_error("Windows HTTPS oturumu baslatilamadi (WinINet " + std::to_string(GetLastError()) + ").");
    HINTERNET response = nullptr;
    try {
        response = InternetOpenUrlW(session, url.c_str(), nullptr, 0,
            INTERNET_FLAG_RELOAD | INTERNET_FLAG_NO_CACHE_WRITE | INTERNET_FLAG_SECURE, 0);
        if (!response) throw std::runtime_error("Manifestteki resmi upstream HTTPS kaynagina baglanilamadi (WinINet " + std::to_string(GetLastError()) + ").");
        DWORD status = 0;
        DWORD statusSize = sizeof(status);
        if (!HttpQueryInfoW(response, HTTP_QUERY_STATUS_CODE | HTTP_QUERY_FLAG_NUMBER, &status, &statusSize, nullptr) || status != HTTP_STATUS_OK)
            throw std::runtime_error("Upstream HTTP 200 dondurmedi (durum " + std::to_string(status) + ").");

        DWORD contentLength = 0;
        DWORD contentLengthSize = sizeof(contentLength);
        const bool totalKnown = HttpQueryInfoW(response, HTTP_QUERY_CONTENT_LENGTH | HTTP_QUERY_FLAG_NUMBER,
            &contentLength, &contentLengthSize, nullptr) != FALSE;
        if (pinnedTotal > maximumPackageFile)
            throw std::runtime_error("Manifestte sabitlenen paket dosyasi 16 MiB boyut sinirini asiyor.");
        if (totalKnown && pinnedTotal && contentLength != pinnedTotal)
            throw std::runtime_error("Sunucunun bildirdigi Content-Length manifestte sabitlenen boyutla eslesmiyor.");
        if (totalKnown && static_cast<std::uint64_t>(contentLength) > maximumPackageFile)
            throw std::runtime_error("Uzak paket dosyasi 16 MiB boyut sinirini asiyor.");
        const std::uint64_t progressTotal = totalKnown ? contentLength : pinnedTotal;

        std::ofstream output(destination, std::ios::binary | std::ios::trunc);
        if (!output) throw std::runtime_error("Indirme dosyasi olusturulamadi: " + destination.string());
        std::array<char, 64 * 1024> buffer{};
        std::uint64_t received = 0;
        DWORD read = 0;
        const wchar_t spinner[] = L"|/-\\";
        unsigned spin = 0;
        while (true) {
            if (!InternetReadFile(response, buffer.data(), static_cast<DWORD>(buffer.size()), &read))
                throw std::runtime_error("Paket aktarimi kesildi (WinINet " + std::to_string(GetLastError()) + ").");
            if (read == 0) break;
            received += read;
            if (received > maximumPackageFile) throw std::runtime_error("Uzak paket dosyasi 16 MiB boyut sinirini asiyor.");
            output.write(buffer.data(), static_cast<std::streamsize>(read));
            if (!output) throw std::runtime_error("Indirilen paket diske yazilamadi.");
            if (progressTotal > 0) {
                const unsigned percent = static_cast<unsigned>(std::min<std::uint64_t>(100, received * 100 / progressTotal));
                const unsigned filled = percent / 2;
                std::wcerr << L"\r[" << std::wstring(filled, L'#') << std::wstring(50 - filled, L' ') << L"] "
                           << percent << L"%  " << received << L" / " << progressTotal << L" bayt" << std::flush;
            } else {
                std::wcerr << L"\rIndiriliyor " << spinner[spin++ % 4] << L"  " << received
                           << L" bayt (sunucu toplam boyutu bildirmedi; yuzde hesaplanamaz)" << std::flush;
            }
        }
        output.close();
        if (!output) throw std::runtime_error("Indirilen paket dosyasi tamamlanamadi.");
        if (totalKnown && received != contentLength)
            throw std::runtime_error("Indirme boyut dogrulamasi basarisiz: beklenen " + std::to_string(contentLength) +
                ", alinan " + std::to_string(received) + " bayt.");
        if (pinnedTotal && received != pinnedTotal)
            throw std::runtime_error("Indirme boyutu manifestte sabitlenen upstream boyutuyla eslesmiyor: beklenen " +
                std::to_string(pinnedTotal) + ", alinan " + std::to_string(received) + " bayt.");
        if (received == 0) throw std::runtime_error("Uzak paket dosyasi bos.");
        std::wcerr << L"\r" << std::wstring(100, L' ') << L"\r" << std::flush;
    } catch (...) {
        if (response) InternetCloseHandle(response);
        InternetCloseHandle(session);
        std::error_code ignored;
        fs::remove(destination, ignored);
        throw;
    }
    if (response) InternetCloseHandle(response);
    InternetCloseHandle(session);
}

static std::string sha256FileHex(const fs::path& path) {
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    DWORD objectLength = 0;
    DWORD resultLength = 0;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0)
        throw std::runtime_error("SHA-256 dogrulayicisi baslatilamadi.");
    try {
        if (BCryptGetProperty(algorithm, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&objectLength), sizeof(objectLength), &resultLength, 0) != 0)
            throw std::runtime_error("SHA-256 hash alani boyutu okunamadi.");
        std::vector<UCHAR> hashObject(objectLength);
        if (BCryptCreateHash(algorithm, &hash, hashObject.data(), objectLength, nullptr, 0, 0) != 0)
            throw std::runtime_error("SHA-256 hash nesnesi olusturulamadi.");
        std::ifstream input(path, std::ios::binary);
        if (!input) throw std::runtime_error("Indirilen upstream dosyasi hash icin acilamadi.");
        std::vector<UCHAR> buffer(64 * 1024);
        while (input) {
            input.read(reinterpret_cast<char*>(buffer.data()), static_cast<std::streamsize>(buffer.size()));
            const auto count = input.gcount();
            if (count > 0 && BCryptHashData(hash, buffer.data(), static_cast<ULONG>(count), 0) != 0)
                throw std::runtime_error("SHA-256 hash verisi islenemedi.");
        }
        if (!input.eof()) throw std::runtime_error("Upstream dosyasi hash hesaplanirken okunamadi.");
        std::array<UCHAR, 32> digest{};
        if (BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0) != 0)
            throw std::runtime_error("SHA-256 sonucu alinamadi.");
        static constexpr char hex[] = "0123456789abcdef";
        std::string output;
        output.reserve(64);
        for (const UCHAR byte : digest) { output.push_back(hex[byte >> 4]); output.push_back(hex[byte & 0x0f]); }
        BCryptDestroyHash(hash);
        hash = nullptr;
        BCryptCloseAlgorithmProvider(algorithm, 0);
        algorithm = nullptr;
        return output;
    } catch (...) {
        if (hash) BCryptDestroyHash(hash);
        if (algorithm) BCryptCloseAlgorithmProvider(algorithm, 0);
        throw;
    }
}

static std::wstring powershellLiteral(const std::wstring& value) {
    std::wstring escaped = value;
    std::size_t at = 0;
    while ((at = escaped.find(L'\'', at)) != std::wstring::npos) { escaped.insert(at, 1, L'\''); at += 2; }
    return L"'" + escaped + L"'";
}

static std::wstring powershellEncodedCommand(const std::wstring& script) {
    static constexpr char base64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const auto* bytes = reinterpret_cast<const unsigned char*>(script.data());
    const std::size_t byteCount = script.size() * sizeof(wchar_t);
    std::string encoded;
    encoded.reserve(((byteCount + 2) / 3) * 4);
    for (std::size_t i = 0; i < byteCount; i += 3) {
        const std::uint32_t a = bytes[i];
        const std::uint32_t b = i + 1 < byteCount ? bytes[i + 1] : 0;
        const std::uint32_t c = i + 2 < byteCount ? bytes[i + 2] : 0;
        const std::uint32_t triple = (a << 16) | (b << 8) | c;
        encoded.push_back(base64[(triple >> 18) & 63]);
        encoded.push_back(base64[(triple >> 12) & 63]);
        encoded.push_back(i + 1 < byteCount ? base64[(triple >> 6) & 63] : '=');
        encoded.push_back(i + 2 < byteCount ? base64[triple & 63] : '=');
    }
    return std::wstring(encoded.begin(), encoded.end());
}

static void extractPinnedZipArchive(const fs::path& archive, const fs::path& destination) {
    std::error_code error;
    fs::create_directories(destination.parent_path(), error);
    if (error) throw std::runtime_error("Upstream kaynak klasoru olusturulamadi: " + error.message());
    const fs::path errorPath = destination.parent_path() / L".upstream-tree-error.txt";
    std::error_code ignored;
    fs::remove(errorPath, ignored);
    const std::wstring script = L"$ErrorActionPreference='Stop'; try { Add-Type -AssemblyName System.IO.Compression.FileSystem; [System.IO.Compression.ZipFile]::ExtractToDirectory(" +
        powershellLiteral(archive.wstring()) + L", " + powershellLiteral(destination.wstring()) + L") } catch { [IO.File]::WriteAllText(" +
        powershellLiteral(errorPath.wstring()) + L", ($_ | Out-String)); exit 1 }";
    std::wstring command = L"powershell.exe -NoLogo -NoProfile -NonInteractive -ExecutionPolicy Bypass -EncodedCommand " + powershellEncodedCommand(script);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESHOWWINDOW;
    startup.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process))
        throw std::runtime_error("Upstream kaynak arsivini acmak icin PowerShell baslatilamadi.");
    WaitForSingleObject(process.hProcess, INFINITE);
    DWORD exitCode = 1;
    GetExitCodeProcess(process.hProcess, &exitCode);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    if (exitCode != 0) {
        std::ifstream details(errorPath, std::ios::binary);
        std::string detail((std::istreambuf_iterator<char>(details)), std::istreambuf_iterator<char>());
        fs::remove(errorPath, error);
        throw std::runtime_error("Upstream ZIP kaynak agaci acilamadi (PowerShell cikis kodu " + std::to_string(exitCode) + "). " + detail);
    }
    fs::remove(errorPath, error);
}

static void extractPinnedZipEntry(const fs::path& archive, const fs::path& extractionDir,
                                 const std::wstring& entryName, const fs::path& destination) {
    std::error_code error;
    fs::create_directories(extractionDir, error);
    if (error) throw std::runtime_error("Upstream arsiv cikarma klasoru olusturulamadi: " + error.message());
    const fs::path errorPath = extractionDir.parent_path() / L".upstream-extract-error.txt";
    std::error_code ignored;
    fs::remove(errorPath, ignored);
    const std::wstring script = L"$ErrorActionPreference='Stop'; try { Add-Type -AssemblyName System.IO.Compression.FileSystem; [System.IO.Compression.ZipFile]::ExtractToDirectory(" +
        powershellLiteral(archive.wstring()) + L", " + powershellLiteral(extractionDir.wstring()) + L"); $f=@(Get-ChildItem -LiteralPath " +
        powershellLiteral(extractionDir.wstring()) + L" -Filter " + powershellLiteral(entryName) +
        L" -File -Recurse); if($f.Count -ne 1){exit 41}; Copy-Item -LiteralPath $f[0].FullName -Destination " +
        powershellLiteral(destination.wstring()) + L" -Force; if(!(Test-Path -LiteralPath " +
        powershellLiteral(destination.wstring()) + L" -PathType Leaf)){exit 42} } catch { [IO.File]::WriteAllText(" +
        powershellLiteral(errorPath.wstring()) + L", ($_ | Out-String)); exit 1 }";
    std::wstring command = L"powershell.exe -NoLogo -NoProfile -NonInteractive -ExecutionPolicy Bypass -EncodedCommand " + powershellEncodedCommand(script);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESHOWWINDOW;
    startup.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process)) {
        fs::remove_all(extractionDir, error);
        throw std::runtime_error("ZIP dosyasini acmak icin Windows PowerShell baslatilamadi.");
    }
    WaitForSingleObject(process.hProcess, INFINITE);
    DWORD exitCode = 1;
    GetExitCodeProcess(process.hProcess, &exitCode);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    fs::remove_all(extractionDir, error);
    if (exitCode != 0) {
        std::ifstream details(errorPath, std::ios::binary);
        std::string detail((std::istreambuf_iterator<char>(details)), std::istreambuf_iterator<char>());
        fs::remove(errorPath, error);
        throw std::runtime_error("Upstream ZIP cikarimi basarisiz oldu (PowerShell cikis kodu " + std::to_string(exitCode) + "). " + detail);
    }
    fs::remove(errorPath, error);
}

static void installPackageFromSource(const std::wstring& name, const fs::path& bundled) {
    if (!validPackageName(name))
        throw std::runtime_error("Gecersiz paket adi. Yalnizca harf, rakam, nokta, tire ve alt cizgi kullanin.");
    if (bundled.empty() || !fs::is_directory(bundled))
        throw std::runtime_error("Paket kaynak klasoru bulunamadi: " + std::string(name.begin(), name.end()));
    const auto info = readPackageInfo(bundled);
    const auto manifestName = info.find("name");
    if (manifestName == info.end() || manifestName->second != std::string(name.begin(), name.end()))
        throw std::runtime_error("Paket manifestindeki ad istenen paketle eslesmiyor.");
    const std::string entry = packageEntryName(info, name);
    const fs::path entryPath(entry);
    if (entry.empty() || entryPath.has_parent_path() || entryPath.filename() != entryPath || entryPath.extension() != ".pts")
        throw std::runtime_error("Paket manifestindeki entry yalnizca guvenli bir .pts dosya adi olabilir.");
    if (!fs::exists(bundled / fs::path(entry)))
        throw std::runtime_error("Paket giris dosyasi bulunamadi: " + entry);
    const fs::path root = installedPackagesRoot();
    if (root.empty()) throw std::runtime_error("Paket dizini icin LOCALAPPDATA bulunamadi.");
    const fs::path target = root / name;
    std::error_code error;
    fs::create_directories(root, error);
    if (error) throw std::runtime_error("Paket dizini olusturulamadi: " + error.message());
    const bool existed = fs::exists(target);
    const std::wstring suffix = L".prcyteras-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
    const fs::path staged = root / (name + suffix + L".stage");
    const fs::path backup = root / (name + suffix + L".backup");
    fs::remove_all(staged, error);
    error.clear();
    fs::copy(bundled, staged, fs::copy_options::recursive | fs::copy_options::overwrite_existing, error);
    if (error) {
        const std::string message = error.message();
        std::error_code ignored;
        fs::remove_all(staged, ignored);
        throw std::runtime_error("Paket gecici alana kopyalanamadi: " + message);
    }
    if (existed) {
        fs::rename(target, backup, error);
        if (error) {
            const std::string message = error.message();
            std::error_code ignored;
            fs::remove_all(staged, ignored);
            throw std::runtime_error("Mevcut paket yedeklenemedi; eski kopya korundu: " + message);
        }
    }
    fs::rename(staged, target, error);
    if (error) {
        const std::string message = error.message();
        std::error_code ignored;
        fs::remove_all(staged, ignored);
        if (existed) {
            std::error_code restoreError;
            fs::rename(backup, target, restoreError);
            if (restoreError) throw std::runtime_error("Yeni paket etkinlestirilemedi (" + message + ") ve eski kopya geri yuklenemedi (" + restoreError.message() + "); yedek: " + backup.string());
        }
        throw std::runtime_error("Yeni paket etkinlestirilemedi; eski kopya korundu: " + message);
    }
    if (existed) {
        std::error_code cleanupError;
        fs::remove_all(backup, cleanupError);
        if (cleanupError) std::wcerr << L"Uyari: eski paket yedegi silinemedi: " << backup.wstring() << L"\n";
    }
    std::wcout << (existed ? L"Guncellendi: " : L"Kuruldu: ") << name;
    const auto version = info.find("version");
    if (version != info.end() && !version->second.empty()) std::wcout << L" " << asciiWide(version->second);
    std::wcout << L" -> " << target.wstring() << L"\n";
}

static std::wstring quoteArg(const std::wstring& value);
static DWORD runProcess(const std::wstring& app, const std::wstring& args);
static std::wstring executablePath();

static void installBundledPackage(const std::wstring& name) {
    if (!validPackageName(name))
        throw std::runtime_error("Gecersiz paket adi. Yalnizca ASCII harf, rakam, nokta, tire ve alt cizgi kullanin.");
    const fs::path bundledPackage = bundledPackagesRoot() / fs::path(name);
    if (!fs::is_directory(bundledPackage))
        throw std::runtime_error("Paket dagitim katalogunda yok; uzak veya benzer isimli paket kurulmayacak: " + std::string(name.begin(), name.end()));
    const fs::path temp = fs::temp_directory_path() /
        (L"prcyteras-cargo-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
    const fs::path packageDir = temp / name;
    std::error_code error;
    fs::create_directories(temp, error);
    if (error) throw std::runtime_error("Paket hazirlik klasoru olusturulamadi: " + error.message());
    try {
        std::wcout << L"Dagitimla gelen PTS paketi: " << name << L"\n";
        fs::copy(bundledPackage, packageDir, fs::copy_options::recursive | fs::copy_options::overwrite_existing, error);
        if (error) throw std::runtime_error("Yerel PTS paketi gecici alana kopyalanamadi: " + error.message());
        const auto info = readPackageInfo(packageDir);
        const auto manifestName = info.find("name");
        if (manifestName == info.end() || manifestName->second != std::string(name.begin(), name.end()))
            throw std::runtime_error("Yerel package.info gecersiz veya paket adi eslesmiyor.");
        const auto packageSourceType = info.find("package_source_type");
        const auto packageSourceLocation = info.find("package_source_location");
        const auto upstreamType = info.find("upstream_type");
        const auto upstream = info.find("upstream_url");
        const auto compatibility = info.find("pts_compatibility");
        const auto installPolicy = info.find("install_policy");
        if (packageSourceType == info.end() || packageSourceLocation == info.end() ||
            upstreamType == info.end() || compatibility == info.end() || installPolicy == info.end())
            throw std::runtime_error("Paketin kaynak turu/PTS uyumlulugu dogrulanamadi; yanlis kaynak kurmamak icin kurulum durduruldu.");
        std::wcout << L"PTS paket kaynagi: " << asciiWide(packageSourceType->second) << L"\n"
                   << L"Paket katalog konumu: " << asciiWide(packageSourceLocation->second) << L"\n"
                   << L"Upstream turu: " << asciiWide(upstreamType->second) << L"\n";
        if (upstream != info.end() && !upstream->second.empty() && upstream->second != "none")
            std::wcout << L"Upstream referansi: " << asciiWide(upstream->second) << L"\n";
        const auto distributionUrl = info.find("upstream_distribution_url");
        if (distributionUrl != info.end() && !distributionUrl->second.empty())
            std::wcout << L"Orijinal SDK dagitim kaydi: " << asciiWide(distributionUrl->second) << L"\n";
        if (compatibility != info.end())
            std::wcout << L"PTS uyumlulugu: " << asciiWide(compatibility->second) << L"\n";
        if (installPolicy != info.end())
            std::wcout << L"Kaynak notu: " << asciiWide(installPolicy->second) << L"\n";
        std::wcout << L"Not: PTS modulu bu dagitim paketinden kurulur; upstream dosyasi yalnizca manifestte acikca sabitlenmis ise indirilir.\n";
        const std::string entry = packageEntryName(info, name);
        const fs::path entryPath(entry);
        if (entry.empty() || entryPath.has_parent_path() || entryPath.filename() != entryPath || entryPath.extension() != ".pts")
            throw std::runtime_error("Yerel manifest guvenli olmayan bir .pts entry bildiriyor.");
        if (!fs::is_regular_file(packageDir / entryPath))
            throw std::runtime_error("Yerel paket manifestindeki .pts giris dosyasi yok.");
        const auto artifactFormat = info.find("upstream_artifact_format");
        const auto artifactUrl = info.find("upstream_artifact_url");
        const auto artifactFile = info.find("upstream_artifact_file");
        const auto artifactSize = info.find("upstream_artifact_size");
        const auto artifactHash = info.find("upstream_artifact_sha256");
        const bool hasArtifact = artifactUrl != info.end() && !artifactUrl->second.empty();
        if (hasArtifact) {
            if (artifactFormat == info.end() || artifactFile == info.end() || artifactSize == info.end() || artifactHash == info.end())
                throw std::runtime_error("Upstream artefakt metadata'si eksik veya bu paket icin izinli degil.");
            const fs::path artifactPath(artifactFile->second);
            const std::wstring pinnedUrl = asciiWide(artifactUrl->second);
            auto parseSize = [](const std::string& text) -> std::uint64_t {
                std::uint64_t value = 0;
                const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
                if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size()) throw std::runtime_error("Upstream dosya boyutu metadata'si gecersiz.");
                return value;
            };
            auto verifyFile = [&](const fs::path& file, std::uint64_t expectedBytes, const std::string& expectedDigest) {
                std::string normalized = expectedDigest;
                std::transform(normalized.begin(), normalized.end(), normalized.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                if (!fs::exists(file) || fs::file_size(file) != expectedBytes || sha256FileHex(file) != normalized)
                    throw std::runtime_error("Upstream dosya boyutu veya SHA-256 ozeti dogrulanamadi.");
            };
            if (artifactPath.empty() || artifactPath.has_parent_path() || artifactPath.filename() != artifactPath)
                throw std::runtime_error("Upstream artifact dosya adi guvenli degil.");
            if (name == L"ogg-vorbis" && artifactFormat->second == "raw") {
                const std::wstring prefix = L"https://raw.githubusercontent.com/nothings/stb/6b5799bae8a1fe3792691ef4b72ae26434c3e799/";
                const auto bytes = parseSize(artifactSize->second);
                if (pinnedUrl != prefix + artifactPath.filename().wstring() || artifactPath.extension() != ".c" || bytes != 199371 ||
                    artifactHash->second != "97a8febc738e6a29fafc8d8bc557c7f17ad3db7ba6544485f59395cc6008b764")
                    throw std::runtime_error("Ogg Vorbis upstream manifesti sabitlenmis resmî kaynakla eslesmiyor.");
                std::wcout << L"Orijinal upstream dosyasi indiriliyor: " << artifactPath.wstring() << L"\n";
                const fs::path destination = packageDir / artifactPath;
                downloadRegistryFile(pinnedUrl, destination, bytes);
                verifyFile(destination, bytes, artifactHash->second);
            } else if (name == L"sqlite" && artifactFormat->second == "zip-entry") {
                const auto archiveFile = info.find("upstream_archive_file");
                const auto archiveSize = info.find("upstream_archive_size");
                const auto archiveHash = info.find("upstream_archive_sha256");
                constexpr char sqliteUrl[] = "https://www.sqlite.org/2026/sqlite-dll-win-x64-3550000.zip";
                constexpr char sqliteArchive[] = "sqlite-dll-win-x64-3550000.zip";
                constexpr char sqliteArchiveHash[] = "7a33322371a02704554eace07eeb93d05f424533bd58ca4208c982d944e5e046";
                constexpr char sqliteDllHash[] = "1f6993a4eb45403b6bf7145a1f08193634aea21b69b84ee8ce5ce2861e7ac94d";
                if (archiveFile == info.end() || archiveSize == info.end() || archiveHash == info.end() ||
                    artifactFile->second != "sqlite3.dll" || pinnedUrl != asciiWide(sqliteUrl) || archiveFile->second != sqliteArchive ||
                    parseSize(archiveSize->second) != 1482779 || archiveHash->second != sqliteArchiveHash ||
                    parseSize(artifactSize->second) != 3589632 || artifactHash->second != sqliteDllHash)
                    throw std::runtime_error("SQLite upstream manifesti resmi, sabitlenmis SQLite 3.55.0 x64 artefaktiyla eslesmiyor.");
                const fs::path archivePath = packageDir / archiveFile->second;
                std::wcout << L"Orijinal upstream arsivi indiriliyor: " << archivePath.filename().wstring() << L"\n";
                downloadRegistryFile(pinnedUrl, archivePath, 1482779);
                verifyFile(archivePath, 1482779, sqliteArchiveHash);
                const fs::path dllPath = packageDir / artifactPath;
                extractPinnedZipEntry(archivePath, packageDir / L".sqlite-extract", L"sqlite3.dll", dllPath);
                verifyFile(dllPath, 3589632, sqliteDllHash);
            } else if (name == L"argon2" && artifactFormat->second == "zip-tree") {
                constexpr char argon2Url[] = "https://github.com/P-H-C/phc-winner-argon2/archive/f57e61e19229e23c4445b85494dbf7c07de721cb.zip";
                constexpr char argon2Archive[] = "phc-winner-argon2.zip";
                constexpr char argon2ArchiveHash[] = "8ef5ee0b45e69d6ddcf5e91d79c8227c0f3da1803a0eadb4a865a56ae38e88ef";
                constexpr char argon2SourceRoot[] = "phc-winner-argon2-f57e61e19229e23c4445b85494dbf7c07de721cb";
                if (artifactFile->second != argon2Archive || pinnedUrl != asciiWide(argon2Url) ||
                    parseSize(artifactSize->second) != 1548417 || artifactHash->second != argon2ArchiveHash)
                    throw std::runtime_error("Argon2 upstream manifesti sabitlenmis PHC referans arsiviyle eslesmiyor.");
                const fs::path archivePath = packageDir / artifactFile->second;
                std::wcout << L"Orijinal upstream kaynak arsivi indiriliyor: " << archivePath.filename().wstring() << L"\n";
                downloadRegistryFile(pinnedUrl, archivePath, 1548417);
                verifyFile(archivePath, 1548417, argon2ArchiveHash);
                const fs::path upstreamRoot = packageDir / L"upstream";
                extractPinnedZipArchive(archivePath, upstreamRoot);
                const fs::path sourceRoot = upstreamRoot / argon2SourceRoot;
                for (const fs::path& required : {fs::path(L"LICENSE"), fs::path(L"include/argon2.h"),
                    fs::path(L"src/argon2.c"), fs::path(L"src/core.c"), fs::path(L"src/ref.c"),
                    fs::path(L"src/thread.c"), fs::path(L"src/encoding.c"), fs::path(L"src/blake2/blake2b.c")}) {
                    if (!fs::is_regular_file(sourceRoot / required))
                        throw std::runtime_error("PHC Argon2 arsivinde gerekli upstream kaynak dosyasi bulunamadi: " + required.string());
                }
                const fs::path zigCompiler = fs::path(executablePath()).parent_path() / L"zig" / L"zig.exe";
                if (!fs::is_regular_file(zigCompiler))
                    throw std::runtime_error("Argon2 upstream C kaynaklarini derlemek icin dagitimdaki zig\\zig.exe gerekli.");
                const fs::path objectDirectory = packageDir / L".argon2-objects";
                fs::create_directories(objectDirectory);
                const std::array<fs::path, 6> argon2Sources = {
                    sourceRoot / L"src/argon2.c", sourceRoot / L"src/core.c", sourceRoot / L"src/blake2/blake2b.c",
                    sourceRoot / L"src/thread.c", sourceRoot / L"src/encoding.c", sourceRoot / L"src/ref.c"};
                std::vector<fs::path> objects;
                for (std::size_t index = 0; index < argon2Sources.size(); ++index) {
                    const fs::path object = objectDirectory / (L"argon2-" + std::to_wstring(index) + L".o");
                    const std::wstring args = L"cc -target x86_64-windows-gnu -O3 -std=c89 -DARGON2_NO_THREADS -I " +
                        quoteArg((sourceRoot / L"include").wstring()) + L" -I " + quoteArg((sourceRoot / L"src").wstring()) +
                        L" -c " + quoteArg(argon2Sources[index].wstring()) + L" -o " + quoteArg(object.wstring());
                    const DWORD compileCode = runProcess(zigCompiler.wstring(), args);
                    if (compileCode != 0) throw std::runtime_error("PHC Argon2 upstream C kaynak derlemesi basarisiz oldu.");
                    objects.push_back(object);
                }
                const fs::path argon2Library = sourceRoot / L"lib" / L"libargon2.a";
                fs::create_directories(argon2Library.parent_path());
                std::wstring archiveArgs = L"ar rcs " + quoteArg(argon2Library.wstring());
                for (const fs::path& object : objects) archiveArgs += L" " + quoteArg(object.wstring());
                const DWORD archiveCode = runProcess(zigCompiler.wstring(), archiveArgs);
                if (archiveCode != 0 || !fs::is_regular_file(argon2Library))
                    throw std::runtime_error("PHC Argon2 upstream static kutuphanesi olusturulamadi.");
                std::error_code cleanupObjects;
                fs::remove_all(objectDirectory, cleanupObjects);
                if (cleanupObjects) throw std::runtime_error("Argon2 derleme ara dosyalari temizlenemedi: " + cleanupObjects.message());
            } else {
                throw std::runtime_error("Bu upstream artefakt tipi icin PTS kurulum baglantisi tanimli degil.");
            }
        }
        installPackageFromSource(name, packageDir);
    } catch (...) {
        std::error_code ignored;
        fs::remove_all(temp, ignored);
        throw;
    }
    std::error_code ignored;
    fs::remove_all(temp, ignored);
}

static int installAllBundledPackages() {
    const fs::path root = bundledPackagesRoot();
    if (root.empty() || !fs::is_directory(root)) throw std::runtime_error("Yerel paket katalogu bulunamadi.");
    std::vector<std::wstring> names;
    for (const auto& entry : fs::directory_iterator(root)) {
        if (entry.is_directory()) names.push_back(entry.path().filename().wstring());
    }
    std::sort(names.begin(), names.end());
    if (names.empty()) throw std::runtime_error("Yerel paket katalogu bos.");
    std::size_t installed = 0;
    std::vector<std::pair<std::wstring, std::string>> failures;
    for (const auto& name : names) {
        try {
            installBundledPackage(name);
            ++installed;
        } catch (const std::exception& error) {
            failures.emplace_back(name, error.what());
            std::wcerr << L"HATA: " << name << L" kurulamadi; diger paketlere devam ediliyor.\n";
            std::cerr << "  " << error.what() << "\n";
        }
    }
    std::wcout << L"Sonuc: " << installed << L"/" << names.size() << L" dagitim PTS paketi kuruldu; tanimli upstream dosyalari indirildi ve dogrulandi.";
    if (!failures.empty()) std::wcout << L" " << failures.size() << L" paket basarisiz.";
    std::wcout << L"\n";
    return failures.empty() ? 0 : 1;
}

static int listInstalledPackages() {
    const fs::path root = installedPackagesRoot();
    if (root.empty() || !fs::is_directory(root)) {
        std::wcout << L"Kurulu paket yok.\n";
        return 0;
    }
    std::vector<fs::path> packages;
    for (const auto& entry : fs::directory_iterator(root)) if (entry.is_directory()) packages.push_back(entry.path());
    std::sort(packages.begin(), packages.end());
    if (packages.empty()) {
        std::wcout << L"Kurulu paket yok.\n";
        return 0;
    }
    for (const auto& directory : packages) {
        const auto info = readPackageInfo(directory);
        const auto version = info.find("version");
        const auto description = info.find("description");
        std::wcout << directory.filename().wstring();
        if (version != info.end() && !version->second.empty()) std::wcout << L" " << asciiWide(version->second);
        if (description != info.end() && !description->second.empty()) std::wcout << L" - " << asciiWide(description->second);
        std::wcout << L"\n";
    }
    return 0;
}

static int searchBundledPackages() {
    const fs::path root = bundledPackagesRoot();
    if (root.empty() || !fs::is_directory(root)) {
        std::wcout << L"Gomulu paket bulunamadi.\n";
        return 0;
    }

    std::vector<fs::path> packages;
    for (const auto& entry : fs::directory_iterator(root)) if (entry.is_directory()) packages.push_back(entry.path());
    std::sort(packages.begin(), packages.end());
    for (const auto& directory : packages) {
        const auto info = readPackageInfo(directory);
        const auto version = info.find("version");
        const auto description = info.find("description");
        std::wcout << directory.filename().wstring();
        if (version != info.end() && !version->second.empty()) std::wcout << L" " << asciiWide(version->second);
        if (description != info.end() && !description->second.empty()) std::wcout << L" - " << asciiWide(description->second);
        std::wcout << L"\n";
    }
    return 0;
}

static int showPackageDocumentation(const std::wstring& requestedName) {
    if (requestedName.empty()) {
        std::wcout << L"Yerel paket belgeleri icin: pts doc <paket>\n";
        return searchBundledPackages();
    }
    if (!validPackageName(requestedName))
        throw std::runtime_error("Gecersiz paket adi.");
    fs::path directory = installedPackagesRoot() / requestedName;
    if (!fs::is_directory(directory))
        directory = bundledPackagesRoot() / requestedName;
    if (!fs::is_directory(directory))
        throw std::runtime_error("Paket bulunamadi: " + std::string(requestedName.begin(), requestedName.end()));

    const auto info = readPackageInfo(directory);
    const auto field = [&](const char* key) -> std::string {
        const auto found = info.find(key);
        return found == info.end() ? std::string{} : found->second;
    };
    std::wcout << L"Paket: " << requestedName << L"\n";
    if (!field("version").empty()) std::cout << "Surum: " << field("version") << "\n";
    if (!field("description").empty()) std::cout << "Aciklama: " << field("description") << "\n";
    const std::string entryName = packageEntryName(info, requestedName);
    std::cout << "Giris: " << entryName << "\n\n";
    std::cout << "Bildirimler (kaynakta bulunan sinif/fonksiyon imzalari):\n";

    std::vector<fs::path> sourceFiles;
    std::error_code iterationError;
    for (fs::recursive_directory_iterator it(directory, iterationError), end;
         !iterationError && it != end; it.increment(iterationError)) {
        if (it->is_regular_file(iterationError) && it->path().extension() == L".pts")
            sourceFiles.push_back(it->path());
    }
    if (iterationError)
        throw std::runtime_error("Paket kaynaklari okunamadi: " + iterationError.message());
    std::sort(sourceFiles.begin(), sourceFiles.end());

    std::size_t declarationCount = 0;
    fs::path lastDocumentedSource;
    for (const fs::path& sourcePath : sourceFiles) {
        std::ifstream input(sourcePath, std::ios::binary);
        if (!input) throw std::runtime_error("Paket kaynak dosyasi acilamadi: " + sourcePath.string());
        std::string line;
        while (std::getline(input, line)) {
            std::size_t first = 0;
            while (first < line.size() && std::isspace(static_cast<unsigned char>(line[first]))) ++first;
            const std::string_view declaration(line.data() + first, line.size() - first);
            if (declaration.starts_with("fn ") || declaration.starts_with("class ") ||
                declaration.starts_with("struct ") || declaration.starts_with("action ") ||
                declaration.starts_with("process ")) {
                if (lastDocumentedSource != sourcePath) {
                    std::cout << sourcePath.filename().string() << ":\n";
                    lastDocumentedSource = sourcePath;
                }
                std::cout << "  " << declaration << "\n";
                ++declarationCount;
            }
        }
        if (!input.eof()) throw std::runtime_error("Paket kaynak dosyasi okunamadi: " + sourcePath.string());
    }
    if (declarationCount == 0)
        std::cout << "Kaynakta imza bulunamadi; giris dosyasini inceleyin.\n";
    std::cout << "\nTam kaynak: " << directory.string() << "\n";
    return 0;
}

static int uninstallPackage(const std::wstring& name) {
    if (!validPackageName(name))
        throw std::runtime_error("Gecersiz paket adi. Yalnizca harf, rakam, nokta, tire ve alt cizgi kullanin.");
    const fs::path root = installedPackagesRoot();
    if (root.empty()) throw std::runtime_error("Paket dizini icin LOCALAPPDATA bulunamadi.");
    const fs::path target = root / name;
    if (!fs::exists(target)) throw std::runtime_error("Paket kurulu degil: " + std::string(name.begin(), name.end()));
    std::error_code error;
    fs::remove_all(target, error);
    if (error) throw std::runtime_error("Paket kaldirilamadi: " + error.message());
    std::wcout << L"Kaldirildi: " << name << L"\n";
    return 0;
}

static int uninstallAllPackages() {
    const fs::path dataRoot = prcyterasDataRoot();
    const fs::path root = installedPackagesRoot();
    if (dataRoot.empty() || root.empty())
        throw std::runtime_error("Paket dizini icin LOCALAPPDATA bulunamadi.");
    std::error_code error;
    if (!fs::exists(root, error)) {
        if (error) throw std::runtime_error("Paket dizini denetlenemedi: " + error.message());
        std::wcout << L"Kurulu paket yok.\n";
        return 0;
    }
    const fs::path canonicalDataRoot = fs::weakly_canonical(dataRoot, error);
    if (error) throw std::runtime_error("PRCYTERAS veri dizini dogrulanamadi: " + error.message());
    const fs::path canonicalPackagesRoot = fs::weakly_canonical(root, error);
    if (error || canonicalPackagesRoot.parent_path() != canonicalDataRoot ||
        canonicalPackagesRoot.filename() != L"packages")
        throw std::runtime_error("Guvenlik nedeniyle paket yolu beklenen LOCALAPPDATA\\PRCYTERAS\\packages konumuyla eslesmiyor.");

    std::vector<fs::path> packages;
    for (const auto& entry : fs::directory_iterator(canonicalPackagesRoot)) {
        const fs::file_status status = entry.symlink_status(error);
        if (error) throw std::runtime_error("Paket girdisi denetlenemedi: " + error.message());
        if (fs::is_directory(status) || fs::is_symlink(status)) packages.push_back(entry.path());
    }
    std::sort(packages.begin(), packages.end());
    if (packages.empty()) {
        std::wcout << L"Kurulu paket yok.\n";
        return 0;
    }

    std::size_t removed = 0;
    std::vector<std::pair<fs::path, std::string>> failures;
    for (const fs::path& package : packages) {
        error.clear();
        fs::remove_all(package, error);
        if (error) {
            failures.emplace_back(package.filename(), error.message());
            std::wcerr << L"Kaldirilamadi: " << package.filename().wstring() << L"\n";
            continue;
        }
        ++removed;
        std::wcout << L"Kaldirildi: " << package.filename().wstring() << L"\n";
    }
    std::wcout << L"Sonuc: " << removed << L"/" << packages.size() << L" kurulu paket kaldirildi.\n";
    for (const auto& failure : failures)
        std::cerr << "HATA " << failure.first.string() << ": " << failure.second << "\n";
    return failures.empty() ? 0 : 1;
}

static fs::path packageModuleEntry(const fs::path& root, const std::string& module) {
    if (root.empty() || module.empty()) return {};
    fs::path relative;
    std::size_t start = 0;
    while (start < module.size()) {
        const std::size_t dot = module.find('.', start);
        relative /= asciiWide(module.substr(start, dot == std::string::npos ? std::string::npos : dot - start));
        if(dot==std::string::npos)break;
        start = dot + 1;
    }
    const fs::path directory = root / relative;
    if (!fs::is_directory(directory)) return {};
    const auto info = readPackageInfo(directory);
    const fs::path entry = directory / asciiWide(packageEntryName(info, directory.filename().wstring()));
    if (!fs::exists(entry)) return {};
    return fs::weakly_canonical(entry);
}

static fs::path installedPackageModule(const std::string& module) {
    fs::path result = packageModuleEntry(installedPackagesRoot(), module);
    if (!result.empty()) return result;
    return packageModuleEntry(bundledPackagesRoot(), module);
}

enum class Kind {
    End, Newline, Indent, Dedent, Identifier, Number, String,
    LParen, RParen, LBracket, RBracket, Comma, Colon, Dot, Range, Semicolon,
    Plus, Minus, Star, Slash, Percent,
    Assign, PlusAssign, MinusAssign, StarAssign, SlashAssign, PercentAssign,
    BitAndAssign, BitOrAssign, BitXorAssign, ShiftLeftAssign, ShiftRightAssign,
    Equal, NotEqual, Less, LessEqual, Greater, GreaterEqual,
    Bang, AndAnd, OrOr, BitAnd, BitOr, BitXor, ShiftLeft, ShiftRight, Tilde, Arrow
};

struct Token {
    Kind kind;
    std::string text;
    int line;
    bool interpolated = false;
};

class CompileError : public std::runtime_error {
public:
    explicit CompileError(const std::string& message) : std::runtime_error(message) {}
};

static std::string lineMessage(int line, const std::string& message) {
    return "Satir " + std::to_string(line) + ": " + message;
}

static void printDiagnostic(const fs::path& path, const std::string& source, const std::string& message) {
    std::size_t lineNumber = 0;
    const std::size_t marker = message.find("Satir ");
    if (marker != std::string::npos) {
        const std::size_t firstDigit = marker + 6;
        try { lineNumber = std::stoull(message.substr(firstDigit)); } catch (...) {}
    }
    std::cerr << "PRCYTERAS derleme hatasi\n";
    if (!path.empty()) std::cerr << " --> " << path.string() << (lineNumber ? ":" + std::to_string(lineNumber) : "") << "\n";
    if (lineNumber) {
        std::istringstream lines(source);
        std::string line;
        for (std::size_t current = 1; current <= lineNumber && std::getline(lines, line); ++current) {
            if (current == lineNumber) {
                if (!line.empty() && line.back() == '\r') line.pop_back();
                const std::string number = std::to_string(current);
                std::cerr << "  |\n" << number << " | " << line << "\n";
                std::cerr << std::string(number.size(), ' ') << " | ^\n";
            }
        }
    }
    std::cerr << " = " << message << "\n";
}

class Lexer {
    const std::string& source;
    size_t pos = 0;
    int line = 1;
    bool lineStart = true;
    std::vector<int> indentation{0};
    std::vector<Token> tokens;

    char peek(size_t ahead = 0) const {
        return pos + ahead < source.size() ? source[pos + ahead] : '\0';
    }
    char take() {
        char c = peek();
        if (c != '\0') {
            ++pos;
            if (c == '\n') ++line;
        }
        return c;
    }
    void add(Kind kind, std::string text = {}, int atLine = -1) {
        tokens.push_back(Token{kind, std::move(text), atLine < 0 ? line : atLine});
    }
    static bool identStart(unsigned char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c >= 0x80;
    }
    static bool identPart(unsigned char c) {
        return identStart(c) || (c >= '0' && c <= '9');
    }
    void newline() {
        if (peek() == '\r') take();
        if (peek() == '\n') take();
        add(Kind::Newline, {}, line - 1);
        lineStart = true;
    }
    void skipLineComment() {
        while (peek() != '\n' && peek() != '\0') take();
    }
    void scanString(int atLine, bool interpolated = false) {
        take();
        std::string value;
        while (peek() != '"' && peek() != '\0') {
            char c = take();
            if (c == '\n') throw CompileError(lineMessage(atLine, "Metin ayni satirda bitmeli."));
            if (c == '\\') {
                char escaped = take();
                switch (escaped) {
                    case 'n': value.push_back('\n'); break;
                    case 'r': value.push_back('\r'); break;
                    case 't': value.push_back('\t'); break;
                    case '\\': value.push_back('\\'); break;
                    case '"': value.push_back('"'); break;
                    default: throw CompileError(lineMessage(atLine, "Bilinmeyen metin kacisi."));
                }
            } else {
                value.push_back(c);
            }
        }
        if (peek() != '"') throw CompileError(lineMessage(atLine, "Metin tirnakla kapatilmamis."));
        take();
        tokens.push_back(Token{Kind::String, std::move(value), atLine, interpolated});
    }
    bool two(char first, char second) const { return peek() == first && peek(1) == second; }
public:
    explicit Lexer(const std::string& text) : source(text) {}

    std::vector<Token> scan() {
        while (peek() != '\0') {
            if (lineStart) {
                int spaces = 0;
                while (peek() == ' ') { take(); ++spaces; }
                if (peek() == '\t') throw CompileError(lineMessage(line, "Girinti icin sekme yerine bosluk kullanin."));
                if (peek() == '\r' || peek() == '\n') { newline(); continue; }
                if (peek() == '#' || two('/', '/')) { skipLineComment(); continue; }
                if (spaces > indentation.back()) {
                    indentation.push_back(spaces);
                    add(Kind::Indent, {}, line);
                } else if (spaces < indentation.back()) {
                    while (indentation.size() > 1 && spaces < indentation.back()) {
                        indentation.pop_back();
                        add(Kind::Dedent, {}, line);
                    }
                    if (spaces != indentation.back()) throw CompileError(lineMessage(line, "Girinti onceki bloklarla uyusmuyor."));
                }
                lineStart = false;
            }

            unsigned char c = static_cast<unsigned char>(peek());
            int atLine = line;
            if (peek() == '\r') { take(); continue; }
            if (peek() == '\n') { newline(); continue; }
            if (peek() == ' ' || peek() == '\t') { take(); continue; }
            if (peek() == '#' || two('/', '/')) { skipLineComment(); continue; }
            if (peek() == '"') { scanString(atLine); continue; }
            if (peek() == 'f' && peek(1) == '"') { take(); scanString(atLine, true); continue; }
            if (identStart(c)) {
                size_t start = pos;
                while (identPart(static_cast<unsigned char>(peek()))) take();
                add(Kind::Identifier, source.substr(start, pos - start), atLine);
                continue;
            }
            if (c >= '0' && c <= '9') {
                size_t start = pos;
                while (peek() >= '0' && peek() <= '9') take();
                if (peek() == '.' && peek(1) >= '0' && peek(1) <= '9') {
                    take();
                    while (peek() >= '0' && peek() <= '9') take();
                }
                add(Kind::Number, source.substr(start, pos - start), atLine);
                continue;
            }

            auto singleOrDouble = [&](char second, Kind doubleKind, Kind singleKind) {
                take();
                if (peek() == second) { take(); add(doubleKind, {}, atLine); }
                else add(singleKind, {}, atLine);
            };
            switch (peek()) {
                case '(': take(); add(Kind::LParen, {}, atLine); break;
                case ')': take(); add(Kind::RParen, {}, atLine); break;
                case '[': take(); add(Kind::LBracket, {}, atLine); break;
                case ']': take(); add(Kind::RBracket, {}, atLine); break;
                case ',': take(); add(Kind::Comma, {}, atLine); break;
                case ':': take(); add(Kind::Colon, {}, atLine); break;
                case '.':
                    take();
                    if (peek() == '.') { take(); add(Kind::Range, {}, atLine); }
                    else add(Kind::Dot, {}, atLine);
                    break;
                case ';': take(); add(Kind::Semicolon, {}, atLine); break;
                case '+': singleOrDouble('=', Kind::PlusAssign, Kind::Plus); break;
                case '-':
                    take();
                    if (peek() == '>') { take(); add(Kind::Arrow, {}, atLine); }
                    else if (peek() == '=') { take(); add(Kind::MinusAssign, {}, atLine); }
                    else add(Kind::Minus, {}, atLine);
                    break;
                case '*': singleOrDouble('=', Kind::StarAssign, Kind::Star); break;
                case '/': singleOrDouble('=', Kind::SlashAssign, Kind::Slash); break;
                case '%': singleOrDouble('=', Kind::PercentAssign, Kind::Percent); break;
                case '=': singleOrDouble('=', Kind::Equal, Kind::Assign); break;
                case '!': singleOrDouble('=', Kind::NotEqual, Kind::Bang); break;
                case '>':
                    take();
                    if (peek() == '=') { take(); add(Kind::GreaterEqual, {}, atLine); }
                    else if (peek() == '>') { take(); if (peek() == '=') { take(); add(Kind::ShiftRightAssign, {}, atLine); } else add(Kind::ShiftRight, {}, atLine); }
                    else add(Kind::Greater, {}, atLine);
                    break;
                case '<':
                    take();
                    if (peek() == '=') { take(); add(Kind::LessEqual, {}, atLine); }
                    else if (peek() == '<') { take(); if (peek() == '=') { take(); add(Kind::ShiftLeftAssign, {}, atLine); } else add(Kind::ShiftLeft, {}, atLine); }
                    else add(Kind::Less, {}, atLine);
                    break;
                case '&':
                    if (two('&', '&')) { take(); take(); add(Kind::AndAnd, {}, atLine); }
                    else { take(); if (peek() == '=') { take(); add(Kind::BitAndAssign, {}, atLine); } else add(Kind::BitAnd, {}, atLine); }
                    break;
                case '|':
                    if (two('|', '|')) { take(); take(); add(Kind::OrOr, {}, atLine); }
                    else { take(); if (peek() == '=') { take(); add(Kind::BitOrAssign, {}, atLine); } else add(Kind::BitOr, {}, atLine); }
                    break;
                case '^': take(); if (peek() == '=') { take(); add(Kind::BitXorAssign, {}, atLine); } else add(Kind::BitXor, {}, atLine); break;
                case '~': take(); add(Kind::Tilde, {}, atLine); break;
                default: throw CompileError(lineMessage(atLine, std::string("Taninmayan karakter: '") + static_cast<char>(c) + "'."));
            }
        }
        if (!tokens.empty() && tokens.back().kind != Kind::Newline) add(Kind::Newline, {}, line);
        while (indentation.size() > 1) {
            indentation.pop_back();
            add(Kind::Dedent, {}, line);
        }
        tokens.push_back(Token{Kind::End, {}, line});
        return tokens;
    }
};

static constexpr const char* maliciousCodeDiagnostic =
    "PRCYTERAS hatasi: bu dosyada zararli kodlar tespit edildi bu yuzden derleme yarida birakilmistir "
    "dosyanin kodlari degistirilene kadar bu derlenemeyecektir bir hata oldugunu dusunuyorsaniz "
    "e posta ile iletisime gecin:PRCYTERAS@proton.me";

class MaliciousCodeError : public std::runtime_error {
public:
    MaliciousCodeError() : std::runtime_error(maliciousCodeDiagnostic) {}
};

static std::string lowerAscii(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char ch) {
        return static_cast<char>(std::tolower(ch));
    });
    return text;
}

static bool containsAny(const std::string& value, std::initializer_list<std::string_view> needles) {
    return std::any_of(needles.begin(), needles.end(), [&value](std::string_view needle) {
        return value.find(needle) != std::string::npos;
    });
}

static void scanForMaliciousCode(const std::vector<Token>& tokens) {
    std::unordered_set<std::string> processNamespaces{"system", "sistem", "process", "shell", "command", "os"};
    for(std::size_t i=0;i+3<tokens.size();++i) {
        if(tokens[i].kind!=Kind::Identifier||lowerAscii(tokens[i].text)!="import"||
           tokens[i+1].kind!=Kind::Identifier||tokens[i+2].kind!=Kind::Identifier||
           lowerAscii(tokens[i+2].text)!="as"||tokens[i+3].kind!=Kind::Identifier)
            continue;
        const std::string imported=lowerAscii(tokens[i+1].text);
        if(imported=="system"||imported=="sistem"||imported=="process"||imported=="shell"||
           imported=="command"||imported=="os")
            processNamespaces.insert(lowerAscii(tokens[i+3].text));
    }
    std::vector<std::string> commandValues;
    const auto collectStringArguments=[&](std::size_t openParen) {
        std::size_t depth=0;
        std::string arguments;
        for(std::size_t j=openParen;j<tokens.size();++j) {
            if(tokens[j].kind==Kind::LParen)++depth;
            else if(tokens[j].kind==Kind::RParen) {
                if(depth==0)break;
                if(--depth==0)break;
            } else if(tokens[j].kind==Kind::String) {
                arguments+=lowerAscii(tokens[j].text);
                arguments.push_back(' ');
            }
        }
        if(!arguments.empty())commandValues.push_back(std::move(arguments));
    };
    for (std::size_t i = 0; i < tokens.size(); ++i) {
        if (tokens[i].kind != Kind::Identifier) continue;

        const std::string name = lowerAscii(tokens[i].text);
        const bool directExecution =
            name=="exec"||name=="execute"||name=="eval"||name=="runcommand"||name=="run_command";
        const bool processNamespace = processNamespaces.contains(name);
        if (directExecution && i + 1 < tokens.size() && tokens[i + 1].kind == Kind::LParen) {
            collectStringArguments(i+1);
            continue;
        }
        if (processNamespace && i + 3 < tokens.size() &&
            tokens[i + 1].kind == Kind::Dot && tokens[i + 2].kind == Kind::Identifier &&
            tokens[i + 3].kind == Kind::LParen) {
            const std::string operation = lowerAscii(tokens[i + 2].text);
            if (operation=="exec"||operation=="execute"||operation=="run"||
                operation=="start"||operation=="spawn"||operation=="command")
                collectStringArguments(i+3);
        }
    }
    for (const std::string& value : commandValues) {
        const bool encodedPowerShell =
            containsAny(value, {"powershell", "pwsh"}) &&
            containsAny(value, {"-encodedcommand", "-enc ", "-e "});
        const bool hiddenBypassPowerShell =
            containsAny(value, {"powershell", "pwsh"}) &&
            containsAny(value, {"-windowstyle hidden", "-w hidden"}) &&
            containsAny(value, {"-executionpolicy bypass", "-ep bypass"});
        const bool remoteLoader =
            containsAny(value, {"http://", "https://"}) &&
            containsAny(value, {"downloadstring", "downloadfile", "invoke-webrequest", "webclient"}) &&
            containsAny(value, {"invoke-expression", "iex ", "iex(", "start-process"});
        const bool destructiveCommand = containsAny(value, {
            "format c:", "format d:", "vssadmin delete shadows", "cipher /w",
            "rm -rf /", "remove-item -recurse c:\\", "remove-item -recurse $env:systemdrive",
            "del /f /s /q c:\\"
        });
        if (encodedPowerShell || hiddenBypassPowerShell || remoteLoader || destructiveCommand)
            throw MaliciousCodeError();
    }
}

static std::string cppIdentifier(const std::string& text) {
    std::string out;
    for (size_t i = 0; i < text.size();) {
        if (i + 1 < text.size()) {
            const unsigned char a = static_cast<unsigned char>(text[i]);
            const unsigned char b = static_cast<unsigned char>(text[i + 1]);
            if (a == 0xC3 || a == 0xC4 || a == 0xC5) {
                char replacement = 0;
                if (a == 0xC3) {
                    if (b == 0xA7) replacement = 'c';       // ç
                    else if (b == 0x87) replacement = 'C';  // Ç
                    else if (b == 0xB6) replacement = 'o';  // ö
                    else if (b == 0x96) replacement = 'O';  // Ö
                    else if (b == 0xBC) replacement = 'u';  // ü
                    else if (b == 0x9C) replacement = 'U';  // Ü
                } else if (a == 0xC4) {
                    if (b == 0x9F) replacement = 'g';       // ğ
                    else if (b == 0x9E) replacement = 'G';  // Ğ
                    else if (b == 0xB1) replacement = 'i';  // ı
                    else if (b == 0xB0) replacement = 'I';  // İ
                } else {
                    if (b == 0x9F) replacement = 's';       // ş
                    else if (b == 0x9E) replacement = 'S';  // Ş
                }
                if (replacement) {
                    out.push_back(replacement);
                    i += 2;
                    continue;
                }
            }
        }
        out.push_back(text[i++]);
    }
    return out;
}

static std::string canonicalWord(const std::string& text) {
    std::string result = cppIdentifier(text);
    for (char& c : result) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    static const std::unordered_map<std::string, std::string> aliases = {
        {"yapilandir", "configure"}, {"configure", "configure"},
        {"modul", "module"}, {"module", "module"},
        {"surec", "process"}, {"process", "process"},
        {"eylem", "action"}, {"action", "action"},
        {"ana_akis", "main_flow"}, {"main_flow", "main_flow"},
        {"her", "each"}, {"each", "each"},
        {"icin", "in"}, {"in", "in"},
        {"yeni", "new"}, {"new", "new"},
        {"akislistesi", "flowlist"}, {"flowlist", "flowlist"}, {"flow_list", "flowlist"},
        {"list", "list"},
        {"metin", "string"}, {"yazi", "string"}, {"string", "string"},
        {"sayi", "int"}, {"number", "int"}, {"integer", "int"}, {"int", "int"},
        {"mantik", "bool"}, {"boolean", "bool"}, {"bool", "bool"},
        {"dogru", "true"}, {"true", "true"}, {"yanlis", "false"}, {"false", "false"},
        {"eger", "if"}, {"if", "if"}, {"degilse", "else"}, {"else", "else"},
        {"yoksaeger", "elif"}, {"elif", "elif"},
        {"dondur", "return"}, {"return", "return"},
        {"sabit", "const"}, {"const", "const"},
        {"ve", "and"}, {"and", "and"}, {"veya", "or"}, {"or", "or"},
        {"degil", "not"}, {"not", "not"},
        {"sinif", "class"}, {"class", "class"},
        {"islev", "fn"}, {"fonksiyon", "fn"}, {"fn", "fn"},
        {"dongu", "while"}, {"while", "while"},
        {"herkes", "each"},
        {"kes", "break"}, {"break", "break"},
        {"surdur", "continue"}, {"continue", "continue"},
        {"aktar", "import"}, {"import", "import"},
        {"olarak", "as"}, {"as", "as"},
        {"auto", "auto"}, {"float", "float"}, {"double", "double"},
        {"long", "long"}, {"short", "short"},
        {"isaretsiz", "uint"}, {"tamsayi", "int"}
    };
    auto found = aliases.find(result);
    return found == aliases.end() ? result : found->second;
}

// The native backend lowers PRCYTERAS expressions and control flow directly to
// LLVM IR. The fixed runtime is linked as a library; no per-program C++ source is
// emitted by this backend.
enum class NativeType { Dynamic, Int, Float, Bool, Function };

struct NativeFunctionSignature {
    std::vector<NativeType> parameterTypes;
    std::vector<int> parameterBits;
    std::vector<bool> parameterUnsigned;
    std::vector<std::string> callbackParameterSignatures;
    NativeType resultType = NativeType::Dynamic;
    int resultBits = 64;
    bool resultUnsigned = false;
};

struct NativeStructFieldSlot {
    std::string slot;
    NativeType type = NativeType::Dynamic;
    int bits = 64;
    bool isUnsigned = false;
};

struct NativeFixedArray {
    std::string slot;
    NativeType elementType = NativeType::Dynamic;
    int elementBits = 64;
    bool elementUnsigned = false;
    std::size_t length = 0;
};

struct NativeStructInstance {
    std::string typeName;
    std::unordered_map<std::string, NativeStructFieldSlot> fields;
    bool temporary = true;
};

struct NativeExpr {
    enum class Kind { Value, Variable, Namespace, Qualified, ClassType, StructType, StructValue, ListType, Member, Index } kind = Kind::Value;
    std::string value;
    std::string name;
    std::string owner;
    NativeType type = NativeType::Dynamic;
    int bits = 64;
    bool isUnsigned = false;
    int fieldIndex = -1;
    std::string staticClass;
    std::string nativeData;
    std::shared_ptr<NativeStructInstance> structInstance;
    NativeFunctionSignature functionSignature;
    bool hasFunctionSignature = false;
    std::string baseName;
    std::string collectionElementType;
    bool ownerIsListValueSlot = false;
    bool nativeInt64StorageCreated = false;
    int sourceLine = 0;
};

struct NativeStructFieldDefinition {
    std::string name;
    NativeType type = NativeType::Dynamic;
    int bits = 64;
    bool isUnsigned = false;
    std::string defaultValue = "0";
};

struct NativeFieldType {
    NativeType type = NativeType::Dynamic;
    int bits = 64;
    bool isUnsigned = false;
};

static std::string nativeTypeName(const std::string& type) {
    const std::string canonical = canonicalWord(type);
    if (canonical == "list") return "List";
    if (canonical == "flowlist") return "FlowList";
    return cppIdentifier(type);
}

struct IntegerTypeInfo {
    bool valid = false;
    bool isUnsigned = false;
    int bits = 64;
};

static IntegerTypeInfo integerTypeInfo(const std::string& type) {
    const std::string name = canonicalWord(type);
    if (name == "int" || name == "long" || name == "sint" || name == "int64" || name == "i64") return {true, false, 64};
    if (name == "short" || name == "int16" || name == "i16") return {true, false, 16};
    if (name == "uint" || name == "uint64" || name == "u64") return {true, true, 64};
    if (name == "byte" || name == "uint8" || name == "u8") return {true, true, 8};
    if (name == "word" || name == "uint16" || name == "u16") return {true, true, 16};
    if (name == "dword" || name == "uint32" || name == "u32") return {true, true, 32};
    if (name == "qword") return {true, true, 64};

    std::size_t prefix = 0;
    bool isUnsigned = false;
    if (name.starts_with("unsigned")) { prefix = 8; isUnsigned = true; }
    else if (name.starts_with("isaretsiz")) { prefix = 9; isUnsigned = true; }
    else if (name.starts_with("uint")) { prefix = 4; isUnsigned = true; }
    else if (name.starts_with("signed")) prefix = 6;
    else if (name.starts_with("tamsayi")) prefix = 7;
    else if (name.starts_with("sint")) prefix = 4;
    else if (name.starts_with("int")) prefix = 3;
    else if (name.starts_with("u")) { prefix = 1; isUnsigned = true; }
    else if (name.starts_with("i")) prefix = 1;
    else return {};
    if (prefix >= name.size()) return {};
    int bits = 0;
    for (std::size_t i = prefix; i < name.size(); ++i) {
        if (name[i] < '0' || name[i] > '9') return {};
        bits = bits * 10 + (name[i] - '0');
        if (bits > 64) return {};
    }
    if (bits < 4 || bits > 64) return {};
    return {true, isUnsigned, bits};
}

static bool integerWidthCandidate(const std::string& type) {
    const std::string name = canonicalWord(type);
    static constexpr std::string_view prefixes[] = {
        "unsigned", "isaretsiz", "signed", "tamsayi", "uint", "sint", "int", "u", "i"
    };
    for (const auto prefix : prefixes) {
        if (!name.starts_with(prefix) || name.size() == prefix.size()) continue;
        bool digits = true;
        for (std::size_t i = prefix.size(); i < name.size(); ++i)
            if (name[i] < '0' || name[i] > '9') { digits = false; break; }
        if (digits) return true;
    }
    return false;
}

class NativeIRParser {
    struct LocalValue {
        std::string slot;
        NativeType type = NativeType::Dynamic;
        int bits = 64;
        bool isUnsigned = false;
        bool pinnedBox = false;
        NativeFunctionSignature functionSignature;
        bool hasFunctionSignature = false;
    };
    struct Parameter {
        std::string name;
        NativeType type = NativeType::Dynamic;
        int bits = 64;
        bool isUnsigned = false;
        NativeFunctionSignature callbackSignature;
        bool hasCallbackSignature = false;
    };
    struct DirectNativeFunction {
        std::string symbol;
        std::vector<Parameter> params;
        NativeType resultType = NativeType::Dynamic;
        int resultBits = 64;
        bool resultUnsigned = false;
        bool needsParentEnvironment = true;
    };
    struct FunctionContext {
        struct LoopTarget {
            std::string breakLabel;
            std::string continueLabel;
            std::string metadata;
            std::string iteratorHandle;
        };
        struct ExceptionTarget {
            std::string catchLabel;
            std::string errorSlot;
            std::size_t loopDepth = 0;
        };
        std::ostringstream body;
        std::ostringstream allocas;
        std::ostringstream entryInitializers;
        int temporary = 0;
        int label = 0;
        int local = 0;
        bool terminated = false;
        bool directNative = false;
        int sourceLine = 1;
        std::function<std::string(int)> debugLocation;
        NativeType returnType = NativeType::Dynamic;
        int returnBits = 64;
        bool returnUnsigned = false;
        std::string env = "%env";
        std::vector<LoopTarget> loops;
        std::vector<ExceptionTarget> exceptionTargets;
        std::vector<std::string> pinnedBoxSlots;
        std::unordered_map<std::string, LocalValue> locals;
        std::unordered_set<std::string> dynamicLocals;
        std::unordered_map<std::string, std::string> iterValueSlots;
        std::unordered_map<std::string, std::string> iterNativeIntSlots;
        std::unordered_map<std::string, std::string> iterNativeIntEnvCacheSlots;
        std::unordered_map<std::string, std::string> listValueSlots;
        std::unordered_map<std::string, std::string> listElementTypes;
        std::unordered_set<std::string> releaseInt64StorageProofLocals;
        std::unordered_set<std::string> releaseZeroStartIntLocals;
        std::unordered_set<std::string> constBindings;
        std::unordered_map<std::string, std::string> staticObjectTypes;
        std::unordered_map<std::string, std::string> nativeObjectDataLocals;
        std::string nativeMethodSelfData;
        std::unordered_map<std::string, std::shared_ptr<NativeStructInstance>> nativeStructLocals;
        std::unordered_map<std::string, NativeFixedArray> fixedArrays;
        std::unordered_set<std::string> releaseBoundsSafeArrayIndices;
        std::string temp() { return "%v" + std::to_string(temporary++); }
        std::string newLabel(const char* prefix) { return std::string(prefix) + std::to_string(label++); }
        bool isConstLocal(const std::string& name) const { return constBindings.contains(name); }
        void line(const std::string& text) {
            body << "  " << text;
            if (debugLocation) body << ", !dbg " << debugLocation(sourceLine);
            body << '\n';
        }
        void start(const std::string& name) { body << name << ":\n"; terminated = false; }
        void branch(const std::string& name) {
            if (terminated) return;
            std::string metadata;
            if (!loops.empty() && loops.back().continueLabel == name)
                metadata = loops.back().metadata;
            line("br label %" + name + (metadata.empty() ? "" : ", !llvm.loop " + metadata));
            terminated = true;
        }
        std::string addLocal(const std::string& name, NativeType type, int bits, bool isUnsigned, const std::string& llvmType, bool pinnedBox = false) {
            auto found = locals.find(name);
            if (found != locals.end()) return found->second.slot;
            std::string slot = "%local" + std::to_string(local++);
            allocas << "  " << slot << " = alloca " << llvmType << '\n';
            locals.emplace(name, LocalValue{slot, type, bits, isUnsigned, pinnedBox});
            if (pinnedBox) pinnedBoxSlots.push_back(slot);
            return slot;
        }
        void releasePinnedBoxes() {
            for (const std::string& slot : pinnedBoxSlots) {
                const std::string value = temp();
                line(value + " = load i8*, i8** " + slot);
                line("call void @pts_box_unpin(i8* " + value + ")");
            }
        }
        std::string addPointerDataLocal(const std::string& name) {
            const std::string slot="%local"+std::to_string(local++);
            allocas<<"  "<<slot<<" = alloca i8*\n";
            nativeObjectDataLocals[name]=slot;
            return slot;
        }
        std::string bodyWithAllocas() const {
            std::string text = body.str();
            const size_t firstLine = text.find('\n');
            if (firstLine != std::string::npos) text.insert(firstLine + 1, allocas.str()+entryInitializers.str());
            return text;
        }
    };
    std::vector<Token> tokens;
    fs::path sourcePath;
    fs::path primarySourcePath;
    size_t pos = 0;
    std::ostringstream strings;
    std::ostringstream functionsIR;
    std::ostringstream initBody;
    std::ostringstream registrations;
    std::ostringstream loopMetadata;
    std::unordered_map<std::string, std::string> aliases;
    // Resolved same-module calls go straight to their LLVM function symbol.
    // This avoids the runtime string/hash dispatcher and lets LLVM inline them.
    std::unordered_map<std::string, std::string> directFunctionSymbols;
    std::unordered_map<std::string, NativeFunctionSignature> functionSignatures;
    std::unordered_set<std::string> globalNames;
    std::unordered_set<std::string> globalConstNames;
    std::unordered_set<std::string> emittedNameWarnings;
    // Primitive signatures use a native LLVM ABI at statically-resolved call sites.
    std::unordered_map<std::string, DirectNativeFunction> directNativeFunctions;
    // Statically resolved methods bypass the runtime method-name dispatcher.
    std::unordered_map<std::string, DirectNativeFunction> directMethodSymbols;
    std::unordered_map<std::string, bool> functionNeedsEnvironment;
    std::unordered_map<std::string, NativeExpr> configuredScalars;
    std::vector<std::pair<std::string, std::string>> functionRegistrationCandidates;
    std::unordered_set<std::string> dynamicFunctionCalls;
    std::unordered_set<std::string> usedStdlibModules;
    std::unordered_set<std::string> namespaceRoots = baseNamespaceRoots();
    std::unordered_set<std::string> classNames;
    std::unordered_set<std::string> structNames;
    std::unordered_map<std::string, std::vector<NativeStructFieldDefinition>> structDefinitions;
    std::unordered_map<std::string, std::unordered_map<std::string, int>> classFieldIndices;
    std::unordered_map<std::string, std::unordered_map<std::string, NativeFieldType>> classFieldTypes;
    std::unordered_set<std::wstring> importedModules;
    std::string modulePrefix;
    std::optional<NativeFunctionSignature> parsedFunctionTypeSignature;
    std::string currentClass;
    FunctionContext* current = nullptr;
    FunctionContext initFunction;
    bool releaseOverflowUndefined = false;
    bool releaseOptimizations = false;
    bool supportsReleaseRangeFusion = false;
    struct ReleaseIntListAppendPlan {
        std::string indexName;
        std::string listName;
        std::int64_t limit = 0;
        std::string indexSlot;
        std::string listSlot;
        bool guaranteedFastBuffer = false;
    };
    struct ActiveReleaseIntListAppend {
        std::string listName;
        std::string cursorSlot;
        bool guaranteedFastBuffer = false;
    };
    std::optional<ActiveReleaseIntListAppend> activeReleaseIntListAppend;
    unsigned nextLoopMetadataId = 0;
    int stringIndex = 0;
    int functionIndex = 0;
    bool debugInfoEnabled = false;
    bool testMode = false;
    int nextDebugMetadataId = 100000;
    int debugCompileUnitId = -1;
    int primaryDebugFileId = -1;
    std::ostringstream debugMetadata;
    std::unordered_map<std::string, int> debugFileIds;
    std::unordered_map<std::string, int> debugLocationIds;
    std::string mainSymbol;
    bool mainNeedsEnvironment = true;
    std::string errorMessage;

    const Token& token() const { return tokens[pos]; }
    const Token& look(size_t n = 1) const { return tokens[std::min(pos + n, tokens.size() - 1)]; }
    bool is(Kind kind) const { return token().kind == kind; }
    bool word(const char* name) const { return token().kind == Kind::Identifier && canonicalWord(token().text) == name; }
    Token take() { Token out = token(); if (!is(Kind::End)) ++pos; return out; }
    bool match(Kind kind) { if (!is(kind)) return false; take(); return true; }
    bool matchWord(const char* name) { if (!word(name)) return false; take(); return true; }
    Token expect(Kind kind, const std::string& message) {
        if (!is(kind)) throw CompileError(lineMessage(token().line, message));
        return take();
    }
    Token expectName(const std::string& message) { return expect(Kind::Identifier, message); }
    std::optional<std::int64_t> integerConstant(const NativeExpr& expr) const {
        if (expr.kind != NativeExpr::Kind::Value || expr.type != NativeType::Int || expr.value.empty()) return std::nullopt;
        std::int64_t value = 0;
        const auto parsed = std::from_chars(expr.value.data(), expr.value.data() + expr.value.size(), value, 10);
        if (parsed.ec != std::errc{} || parsed.ptr != expr.value.data() + expr.value.size()) return std::nullopt;
        return value;
    }
    // ben yaptım opencode - 2026-11-11 - sabit dizi baslatma ve const korumasi
    std::string fixedArrayIntegerConstant(const std::string& text, bool negative, int bits, bool isUnsigned, int line, std::size_t index) {
        std::uint64_t magnitude = 0;
        const auto parsed = std::from_chars(text.data(), text.data() + text.size(), magnitude, 10);
        if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size())
            throw CompileError(lineMessage(line, "Sabit dizi baslaticisinda gecersiz tamsayi (eleman " + std::to_string(index + 1) + ")."));
        if (negative && isUnsigned)
            throw CompileError(lineMessage(line, "Isaretsiz sabit dizi elemanina negatif deger atanamaz (eleman " + std::to_string(index + 1) + ")."));
        const unsigned width = bits > 0 ? static_cast<unsigned>(bits) : 64u;
        if (width < 64) {
            const std::uint64_t limit = 1ULL << width;
            const std::uint64_t maxValue = isUnsigned ? (limit - 1) : (limit / 2 - 1);
            const std::uint64_t maxMagnitude = isUnsigned ? maxValue : (limit / 2);
            if (negative ? magnitude > maxMagnitude : magnitude > maxValue)
                throw CompileError(lineMessage(line, "Sabit dizi elemani " + std::to_string(index + 1) + " " + std::to_string(bits) + " bitlik turun sinirini asiyor."));
        } else {
            const std::uint64_t maxMagnitude = 1ULL << 63;
            const std::uint64_t maxValue = maxMagnitude - 1;
            if (negative ? magnitude > maxMagnitude : (!isUnsigned && magnitude > maxValue))
                throw CompileError(lineMessage(line, "Sabit dizi elemani " + std::to_string(index + 1) + " 64 bitlik turun sinirini asiyor."));
        }
        if (magnitude == 0) return "0";
        return negative ? "-" + std::to_string(magnitude) : std::to_string(magnitude);
    }
    // ben yaptım opencode - 2026-11-11 - sabit dizi baslatma ve const korumasi
    // ben yaptım codex - REJECT: '+' ile yazilan bool baslaticisi reddedilmiyor; isaretli bool degerleri gecersiz olmali.
    std::string fixedArrayInitializerElement(NativeType elementType, int bits, bool isUnsigned, std::size_t index) {
        const int elementLine = token().line;
        bool signedValue = false;
        bool negative = false;
        if (match(Kind::Minus)) { negative = true; signedValue = true; }
        else if (match(Kind::Plus)) signedValue = true;
        if (is(Kind::LBracket))
            throw CompileError(lineMessage(elementLine, "Ici ice dizi baslaticilari bu dilimde desteklenmiyor (eleman " + std::to_string(index + 1) + ")."));
        if (is(Kind::Number)) {
            const Token number = take();
            const bool floatLiteral = number.text.find('.') != std::string::npos;
            if (elementType == NativeType::Int) {
                if (floatLiteral)
                    throw CompileError(lineMessage(number.line, "Tamsayi sabit diziye ondalikli deger atanamaz (eleman " + std::to_string(index + 1) + ")."));
                return fixedArrayIntegerConstant(number.text, negative, bits, isUnsigned, number.line, index);
            }
            if (elementType == NativeType::Float) {
                std::string value = number.text;
                if (value.front() == '.') value = "0" + value;
                if (value.back() == '.') value += "0";
                if (!floatLiteral) value += ".0";
                return negative ? "-" + value : value;
            }
            throw CompileError(lineMessage(number.line, "bool sabit diziye sayisal deger atanamaz (eleman " + std::to_string(index + 1) + ")."));
        }
        if (word("true") || word("false")) {
            if (elementType != NativeType::Bool)
                throw CompileError(lineMessage(token().line, "bool olmayan sabit diziye true/false atanamaz (eleman " + std::to_string(index + 1) + ")."));
            if (signedValue)
                throw CompileError(lineMessage(token().line, "bool sabit dizi elemaninda isaret kullanilamaz (eleman " + std::to_string(index + 1) + ")."));
            const bool value = word("true");
            take();
            return value ? "true" : "false";
        }
        if (is(Kind::Identifier))
            throw CompileError(lineMessage(token().line, "Sabit dizi baslaticisi yalnizca derleme zamaninda sabit scalar degerler icerebilir (eleman " + std::to_string(index + 1) + ")."));
        throw CompileError(lineMessage(token().line, "Sabit dizi baslaticisinda gecersiz eleman (eleman " + std::to_string(index + 1) + ")."));
    }
    void skipLines() { while (is(Kind::Newline) || is(Kind::Semicolon)) take(); }
    void endLine() {
        while (match(Kind::Semicolon)) {}
        if (match(Kind::Newline) || is(Kind::Dedent) || is(Kind::End)) return;
        throw CompileError(lineMessage(token().line, "Komut satir sonunda bitmeli; beklenmeyen ifade: '" + token().text + "' (token " + std::to_string(static_cast<int>(token().kind)) + ")."));
    }
    std::string llvmString(const std::string& text) {
        const std::string label = "@.pts.str." + std::to_string(stringIndex++);
        strings << label << " = private unnamed_addr constant [" << (text.size() + 1) << " x i8] c\"";
        static const char hex[] = "0123456789ABCDEF";
        for (unsigned char c : text) { strings << '\\' << hex[c >> 4] << hex[c & 15]; }
        strings << "\\00\", align 1\n";
        return "getelementptr inbounds ([" + std::to_string(text.size() + 1) + " x i8], [" +
               std::to_string(text.size() + 1) + " x i8]* " + label + ", i64 0, i64 0)";
    }
    static std::string llvmMetadataString(const std::string& text) {
        std::ostringstream result;
        result << '"';
        static constexpr char hex[] = "0123456789ABCDEF";
        for (unsigned char ch : text) {
            if (ch >= 0x20 && ch <= 0x7e && ch != '"' && ch != '\\') result << static_cast<char>(ch);
            else result << '\\' << hex[ch >> 4] << hex[ch & 0x0f];
        }
        result << '"';
        return result.str();
    }
    int debugFile(const fs::path& path) {
        const fs::path absolute = fs::absolute(path).lexically_normal();
        const std::string key = absolute.generic_string();
        if (const auto found = debugFileIds.find(key); found != debugFileIds.end())
            return found->second;
        const int id = nextDebugMetadataId++;
        debugFileIds.emplace(key, id);
        debugMetadata << '!' << id << " = !DIFile(filename: "
                      << llvmMetadataString(absolute.filename().generic_string())
                      << ", directory: " << llvmMetadataString(absolute.parent_path().generic_string())
                      << ")\n";
        return id;
    }
    std::string debugSubprogram(const std::string& name, const fs::path& filePath, int line) {
        if (!debugInfoEnabled) return {};
        const int file = debugFile(filePath);
        const int signature = nextDebugMetadataId++;
        const int signatureTypes = nextDebugMetadataId++;
        const int scope = nextDebugMetadataId++;
        debugMetadata << '!' << signature << " = !DISubroutineType(types: !" << signatureTypes << ")\n"
                      << '!' << signatureTypes << " = !{null}\n"
                      << '!' << scope << " = distinct !DISubprogram(name: "
                      << llvmMetadataString(name) << ", scope: !" << file << ", file: !" << file
                      << ", line: " << line << ", type: !" << signature
                      << ", scopeLine: " << line
                      << ", spFlags: DISPFlagDefinition, unit: !" << debugCompileUnitId << ")\n";
        return "!" + std::to_string(scope);
    }
    std::string debugLocation(const std::string& scope, int line) {
        if (!debugInfoEnabled || scope.empty()) return {};
        const std::string key = scope + ":" + std::to_string(std::max(1, line));
        if (const auto found = debugLocationIds.find(key); found != debugLocationIds.end())
            return "!" + std::to_string(found->second);
        const int id = nextDebugMetadataId++;
        debugLocationIds.emplace(key, id);
        debugMetadata << '!' << id << " = !DILocation(line: " << std::max(1, line)
                      << ", column: 1, scope: " << scope << ")\n";
        return "!" + std::to_string(id);
    }
    std::string call(const std::string& function, const std::string& args) {
        std::string result = current->temp();
        current->line(result + " = call i8* @" + function + "(" + args + ")");
        emitPendingExceptionCheck();
        return result;
    }
    void callVoid(const std::string& function, const std::string& args) {
        current->line("call void @" + function + "(" + args + ")");
        emitPendingExceptionCheck();
    }
    void emitPendingExceptionCheck() {
        if(current->exceptionTargets.empty())return;
        const auto target=current->exceptionTargets.back();
        const std::string pending=current->temp();
        current->line(pending+" = call i1 @pts_exception_pending()");
        const std::string propagate=current->newLabel("exception_propagate_");
        const std::string resume=current->newLabel("exception_resume_");
        current->line("br i1 "+pending+", label %"+propagate+", label %"+resume);
        current->terminated=true;
        current->start(propagate);
        const std::string error=current->temp();
        current->line(error+" = call i8* @pts_exception_take()");
        current->line("store i8* "+error+", i8** "+target.errorSlot);
        current->branch(target.catchLabel);
        current->start(resume);
    }
    std::string cstrArg(const std::string& text) { return "i8* " + llvmString(text); }
    std::string intValue(std::int64_t value) { return call("pts_int", "i64 " + std::to_string(value)); }
    std::string boolValue(bool value) { return call("pts_bool", std::string("i1 ") + (value ? "true" : "false")); }
    std::string stringValue(const std::string& value) { return call("pts_string", cstrArg(value)); }
    static std::string llvmType(NativeType type, int bits = 64) {
        switch (type) {
            case NativeType::Int: return "i" + std::to_string(bits);
            case NativeType::Float: return "double";
            case NativeType::Bool: return "i1";
            case NativeType::Function: return "i8*";
            default: return "i8*";
        }
    }
    static NativeType valueType(const std::string& type) {
        const std::string canonical = canonicalWord(type);
        if (integerTypeInfo(canonical).valid) return NativeType::Int;
        if (canonical == "float" || canonical == "double") return NativeType::Float;
        if (canonical == "bool") return NativeType::Bool;
        if (canonical == "function") return NativeType::Function;
        return NativeType::Dynamic;
    }
    static std::string functionSignatureKey(const NativeFunctionSignature& signature) {
        std::string key="(";
        for(std::size_t i=0;i<signature.parameterTypes.size();++i) {
            if(i)key.push_back(';');
            const NativeType type=signature.parameterTypes[i];
            key+=std::to_string(static_cast<int>(type));
            key.push_back(':');
            const int bits=type==NativeType::Int
                ? (i<signature.parameterBits.size()?signature.parameterBits[i]:64)
                : type==NativeType::Bool?1:64;
            key+=std::to_string(bits);
            key.push_back(':');
            key+=(type==NativeType::Int&&i<signature.parameterUnsigned.size()&&signature.parameterUnsigned[i])?'u':'s';
            key.push_back(':');
            if(i<signature.callbackParameterSignatures.size())key+=signature.callbackParameterSignatures[i];
        }
        key+=")->";
        key+=std::to_string(static_cast<int>(signature.resultType));
        key.push_back(':');
        const int resultBits=signature.resultType==NativeType::Int?signature.resultBits:
            signature.resultType==NativeType::Bool?1:64;
        key+=std::to_string(resultBits);
        key.push_back(':');
        key+=(signature.resultType==NativeType::Int&&signature.resultUnsigned)?'u':'s';
        return key;
    }
    static NativeFunctionSignature signatureOf(const std::vector<Parameter>& params,
        NativeType resultType=NativeType::Dynamic,int resultBits=64,bool resultUnsigned=false) {
        NativeFunctionSignature signature;
        signature.resultType=resultType;
        signature.resultBits=resultBits;
        signature.resultUnsigned=resultUnsigned;
        for(const auto& parameter:params) {
            signature.parameterTypes.push_back(parameter.type);
            signature.parameterBits.push_back(parameter.bits);
            signature.parameterUnsigned.push_back(parameter.isUnsigned);
            signature.callbackParameterSignatures.push_back(parameter.type==NativeType::Function&&parameter.hasCallbackSignature
                ? functionSignatureKey(parameter.callbackSignature):std::string{});
        }
        return signature;
    }
    std::string scalarCall(const std::string& resultType, const std::string& function, const std::string& args) {
        std::string result = current->temp();
        current->line(result + " = call " + resultType + " @" + function + "(" + args + ")");
        return result;
    }
    static int editDistanceAtMostTwo(const std::string& left,const std::string& right) {
        if(left.size()>right.size()+2||right.size()>left.size()+2)return 3;
        std::array<int,128> previous{},currentRow{};
        if(right.size()>=previous.size())return 3;
        for(std::size_t j=0;j<=right.size();++j)previous[j]=static_cast<int>(j);
        for(std::size_t i=1;i<=left.size();++i) {
            currentRow[0]=static_cast<int>(i);
            int rowMinimum=currentRow[0];
            for(std::size_t j=1;j<=right.size();++j) {
                currentRow[j]=std::min({previous[j]+1,currentRow[j-1]+1,
                    previous[j-1]+(left[i-1]==right[j-1]?0:1)});
                rowMinimum=std::min(rowMinimum,currentRow[j]);
            }
            if(rowMinimum>2)return 3;
            previous=currentRow;
        }
        return previous[right.size()];
    }
    NativeExpr materialize(NativeExpr expr, bool preserveReleaseListProof = false) {
        if(expr.kind==NativeExpr::Kind::Variable&&!preserveReleaseListProof)
            current->releaseInt64StorageProofLocals.erase(expr.name);
        if (expr.kind == NativeExpr::Kind::StructValue ||
            (expr.kind == NativeExpr::Kind::Variable && expr.structInstance)) return expr;
        if (expr.kind == NativeExpr::Kind::Variable) {
            if(current->fixedArrays.contains(expr.name))
                throw CompileError(lineMessage(token().line,"Sabit dizi yalnizca indislenerek kullanilabilir: "+expr.name));
            auto local = current->locals.find(expr.name);
            if (local != current->locals.end()) {
                const std::string value = current->temp();
                const std::string type = llvmType(local->second.type, local->second.bits);
                current->line(value + " = load " + type + ", " + type + "* " + local->second.slot);
                NativeExpr result{NativeExpr::Kind::Value, value, {}, {}, local->second.type, local->second.bits, local->second.isUnsigned};
                if(local->second.type==NativeType::Function&&local->second.hasFunctionSignature) {
                    result.functionSignature=local->second.functionSignature;
                    result.hasFunctionSignature=true;
                }
                return result;
            }
            if (const auto iterIntSlot = current->iterNativeIntSlots.find(expr.name); iterIntSlot != current->iterNativeIntSlots.end()) {
                const std::string value = current->temp();
                current->line(value + " = load i64, i64* " + iterIntSlot->second);
                return NativeExpr{NativeExpr::Kind::Value, value, {}, {}, NativeType::Int, 64, false};
            }
            if (const auto iterSlot = current->iterValueSlots.find(expr.name); iterSlot != current->iterValueSlots.end()) {
                const std::string value = current->temp();
                current->line(value + " = load i8*, i8** " + iterSlot->second);
                return NativeExpr{NativeExpr::Kind::Value, value, {}, {}};
            }            if(!current->dynamicLocals.contains(expr.name)&&!globalNames.contains(expr.name)) {
                std::string functionName=expr.name;
                if(const auto alias=aliases.find(functionName);alias!=aliases.end())functionName=alias->second;
                if(!modulePrefix.empty()&&functionName.find('.')==std::string::npos)functionName=modulePrefix+"."+functionName;
                const auto function=directFunctionSymbols.find(functionName);
                if(function!=directFunctionSymbols.end()) {
                    NativeExpr result{NativeExpr::Kind::Value,functionPointer(function->second),{}, {},NativeType::Function};
                    if(const auto signature=functionSignatures.find(functionName);signature!=functionSignatures.end()) {
                        result.functionSignature=signature->second;
                        result.hasFunctionSignature=true;
                    }
                    return result;
                }
            }
            if(!expr.name.empty()&&expr.name.size()>=4) {
                std::string nearest;
                int distance=3;
                const auto consider=[&](const std::string& candidate) {
                    if(candidate==expr.name||candidate.size()<4)return;
                    const int candidateDistance=editDistanceAtMostTwo(expr.name,candidate);
                    if(candidateDistance<distance){distance=candidateDistance;nearest=candidate;}
                };
                for(const auto& [candidate,value]:current->locals){(void)value;consider(candidate);}
                for(const std::string& candidate:current->dynamicLocals)consider(candidate);
                for(const std::string& candidate:globalNames)consider(candidate);
                if(distance>0&&distance<=2) {
                    const std::string warningKey=sourcePath.string()+"\n"+
                        std::to_string(expr.sourceLine)+"\n"+expr.name;
                    if(emittedNameWarnings.insert(warningKey).second)
                        std::cerr<<"PRCYTERAS uyari: "<<sourcePath.string()<<":"<<expr.sourceLine
                            <<": '"<<expr.name<<"' tanimsiz degiskeni '"<<nearest
                            <<"' adina benziyor; dinamik arama yine de kullanilacak.\n";
                }
            }
            NativeExpr value{NativeExpr::Kind::Value, call("pts_env_get", "i8* " + current->env + ", " + cstrArg(expr.name)), {}, {}};value.staticClass=expr.staticClass;if(const auto listType=current->listElementTypes.find(expr.name);listType!=current->listElementTypes.end())value.collectionElementType=listType->second;return value;
        }
        if(expr.kind==NativeExpr::Kind::Qualified) {
            const auto function=directFunctionSymbols.find(expr.name);
            if(function!=directFunctionSymbols.end()) {
                NativeExpr result{NativeExpr::Kind::Value,functionPointer(function->second),{}, {},NativeType::Function};
                if(const auto signature=functionSignatures.find(expr.name);signature!=functionSignatures.end()) {
                    result.functionSignature=signature->second;
                    result.hasFunctionSignature=true;
                }
                return result;
            }
        }
        if (expr.kind == NativeExpr::Kind::Member) {
            if (expr.fieldIndex == -2 || expr.fieldIndex == -3) {
                const std::string type = llvmType(expr.type, expr.bits);
                const std::string value = current->temp();
                current->line(value + " = load " + type + ", " + type + "* " + expr.owner);
                return NativeExpr{NativeExpr::Kind::Value, value, {}, {}, expr.type, expr.bits, expr.isUnsigned};
            }
            if (expr.fieldIndex >= 0 && expr.type == NativeType::Int) {
                const std::string value = scalarCall("i64", expr.isUnsigned ? "pts_get_member_u64" : "pts_get_member_i64",
                    "i8* " + expr.owner + ", i64 " + std::to_string(expr.fieldIndex));
                if (expr.bits == 64) return NativeExpr{NativeExpr::Kind::Value, value, {}, {}, NativeType::Int, 64, expr.isUnsigned};
                const std::string narrowed = current->temp();
                current->line(narrowed + " = trunc i64 " + value + " to " + llvmType(NativeType::Int, expr.bits));
                return NativeExpr{NativeExpr::Kind::Value, narrowed, {}, {}, NativeType::Int, expr.bits, expr.isUnsigned};
            }
            if (expr.fieldIndex >= 0 && expr.type == NativeType::Float)
                return NativeExpr{NativeExpr::Kind::Value, scalarCall("double", "pts_get_member_f64", "i8* " + expr.owner + ", i64 " + std::to_string(expr.fieldIndex)), {}, {}, NativeType::Float};
            if (expr.fieldIndex >= 0 && expr.type == NativeType::Bool)
                return NativeExpr{NativeExpr::Kind::Value, scalarCall("i1", "pts_get_member_bool", "i8* " + expr.owner + ", i64 " + std::to_string(expr.fieldIndex)), {}, {}, NativeType::Bool};
            const std::string getter = expr.fieldIndex >= 0 ? "pts_get_member_index" : "pts_get_member";
            const std::string arguments = expr.fieldIndex >= 0
                ? "i8* " + expr.owner + ", i64 " + std::to_string(expr.fieldIndex)
                : "i8* " + expr.owner + ", " + cstrArg(expr.name);
            return NativeExpr{NativeExpr::Kind::Value, call(getter, arguments), {}, {}};
        }
        if (expr.kind == NativeExpr::Kind::Index)
            return NativeExpr{NativeExpr::Kind::Value, call("pts_index_get", "i8* " + expr.owner + ", i8* " + expr.name), {}, {}};
        return expr;
    }
    std::string valueOf(NativeExpr expr, bool preserveReleaseListProof = false) {
        expr = materialize(std::move(expr),preserveReleaseListProof);
        if (expr.kind != NativeExpr::Kind::Value) throw CompileError(lineMessage(token().line, "Bu ad bir deger olarak kullanilamiyor."));
        if (expr.type == NativeType::Int) {
            std::string value = expr.value;
            if (expr.bits < 64) {
                value = current->temp();
                current->line(value + " = " + std::string(expr.isUnsigned ? "zext " : "sext ") + llvmType(NativeType::Int, expr.bits) + " " + expr.value + " to i64");
            }
            return call(expr.isUnsigned ? "pts_uint" : "pts_int", "i64 " + value);
        }
        if (expr.type == NativeType::Float) return call("pts_float", "double " + expr.value);
        if (expr.type == NativeType::Bool) return call("pts_bool", "i1 " + expr.value);
        return expr.value;
    }
    std::string convertValue(NativeExpr expr, NativeType target, int targetBits = 64, bool targetUnsigned = false) {
        expr = materialize(std::move(expr));
        if (expr.kind != NativeExpr::Kind::Value) throw CompileError(lineMessage(token().line, "Tur donusumu icin bir deger bekleniyordu."));
        if (expr.type == NativeType::Dynamic) {
            const std::string boxed = expr.value;
            if (target == NativeType::Int) {
                const std::string value = scalarCall("i64", targetUnsigned ? "pts_as_uint" : "pts_as_int", "i8* " + boxed);
                NativeExpr converted{NativeExpr::Kind::Value, value, {}, {}, NativeType::Int, 64, targetUnsigned};
                return convertValue(converted, NativeType::Int, targetBits, targetUnsigned);
            }
            if (target == NativeType::Float) return scalarCall("double", "pts_as_float", "i8* " + boxed);
            if (target == NativeType::Bool) return scalarCall("i1", "pts_as_bool", "i8* " + boxed);
        }
        if (expr.type == target) {
            if (target != NativeType::Int || (expr.bits == targetBits && expr.isUnsigned == targetUnsigned)) return expr.value;
            const std::string sourceType = llvmType(NativeType::Int, expr.bits);
            const std::string destinationType = llvmType(NativeType::Int, targetBits);
            const std::string result = current->temp();
            if (expr.bits < targetBits)
                current->line(result + " = " + std::string(expr.isUnsigned ? "zext " : "sext ") + sourceType + " " + expr.value + " to " + destinationType);
            else if (expr.bits > targetBits)
                current->line(result + " = trunc " + sourceType + " " + expr.value + " to " + destinationType);
            else return expr.value;
            return result;
        }
        const std::string result = current->temp();
        if (target == NativeType::Float && expr.type == NativeType::Int)
            current->line(result + " = " + std::string(expr.isUnsigned ? "uitofp " : "sitofp ") + llvmType(NativeType::Int, expr.bits) + " " + expr.value + " to double");
        else if (target == NativeType::Float && expr.type == NativeType::Bool)
            current->line(result + " = uitofp i1 " + expr.value + " to double");
        else if (target == NativeType::Int && expr.type == NativeType::Bool)
            current->line(result + " = zext i1 " + expr.value + " to " + llvmType(NativeType::Int, targetBits));
        else if (target == NativeType::Int && expr.type == NativeType::Float)
            current->line(result + " = " + std::string(targetUnsigned ? "fptoui " : "fptosi ") + "double " + expr.value + " to " + llvmType(NativeType::Int, targetBits));
        else if (target == NativeType::Bool && expr.type == NativeType::Int)
            current->line(result + " = icmp ne " + llvmType(NativeType::Int, expr.bits) + " " + expr.value + ", 0");
        else if (target == NativeType::Bool && expr.type == NativeType::Float)
            current->line(result + " = fcmp une double " + expr.value + ", 0.0");
        else return valueOf(expr);
        return result;
    }
    std::string truthValue(NativeExpr expr) {
        expr = materialize(std::move(expr));
        if (expr.kind != NativeExpr::Kind::Value) throw CompileError(lineMessage(token().line, "Kosul icin bir deger bekleniyordu."));
        if (expr.type == NativeType::Bool) return expr.value;
        if (expr.type == NativeType::Int) {
            const std::string result = current->temp();
            current->line(result + " = icmp ne " + llvmType(NativeType::Int, expr.bits) + " " + expr.value + ", 0");
            return result;
        }
        if (expr.type == NativeType::Float) {
            const std::string result = current->temp();
            current->line(result + " = fcmp une double " + expr.value + ", 0.0");
            return result;
        }
        return scalarCall("i1", "pts_truthy", "i8* " + expr.value);
    }
    NativeExpr binaryValue(const std::string& op, NativeExpr left, NativeExpr right) {
        left = materialize(std::move(left));
        right = materialize(std::move(right));
        const bool leftInteger = left.type == NativeType::Int;
        const bool rightInteger = right.type == NativeType::Int;
        const bool leftNumeric = leftInteger || left.type == NativeType::Float;
        const bool rightNumeric = rightInteger || right.type == NativeType::Float;
        if (left.kind == NativeExpr::Kind::Value && right.kind == NativeExpr::Kind::Value && leftNumeric && rightNumeric) {
            const bool floating = left.type == NativeType::Float || right.type == NativeType::Float;
            if (floating) {
                const std::string a = convertValue(left, NativeType::Float), b = convertValue(right, NativeType::Float), result = current->temp();
                if (op == "+" || op == "-" || op == "*" || op == "/") {
                    const char* instruction = op == "+" ? "fadd" : op == "-" ? "fsub" : op == "*" ? "fmul" : "fdiv";
                    const bool allowContraction = releaseOverflowUndefined && op != "/";
                    current->line(result + " = " + instruction +
                        (releaseOptimizations ? " fast" : allowContraction ? " contract" : "") +
                        " double " + a + ", " + b);
                    return NativeExpr{NativeExpr::Kind::Value, result, {}, {}, NativeType::Float};
                }
                if (op == "==" || op == "!=" || op == "<" || op == "<=" || op == ">" || op == ">=") {
                    const char* predicate = op == "==" ? "oeq" : op == "!=" ? "une" : op == "<" ? "olt" : op == "<=" ? "ole" : op == ">" ? "ogt" : "oge";
                    current->line(result + " = fcmp " + std::string(releaseOptimizations ? "fast " : "") +
                        predicate + " double " + a + ", " + b);
                    return NativeExpr{NativeExpr::Kind::Value, result, {}, {}, NativeType::Bool};
                }
            } else if (leftInteger && rightInteger) {
                const int bits = std::max(left.bits, right.bits);
                const bool isUnsigned = left.isUnsigned == right.isUnsigned ? left.isUnsigned :
                    (left.isUnsigned ? left.bits >= right.bits : right.bits >= left.bits);
                const std::string type = llvmType(NativeType::Int, bits);
                const std::string a = convertValue(left, NativeType::Int, bits, isUnsigned);
                const std::string b = convertValue(right, NativeType::Int, bits, isUnsigned);
                const std::string result = current->temp();
                if (op == "+" || op == "-" || op == "*" || op == "&" || op == "|" || op == "^") {
                    std::string instruction = op == "+" ? "add" : op == "-" ? "sub" : op == "*" ? "mul" : op == "&" ? "and" : op == "|" ? "or" : "xor";
                    if (releaseOverflowUndefined && !isUnsigned && (op == "+" || op == "-" || op == "*")) instruction += " nsw";
                    current->line(result + " = " + instruction + " " + type + " " + a + ", " + b);
                    return NativeExpr{NativeExpr::Kind::Value, result, {}, {}, NativeType::Int, bits, isUnsigned};
                }
                if (op == "<<" || op == ">>") {
                    const std::string shiftCount = current->temp();
                    current->line(shiftCount + " = urem " + type + " " + b + ", " + std::to_string(bits));
                    const char* instruction = op == "<<" ? "shl" : isUnsigned ? "lshr" : "ashr";
                    current->line(result + " = " + instruction + " " + type + " " + a + ", " + shiftCount);
                    return NativeExpr{NativeExpr::Kind::Value, result, {}, {}, NativeType::Int, bits, isUnsigned};
                }
                if (op == "/" || op == "%") {
                    const auto constantDivisor = integerConstant(right);
                    if (constantDivisor && *constantDivisor != 0 && (isUnsigned || *constantDivisor != -1)) {
                        const std::string divisor = convertValue(right, NativeType::Int, bits, isUnsigned);
                        current->line(result + " = " + std::string(op == "/" ? (isUnsigned ? "udiv" : "sdiv") : (isUnsigned ? "urem" : "srem")) +
                            " " + type + " " + a + ", " + divisor);
                        return NativeExpr{NativeExpr::Kind::Value, result, {}, {}, NativeType::Int, bits, isUnsigned};
                    }
                    const std::string wideA = convertValue(NativeExpr{NativeExpr::Kind::Value, a, {}, {}, NativeType::Int, bits, isUnsigned}, NativeType::Int, 64, isUnsigned);
                    const std::string wideB = convertValue(NativeExpr{NativeExpr::Kind::Value, b, {}, {}, NativeType::Int, bits, isUnsigned}, NativeType::Int, 64, isUnsigned);
                    const std::string wideResult = scalarCall("i64", isUnsigned ? (op == "/" ? "pts_uint_div" : "pts_uint_mod") : (op == "/" ? "pts_int_div" : "pts_int_mod"), "i64 " + wideA + ", i64 " + wideB);
                    NativeExpr divided{NativeExpr::Kind::Value, wideResult, {}, {}, NativeType::Int, 64, isUnsigned};
                    const std::string narrowed = convertValue(divided, NativeType::Int, bits, isUnsigned);
                    return NativeExpr{NativeExpr::Kind::Value, narrowed, {}, {}, NativeType::Int, bits, isUnsigned};
                }
                if (op == "==" || op == "!=" || op == "<" || op == "<=" || op == ">" || op == ">=") {
                    const char* predicate = op == "==" ? "eq" : op == "!=" ? "ne" : op == "<" ? (isUnsigned ? "ult" : "slt") : op == "<=" ? (isUnsigned ? "ule" : "sle") : op == ">" ? (isUnsigned ? "ugt" : "sgt") : (isUnsigned ? "uge" : "sge");
                    current->line(result + " = icmp " + predicate + " " + type + " " + a + ", " + b);
                    return NativeExpr{NativeExpr::Kind::Value, result, {}, {}, NativeType::Bool};
                }
            }
        }
        if (left.kind == NativeExpr::Kind::Value && right.kind == NativeExpr::Kind::Value && left.type!=NativeType::Dynamic && right.type!=NativeType::Dynamic && (op == "and" || op == "or")) {
            const std::string a=truthValue(left),b=truthValue(right),result = current->temp();
            current->line(result + " = " + (op == "and" ? "and" : "or") + " i1 " + a + ", " + b);
            return NativeExpr{NativeExpr::Kind::Value, result, {}, {}, NativeType::Bool};
        }
        if (left.kind == NativeExpr::Kind::Value && right.kind == NativeExpr::Kind::Value && left.type == NativeType::Bool && right.type == NativeType::Bool && (op == "==" || op == "!=")) {
            const std::string result = current->temp();
            current->line(result + " = icmp " + std::string(op == "==" ? "eq" : "ne") + " i1 " + left.value + ", " + right.value);
            return NativeExpr{NativeExpr::Kind::Value, result, {}, {}, NativeType::Bool};
        }
        const std::string a = valueOf(left), b = valueOf(right);
        return NativeExpr{NativeExpr::Kind::Value, call("pts_binary", cstrArg(op) + ", i8* " + a + ", i8* " + b), {}, {}};
    }
    void validateFunctionArguments(const std::vector<NativeExpr>& expressions,
        const NativeFunctionSignature& expected,int line,const std::string& functionName) {
        if(expressions.size()!=expected.parameterTypes.size())
            throw CompileError(lineMessage(line,"Function/callback arguman sayisi uyusmuyor: "+functionName+" icin "+
                std::to_string(expected.parameterTypes.size())+" bekleniyor, "+std::to_string(expressions.size())+" verildi."));
        for(std::size_t i=0;i<expressions.size();++i) {
            const NativeType expectedType=expected.parameterTypes[i];
            NativeExpr actual=materialize(expressions[i]);
            if(expectedType==NativeType::Function) {
                if(actual.type!=NativeType::Function)
                    throw CompileError(lineMessage(line,"Function parametresine yalnizca duz fonksiyon adresi veya Function yereli verilebilir."));
                const std::string nested=i<expected.callbackParameterSignatures.size()?expected.callbackParameterSignatures[i]:std::string{};
                if(!nested.empty()&&(!actual.hasFunctionSignature||functionSignatureKey(actual.functionSignature)!=nested))
                    throw CompileError(lineMessage(line,"Function callback argumaninin imzasi uyusmuyor."));
                continue;
            }
            if(expectedType==NativeType::Dynamic)continue;
            const int expectedBits=i<expected.parameterBits.size()?expected.parameterBits[i]:64;
            const bool expectedUnsigned=i<expected.parameterUnsigned.size()&&expected.parameterUnsigned[i];
            if(actual.type!=expectedType||(expectedType==NativeType::Int&&
                (actual.bits!=expectedBits||actual.isUnsigned!=expectedUnsigned)))
                throw CompileError(lineMessage(line,"Function/callback argumani tur imzasi uyusmuyor: "+functionName+
                    " parametre "+std::to_string(i+1)+"."));
        }
    }
    void emitFixedArrayBoundsCheck(const std::string& index,std::size_t length,int line) {
        if(current==&initFunction)
            throw CompileError(lineMessage(line,"Sabit diziler yalnizca fonksiyon icinde kullanilabilir."));
        const std::string inBounds=current->temp();
        const std::string valid=current->newLabel("array_index_valid_");
        const std::string invalid=current->newLabel("array_index_invalid_");
        current->line(inBounds+" = icmp ult i64 "+index+", "+std::to_string(length));
        current->line("br i1 "+inBounds+", label %"+valid+", label %"+invalid);
        current->terminated=true;
        current->start(invalid);
        current->line("call void @pts_array_bounds_fail(i64 "+index+", i64 "+std::to_string(length)+")");
        current->line("unreachable");
        current->terminated=true;
        current->start(valid);
    }
    std::string arguments(const std::vector<NativeExpr>& expressions) {
        if (expressions.empty()) return "i8** null";
        std::string array = current->temp();
        //ben yaptım codex: keep per-call-site argument storage in the entry block; loop-local alloca grows the stack on every iteration.
        current->allocas << "  " << array << " = alloca [" << expressions.size() << " x i8*]\n";
        for (size_t i = 0; i < expressions.size(); ++i) {
            NativeExpr copy = expressions[i];
            std::string value = valueOf(copy);
            std::string slot = current->temp();
            current->line(slot + " = getelementptr inbounds [" + std::to_string(expressions.size()) + " x i8*], [" +
                         std::to_string(expressions.size()) + " x i8*]* " + array + ", i64 0, i64 " + std::to_string(i));
            current->line("store i8* " + value + ", i8** " + slot);
        }
        std::string first = current->temp();
        current->line(first + " = getelementptr inbounds [" + std::to_string(expressions.size()) + " x i8*], [" +
                      std::to_string(expressions.size()) + " x i8*]* " + array + ", i64 0, i64 0");
        return "i8** " + first;
    }
    NativeExpr callNamed(const std::string& name, const std::vector<NativeExpr>& args) {
        const auto structure=structDefinitions.find(name);
        if(structure!=structDefinitions.end())return NativeExpr{NativeExpr::Kind::StructType,{},name,{}};
        if (classNames.contains(name)) { NativeExpr instance{NativeExpr::Kind::Value,
            call("pts_make", cstrArg(name) + ", " + arguments(args) + ", i32 " + std::to_string(args.size())), {}, {}};instance.staticClass=name;return instance; }
        std::string functionName = name;
        auto alias = aliases.find(functionName);
        if (alias != aliases.end()) functionName = alias->second;
        if (!modulePrefix.empty() && functionName.find('.') == std::string::npos)
            functionName = modulePrefix + "." + functionName;
        if(const auto signature=functionSignatures.find(functionName);signature!=functionSignatures.end()&&
            std::find(signature->second.parameterTypes.begin(),signature->second.parameterTypes.end(),NativeType::Function)!=signature->second.parameterTypes.end())
            validateFunctionArguments(args,signature->second,token().line,functionName);
        const auto nativeFunction = directNativeFunctions.find(functionName);
        if (nativeFunction != directNativeFunctions.end() && args.size() == nativeFunction->second.params.size()) {
            const auto& signature = nativeFunction->second;
            std::string callArguments = signature.needsParentEnvironment ? "i8* " + current->env : std::string{};
            for (size_t i = 0; i < args.size(); ++i) {
                const auto& parameter = signature.params[i];
                const std::string value = convertValue(args[i], parameter.type, parameter.bits, parameter.isUnsigned);
                if (!callArguments.empty()) callArguments += ", ";
                callArguments += llvmType(parameter.type, parameter.bits) + " " + value;
            }
            const std::string result = current->temp();
            current->line(result + " = call " + std::string(releaseOptimizations ? "fastcc " : "") +
                llvmType(signature.resultType, signature.resultBits) + " @" +
                signature.symbol + "(" + callArguments + ")");
            emitPendingExceptionCheck();
            return NativeExpr{NativeExpr::Kind::Value, result, {}, {}, signature.resultType,
                signature.resultBits, signature.resultUnsigned};
        }
        if (functionName == "random.int_range" && args.size() == 2 &&
            args[0].type == NativeType::Int && args[1].type == NativeType::Int) {
            const std::string packed = arguments(args);
            const std::string boxedResult = call("pts_random_call", cstrArg("int_range") + ", " + packed + ", i32 2");
            const std::string result = current->temp();
            current->line(result + " = call i64 @pts_as_int(i8* " + boxedResult + ")");
            return NativeExpr{NativeExpr::Kind::Value, result, {}, {}, NativeType::Int, 64, false};
        }
        const std::size_t mathDot = functionName.find('.');
        const bool isMathCall = mathDot != std::string::npos &&
            (functionName.substr(0, mathDot) == "Math" || functionName.substr(0, mathDot) == "Matematik");
        std::vector<NativeExpr> evaluatedMathArgs;
        if (isMathCall) {
            evaluatedMathArgs.reserve(args.size());
            for (const auto& argument : args) {
                const bool staticallyStoredLocal = argument.kind == NativeExpr::Kind::Variable && current->locals.contains(argument.name);
                const bool staticallyTypedMember = argument.kind == NativeExpr::Kind::Member && argument.type != NativeType::Dynamic;
                evaluatedMathArgs.push_back(staticallyStoredLocal || staticallyTypedMember ? materialize(argument) : argument);
            }
        }
        const std::vector<NativeExpr>& mathArgs = isMathCall ? evaluatedMathArgs : args;
        if (isMathCall) {
            const std::string operation = functionName.substr(mathDot + 1);
            const auto isStaticNumber = [](const NativeExpr& value) {
                return value.kind == NativeExpr::Kind::Value &&
                    (value.type == NativeType::Int || value.type == NativeType::Float);
            };
            const auto asDouble = [&](const NativeExpr& value) {
                return convertValue(value, NativeType::Float);
            };
            const auto callFloatIntrinsic = [&](const std::string& intrinsic, const NativeExpr& argument) {
                const std::string result = current->temp();
                current->line(result + " = call double @llvm." + intrinsic + ".f64(double " + asDouble(argument) + ")");
                return NativeExpr{NativeExpr::Kind::Value, result, {}, {}, NativeType::Float};
            };
            const auto callFloatFunction = [&](const std::string& function, const NativeExpr& argument) {
                const std::string result = current->temp();
                current->line(result + " = call double @" + function + "(double " + asDouble(argument) + ")");
                return NativeExpr{NativeExpr::Kind::Value, result, {}, {}, NativeType::Float};
            };
            if (mathArgs.empty()) {
                if (operation == "pi" || operation == "PI")
                    return NativeExpr{NativeExpr::Kind::Value, "3.141592653589793238462643383279502884", {}, {}, NativeType::Float};
                if (operation == "e" || operation == "E")
                    return NativeExpr{NativeExpr::Kind::Value, "2.718281828459045235360287471352662498", {}, {}, NativeType::Float};
                if (operation == "tau" || operation == "TAU")
                    return NativeExpr{NativeExpr::Kind::Value, "6.283185307179586476925286766559005768", {}, {}, NativeType::Float};
            }
            if (mathArgs.size() == 1 && isStaticNumber(mathArgs[0])) {
                if (operation == "sqrt" || operation == "karekok") return callFloatIntrinsic("sqrt", mathArgs[0]);
                if (operation == "sin") return callFloatIntrinsic("sin", mathArgs[0]);
                if (operation == "cos") return callFloatIntrinsic("cos", mathArgs[0]);
                if (operation == "tan") return callFloatFunction("tan", mathArgs[0]);
                if (operation == "asin") return callFloatFunction("asin", mathArgs[0]);
                if (operation == "acos") return callFloatFunction("acos", mathArgs[0]);
                if (operation == "atan") return callFloatFunction("atan", mathArgs[0]);
                if (operation == "exp") return callFloatIntrinsic("exp", mathArgs[0]);
                if (operation == "log" || operation == "ln") return callFloatIntrinsic("log", mathArgs[0]);
                if (operation == "log10") return callFloatIntrinsic("log10", mathArgs[0]);
                if (operation == "floor" || operation == "taban") return callFloatIntrinsic("floor", mathArgs[0]);
                if (operation == "ceil" || operation == "tavan") return callFloatIntrinsic("ceil", mathArgs[0]);
                if (operation == "round" || operation == "yuvarla") return callFloatIntrinsic("round", mathArgs[0]);
                if (operation == "abs" || operation == "mutlak") {
                    if (mathArgs[0].type == NativeType::Float) return callFloatIntrinsic("fabs", mathArgs[0]);
                    if (mathArgs[0].isUnsigned) {
                        const std::string result = convertValue(mathArgs[0], NativeType::Int, 64, true);
                        return NativeExpr{NativeExpr::Kind::Value, result, {}, {}, NativeType::Int, 64, true};
                    }
                    const std::string value = convertValue(mathArgs[0], NativeType::Int, 64, false);
                    const std::string negative = current->temp();
                    const std::string negated = current->temp();
                    const std::string isMinimum = current->temp();
                    const std::string saturated = current->temp();
                    const std::string result = current->temp();
                    current->line(negative + " = icmp slt i64 " + value + ", 0");
                    current->line(negated + " = sub i64 0, " + value);
                    current->line(isMinimum + " = icmp eq i64 " + value + ", -9223372036854775808");
                    current->line(saturated + " = select i1 " + isMinimum + ", i64 9223372036854775807, i64 " + negated);
                    current->line(result + " = select i1 " + negative + ", i64 " + saturated + ", i64 " + value);
                    return NativeExpr{NativeExpr::Kind::Value, result, {}, {}, NativeType::Int, 64, false};
                }
                if (operation == "radians" || operation == "radyan" || operation == "degrees" || operation == "derece") {
                    const bool toRadians = operation == "radians" || operation == "radyan";
                    const std::string factor = toRadians ? "0.017453292519943295769236907684886" : "57.295779513082320876798154814105";
                    const std::string result = current->temp();
                    current->line(result + " = fmul double " + asDouble(mathArgs[0]) + ", " + factor);
                    return NativeExpr{NativeExpr::Kind::Value, result, {}, {}, NativeType::Float};
                }
            }
            if (mathArgs.size() == 2 && isStaticNumber(mathArgs[0]) && isStaticNumber(mathArgs[1])) {
                const std::string a = asDouble(mathArgs[0]);
                const std::string b = asDouble(mathArgs[1]);
                if (operation == "pow" || operation == "kuvvet") {
                    const std::string result = current->temp();
                    current->line(result + " = call double @llvm.pow.f64(double " + a + ", double " + b + ")");
                    return NativeExpr{NativeExpr::Kind::Value, result, {}, {}, NativeType::Float};
                }
                if (operation == "min" || operation == "minimum" || operation == "max" || operation == "maksimum") {
                    const bool isMinimum = operation == "min" || operation == "minimum";
                    const std::string compare = current->temp();
                    const std::string result = current->temp();
                    current->line(compare + " = fcmp olt double " + (isMinimum ? b : a) + ", " + (isMinimum ? a : b));
                    current->line(result + " = select i1 " + compare + ", double " + b + ", double " + a);
                    return NativeExpr{NativeExpr::Kind::Value, result, {}, {}, NativeType::Float};
                }
                if (operation == "atan2") {
                    const std::string result = current->temp();
                    current->line(result + " = call double @atan2(double " + a + ", double " + b + ")");
                    return NativeExpr{NativeExpr::Kind::Value, result, {}, {}, NativeType::Float};
                }
            }
            if (mathArgs.size() == 3 && isStaticNumber(mathArgs[0]) && isStaticNumber(mathArgs[1]) && isStaticNumber(mathArgs[2])) {
                const std::string value = asDouble(mathArgs[0]);
                const std::string lower = asDouble(mathArgs[1]);
                const std::string upper = asDouble(mathArgs[2]);
                if (operation == "lerp" || operation == "dogrusal_aradeger") {
                    const std::string factor = asDouble(mathArgs[2]);
                    const std::string endpoint = asDouble(mathArgs[1]);
                    const std::string difference = current->temp();
                    const std::string scaled = current->temp();
                    const std::string result = current->temp();
                    current->line(difference + " = fsub double " + endpoint + ", " + value);
                    current->line(scaled + " = fmul double " + difference + ", " + factor);
                    current->line(result + " = fadd double " + value + ", " + scaled);
                    return NativeExpr{NativeExpr::Kind::Value, result, {}, {}, NativeType::Float};
                }
                if (operation == "clamp" || operation == "sinirla") {
                    const std::string below = current->temp();
                    const std::string lowClamped = current->temp();
                    const std::string above = current->temp();
                    const std::string result = current->temp();
                    current->line(below + " = fcmp olt double " + value + ", " + lower);
                    current->line(lowClamped + " = select i1 " + below + ", double " + lower + ", double " + value);
                    current->line(above + " = fcmp olt double " + upper + ", " + lowClamped);
                    current->line(result + " = select i1 " + above + ", double " + upper + ", double " + lowClamped);
                    return NativeExpr{NativeExpr::Kind::Value, result, {}, {}, NativeType::Float};
                }
            }
        }
        const std::string packed = arguments(args);
        const std::string count = "i32 " + std::to_string(args.size());
        if (name == "Color.count" || name == "Color.palette_count" || name == "Color.generated_count") {
            const std::string result = scalarCall("i64", name == "Color.generated_count" ? "pts_color_generated_count" : "pts_color_count", "");
            return NativeExpr{NativeExpr::Kind::Value, result, {}, {}, NativeType::Int, 64, false};
        }
        if (name.rfind("Color.", 0) == 0 && name.find('.', 6) == std::string::npos &&
            (name == "Color.rgb" || name == "Color.hex" || name == "Color.index4" || name == "Color.rgb565" ||
             name == "Color.rgba64" || name == "Color.rgb_depth" || name == "Color.at" || name == "Color.palette" ||
             name == "Color.generate" || name == "Color.spectrum" || name == "Color.named" || name == "Color.name"))
            return NativeExpr{NativeExpr::Kind::Value, call("pts_color_call", cstrArg(name.substr(6)) + ", " + packed + ", " + count), {}, {}};
        if (name.rfind("Engine.", 0) == 0) return NativeExpr{NativeExpr::Kind::Value,
            call("pts_engine_call", cstrArg(name.substr(7)) + ", " + packed + ", " + count), {}, {}};
        if (name.rfind("Engine3D.", 0) == 0) return NativeExpr{NativeExpr::Kind::Value,
            call("pts_engine3d_call", cstrArg(name.substr(9)) + ", " + packed + ", " + count), {}, {}};
        if (name.rfind("Physics3D.", 0) == 0) return NativeExpr{NativeExpr::Kind::Value,
            call("pts_engine3d_call", cstrArg("physics_" + name.substr(10)) + ", " + packed + ", " + count), {}, {}};
        if (name.rfind("UI.", 0) == 0) return NativeExpr{NativeExpr::Kind::Value,
            call("pts_ui_call", cstrArg(name.substr(3)) + ", " + packed + ", " + count), {}, {}};
        if (name.rfind("File.", 0) == 0 || name.rfind("Dosya.", 0) == 0)
            return NativeExpr{NativeExpr::Kind::Value, call("pts_file_call", cstrArg(name.substr(name.find('.') + 1)) + ", " + packed + ", " + count), {}, {}};
        if (name.rfind("Console.", 0) == 0 || name.rfind("Konsol.", 0) == 0)
            return NativeExpr{NativeExpr::Kind::Value, call("pts_console_call", cstrArg(name.substr(name.find('.') + 1)) + ", " + packed + ", " + count), {}, {}};
        if (name.rfind("Math.", 0) == 0 || name.rfind("Matematik.", 0) == 0)
            return NativeExpr{NativeExpr::Kind::Value, call("pts_math_call", cstrArg(name.substr(name.find('.') + 1)) + ", " + packed + ", " + count), {}, {}};
        if (name.rfind("System.", 0) == 0 || name.rfind("Sistem.", 0) == 0)
            return NativeExpr{NativeExpr::Kind::Value, call("pts_system_call", cstrArg(name.substr(name.find('.') + 1)) + ", " + packed + ", " + count), {}, {}};
        if (name.rfind("String.", 0) == 0 || name.rfind("Metin.", 0) == 0)
            return NativeExpr{NativeExpr::Kind::Value, call("pts_string_call", cstrArg(name.substr(name.find('.') + 1)) + ", " + packed + ", " + count), {}, {}};
        // ben yaptım opencode - 2026-11-14 - stdlib cagri yonlendirmesi
        {
            const std::size_t dot = name.find('.');
            if (dot != std::string::npos && isStdlibNamespace(name.substr(0, dot))) {
                usedStdlibModules.insert(name.substr(0, dot));
                return NativeExpr{NativeExpr::Kind::Value,
                    call("pts_stdlib_call", cstrArg(name.substr(0, dot)) + ", " + cstrArg(name.substr(dot + 1)) + ", " + packed + ", " + count), {}, {}};
            }
        }
        if (name.rfind("Arena.", 0) == 0)
            return NativeExpr{NativeExpr::Kind::Value, call("pts_arena_call", cstrArg(name.substr(6)) + ", " + packed + ", " + count), {}, {}};
        if (name.rfind("Color.", 0) == 0) return NativeExpr{NativeExpr::Kind::Value, stringValue(name.substr(6)), {}, {}};
        if (name.rfind("random.", 0) == 0) return NativeExpr{NativeExpr::Kind::Value,
            call("pts_random_call", cstrArg(name.substr(7)) + ", " + packed + ", " + count), {}, {}};
        if (name == "List" || name == "FlowList") return NativeExpr{NativeExpr::Kind::Value,
            call("pts_list_new", std::string("i1 ") + (name == "FlowList" ? "true" : "false")), {}, {}};
        if (name == "string") return NativeExpr{NativeExpr::Kind::Value,
            call("pts_to_string", "i8* " + (args.empty() ? std::string("null") : valueOf(args[0]))), {}, {}};
        if (name == "print" || name == "yaz" || name == "write") {
            callVoid("pts_print", packed + ", " + count);
            return NativeExpr{NativeExpr::Kind::Value, "null", {}, {}};
        }
        const auto directFunction = directFunctionSymbols.find(functionName);
        if (directFunction != directFunctionSymbols.end()) {
            const auto needsEnv = functionNeedsEnvironment.find(functionName);
            if(needsEnv==functionNeedsEnvironment.end()||needsEnv->second) {
                current->releaseInt64StorageProofLocals.clear();
                current->releaseZeroStartIntLocals.clear();
            }
            const std::string parent = needsEnv != functionNeedsEnvironment.end() && !needsEnv->second ? "null" : current->env;
            return NativeExpr{NativeExpr::Kind::Value,
                call(directFunction->second, "i8* " + parent + ", " + packed + ", " + count), {}, {}};
        }
        current->releaseInt64StorageProofLocals.clear();
        current->releaseZeroStartIntLocals.clear();
        const std::string dispatcher = functionName.find('.') == std::string::npos ? "pts_call_global" : "pts_call_namespace";
        dynamicFunctionCalls.insert(functionName);
        return NativeExpr{NativeExpr::Kind::Value,
            call(dispatcher, cstrArg(functionName) + ", i8* " + current->env + ", " + packed + ", " + count), {}, {}};
    }
    NativeExpr invokeFunctionPointer(const std::string& name,const LocalValue& local,
        const std::vector<NativeExpr>& args,int line) {
        current->releaseInt64StorageProofLocals.clear();
        current->releaseZeroStartIntLocals.clear();
        if(local.hasFunctionSignature)
            validateFunctionArguments(args,local.functionSignature,line,name);
        const std::string pointer=current->temp();
        current->line(pointer+" = load i8*, i8** "+local.slot);
        const std::string callable=current->temp();
        current->line(callable+" = bitcast i8* "+pointer+" to i8* (i8*, i8**, i32)*");
        const std::string packed=arguments(args);
        const std::string result=current->temp();
        current->line(result+" = call i8* "+callable+"(i8* "+current->env+", "+packed+", i32 "+std::to_string(args.size())+")");
        NativeExpr boxed{NativeExpr::Kind::Value,result,{}, {}};
        if(local.hasFunctionSignature&&local.functionSignature.resultType!=NativeType::Dynamic) {
            const auto& signature=local.functionSignature;
            const std::string value=convertValue(boxed,signature.resultType,signature.resultBits,signature.resultUnsigned);
            return NativeExpr{NativeExpr::Kind::Value,value,{}, {},signature.resultType,signature.resultBits,signature.resultUnsigned};
        }
        return boxed;
    }
    NativeExpr invoke(NativeExpr callee, const std::vector<NativeExpr>& args) {
        if(callee.kind==NativeExpr::Kind::StructType) {
            const auto definition=structDefinitions.find(callee.name);
            if(definition==structDefinitions.end())throw CompileError(lineMessage(token().line,"Struct tanimi bulunamadi: "+callee.name));
            if(args.size()>definition->second.size())throw CompileError(lineMessage(token().line,"Struct kurucusuna alan sayisindan fazla deger verildi."));
            auto instance=std::make_shared<NativeStructInstance>();
            instance->typeName=callee.name;
            for(std::size_t i=0;i<definition->second.size();++i) {
                const auto& field=definition->second[i];
                const std::string internalName="__pts_struct_"+std::to_string(current->local)+"_"+field.name;
                const std::string type=llvmType(field.type,field.bits);
                const std::string slot=current->addLocal(internalName,field.type,field.bits,field.isUnsigned,type);
                NativeExpr value;
                if(i<args.size())value=materialize(args[i]);
                else value=NativeExpr{NativeExpr::Kind::Value,field.defaultValue,{}, {},field.type,field.bits,field.isUnsigned};
                const std::string native=convertValue(std::move(value),field.type,field.bits,field.isUnsigned);
                current->line("store "+type+" "+native+", "+type+"* "+slot);
                instance->fields.emplace(field.name,NativeStructFieldSlot{slot,field.type,field.bits,field.isUnsigned});
            }
            NativeExpr result{NativeExpr::Kind::StructValue,{},callee.name,{}};
            result.staticClass=callee.name;
            result.structInstance=std::move(instance);
            return result;
        }
        if (callee.kind == NativeExpr::Kind::ClassType) { NativeExpr instance{NativeExpr::Kind::Value,
            call("pts_make", cstrArg(callee.name) + ", " + arguments(args) + ", i32 " + std::to_string(args.size())), {}, {}};instance.staticClass=callee.name;return instance; }
if (callee.kind == NativeExpr::Kind::ListType) {
            NativeExpr result;
            if(callee.value=="List"&&canonicalWord(callee.collectionElementType)=="int"&&args.empty())
                result=NativeExpr{NativeExpr::Kind::Value,call("pts_list_new_i64","i1 false"),{},{}};
            else result=callNamed(callee.value,args);
            result.collectionElementType=callee.collectionElementType;
    result.nativeInt64StorageCreated=callee.value=="List"&&
        canonicalWord(callee.collectionElementType)=="int"&&args.empty();
            return result;
        }
        if (callee.kind == NativeExpr::Kind::Qualified) return callNamed(callee.name, args);
        if (callee.kind == NativeExpr::Kind::Member) {
            const bool typedListSize=(callee.name=="size"||callee.name=="boyut")&&
                canonicalWord(callee.collectionElementType)=="int"&&args.empty()&&callee.ownerIsListValueSlot;
            if(typedListSize) {
                const std::string size=scalarCall("i64","pts_list_size_i64_slot","i8* "+callee.owner);
                return NativeExpr{NativeExpr::Kind::Value,size,{}, {},NativeType::Int,64,false};
            }
            const bool typedListAdd=(callee.name=="add"||callee.name=="ekle")&&
                valueType(callee.collectionElementType)==NativeType::Int&&args.size()==1;
            if(typedListAdd) {
                NativeExpr element=materialize(args[0]);
                if(element.type==NativeType::Int&&!element.isUnsigned) {
                    const std::string value=convertValue(std::move(element),NativeType::Int,64,false);
                    if(activeReleaseIntListAppend&&callee.ownerIsListValueSlot&&
                        callee.baseName==activeReleaseIntListAppend->listName) {
                        const std::string cursor=current->temp();
                        current->line(cursor+" = load i64*, i64** "+activeReleaseIntListAppend->cursorSlot);
                        if(activeReleaseIntListAppend->guaranteedFastBuffer) {
                            current->line("store i64 "+value+", i64* "+cursor);
                            const std::string next=current->temp();
                            current->line(next+" = getelementptr inbounds i64, i64* "+cursor+", i64 1");
                            current->line("store i64* "+next+", i64** "+activeReleaseIntListAppend->cursorSlot);
                            return NativeExpr{NativeExpr::Kind::Value,"null",{},{ }};
                        }
                        const std::string hasBuffer=current->temp();
                        current->line(hasBuffer+" = icmp ne i64* "+cursor+", null");
                        const std::string fast=current->newLabel("list_append_fast_");
                        const std::string slow=current->newLabel("list_append_slow_");
                        const std::string done=current->newLabel("list_append_done_");
                        current->line("br i1 "+hasBuffer+", label %"+fast+", label %"+slow);
                        current->terminated=true;
                        current->start(fast);
                        current->line("store i64 "+value+", i64* "+cursor);
                        const std::string next=current->temp();
                        current->line(next+" = getelementptr i64, i64* "+cursor+", i64 1");
                        current->line("store i64* "+next+", i64** "+activeReleaseIntListAppend->cursorSlot);
                        current->branch(done);
                        current->start(slow);
                        callVoid("pts_list_add_i64_slot","i8* "+callee.owner+", i64 "+value);
                        current->branch(done);
                        current->start(done);
                        return NativeExpr{NativeExpr::Kind::Value,"null",{},{}};
                    }
                    current->releaseInt64StorageProofLocals.erase(callee.baseName);
                    callVoid(callee.ownerIsListValueSlot?"pts_list_add_i64_slot":"pts_list_add_i64","i8* "+callee.owner+", i64 "+value);
                    return NativeExpr{NativeExpr::Kind::Value,"null",{}, {}};
                }
            }
            if(!callee.baseName.empty()&&canonicalWord(callee.name)!="reserve"&&
               canonicalWord(callee.name)!="kapasite_ayir")
                current->releaseInt64StorageProofLocals.erase(callee.baseName);
            const std::string methodKey=callee.staticClass.empty()?std::string{}:
                callee.staticClass+"."+callee.name;
            const auto directMethod=directMethodSymbols.find(methodKey);
            if(directMethod!=directMethodSymbols.end()&&args.size()==directMethod->second.params.size()) {
                const auto& signature=directMethod->second;
                std::string callArguments="i8* "+callee.owner;
                if(signature.needsParentEnvironment) {
                    const std::string globalEnvironment=current->temp();
                    current->line(globalEnvironment+" = call i8* @pts_global_env()");
                    callArguments+=", i8* "+globalEnvironment;
                }
                for(std::size_t i=0;i<args.size();++i) {
                    const auto& parameter=signature.params[i];
                    callArguments+=", "+llvmType(parameter.type,parameter.bits)+" "+
                        convertValue(args[i],parameter.type,parameter.bits,parameter.isUnsigned);
                }
                const std::string result=current->temp();
                current->line(result+" = call "+std::string(releaseOptimizations?"fastcc ":"")+ 
                    llvmType(signature.resultType,signature.resultBits)+" @"+signature.symbol+"("+callArguments+")");
                emitPendingExceptionCheck();
                return NativeExpr{NativeExpr::Kind::Value,result,{}, {},signature.resultType,
                    signature.resultBits,signature.resultUnsigned};
            }
            return NativeExpr{NativeExpr::Kind::Value,
                call("pts_call_method", "i8* " + callee.owner + ", " + cstrArg(callee.name) + ", " + arguments(args) + ", i32 " + std::to_string(args.size())), {}, {}};
        }
        if (callee.kind == NativeExpr::Kind::Variable) {
            const auto local=current->locals.find(callee.name);
            if(local!=current->locals.end()&&local->second.type==NativeType::Function)
                return invokeFunctionPointer(callee.name,local->second,args,token().line);
            return callNamed(callee.name, args);
        }
        if (callee.kind == NativeExpr::Kind::Namespace) throw CompileError(lineMessage(token().line, "Modul adi fonksiyon gibi cagrilamaz."));
        throw CompileError(lineMessage(token().line, "Bu ifade cagrilabilir degil."));
    }
    int precedence() const {
        if (word("or") || is(Kind::OrOr)) return 1;
        if (word("and") || is(Kind::AndAnd)) return 2;
        if (is(Kind::BitOr)) return 3;
        if (is(Kind::BitXor)) return 4;
        if (is(Kind::BitAnd)) return 5;
        if (is(Kind::Equal)||is(Kind::NotEqual)) return 6;
        if (is(Kind::Less)||is(Kind::LessEqual)||is(Kind::Greater)||is(Kind::GreaterEqual)) return 7;
        if (is(Kind::ShiftLeft)||is(Kind::ShiftRight)) return 8;
        if (is(Kind::Plus)||is(Kind::Minus)) return 9;
        if (is(Kind::Star)||is(Kind::Slash)||is(Kind::Percent)) return 10;
        return 0;
    }
    std::string opText(const Token& op) const {
        switch(op.kind) {
            case Kind::Plus:return "+";case Kind::Minus:return "-";case Kind::Star:return "*";case Kind::Slash:return "/";case Kind::Percent:return "%";
            case Kind::Equal:return "==";case Kind::NotEqual:return "!=";case Kind::Less:return "<";case Kind::LessEqual:return "<=";case Kind::Greater:return ">";case Kind::GreaterEqual:return ">=";
            case Kind::AndAnd:return "and";case Kind::OrOr:return "or";case Kind::BitAnd:return "&";case Kind::BitOr:return "|";case Kind::BitXor:return "^";case Kind::ShiftLeft:return "<<";case Kind::ShiftRight:return ">>";default:return canonicalWord(op.text);
        }
    }
    NativeExpr expression(int minPrec = 1) {
        NativeExpr left = unaryExpr();
        while (precedence() >= minPrec && precedence() > 0) {
            int p = precedence(); Token operation = take();
            NativeExpr right = expression(p + 1);
            left = binaryValue(opText(operation), std::move(left), std::move(right));
        }
        return left;
    }
    NativeExpr unaryExpr() {
        if (match(Kind::Minus)) {
            NativeExpr value = materialize(unaryExpr());
            if (value.type == NativeType::Int) { const std::string result=current->temp();const std::string type=llvmType(NativeType::Int,value.bits);current->line(result+" = sub"+std::string(releaseOverflowUndefined&&!value.isUnsigned?" nsw":"")+" "+type+" 0, "+value.value);return NativeExpr{NativeExpr::Kind::Value,result,{}, {},NativeType::Int,value.bits,value.isUnsigned}; }
            if (value.type == NativeType::Float) { const std::string result=current->temp();current->line(result+" = fneg double "+value.value);return NativeExpr{NativeExpr::Kind::Value,result,{}, {},NativeType::Float}; }
            return NativeExpr{NativeExpr::Kind::Value,call("pts_unary",cstrArg("-")+", i8* "+valueOf(value)),{}, {}};
        }
        if (match(Kind::Tilde)) {
            NativeExpr value = materialize(unaryExpr());
            if (value.type == NativeType::Int) {
                const std::string result = current->temp(), type = llvmType(NativeType::Int, value.bits);
                current->line(result + " = xor " + type + " " + value.value + ", -1");
                return NativeExpr{NativeExpr::Kind::Value, result, {}, {}, NativeType::Int, value.bits, value.isUnsigned};
            }
            return NativeExpr{NativeExpr::Kind::Value, call("pts_unary", cstrArg("~") + ", i8* " + valueOf(value)), {}, {}};
        }
        if (match(Kind::Bang) || matchWord("not")) {
            NativeExpr value = materialize(unaryExpr());
            const std::string condition=value.type==NativeType::Bool?value.value:truthValue(value),result=current->temp();
            current->line(result+" = xor i1 "+condition+", true");return NativeExpr{NativeExpr::Kind::Value,result,{}, {},NativeType::Bool};
        }
        return postfixExpr(primaryExpr());
    }
    NativeExpr stringLiteral(Token literal) {
        std::string text=std::move(literal.text);
        std::string plain;
        std::optional<NativeExpr> result;
        const auto append=[&](NativeExpr part) {
            if(!result)result=std::move(part);
            else result=binaryValue("+",std::move(*result),std::move(part));
        };
        const auto validPath=[](const std::string& path) {
            bool expectStart=true;
            for(unsigned char ch:path) {
                if(ch=='.') {
                    if(expectStart)return false;
                    expectStart=true;
                } else if(expectStart) {
                    if(!(std::isalpha(ch)||ch=='_'||ch>=0x80))return false;
                    expectStart=false;
                } else if(!(std::isalnum(ch)||ch=='_'||ch>=0x80))return false;
            }
            return !expectStart;
        };
        const auto flushPlain=[&]() {
            if(!plain.empty()) {
                append(NativeExpr{NativeExpr::Kind::Value,stringValue(plain),{},{}});
                plain.clear();
            }
        };
        for(std::size_t i=0;i<text.size();) {
            if(text[i]=='{'&&i+1<text.size()&&text[i+1]=='{') {
                plain.push_back('{');i+=2;continue;
            }
            if(text[i]=='}'&&i+1<text.size()&&text[i+1]=='}') {
                plain.push_back('}');i+=2;continue;
            }
            if(text[i]!='{') { plain.push_back(text[i++]);continue; }
            const std::size_t end=text.find('}',i+1);
            if(end==std::string::npos) {
                if(literal.interpolated)
                    throw CompileError(lineMessage(literal.line,"f-string icinde kapanmamis '{' var."));
                plain.push_back(text[i++]);continue;
            }
            const std::string path=text.substr(i+1,end-i-1);
            if(!validPath(path)) {
                if(literal.interpolated)
                    throw CompileError(lineMessage(literal.line,"f-string yerlestiricisi basit bir degisken/alan yolu olmali."));
                plain.append(text,i,end-i+1);i=end+1;continue;
            }
            flushPlain();
            const std::size_t dot=path.find('.');
            NativeExpr value{NativeExpr::Kind::Variable,{},cppIdentifier(path.substr(0,dot)),{}};
            value.sourceLine=literal.line;
            std::size_t segmentStart=dot==std::string::npos?path.size():dot+1;
            while(segmentStart<path.size()) {
                const std::size_t nextDot=path.find('.',segmentStart);
                const std::string member=cppIdentifier(path.substr(segmentStart,
                    nextDot==std::string::npos?std::string::npos:nextDot-segmentStart));
                value=NativeExpr{NativeExpr::Kind::Member,{},member,valueOf(std::move(value))};
                segmentStart=nextDot==std::string::npos?path.size():nextDot+1;
            }
            append(NativeExpr{NativeExpr::Kind::Value,
                call("pts_to_string","i8* "+valueOf(std::move(value))),{},{}});
            i=end+1;
        }
        flushPlain();
        return result?std::move(*result):NativeExpr{NativeExpr::Kind::Value,stringValue(text),{},{}};
    }
    NativeExpr primaryExpr() {
        if (is(Kind::Number)) { std::string n=take().text; if(n.find('.')!=std::string::npos)return NativeExpr{NativeExpr::Kind::Value,n,{}, {},NativeType::Float}; return NativeExpr{NativeExpr::Kind::Value,n,{}, {},NativeType::Int}; }
        if (is(Kind::String)) return stringLiteral(take());
        if (match(Kind::LBracket)) {
            std::vector<NativeExpr> items;
            if(!is(Kind::RBracket))do{items.push_back(expression());}while(match(Kind::Comma));
            expect(Kind::RBracket,"Liste sabiti ']' ile kapanmali.");
            for(NativeExpr& item:items)item=materialize(std::move(item));
            const bool integerList=!items.empty()&&std::all_of(items.begin(),items.end(),[](const NativeExpr& item) {
                return item.type==NativeType::Int;
            });
            const std::string list=call(integerList?"pts_list_new_i64":"pts_list_new","i1 false");
            if(integerList) {
                for(NativeExpr& item:items) {
                    const std::string value=convertValue(std::move(item),NativeType::Int,64,false);
                    callVoid("pts_list_add_i64","i8* "+list+", i64 "+value);
                }
            } else {
                for(NativeExpr& item:items) {
                    std::vector<NativeExpr> argument{std::move(item)};
                    call("pts_call_method","i8* "+list+", "+cstrArg("add")+", "+arguments(argument)+", i32 1");
                }
            }
            NativeExpr result{NativeExpr::Kind::Value,list,{},{}};
            if(integerList)result.collectionElementType="int";
            return result;
        }
        if (word("true")) { take();return NativeExpr{NativeExpr::Kind::Value,"true",{}, {},NativeType::Bool}; }
        if (word("false")) { take();return NativeExpr{NativeExpr::Kind::Value,"false",{}, {},NativeType::Bool}; }
        if (match(Kind::LParen)) { auto e=expression();expect(Kind::RParen,"')' bekleniyordu.");return e; }
        if (!is(Kind::Identifier)) throw CompileError(lineMessage(token().line,"Bir ifade bekleniyordu."));
        Token id=take(); std::string canonical=canonicalWord(id.text); std::string name=cppIdentifier(id.text);
        if (canonical=="new") { Token type=expectName("new sonrasinda tur bekleniyordu.");std::string t=nativeTypeName(type.text);if(t=="List")return NativeExpr{NativeExpr::Kind::ListType,"List",{}, {}};if(t=="FlowList")return NativeExpr{NativeExpr::Kind::ListType,"FlowList",{}, {}};if(!modulePrefix.empty()&&structDefinitions.contains(modulePrefix+"."+t))t=modulePrefix+"."+t;if(!modulePrefix.empty()&&classNames.contains(modulePrefix+"."+t))t=modulePrefix+"."+t;if(structDefinitions.contains(t))return NativeExpr{NativeExpr::Kind::StructType,{},t,{}};return NativeExpr{NativeExpr::Kind::ClassType,{},t,{}}; }
if (canonical=="list" && match(Kind::Less)) {
            std::string elementType;
            int depth=1;
            while(!is(Kind::End)&&depth>0) {
                const Token part=take();
                if(part.kind==Kind::Less) { ++depth; continue; }
                if(part.kind==Kind::Greater) { --depth; continue; }
                if(depth==1&&elementType.empty()&&part.kind==Kind::Identifier)
                    elementType=nativeTypeName(part.text);
            }
            if(depth!=0) throw CompileError(lineMessage(id.line,"Generic tur '>' ile bitmeli."));
            NativeExpr listType{NativeExpr::Kind::ListType,"List",{}, {}};
            listType.collectionElementType=elementType;
            return listType;
        }
        if (canonical=="self" || canonical=="this") {
            NativeExpr self{NativeExpr::Kind::Value,
                current->directNative&&!currentClass.empty()?"%self":
                    call("pts_env_get","i8* "+current->env+", "+cstrArg("self")),{}, {}};
            self.staticClass=currentClass;
            return self;
        }
        if (canonical=="flowlist") return NativeExpr{NativeExpr::Kind::ListType,"FlowList",{}, {}};
        auto alias=aliases.find(name);if(alias!=aliases.end())name=alias->second;
        if (name=="Engine"||name=="Engine3D"||name=="Physics3D"||name=="UI"||name=="Color"||name=="File"||name=="Dosya"||name=="Console"||name=="Konsol"||name=="Math"||name=="Matematik"||name=="System"||name=="Sistem"||name=="String"||name=="Metin"||name=="random"||namespaceRoots.contains(name)) return NativeExpr{NativeExpr::Kind::Namespace,{},name,{}};
        if (structDefinitions.contains(name)) return NativeExpr{NativeExpr::Kind::StructType,{},name,{}};
        if (!modulePrefix.empty() && structDefinitions.contains(modulePrefix + "." + name)) return NativeExpr{NativeExpr::Kind::StructType,{},modulePrefix + "." + name,{}};
        if (classNames.contains(name)) return NativeExpr{NativeExpr::Kind::ClassType,{},name,{}};
        if (!modulePrefix.empty() && classNames.contains(modulePrefix + "." + name)) return NativeExpr{NativeExpr::Kind::ClassType,{},modulePrefix + "." + name,{}};
        const bool assignmentTarget=is(Kind::Assign)||is(Kind::PlusAssign)||is(Kind::MinusAssign)||is(Kind::StarAssign)||is(Kind::SlashAssign)||is(Kind::PercentAssign)||is(Kind::BitAndAssign)||is(Kind::BitOrAssign)||is(Kind::BitXorAssign)||is(Kind::ShiftLeftAssign)||is(Kind::ShiftRightAssign);
        const auto configured=configuredScalars.find(name);
        if(!assignmentTarget&&!is(Kind::LParen)&&configured!=configuredScalars.end()&&current!=&initFunction&&
           !current->locals.contains(name)&&!current->dynamicLocals.contains(name)&&
           !current->nativeObjectDataLocals.contains(name)&&!current->nativeStructLocals.contains(name))
            return configured->second;
        NativeExpr variable{NativeExpr::Kind::Variable,{},name,{}};variable.sourceLine=id.line;if(const auto listType=current->listElementTypes.find(name);listType!=current->listElementTypes.end())variable.collectionElementType=listType->second;const auto objectType=current->staticObjectTypes.find(name);if(objectType!=current->staticObjectTypes.end())variable.staticClass=objectType->second;const auto nativeObjectData=current->nativeObjectDataLocals.find(name);if(nativeObjectData!=current->nativeObjectDataLocals.end()){variable.nativeData=current->temp();current->line(variable.nativeData+" = load i8*, i8** "+nativeObjectData->second);}const auto nativeStruct=current->nativeStructLocals.find(name);if(nativeStruct!=current->nativeStructLocals.end())variable.structInstance=nativeStruct->second;return variable;
    }
    NativeExpr postfixExpr(NativeExpr value) {
        while(true) {
            if(match(Kind::Dot)||match(Kind::Arrow)) {
                Token member=expectName("Nokta/ok operatorunden sonra ad bekleniyordu.");std::string m=cppIdentifier(member.text);
                if(value.kind==NativeExpr::Kind::Namespace) {
                    if(value.name=="Color") {
                        const bool colorFunction = m=="count" || m=="palette_count" || m=="generated_count" ||
                            m=="rgb" || m=="hex" || m=="index4" || m=="rgb565" || m=="rgba64" ||
                            m=="rgb_depth" || m=="at" || m=="palette" || m=="generate" ||
                            m=="spectrum" || m=="named" || m=="name";
                        value=colorFunction
                            ? NativeExpr{NativeExpr::Kind::Qualified,{},"Color."+m,{}}
                            : NativeExpr{NativeExpr::Kind::Value,stringValue(m),{}, {}};
                    }
                    else { std::string joined=value.name+"."+m;value=namespaceRoots.contains(joined)?NativeExpr{NativeExpr::Kind::Namespace,{},joined,{}}:NativeExpr{NativeExpr::Kind::Qualified,{},joined,{}}; }
                } else if(value.kind==NativeExpr::Kind::Qualified && namespaceRoots.contains(value.name+"."+m)) {
                    value=NativeExpr{NativeExpr::Kind::Namespace,{},value.name+"."+m,{}};
                } else {
                    std::shared_ptr<NativeStructInstance> structInstance;
                    if(value.kind==NativeExpr::Kind::StructValue || value.kind==NativeExpr::Kind::Variable)
                        structInstance=value.structInstance;
                    if(structInstance) {
                        const auto field=structInstance->fields.find(m);
                        if(field==structInstance->fields.end())
                            throw CompileError(lineMessage(member.line,"Struct alanı bulunamadı: "+m));
                        NativeExpr memberExpr{NativeExpr::Kind::Member,{},m,field->second.slot,
                            field->second.type,field->second.bits,field->second.isUnsigned,-2,structInstance->typeName};
                        memberExpr.baseName=value.kind==NativeExpr::Kind::Variable?value.name:value.baseName;memberExpr.collectionElementType=value.collectionElementType;
                        value=std::move(memberExpr);
                        continue;
                    }
                    std::string owner;NativeExpr memberExpr{NativeExpr::Kind::Member,{},m,{}};memberExpr.staticClass=value.staticClass;
                    memberExpr.baseName=value.kind==NativeExpr::Kind::Variable?value.name:value.baseName;memberExpr.collectionElementType=value.collectionElementType;
                    const auto classFields=classFieldIndices.find(memberExpr.staticClass);
                    if(classFields!=classFieldIndices.end()){
                        const auto field=classFields->second.find(m);
                        if(field!=classFields->second.end()){
                            memberExpr.fieldIndex=field->second;
                            const auto typeMap=classFieldTypes.find(memberExpr.staticClass);
                            if(typeMap!=classFieldTypes.end()){
                                const auto fieldType=typeMap->second.find(m);
                                if(fieldType!=typeMap->second.end()){
                                    memberExpr.type=fieldType->second.type;
                                    memberExpr.bits=fieldType->second.bits;
                                    memberExpr.isUnsigned=fieldType->second.isUnsigned;
                                }
                            }
                            if(memberExpr.type!=NativeType::Dynamic) {
                                std::string base=value.nativeData;
                                if(base.empty()&&current->directNative&&!currentClass.empty()&&value.value=="%self") {
                                    if(current->nativeMethodSelfData.empty())
                                        current->nativeMethodSelfData=scalarCall("i8*","pts_native_data","i8* %self");
                                    base=current->nativeMethodSelfData;
                                }
                                if(base.empty()) { owner=valueOf(value);base=scalarCall("i8*","pts_native_data","i8* "+owner); }
                                const std::string byteAddress=current->temp();
                                current->line(byteAddress+" = getelementptr inbounds i8, i8* "+base+", i64 "+std::to_string(memberExpr.fieldIndex*8));
                                const std::string fieldAddress=current->temp();
                                current->line(fieldAddress+" = bitcast i8* "+byteAddress+" to "+llvmType(memberExpr.type,memberExpr.bits)+"*");
                                memberExpr.owner=fieldAddress;
                                memberExpr.fieldIndex=-3;
                            }
                        }
                    }
                    if(memberExpr.fieldIndex!=-3) {
                        const bool typedIntListMember=(m=="add"||m=="ekle"||m=="size"||m=="boyut")&&
                            valueType(value.collectionElementType)==NativeType::Int&&value.kind==NativeExpr::Kind::Variable;
                        const bool preserveReleaseListProof=value.kind==NativeExpr::Kind::Variable&&
                            current->releaseInt64StorageProofLocals.contains(value.name)&&
                            (canonicalWord(m)=="reserve"||canonicalWord(m)=="kapasite_ayir");
                        const auto listSlot=typedIntListMember?current->listValueSlots.find(value.name):current->listValueSlots.end();
                        if(listSlot!=current->listValueSlots.end()) {
                            owner=current->temp();
                            current->line(owner+" = load i8*, i8** "+listSlot->second);
                            memberExpr.ownerIsListValueSlot=true;
                        } else if(owner.empty())owner=valueOf(value,preserveReleaseListProof);
                        memberExpr.owner=owner;
                    }
                    value=std::move(memberExpr);
                }
            } else if(match(Kind::LParen)) {
                std::vector<NativeExpr> args;if(!is(Kind::RParen)){do{args.push_back(expression());}while(match(Kind::Comma));}expect(Kind::RParen,"Fonksiyon cagrisinda ')' bekleniyordu.");value=invoke(std::move(value),args);
            } else if(match(Kind::LBracket)) {
                if(value.kind==NativeExpr::Kind::Variable) {
                    const auto fixed=current->fixedArrays.find(value.name);
                    if(fixed!=current->fixedArrays.end()) {
                        const std::string arrayName=value.name;
                        const int indexLine=token().line;
                        const bool negativeIntegerLiteral=is(Kind::Minus)&&look().kind==Kind::Number&&
                            look(2).kind==Kind::RBracket&&look().text.find('.')==std::string::npos;
                        NativeExpr rawIndex=expression();
                        const std::string indexName=rawIndex.kind==NativeExpr::Kind::Variable?rawIndex.name:std::string{};
                        NativeExpr indexExpr=materialize(std::move(rawIndex));
                        expect(Kind::RBracket,"Sabit dizi indisinden sonra ']' bekleniyordu.");
                        if(indexExpr.type!=NativeType::Int&&indexExpr.type!=NativeType::Dynamic)
                            throw CompileError(lineMessage(indexLine,"Sabit dizi indisi tam sayi olmali."));
                        if(negativeIntegerLiteral)
                            throw CompileError(lineMessage(indexLine,"Sabit dizi indis sabiti sinir disinda: "+arrayName));
                        std::optional<bool> constantIndexInBounds;
                        if(indexExpr.kind==NativeExpr::Kind::Value&&indexExpr.type==NativeType::Int&&!indexExpr.value.empty()) {
                            std::int64_t signedIndex=0;
                            const char* begin=indexExpr.value.data();
                            const char* end=begin+indexExpr.value.size();
                            const auto signedResult=std::from_chars(begin,end,signedIndex,10);
                            if(signedResult.ec==std::errc{}&&signedResult.ptr==end)
                                constantIndexInBounds=signedIndex>=0&&static_cast<std::uint64_t>(signedIndex)<fixed->second.length;
                            else {
                                std::uint64_t unsignedIndex=0;
                                const auto unsignedResult=std::from_chars(begin,end,unsignedIndex,10);
                                if(unsignedResult.ec==std::errc{}&&unsignedResult.ptr==end)
                                    constantIndexInBounds=unsignedIndex<fixed->second.length;
                            }
                        }
                        if(constantIndexInBounds.has_value()&&!*constantIndexInBounds)
                            throw CompileError(lineMessage(indexLine,"Sabit dizi indis sabiti sinir disinda: "+arrayName));
                        const std::string boundsProofKey=arrayName+"\n"+indexName;
                        const std::string index=convertValue(std::move(indexExpr),NativeType::Int,64,false);
                        if(!constantIndexInBounds.has_value()&&!current->releaseBoundsSafeArrayIndices.contains(boundsProofKey))
                            emitFixedArrayBoundsCheck(index,fixed->second.length,indexLine);
                        const std::string arrayLLVM="["+std::to_string(fixed->second.length)+" x "+llvmType(fixed->second.elementType,fixed->second.elementBits)+"]";
                        const std::string pointer=current->temp();
                        current->line(pointer+" = getelementptr inbounds "+arrayLLVM+", "+arrayLLVM+"* "+fixed->second.slot+", i64 0, i64 "+index);
                        NativeExpr element{NativeExpr::Kind::Member,{},arrayName,pointer,
                            fixed->second.elementType,fixed->second.elementBits,fixed->second.elementUnsigned,-2};
                        element.baseName=arrayName;
                        value=std::move(element);
                        continue;
                    }
                }
                const std::string container = valueOf(value);
                const std::string index = valueOf(expression());
                expect(Kind::RBracket,"Dizi/list indisinden sonra ']' bekleniyordu.");
                value=NativeExpr{NativeExpr::Kind::Index,{},index,container};
            } else break;
        }
        return value;
    }
    void parseBody(bool colon, const std::function<void()>& beforeClose = {}) {
        if(colon)expect(Kind::Colon,"Blok ':' ile bitmeli.");
        while(is(Kind::Newline))take();expect(Kind::Indent,"Blok govdesi girintili olmali.");
        while(!is(Kind::Dedent)&&!is(Kind::End)){skipLines();if(is(Kind::Dedent)||is(Kind::End))break;if(current->terminated)current->start(current->newLabel("dead_"));statement();}
        if(beforeClose)beforeClose();expect(Kind::Dedent,"Blok girintisi kapatilamadi.");
    }
    NativeFunctionSignature parseFunctionTypeArguments(int line) {
        expect(Kind::Less,"Function imzasi '<' ile baslamali.");
        NativeFunctionSignature signature;
        while(!is(Kind::Greater)&&!is(Kind::Arrow)&&!is(Kind::End)) {
            Token argument=expectName("Function imzasinda parametre turu bekleniyordu.");
            const std::string typeName=nativeTypeName(argument.text);
            if(is(Kind::Less))
                throw CompileError(lineMessage(argument.line,"Ici ice Function callback imzalari henuz desteklenmiyor."));
            const NativeType type=valueType(typeName);
            const IntegerTypeInfo integer=integerTypeInfo(typeName);
            if(type==NativeType::Dynamic&&canonicalWord(typeName)!="string"&&canonicalWord(typeName)!="auto")
                throw CompileError(lineMessage(argument.line,"Function imzasi int/uint, float/double, bool veya string parametrelerini destekliyor."));
            signature.parameterTypes.push_back(type);
            signature.parameterBits.push_back(integer.valid?integer.bits:type==NativeType::Bool?1:64);
            signature.parameterUnsigned.push_back(integer.valid&&integer.isUnsigned);
            signature.callbackParameterSignatures.emplace_back();
            if(!match(Kind::Comma))break;
        }
        if(match(Kind::Arrow)) {
            Token result=expectName("Function imzasinda donus turu bekleniyordu.");
            const std::string typeName=nativeTypeName(result.text);
            if(is(Kind::Less))
                throw CompileError(lineMessage(result.line,"Function pointer donus turleri henuz desteklenmiyor."));
            signature.resultType=valueType(typeName);
            const IntegerTypeInfo integer=integerTypeInfo(typeName);
            if(signature.resultType==NativeType::Dynamic&&canonicalWord(typeName)!="string"&&canonicalWord(typeName)!="void")
                throw CompileError(lineMessage(result.line,"Function donus imzasi int/uint, float/double, bool, string veya void olmali."));
            signature.resultBits=integer.valid?integer.bits:signature.resultType==NativeType::Bool?1:64;
            signature.resultUnsigned=integer.valid&&integer.isUnsigned;
            if(is(Kind::Comma))
                throw CompileError(lineMessage(token().line,"Function donus turunden sonra baska tur yazilamaz."));
        }
        expect(Kind::Greater,"Function imzasi '>' ile kapanmali.");
        (void)line;
        return signature;
    }
    std::string parseType() {
        parsedFunctionTypeSignature.reset();
        Token type=expectName("Tur adi bekleniyordu.");std::string t=nativeTypeName(type.text);
        if (integerWidthCandidate(t) && !integerTypeInfo(t).valid)
            throw CompileError(lineMessage(type.line, "Tamsayi bit genisligi 4 ile 64 arasinda olmali (ornek: i4, u16, int32, uint64)."));
        if(canonicalWord(t)=="function"&&is(Kind::Less))parsedFunctionTypeSignature=parseFunctionTypeArguments(type.line);
        else if(match(Kind::Less)){while(!is(Kind::Greater)&&!is(Kind::End))take();expect(Kind::Greater,"Generic tur '>' ile bitmeli.");}
        return t;
    }
    bool startsDeclaration() const {
        size_t at=pos;if(tokens[at].kind==Kind::Identifier&&canonicalWord(tokens[at].text)=="const")++at;
        if(at>=tokens.size()||tokens[at].kind!=Kind::Identifier)return false;
        std::string t=canonicalWord(tokens[at].text);
        const bool builtinType=valueType(t)!=NativeType::Dynamic||integerWidthCandidate(t)||t=="string"||t=="auto"||t=="list"||t=="flowlist";
        if(builtinType) {
            size_t next=at+1;
            if((t=="list"||t=="flowlist"||t=="function")&&next<tokens.size()&&tokens[next].kind==Kind::Less) {
                while(next<tokens.size()&&tokens[next].kind!=Kind::Greater&&tokens[next].kind!=Kind::Newline)++next;
                if(next<tokens.size()&&tokens[next].kind==Kind::Greater)++next;
            }
            if(next<tokens.size()&&tokens[next].kind==Kind::LBracket) {
                while(next<tokens.size()&&tokens[next].kind!=Kind::RBracket&&tokens[next].kind!=Kind::Newline)++next;
                if(next<tokens.size()&&tokens[next].kind==Kind::RBracket)++next;
            }
            return next<tokens.size()&&tokens[next].kind==Kind::Identifier;
        }
        const std::string customType=cppIdentifier(tokens[at].text);
        const bool knownType=classNames.contains(customType) || structDefinitions.contains(customType) ||
            (!modulePrefix.empty() && (classNames.contains(modulePrefix+"."+customType) || structDefinitions.contains(modulePrefix+"."+customType)));
        return knownType&&at+1<tokens.size()&&tokens[at+1].kind==Kind::Identifier;
    }
    std::string envSet(const std::string& env,const std::string& name,const std::string& value) {
        current->iterValueSlots.erase(name);
        callVoid("pts_env_set","i8* "+env+", "+cstrArg(name)+", i8* "+value);return value;
    }
    void cacheListValueSlot(const std::string& name,const std::string& env) {
        if(current==&initFunction)return;
        auto found=current->listValueSlots.find(name);
        std::string slot;
        if(found==current->listValueSlots.end()) {
            slot="%local"+std::to_string(current->local++);
            current->allocas<<"  "<<slot<<" = alloca i8*\n";
            current->entryInitializers<<"  store i8* null, i8** "<<slot<<"\n";
            current->listValueSlots.emplace(name,slot);
        } else slot=found->second;
        const std::string listValue=call("pts_env_list_value","i8* "+env+", "+cstrArg(name));
        current->line("store i8* "+listValue+", i8** "+slot);
    }
    std::string functionPointer(const std::string& symbol) { return "bitcast (i8* (i8*, i8**, i32)* @"+symbol+" to i8*)"; }
    std::vector<Parameter> parameterDefinitions() {
        expect(Kind::LParen,"Fonksiyon parametreleri '(' ile baslamali.");
        std::vector<Parameter> params;
        while(!is(Kind::RParen)&&!is(Kind::End)) {
            Token first=expectName("Parametre adi veya turu bekleniyordu.");
            Parameter parameter;
            if(match(Kind::Colon)) {
                parameter.name=cppIdentifier(first.text);
                const std::string typeName=parseType();
                parameter.type=valueType(typeName);
                if(parameter.type==NativeType::Function&&parsedFunctionTypeSignature) {
                    parameter.callbackSignature=*parsedFunctionTypeSignature;
                    parameter.hasCallbackSignature=true;
                }
                const auto integer=integerTypeInfo(typeName);
                if(integer.valid){parameter.bits=integer.bits;parameter.isUnsigned=integer.isUnsigned;}
            } else {
                const std::string typeName=nativeTypeName(first.text);
                const std::string canonical=canonicalWord(first.text);
                const bool typePrefix=valueType(typeName)!=NativeType::Dynamic || canonical=="string" || canonical=="auto" || canonical=="list" || canonical=="flowlist" || classNames.contains(cppIdentifier(first.text));
                if(typePrefix) {
                    parsedFunctionTypeSignature.reset();
                    if(canonical=="function"&&is(Kind::Less))parsedFunctionTypeSignature=parseFunctionTypeArguments(first.line);
                    else if(match(Kind::Less)){while(!is(Kind::Greater)&&!is(Kind::End))take();expect(Kind::Greater,"Generic tur '>' ile bitmeli.");}
                    parameter.name=cppIdentifier(expectName("Tur adindan sonra parametre adi bekleniyordu.").text);
                    parameter.type=valueType(typeName);
                    if(parameter.type==NativeType::Function&&parsedFunctionTypeSignature) {
                        parameter.callbackSignature=*parsedFunctionTypeSignature;
                        parameter.hasCallbackSignature=true;
                    }
                    const auto integer=integerTypeInfo(typeName);
                    if(integer.valid){parameter.bits=integer.bits;parameter.isUnsigned=integer.isUnsigned;}
                } else parameter.name=cppIdentifier(first.text);
            }
            params.push_back(std::move(parameter));
            if(!match(Kind::Comma))break;
        }
        expect(Kind::RParen,"Fonksiyon parametreleri ')' ile kapanmali.");
        return params;
    }
    std::string releaseEnvironmentBeforeReturns(const std::string& body) const {
        std::istringstream input(body);
        std::ostringstream output;
        std::string line;
        while (std::getline(input, line)) {
            const std::size_t first = line.find_first_not_of(" \t");
            if (first != std::string::npos && line.compare(first, 4, "ret ") == 0)
                output << "  call void @pts_env_destroy(i8* %env)\n";
            output << line << '\n';
        }
        return output.str();
    }
    std::string addFunction(const std::string& name,const std::vector<Parameter>& params,bool method,bool colon=true,
        NativeType resultType=NativeType::Dynamic,int resultBits=64,bool resultUnsigned=false,int declarationLine=1) {
        const std::string wrapperSymbol="pts_fn_"+std::to_string(functionIndex++);
        const std::string nativeSymbol="pts_native_fn_"+std::to_string(functionIndex);
        bool useNativeAbi=method||resultType!=NativeType::Dynamic;
        for(const auto& parameter:params)if(parameter.type==NativeType::Dynamic||parameter.type==NativeType::Function)useNativeAbi=false;
        const std::string methodKey=method?currentClass+"."+name:std::string{};
        std::string registeredName;
        if (!method) {
            registeredName = modulePrefix.empty() ? name : modulePrefix + "." + name;
            if (!directFunctionSymbols.try_emplace(registeredName, wrapperSymbol).second)
                throw CompileError(lineMessage(token().line, "Ayni modulde fonksiyon adi tekrar tanimlanamaz: " + registeredName));
            functionSignatures[registeredName]=signatureOf(params,resultType,resultBits,resultUnsigned);
            if(useNativeAbi)directNativeFunctions.emplace(registeredName,
                DirectNativeFunction{nativeSymbol,params,resultType,resultBits,resultUnsigned,true});
            functionNeedsEnvironment[registeredName] = true;
        }
        const std::string displayName=method?currentClass+"."+name:registeredName;
        const std::string nativeDebugScope=debugSubprogram(displayName,sourcePath,declarationLine);
        const std::string wrapperDebugScope=useNativeAbi
            ?debugSubprogram(displayName,sourcePath,declarationLine):nativeDebugScope;
        auto* outer=current;FunctionContext fn;current=&fn;fn.start("entry");fn.directNative=useNativeAbi;
        fn.sourceLine=declarationLine;
        if(debugInfoEnabled) {
            const std::string bodyScope=useNativeAbi?nativeDebugScope:wrapperDebugScope;
            fn.debugLocation=[this,bodyScope](int line){return debugLocation(bodyScope,line);};
        }
        fn.returnType=resultType;fn.returnBits=resultBits;fn.returnUnsigned=resultUnsigned;
        for(size_t i=0;i<params.size();++i){
            const std::string type=llvmType(params[i].type,params[i].bits);
            const bool pinnedBox=params[i].type==NativeType::Dynamic;
            const std::string slot=fn.addLocal(params[i].name,params[i].type,params[i].bits,params[i].isUnsigned,type,pinnedBox);
            if(pinnedBox)fn.dynamicLocals.insert(params[i].name);
            if(useNativeAbi)fn.line("store "+type+" %arg"+std::to_string(i)+", "+type+"* "+slot);
            else {
                std::string arg=fn.temp();fn.line(arg+" = call i8* @pts_arg(i8** %args, i32 "+std::to_string(i)+")");
                if(pinnedBox)fn.line("call void @pts_box_pin(i8* "+arg+")");
                const std::string value=params[i].type==NativeType::Function?arg:
                    convertValue(NativeExpr{NativeExpr::Kind::Value,arg,{},{}} ,params[i].type,params[i].bits,params[i].isUnsigned);
                fn.line("store "+type+" "+value+", "+type+"* "+slot);
            }
            if(params[i].type==NativeType::Function&&params[i].hasCallbackSignature) {
                auto& local=fn.locals.at(params[i].name);
                local.functionSignature=params[i].callbackSignature;
                local.hasFunctionSignature=true;
            }
        }
        if(method&&!useNativeAbi) { auto self=call("pts_env_get","i8* %parent, "+cstrArg("self"));envSet("%env","self",self); }
        if(name=="main" && !method && modulePrefix.empty())mainSymbol=wrapperSymbol;
        parseBody(colon,[&](){
            if(!current->terminated){
                current->releasePinnedBoxes();
                if(useNativeAbi)current->line("ret "+llvmType(resultType,resultBits)+" "+
                    (resultType==NativeType::Int?"0":resultType==NativeType::Float?"0.0":
                     resultType==NativeType::Bool?"false":"null"));
                else current->line("ret i8* null");
                current->terminated=true;
            }
        });
        current->body << "}\n";

        if(useNativeAbi) {
            std::string body=fn.bodyWithAllocas();
            const bool needsEnvironment = body.find("%env") != std::string::npos;
            if (!registeredName.empty()) {
                functionNeedsEnvironment[registeredName] = needsEnvironment;
                auto native = directNativeFunctions.find(registeredName);
                if (native != directNativeFunctions.end()) native->second.needsParentEnvironment = needsEnvironment;
            }
            if(needsEnvironment) {
                const size_t firstLine=body.find('\n');
                if(firstLine!=std::string::npos) {
                    std::string setup="  %env = call i8* @pts_env_create(i8* %parent, i8* null)\n";
                    if(method)setup+="  call void @pts_env_set(i8* %env, "+cstrArg("self")+", i8* %self)\n";
                    body.insert(firstLine+1,setup);
                }
                body=releaseEnvironmentBeforeReturns(body);
            }
            std::ostringstream signature;
            signature<<"define internal "<<(releaseOptimizations?"fastcc ":"")
                     <<llvmType(resultType,resultBits)<<" @"<<nativeSymbol<<"(";
            if(method)signature<<"i8* %self";
            if(needsEnvironment)signature<<(method?", ":"")<<"i8* %parent";
            for(size_t i=0;i<params.size();++i)signature<<(i||needsEnvironment||method?", ":"")<<llvmType(params[i].type,params[i].bits)<<" %arg"<<i;
            const std::size_t tinyLeafLimit=releaseOptimizations?4096u:1024u;
            const bool tinyLeaf=(method&&releaseOptimizations&&body.size()<=tinyLeafLimit)||
                (body.size()<=tinyLeafLimit&&body.find("call ")==std::string::npos);
            signature<<") "<<(tinyLeaf?"alwaysinline":"inlinehint");
            if(body.find("call ")==std::string::npos) {
                signature<<" nounwind";
                if(body.find("store ")==std::string::npos)signature<<" readonly";
                if(body.find("br ")==std::string::npos&&body.find("switch ")==std::string::npos)
                    signature<<" willreturn";
            }
            if(debugInfoEnabled)signature<<" !dbg "<<nativeDebugScope;
            signature<<" {\n"<<body;
            functionsIR<<signature.str();
            if(method)directMethodSymbols[methodKey]=DirectNativeFunction{
                nativeSymbol,params,resultType,resultBits,resultUnsigned,needsEnvironment};

            std::ostringstream wrapper;
            wrapper<<"define internal i8* @"<<wrapperSymbol<<"("
                   <<(releaseOptimizations?"i8* noalias %parent, i8** nocapture noalias %args, i32 %argc":
                        "i8* %parent, i8** %args, i32 %argc")<<")";
            if(debugInfoEnabled)wrapper<<" !dbg "<<wrapperDebugScope;
            wrapper<<" {\nentry:\n";
            std::string nativeArguments;
            if(method) {
                wrapper<<"  %native_self = call i8* @pts_env_get(i8* %parent, "<<cstrArg("self")<<")\n";
                nativeArguments="i8* %native_self";
            }
            if(needsEnvironment) {
                if(!nativeArguments.empty())nativeArguments+=", ";
                nativeArguments+="i8* %parent";
            }
            for(size_t i=0;i<params.size();++i) {
                const auto& parameter=params[i];
                const std::string boxed="%boxed_arg"+std::to_string(i);
                const std::string raw="%raw_arg"+std::to_string(i);
                const std::string source=parameter.type==NativeType::Int?(parameter.isUnsigned?"pts_as_uint":"pts_as_int"):
                    parameter.type==NativeType::Float?"pts_as_float":"pts_as_bool";
                wrapper<<"  "<<boxed<<" = call i8* @pts_arg(i8** %args, i32 "<<i<<")\n";
                wrapper<<"  "<<raw<<" = call "<<llvmType(parameter.type,parameter.type==NativeType::Int?64:parameter.bits)
                       <<" @"<<source<<"(i8* "<<boxed<<")\n";
                std::string nativeValue=raw;
                if(parameter.type==NativeType::Int&&parameter.bits<64) {
                    nativeValue="%native_arg"+std::to_string(i);
                    wrapper<<"  "<<nativeValue<<" = trunc i64 "<<raw<<" to "<<llvmType(NativeType::Int,parameter.bits)<<"\n";
                }
                if(!nativeArguments.empty())nativeArguments+=", ";
                nativeArguments+=llvmType(parameter.type,parameter.bits)+" "+nativeValue;
            }
            const std::string nativeResult="%native_result";
            wrapper<<"  "<<nativeResult<<" = call "<<(releaseOptimizations?"fastcc ":"")
                   <<llvmType(resultType,resultBits)<<" @"<<nativeSymbol<<"("<<nativeArguments<<")\n";
            const std::string boxedResult="%boxed_result";
            std::string resultArgument=llvmType(resultType,resultBits)+" "+nativeResult;
            if(resultType==NativeType::Int) {
                if(resultBits<64) {
                    const std::string wide="%wide_result";
                    wrapper<<"  "<<wide<<" = "<<(resultUnsigned?"zext ":"sext ")<<llvmType(NativeType::Int,resultBits)<<" "<<nativeResult<<" to i64\n";
                    resultArgument="i64 "+wide;
                }
                wrapper<<"  "<<boxedResult<<" = call i8* @"<<(resultUnsigned?"pts_uint":"pts_int")<<"("<<resultArgument<<")\n";
            } else if(resultType==NativeType::Float)
                wrapper<<"  "<<boxedResult<<" = call i8* @pts_float("<<resultArgument<<")\n";
            else if(resultType==NativeType::Bool)
                wrapper<<"  "<<boxedResult<<" = call i8* @pts_bool("<<resultArgument<<")\n";
            else
                wrapper<<"  ret i8* "<<nativeResult<<"\n}\n";
            if(resultType!=NativeType::Dynamic)wrapper<<"  ret i8* "<<boxedResult<<"\n}\n";
            functionsIR<<wrapper.str();
        } else {
            std::string body=fn.bodyWithAllocas();
            const bool needsEnvironment=body.find("%env")!=std::string::npos;
            if (!registeredName.empty()) functionNeedsEnvironment[registeredName]=needsEnvironment;
            if(name=="main"&&!method&&modulePrefix.empty())mainNeedsEnvironment=needsEnvironment;
            if(needsEnvironment) {
                const size_t firstLine=body.find('\n');
                if(firstLine!=std::string::npos)body.insert(firstLine+1,"  %env = call i8* @pts_env_create(i8* %parent, i8* null)\n");
                body=releaseEnvironmentBeforeReturns(body);
            }
            std::ostringstream signature;
            signature<<"define internal i8* @"<<wrapperSymbol<<"("
                     <<(releaseOptimizations?"i8* noalias %parent, i8** nocapture noalias %args, i32 %argc":
                          "i8* %parent, i8** %args, i32 %argc")<<")";
            if(body.find("call ")==std::string::npos) {
                signature<<" nounwind readonly";
                if(body.find("br ")==std::string::npos&&body.find("switch ")==std::string::npos)
                    signature<<" willreturn";
            }
            if(debugInfoEnabled)signature<<" !dbg "<<wrapperDebugScope;
            signature<<" {\n"<<body;
            functionsIR<<signature.str();
        }
        current=outer;
        if(method)callVoid("pts_register_method",cstrArg(currentClass)+", "+cstrArg(name)+", i8* "+functionPointer(wrapperSymbol));
        else functionRegistrationCandidates.emplace_back(registeredName,wrapperSymbol);
        return wrapperSymbol;
    }
    void parseClass() {
        take();Token name=expectName("Sinif adi bekleniyordu.");std::string className=cppIdentifier(name.text);if(!modulePrefix.empty())className=modulePrefix+"."+className;classNames.insert(className);
        classFieldIndices.try_emplace(className);
        callVoid("pts_register_class",cstrArg(className));expect(Kind::Colon,"Sinif tanimi ':' ile bitmeli.");while(is(Kind::Newline))take();expect(Kind::Indent,"Sinif govdesi girintili olmali.");
        std::string old=currentClass;currentClass=className;
        while(!is(Kind::Dedent)&&!is(Kind::End)){
            skipLines();if(is(Kind::Dedent)||is(Kind::End))break;
            if(word("fn")){parseFunction(true);continue;}
            if(startsDeclaration()){
                matchWord("const");const std::string fieldType=parseType();const IntegerTypeInfo integer=integerTypeInfo(fieldType);Token field=expectName("Alan adi bekleniyordu.");std::string value;
                const std::string fieldName=cppIdentifier(field.text);auto& fieldIndices=classFieldIndices[className];if(fieldIndices.contains(fieldName))throw CompileError(lineMessage(field.line,"Ayni sinifta alan adi tekrar edemez: "+fieldName));fieldIndices.emplace(fieldName,static_cast<int>(fieldIndices.size()));
                classFieldTypes[className][fieldName]=NativeFieldType{valueType(fieldType),integer.valid?integer.bits:64,integer.valid&&integer.isUnsigned};
                if(match(Kind::Assign)){auto* save=current;current=&initFunction;NativeExpr initial=expression();value=valueOf(initial);current=save;}
                else {auto* save=current;current=&initFunction;value=call("pts_null","");current=save;}
                const NativeType nativeType=valueType(fieldType);const int nativeKind=nativeType==NativeType::Int?1:nativeType==NativeType::Float?2:nativeType==NativeType::Bool?3:0;
                callVoid("pts_class_field",cstrArg(className)+", "+cstrArg(fieldName)+", i8* "+value+", i32 "+std::to_string(integer.valid?integer.bits:0)+", i1 "+(integer.isUnsigned?"true":"false")+", i32 "+std::to_string(nativeKind));endLine();continue;
            }
            throw CompileError(lineMessage(token().line,"Sinif govdesinde yalnizca alanlar ve fn metotlari destekleniyor."));
        }
        expect(Kind::Dedent,"Sinif govdesi kapatilamadi.");currentClass=old;
    }
    void parseStruct() {
        take();
        Token name=expectName("Struct adi bekleniyordu.");
        std::string structName=cppIdentifier(name.text);
        if(!modulePrefix.empty())structName=modulePrefix+"."+structName;
        if(classNames.contains(structName)||structDefinitions.contains(structName))
            throw CompileError(lineMessage(name.line,"Bu tur adi daha once tanimlanmis: "+structName));
        expect(Kind::Colon,"Struct tanimi ':' ile bitmeli.");
        while(is(Kind::Newline))take();
        expect(Kind::Indent,"Struct govdesi girintili olmali.");
        std::vector<NativeStructFieldDefinition> fields;
        std::unordered_set<std::string> fieldNames;
        while(!is(Kind::Dedent)&&!is(Kind::End)) {
            skipLines();
            if(is(Kind::Dedent)||is(Kind::End))break;
            if(!startsDeclaration())
                throw CompileError(lineMessage(token().line,"Struct govdesinde yalnizca sayisal/bool alanlar destekleniyor."));
            matchWord("const");
            const std::string typeName=parseType();
            const NativeType type=valueType(typeName);
            const IntegerTypeInfo integer=integerTypeInfo(typeName);
            Token field=expectName("Struct alani adi bekleniyordu.");
            const std::string fieldName=cppIdentifier(field.text);
            if(!fieldNames.insert(fieldName).second)
                throw CompileError(lineMessage(field.line,"Struct alan adi tekrar edemez: "+fieldName));
            if(type!=NativeType::Int&&type!=NativeType::Float&&type!=NativeType::Bool)
                throw CompileError(lineMessage(field.line,"Struct alanlari int, float/double veya bool olmali."));
            NativeStructFieldDefinition definition;
            definition.name=fieldName;
            definition.type=type;
            definition.bits=integer.valid?integer.bits:64;
            definition.isUnsigned=integer.valid&&integer.isUnsigned;
            definition.defaultValue=type==NativeType::Bool?"false":type==NativeType::Float?"0.0":"0";
            if(match(Kind::Assign)) {
                bool negative=match(Kind::Minus);
                const Token value=take();
                if(type==NativeType::Bool) {
                    if(negative||value.kind!=Kind::Identifier||
                       (canonicalWord(value.text)!="true"&&canonicalWord(value.text)!="false"))
                        throw CompileError(lineMessage(value.line,"Bool struct varsayilani true veya false olmali."));
                    definition.defaultValue=canonicalWord(value.text)=="true"?"true":"false";
                } else if(value.kind==Kind::Number) {
                    if(type==NativeType::Int&&value.text.find('.')!=std::string::npos)
                        throw CompileError(lineMessage(value.line,"Tamsayi struct alanina tam sayi sabiti verin."));
                    definition.defaultValue=(negative?"-":"")+value.text;
                } else throw CompileError(lineMessage(value.line,"Struct varsayilanlari sabit sayi veya bool olmali."));
            }
            fields.push_back(std::move(definition));
            endLine();
        }
        expect(Kind::Dedent,"Struct govdesi kapatilamadi.");
        structNames.insert(structName);
        structDefinitions.emplace(structName,std::move(fields));
    }
    std::shared_ptr<NativeStructInstance> copyStructValue(const NativeExpr& source, bool clone) {
        const std::shared_ptr<NativeStructInstance> sourceInstance = source.structInstance;
        if (!sourceInstance)
            throw CompileError(lineMessage(token().line,"Struct degeri bekleniyordu."));
        if (!clone) return sourceInstance;
        auto definition=structDefinitions.find(sourceInstance->typeName);
        if(definition==structDefinitions.end())
            throw CompileError(lineMessage(token().line,"Struct tanimi bulunamadi: "+sourceInstance->typeName));
        auto copy=std::make_shared<NativeStructInstance>();
        copy->typeName=sourceInstance->typeName;
        copy->temporary=false;
        for(const auto& field:definition->second) {
            const auto from=sourceInstance->fields.find(field.name);
            if(from==sourceInstance->fields.end())
                throw CompileError(lineMessage(token().line,"Struct alaninda kopyalama hatasi: "+field.name));
            const std::string type=llvmType(field.type,field.bits);
            const std::string internalName="__pts_struct_copy_"+std::to_string(current->local)+"_"+field.name;
            const std::string slot=current->addLocal(internalName,field.type,field.bits,field.isUnsigned,type);
            const std::string value=current->temp();
            current->line(value+" = load "+type+", "+type+"* "+from->second.slot);
            current->line("store "+type+" "+value+", "+type+"* "+slot);
            copy->fields.emplace(field.name,NativeStructFieldSlot{slot,field.type,field.bits,field.isUnsigned});
        }
        return copy;
    }
    void parseProcess() {
        take();Token name=expectName("Surec adi bekleniyordu.");std::string className=cppIdentifier(name.text);classNames.insert(className);classFieldIndices.try_emplace(className);callVoid("pts_register_class",cstrArg(className));
        expect(Kind::LBracket,"Surec alanlari '[' ile baslamali.");if(!is(Kind::RBracket)){do{Token field=expectName("Alan adi bekleniyordu.");expect(Kind::Colon,"Alan adi ile tur arasinda ':' olmali.");const std::string fieldName=cppIdentifier(field.text);auto& fieldIndices=classFieldIndices[className];if(fieldIndices.contains(fieldName))throw CompileError(lineMessage(field.line,"Ayni surecte alan adi tekrar edemez: "+fieldName));fieldIndices.emplace(fieldName,static_cast<int>(fieldIndices.size()));const std::string fieldType=parseType();const IntegerTypeInfo integer=integerTypeInfo(fieldType);const NativeType nativeType=valueType(fieldType);classFieldTypes[className][fieldName]=NativeFieldType{nativeType,integer.valid?integer.bits:64,integer.valid&&integer.isUnsigned};std::string nil=call("pts_null","");const int nativeKind=nativeType==NativeType::Int?1:nativeType==NativeType::Float?2:nativeType==NativeType::Bool?3:0;callVoid("pts_class_field",cstrArg(className)+", "+cstrArg(fieldName)+", i8* "+nil+", i32 "+std::to_string(integer.valid?integer.bits:0)+", i1 "+(integer.isUnsigned?"true":"false")+", i32 "+std::to_string(nativeKind));}while(match(Kind::Comma));}
        expect(Kind::RBracket,"Surec alanlari ']' ile kapanmali.");endLine();expect(Kind::Indent,"Surec govdesi girintili olmali.");std::string old=currentClass;currentClass=className;
        while(!is(Kind::Dedent)&&!is(Kind::End)){skipLines();if(is(Kind::Dedent)||is(Kind::End))break;if(word("action")){parseAction();continue;}if(word("fn")){parseFunction(true);continue;}throw CompileError(lineMessage(token().line,"Surec govdesinde eylem/action tanimi bekleniyordu."));}
        expect(Kind::Dedent,"Surec govdesi kapatilamadi.");currentClass=old;
    }
    void parseAction() {
        take();Token name=expectName("Eylem adi bekleniyordu.");std::vector<Parameter> params;if(is(Kind::LParen))params=parameterDefinitions();
        if(std::any_of(params.begin(),params.end(),[](const Parameter& parameter){return parameter.type==NativeType::Function;}))
            throw CompileError(lineMessage(name.line,"Action/eylem callback parametreleri bu surumde desteklenmiyor; fn kullanin."));
        const std::string symbol="pts_fn_"+std::to_string(functionIndex++);auto* outer=current;FunctionContext fn;current=&fn;fn.start("entry");fn.line("%env = call i8* @pts_env_create(i8* %parent, i8* null)");
        auto self=call("pts_env_get","i8* %parent, "+cstrArg("self"));envSet("%env","self",self);fn.env="%env";
        for(size_t i=0;i<params.size();++i){auto arg=call("pts_arg","i8** %args, i32 "+std::to_string(i));if(params[i].type!=NativeType::Dynamic){const std::string type=llvmType(params[i].type,params[i].bits);const std::string slot=fn.addLocal(params[i].name,params[i].type,params[i].bits,params[i].isUnsigned,type);const std::string value=convertValue(NativeExpr{NativeExpr::Kind::Value,arg,{},{}},params[i].type,params[i].bits,params[i].isUnsigned);fn.line("store "+type+" "+value+", "+type+"* "+slot);}else { envSet("%env",params[i].name,arg);fn.dynamicLocals.insert(params[i].name); }}
        parseBody(false,[&](){if(!current->terminated){current->line("ret i8* null");current->terminated=true;}});
        fn.body<<"}\n";
        functionsIR<<"define internal i8* @"<<symbol<<"("
                   <<(releaseOptimizations?"i8* noalias %parent, i8** nocapture noalias %args, i32 %argc":
                        "i8* %parent, i8** %args, i32 %argc")
                   <<") {\n"<<releaseEnvironmentBeforeReturns(fn.bodyWithAllocas());
        current=outer;
        callVoid("pts_register_method",cstrArg(currentClass)+", "+cstrArg(cppIdentifier(name.text))+", i8* "+functionPointer(symbol));
    }
    void parseFunction(bool method=false) {
        current->releaseInt64StorageProofLocals.clear();
        current->releaseZeroStartIntLocals.clear();
        take();Token name=expectName("Fonksiyon adi bekleniyordu.");auto params=parameterDefinitions();
        if(method&&std::any_of(params.begin(),params.end(),[](const Parameter& parameter){return parameter.type==NativeType::Function;}))
            throw CompileError(lineMessage(name.line,"Method callback parametreleri bu surumde desteklenmiyor."));
        NativeType resultType=NativeType::Dynamic;int resultBits=64;bool resultUnsigned=false;
        if(match(Kind::Arrow)) {
            const std::string typeName=parseType();resultType=valueType(typeName);
            if(resultType==NativeType::Function)
                throw CompileError(lineMessage(name.line,"Function pointer donus degerleri henuz desteklenmiyor."));
            const auto integer=integerTypeInfo(typeName);
            if(integer.valid){resultBits=integer.bits;resultUnsigned=integer.isUnsigned;}
        }
        addFunction(cppIdentifier(name.text),params,method,true,resultType,resultBits,resultUnsigned,name.line);
    }
    fs::path resolveModule(const std::string& module) {
        fs::path relative;
        size_t start=0;
        while(start<module.size()) { size_t dot=module.find('.',start);relative/=module.substr(start,dot==std::string::npos?std::string::npos:dot-start);if(dot==std::string::npos)break;start=dot+1; }
        fs::path beside=sourcePath.parent_path()/(relative.wstring()+L".pts");
        if(fs::exists(beside))return fs::weakly_canonical(beside);
        fs::path inModules=sourcePath.parent_path()/L"modules"/(relative.wstring()+L".pts");
        if(fs::exists(inModules))return fs::weakly_canonical(inModules);
        // ben yaptım opencode - 2026-11-14 - paket modulu cozumleme
        const fs::path packaged=installedPackageModule(module);
        if(!packaged.empty())return packaged;
        throw CompileError(lineMessage(token().line,".pts modul dosyasi bulunamadi: "+module));
    }
    void parseModuleSource(const fs::path& path,const std::string& prefix) {
        const std::wstring key=fs::weakly_canonical(path).wstring();
        if(importedModules.contains(key))return;
        importedModules.insert(key);
        std::ifstream input(path,std::ios::binary);
        if(!input)throw CompileError("Modul dosyasi acilamadi: "+path.string());
        std::string source((std::istreambuf_iterator<char>(input)),std::istreambuf_iterator<char>());
        auto moduleTokens=Lexer(source).scan();
        scanForMaliciousCode(moduleTokens);
        auto oldTokens=std::move(tokens);size_t oldPos=pos;fs::path oldPath=sourcePath;std::string oldPrefix=modulePrefix;
        tokens=std::move(moduleTokens);pos=0;sourcePath=path;modulePrefix=prefix;preloadConfiguredScalars();
        try {
            while(!is(Kind::End)){skipLines();if(is(Kind::End))break;if(is(Kind::Indent)||is(Kind::Dedent))throw CompileError(lineMessage(token().line,"Beklenmeyen girinti."));statement();}
        } catch(...) { tokens=std::move(oldTokens);pos=oldPos;sourcePath=oldPath;modulePrefix=oldPrefix;throw; }
        tokens=std::move(oldTokens);pos=oldPos;sourcePath=oldPath;modulePrefix=oldPrefix;
    }
    void parseImport() {
        take();std::vector<std::pair<fs::path,std::string>> toLoad;
        auto moduleSegment=[&](){std::string segment=cppIdentifier(expectName("Modul adi bekleniyordu.").text);while(is(Kind::Minus)&&pos+1<tokens.size()&&tokens[pos+1].kind==Kind::Identifier){take();segment+="-"+cppIdentifier(expectName("Modul adi bekleniyordu.").text);}return segment;};
        do {
            std::string module=moduleSegment();while(match(Kind::Dot))module+="."+moduleSegment();std::string alias;if(matchWord("as"))alias=cppIdentifier(expectName("as sonrasinda ad bekleniyordu.").text);
            if(module=="math.random"){std::string a=alias.empty()?"random":alias;aliases[a]="random";namespaceRoots.insert(a);}
            else if(module=="math"||module=="Math"||module=="Matematik"||module=="system"||module=="System"||module=="Sistem"||module=="String"||module=="Metin"||module=="Engine"||module=="Engine3D"||module=="Physics3D"||module=="UI"||module=="Color"||module=="File"||module=="Dosya"||module=="Console"||module=="Konsol"||module=="Arena"||module=="Scheduler"||isStdlibNamespace(module)) { const std::string canonical=(module=="math"?"Math":module=="system"?"System":module=="Sistem"?"System":module);const std::string importedName=alias.empty()?(module=="math"?"math":module=="system"?"system":module):alias;namespaceRoots.insert(importedName);if(importedName!=canonical)aliases[importedName]=canonical; }
            else {std::string prefix=module;size_t dot=prefix.find('.');while(dot!=std::string::npos){namespaceRoots.insert(prefix.substr(0,dot));dot=prefix.find('.',dot+1);}namespaceRoots.insert(prefix);if(!alias.empty()){namespaceRoots.insert(alias);aliases[alias]=prefix;}toLoad.emplace_back(resolveModule(module),prefix);}
        }while(match(Kind::Comma));endLine();
        if(current!=&initFunction)throw CompileError(lineMessage(token().line,"import yalnizca dosyanin ust seviyesinde kullanilabilir."));
        for(const auto& [path,prefix]:toLoad)parseModuleSource(path,prefix);
    }
    void preloadConfiguredScalars() {
        int indentation=0;
        for(std::size_t i=0;i<tokens.size();++i) {
            if(tokens[i].kind==Kind::Indent) { ++indentation;continue; }
            if(tokens[i].kind==Kind::Dedent) { indentation=std::max(0,indentation-1);continue; }
            if(indentation!=0||tokens[i].kind!=Kind::Identifier)continue;
            if(canonicalWord(tokens[i].text)=="const") {
                std::size_t next=i+1;
                if(next>=tokens.size()||tokens[next].kind!=Kind::Identifier)continue;
                ++next;
                if(next<tokens.size()&&tokens[next].kind==Kind::Less) {
                    while(next<tokens.size()&&tokens[next].kind!=Kind::Greater&&tokens[next].kind!=Kind::Newline)++next;
                    if(next<tokens.size()&&tokens[next].kind==Kind::Greater)++next;
                }
                if(next<tokens.size()&&tokens[next].kind==Kind::Identifier) {
                    const std::string name=cppIdentifier(tokens[next].text);
                    globalConstNames.insert(name);
                    globalNames.insert(name);
                }
                continue;
            }
            if(canonicalWord(tokens[i].text)!="configure"||i+3>=tokens.size())continue;
            const Token& key=tokens[i+1];
            if(key.kind!=Kind::Identifier||tokens[i+2].kind!=Kind::Arrow)continue;
            if(canonicalWord(key.text)=="module")continue;
            const Token& value=tokens[i+3];
            const std::string name=cppIdentifier(key.text);
            configuredScalars.erase(name);
            if(value.kind==Kind::Number) {
                if(value.text.find('.')!=std::string::npos)
                    configuredScalars[name]=NativeExpr{NativeExpr::Kind::Value,value.text,{}, {},NativeType::Float};
                else {
                    const std::int64_t number=std::stoll(value.text);
                    configuredScalars[name]=NativeExpr{NativeExpr::Kind::Value,std::to_string(number),{}, {},NativeType::Int,64,false};
                }
            } else if(value.kind==Kind::Identifier&&(canonicalWord(value.text)=="true"||canonicalWord(value.text)=="false")) {
                const bool boolean=canonicalWord(value.text)=="true";
                configuredScalars[name]=NativeExpr{NativeExpr::Kind::Value,boolean?"true":"false",{}, {},NativeType::Bool};
            }
        }
    }
    void parseConfigure() {
        take();Token key=expectName("Yapilandirma adi bekleniyordu.");expect(Kind::Arrow,"Yapilandirma icin '->' bekleniyordu.");
        if(canonicalWord(key.text)=="module") { do { std::string n=cppIdentifier(expectName("Modul adi bekleniyordu.").text);if(n=="Engine"||n=="Engine3D"||n=="Physics3D"||n=="UI"||n=="Color"||n=="File"||n=="Dosya"||n=="Console"||n=="Konsol"||n=="Math"||n=="Matematik"||n=="System"||n=="Sistem"||n=="String"||n=="Metin"||n=="Arena"||isStdlibNamespace(n))namespaceRoots.insert(n);else if(n=="math.random"){aliases["random"]="random";namespaceRoots.insert("random");} } while(match(Kind::Comma)); }
        else {
            Token v=take();
            const std::string name=cppIdentifier(key.text);
            std::string val;
            configuredScalars.erase(name);
            if(v.kind==Kind::String)val=stringValue(v.text);
            else if(v.kind==Kind::Number) {
                if(v.text.find('.')!=std::string::npos) {
                    val=call("pts_float","double "+v.text);
                    configuredScalars[name]=NativeExpr{NativeExpr::Kind::Value,v.text,{}, {},NativeType::Float};
                } else {
                    const std::int64_t number=std::stoll(v.text);
                    val=intValue(number);
                    configuredScalars[name]=NativeExpr{NativeExpr::Kind::Value,std::to_string(number),{}, {},NativeType::Int,64,false};
                }
            } else if(v.kind==Kind::Identifier&&(canonicalWord(v.text)=="true"||canonicalWord(v.text)=="false")) {
                const bool value=canonicalWord(v.text)=="true";
                val=boolValue(value);
                configuredScalars[name]=NativeExpr{NativeExpr::Kind::Value,value?"true":"false",{}, {},NativeType::Bool};
            } else if(v.kind==Kind::Identifier)val=stringValue(v.text);
            else throw CompileError(lineMessage(v.line,"Yapilandirma degeri gecersiz."));
            envSet("%global",name,val);
        }
        endLine();
    }
    void parseIf() {
        current->releaseInt64StorageProofLocals.clear();
        current->releaseZeroStartIntLocals.clear();
        take();std::string truth=truthValue(expression());std::string yes=current->newLabel("if_yes_"),no=current->newLabel("if_no_"),end=current->newLabel("if_end_");current->line("br i1 "+truth+", label %"+yes+", label %"+no);current->terminated=true;current->start(yes);parseBody(true);current->branch(end);current->start(no);
        current->releaseInt64StorageProofLocals.clear();
        current->releaseZeroStartIntLocals.clear();
        if(matchWord("elif")){ // Re-enter the same conditional parser after consuming elif.
            std::string t=truthValue(expression());std::string y=current->newLabel("elif_yes_"),n=current->newLabel("elif_no_");current->line("br i1 "+t+", label %"+y+", label %"+n);current->terminated=true;current->start(y);parseBody(true);current->branch(end);current->start(n);current->releaseInt64StorageProofLocals.clear();current->releaseZeroStartIntLocals.clear();if(matchWord("else")){parseBody(true);current->branch(end);}else current->branch(end);
        } else if(matchWord("else")){parseBody(true);current->branch(end);}else current->branch(end);
        current->start(end);
        current->releaseInt64StorageProofLocals.clear();
        current->releaseZeroStartIntLocals.clear();
    }
    void parseMatch() {
        take();
        NativeExpr selected=materialize(expression());
        expect(Kind::Colon,"match/switch basligi ':' ile bitmeli.");
        while(is(Kind::Newline))take();
        expect(Kind::Indent,"match/switch govdesi girintili olmali.");
        const std::string end=current->newLabel("match_end_");
        bool anyCase=false;
        bool hasDefault=false;
        while(!is(Kind::Dedent)&&!is(Kind::End)) {
            skipLines();
            if(is(Kind::Dedent)||is(Kind::End))break;
            if(!is(Kind::Identifier))
                throw CompileError(lineMessage(token().line,"match govdesinde case veya default bekleniyordu."));
            const std::string arm=canonicalWord(token().text);
            if(arm=="case"||arm=="when") {
                if(hasDefault)throw CompileError(lineMessage(token().line,"default/esle match blogunda son arm olmali."));
                take();
                NativeExpr caseValue=expression();
                NativeExpr comparison=binaryValue("==",selected,std::move(caseValue));
                const std::string condition=truthValue(std::move(comparison));
                expect(Kind::Colon,"case etiketi ':' ile bitmeli.");
                const std::string body=current->newLabel("match_case_");
                const std::string next=current->newLabel("match_next_");
                current->line("br i1 "+condition+", label %"+body+", label %"+next);
                current->terminated=true;
                current->start(body);
                parseBody(false);
                current->branch(end);
                current->start(next);
                anyCase=true;
                continue;
            }
            if(arm=="default"||arm=="else") {
                if(hasDefault)throw CompileError(lineMessage(token().line,"match blogunda yalnizca bir default/esle arm olabilir."));
                take();
                expect(Kind::Colon,"default/esle etiketi ':' ile bitmeli.");
                const std::string body=current->newLabel("match_default_");
                current->branch(body);
                current->start(body);
                parseBody(false);
                current->branch(end);
                hasDefault=true;
                continue;
            }
            throw CompileError(lineMessage(token().line,"match govdesinde case veya default bekleniyordu."));
        }
        expect(Kind::Dedent,"match/switch govdesi kapatilamadi.");
        if(!anyCase)throw CompileError(lineMessage(token().line,"match/switch en az bir case icermeli."));
        if(!hasDefault)current->branch(end);
        current->start(end);
        current->releaseInt64StorageProofLocals.clear();
        current->releaseZeroStartIntLocals.clear();
    }
    void parseTry() {
        take();
        const std::string errorSlot="%local"+std::to_string(current->local++);
        current->allocas<<"  "<<errorSlot<<" = alloca i8*\n";
        current->line("store i8* null, i8** "+errorSlot);
        const std::string catchLabel=current->newLabel("try_catch_");
        const std::string end=current->newLabel("try_end_");
        current->exceptionTargets.push_back({catchLabel,errorSlot,current->loops.size()});
        parseBody(true);
        current->exceptionTargets.pop_back();
        current->branch(end);
        if(!matchWord("catch")&&!matchWord("except"))
            throw CompileError(lineMessage(token().line,"try blogunu catch hataDegiskeni: blogu izlemeli."));
        std::string errorName;
        if(!is(Kind::Colon)) {
            Token errorToken=expectName("catch sonrasinda hata degiskeni bekleniyordu.");
            errorName=cppIdentifier(errorToken.text);
            if(current->locals.contains(errorName))
                throw CompileError(lineMessage(errorToken.line,"catch degiskeni mevcut yerel degiskeni golgeleyemez."));
        }
        expect(Kind::Colon,"catch blogu ':' ile bitmeli.");
        current->start(catchLabel);
        if(!errorName.empty()) {
            const std::string error=current->temp();
            current->line(error+" = load i8*, i8** "+errorSlot);
            envSet(current->env,errorName,error);
            current->dynamicLocals.insert(errorName);
        }
        parseBody(false);
        current->branch(end);
        current->start(end);
        current->releaseInt64StorageProofLocals.clear();
        current->releaseZeroStartIntLocals.clear();
    }
    // Fuse only the exact append/increment body; other loop shapes keep normal lowering.
    bool tryParseReleaseIntListAppendWhile() {
        if(!releaseOptimizations||!supportsReleaseRangeFusion||!word("while"))return false;
        std::size_t cursor=pos+1;
        const auto tokenAt=[&](std::size_t index)->const Token& {
            return tokens[std::min(index,tokens.size()-1)];
        };
        const auto skipNewlines=[&](std::size_t& index) {
            while(tokenAt(index).kind==Kind::Newline)++index;
        };
        if(tokenAt(cursor).kind!=Kind::Identifier)return false;
        const std::string indexName=cppIdentifier(tokenAt(cursor++).text);
        if(tokenAt(cursor++).kind!=Kind::Less)return false;
        bool negativeLimit=false;
        if(tokenAt(cursor).kind==Kind::Minus){negativeLimit=true;++cursor;}
        if(tokenAt(cursor).kind!=Kind::Number)return false;
        const std::string& limitText=tokenAt(cursor++).text;
        std::int64_t limit=0;
        const auto parsed=std::from_chars(limitText.data(),limitText.data()+limitText.size(),limit,10);
        if(parsed.ec!=std::errc{}||parsed.ptr!=limitText.data()+limitText.size())return false;
        if(negativeLimit) {
            if(limit==std::numeric_limits<std::int64_t>::min())return false;
            limit=-limit;
        }
        if(tokenAt(cursor++).kind!=Kind::Colon)return false;
        skipNewlines(cursor);
        if(tokenAt(cursor++).kind!=Kind::Indent)return false;
        if(tokenAt(cursor).kind!=Kind::Identifier)return false;
        const std::string listName=cppIdentifier(tokenAt(cursor++).text);
        if(tokenAt(cursor++).kind!=Kind::Dot||tokenAt(cursor).kind!=Kind::Identifier)return false;
        const std::string method=canonicalWord(tokenAt(cursor++).text);
        if(method!="add"&&method!="ekle")return false;
        if(tokenAt(cursor++).kind!=Kind::LParen||tokenAt(cursor).kind!=Kind::Identifier||
            cppIdentifier(tokenAt(cursor++).text)!=indexName||tokenAt(cursor++).kind!=Kind::RParen)
            return false;
        if(tokenAt(cursor++).kind!=Kind::Newline||tokenAt(cursor).kind!=Kind::Identifier||
            cppIdentifier(tokenAt(cursor++).text)!=indexName||tokenAt(cursor++).kind!=Kind::PlusAssign||
            tokenAt(cursor).kind!=Kind::Number||tokenAt(cursor++).text!="1")
            return false;
        if(tokenAt(cursor++).kind!=Kind::Newline)return false;
        skipNewlines(cursor);
        if(tokenAt(cursor++).kind!=Kind::Dedent)return false;

        const auto indexLocal=current->locals.find(indexName);
        const auto listSlot=current->listValueSlots.find(listName);
        const auto elementType=current->listElementTypes.find(listName);
        if(indexLocal==current->locals.end()||indexLocal->second.type!=NativeType::Int||
            indexLocal->second.bits!=64||indexLocal->second.isUnsigned||current->isConstLocal(indexName)||
            current->iterNativeIntSlots.contains(indexName)||current->iterValueSlots.contains(indexName)||
            current->iterNativeIntSlots.contains(listName)||current->iterValueSlots.contains(listName)||
            listSlot==current->listValueSlots.end()||elementType==current->listElementTypes.end()||
            canonicalWord(elementType->second)!="int")
            return false;

        pos=cursor;
        const std::string listPointer=current->temp();
        current->line(listPointer+" = load i8*, i8** "+listSlot->second);
        const std::string start=current->temp();
        current->line(start+" = load i64, i64* "+indexLocal->second.slot);
        const std::string final=scalarCall("i64","pts_list_add_i64_range_slot",
            "i8* "+listPointer+", i64 "+start+", i64 "+std::to_string(limit));
        current->line("store i64 "+final+", i64* "+indexLocal->second.slot);
        current->releaseInt64StorageProofLocals.erase(listName);
        current->releaseZeroStartIntLocals.erase(indexName);
        return true;
    }
    std::optional<ReleaseIntListAppendPlan> releaseIntListAppendWhilePlan() const {
        if(!releaseOptimizations||!supportsReleaseRangeFusion||!word("while"))return std::nullopt;
        std::size_t cursor=pos+1;
        const auto tokenAt=[&](std::size_t index)->const Token& {
            return tokens[std::min(index,tokens.size()-1)];
        };
        const auto skipNewlines=[&](std::size_t& index) {
            while(tokenAt(index).kind==Kind::Newline)++index;
        };
        if(tokenAt(cursor).kind!=Kind::Identifier)return std::nullopt;
        const std::string indexName=cppIdentifier(tokenAt(cursor++).text);
        if(tokenAt(cursor++).kind!=Kind::Less)return std::nullopt;
        bool negativeLimit=false;
        if(tokenAt(cursor).kind==Kind::Minus){negativeLimit=true;++cursor;}
        if(tokenAt(cursor).kind!=Kind::Number)return std::nullopt;
        const std::string& limitText=tokenAt(cursor++).text;
        std::int64_t limit=0;
        const auto parsed=std::from_chars(limitText.data(),limitText.data()+limitText.size(),limit,10);
        if(parsed.ec!=std::errc{}||parsed.ptr!=limitText.data()+limitText.size())return std::nullopt;
        if(negativeLimit) {
            if(limit==std::numeric_limits<std::int64_t>::min())return std::nullopt;
            limit=-limit;
        }
        if(tokenAt(cursor++).kind!=Kind::Colon)return std::nullopt;
        skipNewlines(cursor);
        if(tokenAt(cursor++).kind!=Kind::Indent)return std::nullopt;

        const auto indexLocal=current->locals.find(indexName);
        if(indexLocal==current->locals.end()||indexLocal->second.type!=NativeType::Int||
            indexLocal->second.bits!=64||indexLocal->second.isUnsigned||current->isConstLocal(indexName)||
            current->iterNativeIntSlots.contains(indexName)||current->iterValueSlots.contains(indexName))
            return std::nullopt;

        const auto numericExpression=[&](std::size_t begin,std::size_t end) {
            if(begin>=end)return false;
            int depth=0;
            for(std::size_t index=begin;index<end;++index) {
                const Token& part=tokenAt(index);
                switch(part.kind) {
                case Kind::Identifier: {
                    const std::string name=cppIdentifier(part.text);
                    const auto local=current->locals.find(name);
                    if(local==current->locals.end()||local->second.type!=NativeType::Int||
                        local->second.bits!=64||local->second.isUnsigned||
                        current->dynamicLocals.contains(name))return false;
                    break;
                }
                case Kind::Number:
                    if(part.text.empty()||!std::all_of(part.text.begin(),part.text.end(),
                        [](unsigned char ch){return ch>='0'&&ch<='9';}))return false;
                    break;
                case Kind::LParen: ++depth; break;
                case Kind::RParen: if(--depth<0)return false; break;
                case Kind::Plus: case Kind::Minus: case Kind::Star: case Kind::Slash:
                case Kind::Percent: case Kind::BitAnd: case Kind::BitOr: case Kind::BitXor:
                case Kind::ShiftLeft: case Kind::ShiftRight: case Kind::Tilde:
                    break;
                default: return false;
                }
            }
            return depth==0;
        };

        std::string listName;
        bool sawAppend=false;
        bool sawIndexIncrement=false;
        for(;;) {
            skipNewlines(cursor);
            if(tokenAt(cursor).kind==Kind::Dedent)break;
            const std::size_t begin=cursor;
            while(tokenAt(cursor).kind!=Kind::Newline&&tokenAt(cursor).kind!=Kind::Dedent&&
                tokenAt(cursor).kind!=Kind::End&&tokenAt(cursor).kind!=Kind::Indent)++cursor;
            const std::size_t end=cursor;
            if(begin==end||tokenAt(cursor).kind!=Kind::Newline)return std::nullopt;

            if(tokenAt(begin).kind==Kind::Identifier&&tokenAt(begin+1).kind==Kind::Dot&&
                tokenAt(begin+2).kind==Kind::Identifier&&
                (canonicalWord(tokenAt(begin+2).text)=="add"||canonicalWord(tokenAt(begin+2).text)=="ekle")&&
                tokenAt(begin+3).kind==Kind::LParen) {
                if(sawAppend)return std::nullopt;
                listName=cppIdentifier(tokenAt(begin).text);
                int depth=0;
                std::size_t close=end;
                for(std::size_t index=begin+3;index<end;++index) {
                    if(tokenAt(index).kind==Kind::LParen)++depth;
                    else if(tokenAt(index).kind==Kind::RParen&&--depth==0) {
                        close=index;
                        break;
                    }
                }
                if(close!=end-1||!numericExpression(begin+4,close))return std::nullopt;
                sawAppend=true;
            } else {
                if(tokenAt(begin).kind!=Kind::Identifier||begin+2>=end)return std::nullopt;
                const std::string target=cppIdentifier(tokenAt(begin).text);
                const Kind assignment=tokenAt(begin+1).kind;
                if(target==indexName) {
                    if(sawIndexIncrement||assignment!=Kind::PlusAssign||end!=begin+3||
                        tokenAt(begin+2).kind!=Kind::Number||tokenAt(begin+2).text!="1")
                        return std::nullopt;
                    sawIndexIncrement=true;
                } else {
                    const auto local=current->locals.find(target);
                    const bool supportedAssignment=assignment==Kind::Assign||assignment==Kind::PlusAssign||
                        assignment==Kind::MinusAssign||assignment==Kind::StarAssign||
                        assignment==Kind::SlashAssign||assignment==Kind::PercentAssign||
                        assignment==Kind::BitAndAssign||assignment==Kind::BitOrAssign||
                        assignment==Kind::BitXorAssign||assignment==Kind::ShiftLeftAssign||
                        assignment==Kind::ShiftRightAssign;
                    if(sawIndexIncrement||!supportedAssignment||local==current->locals.end()||
                        local->second.type!=NativeType::Int||local->second.bits!=64||
                        local->second.isUnsigned||current->isConstLocal(target)||
                        current->dynamicLocals.contains(target)||
                        !numericExpression(begin+2,end))return std::nullopt;
                }
            }
            ++cursor;
            if(sawIndexIncrement) {
                skipNewlines(cursor);
                if(tokenAt(cursor).kind!=Kind::Dedent)return std::nullopt;
            }
        }
        if(!sawAppend||!sawIndexIncrement||tokenAt(cursor).kind!=Kind::Dedent)return std::nullopt;
        const auto listSlot=current->listValueSlots.find(listName);
        const auto elementType=current->listElementTypes.find(listName);
        if(listSlot==current->listValueSlots.end()||elementType==current->listElementTypes.end()||
            canonicalWord(elementType->second)!="int"||current->isConstLocal(listName)||
            current->iterNativeIntSlots.contains(listName)||current->iterValueSlots.contains(listName))
            return std::nullopt;
        const bool guaranteedFastBuffer=current->loops.empty()&&
            current->releaseInt64StorageProofLocals.contains(listName)&&
            current->releaseZeroStartIntLocals.contains(indexName)&&
            limit>=1024&&limit<=16*1024*1024;
        return ReleaseIntListAppendPlan{
            indexName,listName,limit,indexLocal->second.slot,listSlot->second,guaranteedFastBuffer};
    }
    bool tryParseReleaseIntListSumFor(const std::string& itemName,const std::string& list,bool nativeIntIteration) {
        if(!releaseOptimizations||!nativeIntIteration||!is(Kind::Colon))return false;
        std::size_t cursor=pos;
        const auto tokenAt=[&](std::size_t index)->const Token& {
            return tokens[std::min(index,tokens.size()-1)];
        };
        const auto skipNewlines=[&](std::size_t& index) {
            while(tokenAt(index).kind==Kind::Newline)++index;
        };
        if(tokenAt(cursor++).kind!=Kind::Colon)return false;
        skipNewlines(cursor);
        if(tokenAt(cursor++).kind!=Kind::Indent||tokenAt(cursor).kind!=Kind::Identifier)return false;
        const std::string accumulatorName=cppIdentifier(tokenAt(cursor++).text);
        if(tokenAt(cursor++).kind!=Kind::PlusAssign||tokenAt(cursor).kind!=Kind::Identifier||
            cppIdentifier(tokenAt(cursor++).text)!=itemName)return false;
        std::int64_t multiplier=1;
        if(tokenAt(cursor).kind==Kind::Star) {
            ++cursor;
            bool negative=false;
            if(tokenAt(cursor).kind==Kind::Minus){negative=true;++cursor;}
            if(tokenAt(cursor).kind!=Kind::Number)return false;
            std::string factorText=negative?"-":"";
            factorText+=tokenAt(cursor++).text;
            const auto parsed=std::from_chars(factorText.data(),factorText.data()+factorText.size(),multiplier,10);
            if(parsed.ec!=std::errc{}||parsed.ptr!=factorText.data()+factorText.size())return false;
        }
        if(tokenAt(cursor++).kind!=Kind::Newline)return false;
        skipNewlines(cursor);
        if(tokenAt(cursor++).kind!=Kind::Dedent)return false;
        const auto accumulator=current->locals.find(accumulatorName);
        if(accumulatorName==itemName||accumulator==current->locals.end()||
            accumulator->second.type!=NativeType::Int||accumulator->second.bits!=64||
            accumulator->second.isUnsigned||current->isConstLocal(accumulatorName)||
            current->dynamicLocals.contains(accumulatorName)||
            current->iterNativeIntSlots.contains(accumulatorName)||
            current->iterValueSlots.contains(accumulatorName)||
            current->locals.contains(itemName)||current->iterNativeIntSlots.contains(itemName)||
            current->iterValueSlots.contains(itemName))
            return false;

        pos=cursor;
        const std::string envValueCacheSlot="%local"+std::to_string(current->local++);
        current->allocas<<"  "<<envValueCacheSlot<<" = alloca i8*\n";
        current->line("store i8* null, i8** "+envValueCacheSlot);
        const std::string sum=scalarCall("i64","pts_list_sum_i64_slot",
            "i8* "+list+", i8* "+current->env+", "+cstrArg(itemName)+", i8** "+envValueCacheSlot);
        std::string contribution=sum;
        if(multiplier!=1) {
            contribution=current->temp();
            current->line(contribution+" = mul"+std::string(releaseOverflowUndefined?" nsw":"")+
                " i64 "+sum+", "+std::to_string(multiplier));
        }
        const std::string previous=current->temp();
        current->line(previous+" = load i64, i64* "+accumulator->second.slot);
        const std::string result=current->temp();
        current->line(result+" = add"+std::string(releaseOverflowUndefined?" nsw":"")+" i64 "+previous+", "+contribution);
        current->line("store i64 "+result+", i64* "+accumulator->second.slot);
        current->dynamicLocals.insert(itemName);
        return true;
    }
    std::optional<std::pair<std::string,std::string>> releaseFixedArrayLoopBoundsProof() const {
        if(!releaseOptimizations||!word("while"))return std::nullopt;
        // Only a fresh zero-based counter with one fixed-array write and a unit increment is proven.
        const auto tokenAt=[&](std::size_t index)->const Token& {
            return tokens[std::min(index,tokens.size()-1)];
        };
        std::size_t cursor=pos+1;
        if(tokenAt(cursor).kind!=Kind::Identifier)return std::nullopt;
        const std::string indexName=cppIdentifier(tokenAt(cursor++).text);
        if(tokenAt(cursor++).kind!=Kind::Less||tokenAt(cursor).kind!=Kind::Number)return std::nullopt;
        std::int64_t limit=0;
        const std::string& limitText=tokenAt(cursor++).text;
        const auto parsed=std::from_chars(limitText.data(),limitText.data()+limitText.size(),limit,10);
        if(parsed.ec!=std::errc{}||parsed.ptr!=limitText.data()+limitText.size()||limit<0)
            return std::nullopt;
        if(tokenAt(cursor++).kind!=Kind::Colon)return std::nullopt;
        while(tokenAt(cursor).kind==Kind::Newline)++cursor;
        if(tokenAt(cursor++).kind!=Kind::Indent||tokenAt(cursor).kind!=Kind::Identifier)
            return std::nullopt;
        const std::string arrayName=cppIdentifier(tokenAt(cursor++).text);
        if(tokenAt(cursor++).kind!=Kind::LBracket||tokenAt(cursor).kind!=Kind::Identifier||
            cppIdentifier(tokenAt(cursor++).text)!=indexName||tokenAt(cursor++).kind!=Kind::RBracket||
            tokenAt(cursor++).kind!=Kind::Assign||tokenAt(cursor).kind!=Kind::Number)
            return std::nullopt;
        ++cursor;
        if(tokenAt(cursor++).kind!=Kind::Newline||tokenAt(cursor).kind!=Kind::Identifier||
            cppIdentifier(tokenAt(cursor++).text)!=indexName||tokenAt(cursor++).kind!=Kind::PlusAssign||
            tokenAt(cursor).kind!=Kind::Number||tokenAt(cursor++).text!="1"||
            tokenAt(cursor++).kind!=Kind::Newline)
            return std::nullopt;
        while(tokenAt(cursor).kind==Kind::Newline)++cursor;
        if(tokenAt(cursor++).kind!=Kind::Dedent)return std::nullopt;
        const auto indexLocal=current->locals.find(indexName);
        const auto fixedArray=current->fixedArrays.find(arrayName);
        if(indexLocal==current->locals.end()||indexLocal->second.type!=NativeType::Int||
            indexLocal->second.bits!=64||indexLocal->second.isUnsigned||current->isConstLocal(indexName)||
            fixedArray==current->fixedArrays.end()||fixedArray->second.elementType!=NativeType::Int||
            static_cast<std::uint64_t>(limit)>fixedArray->second.length)
            return std::nullopt;

        std::size_t previousEnd=pos;
        while(previousEnd>0&&tokenAt(previousEnd-1).kind==Kind::Newline)--previousEnd;
        std::size_t previousStart=previousEnd;
        while(previousStart>0&&tokenAt(previousStart-1).kind!=Kind::Newline&&
            tokenAt(previousStart-1).kind!=Kind::Indent&&tokenAt(previousStart-1).kind!=Kind::Dedent)
            --previousStart;
        if(tokenAt(previousStart).kind!=Kind::Identifier||canonicalWord(tokenAt(previousStart).text)!="int"||
            tokenAt(previousStart+1).kind!=Kind::Identifier||
            cppIdentifier(tokenAt(previousStart+1).text)!=indexName||
            tokenAt(previousStart+2).kind!=Kind::Assign||tokenAt(previousStart+3).kind!=Kind::Number||
            tokenAt(previousStart+3).text!="0"||tokenAt(previousStart+4).kind!=Kind::Newline)
            return std::nullopt;
        return std::pair<std::string,std::string>{indexName,arrayName};
    }
    void parseWhile() {
        if(tryParseReleaseIntListAppendWhile())return;
        const auto appendPlan=releaseIntListAppendWhilePlan();
        const auto boundsProof=releaseFixedArrayLoopBoundsProof();
        std::string appendListPointer;
        std::string appendStart;
        std::string appendBaseSlot;
        std::string appendCursorSlot;
        if(appendPlan) {
            appendListPointer=current->temp();
            current->line(appendListPointer+" = load i8*, i8** "+appendPlan->listSlot);
            appendStart=current->temp();
            current->line(appendStart+" = load i64, i64* "+appendPlan->indexSlot);
            appendCursorSlot="%local"+std::to_string(current->local++);
            current->allocas<<"  "<<appendCursorSlot<<" = alloca i64*\n";
            const std::string appendBuffer=current->temp();
            current->line(appendBuffer+" = call i64* @pts_list_i64_append_prepare_slot(i8* "+
                appendListPointer+", i64 "+appendStart+", i64 "+std::to_string(appendPlan->limit)+")");
            current->line("store i64* "+appendBuffer+", i64** "+appendCursorSlot);
        }
        take();
        const std::string conditionLabel=current->newLabel("while_cond_");
        const std::string bodyLabel=current->newLabel("while_body_");
        const std::string endLabel=current->newLabel("while_end_");
        current->branch(conditionLabel);
        current->start(conditionLabel);
        const std::string condition=truthValue(expression());
        current->line("br i1 "+condition+", label %"+bodyLabel+", label %"+endLabel);
        current->terminated=true;
        current->start(bodyLabel);
        current->loops.push_back({endLabel,conditionLabel,createLoopMetadata()});
        const auto previousAppend=activeReleaseIntListAppend;
        if(appendPlan)
            activeReleaseIntListAppend=ActiveReleaseIntListAppend{
                appendPlan->listName,appendCursorSlot,appendPlan->guaranteedFastBuffer};
        std::string boundsProofKey;
        bool insertedBoundsProof=false;
        if(boundsProof) {
            boundsProofKey=boundsProof->second+"\n"+boundsProof->first;
            insertedBoundsProof=current->releaseBoundsSafeArrayIndices.insert(boundsProofKey).second;
        }
        parseBody(true);
        activeReleaseIntListAppend=previousAppend;
        current->releaseInt64StorageProofLocals.clear();
        current->releaseZeroStartIntLocals.clear();
        if(insertedBoundsProof)current->releaseBoundsSafeArrayIndices.erase(boundsProofKey);
        current->branch(conditionLabel);
        current->loops.pop_back();
        current->start(endLabel);
    }
    bool releaseNativeIntLoopBodySafe(const std::string& itemName) const {
        if(!releaseOptimizations||!is(Kind::Colon))return false;
        std::size_t cursor=pos;
        const auto tokenAt=[&](std::size_t index)->const Token& {
            return tokens[std::min(index,tokens.size()-1)];
        };
        if(tokenAt(cursor++).kind!=Kind::Colon)return false;
        while(tokenAt(cursor).kind==Kind::Newline)++cursor;
        if(tokenAt(cursor++).kind!=Kind::Indent)return false;
        for(;tokenAt(cursor).kind!=Kind::End;++cursor) {
            const Token& currentToken=tokenAt(cursor);
            if(currentToken.kind==Kind::Indent)return false;
            if(currentToken.kind==Kind::Dedent)return true;
            if(currentToken.kind==Kind::Dot||currentToken.kind==Kind::LBracket)return false;
            if(currentToken.kind!=Kind::Identifier)continue;
            if(tokenAt(cursor+1).kind==Kind::LParen)return false;
            if(cppIdentifier(currentToken.text)!=itemName)continue;
            const Kind next=tokenAt(cursor+1).kind;
            if(next==Kind::Assign||next==Kind::PlusAssign||next==Kind::MinusAssign||
                next==Kind::StarAssign||next==Kind::SlashAssign||next==Kind::PercentAssign||
                next==Kind::BitAndAssign||next==Kind::BitOrAssign||next==Kind::BitXorAssign||
                next==Kind::ShiftLeftAssign||next==Kind::ShiftRightAssign)return false;
        }
        return false;
    }
    void parseRangeFor(const Token& item,const std::string& itemName,NativeExpr first,NativeExpr limit) {
        first=materialize(std::move(first));
        limit=materialize(std::move(limit));
        if((first.type!=NativeType::Int&&first.type!=NativeType::Dynamic)||
           (limit.type!=NativeType::Int&&limit.type!=NativeType::Dynamic))
            throw CompileError(lineMessage(item.line,"Aralik dongusu sinirlari tam sayi olmali."));
        const std::string startValue=convertValue(std::move(first),NativeType::Int,64,false);
        const std::string endValue=convertValue(std::move(limit),NativeType::Int,64,false);
        std::string slot;
        const auto existing=current->locals.find(itemName);
        if(existing!=current->locals.end()) {
            if(existing->second.type!=NativeType::Int)
                throw CompileError(lineMessage(item.line,"Aralik dongusu degiskeni tam sayi yereli olmali."));
            slot=existing->second.slot;
        } else {
            slot=current->addLocal(itemName,NativeType::Int,64,false,"i64");
        }
        current->dynamicLocals.erase(itemName);
        current->line("store i64 "+startValue+", i64* "+slot);
        const std::string condition=current->newLabel("for_range_cond_");
        const std::string body=current->newLabel("for_range_body_");
        const std::string step=current->newLabel("for_range_step_");
        const std::string end=current->newLabel("for_range_end_");
        current->branch(condition);
        current->start(condition);
        const std::string index=current->temp();
        current->line(index+" = load i64, i64* "+slot);
        const std::string hasNext=current->temp();
        current->line(hasNext+" = icmp slt i64 "+index+", "+endValue);
        current->line("br i1 "+hasNext+", label %"+body+", label %"+end);
        current->terminated=true;
        current->start(body);
        current->loops.push_back({end,step,createLoopMetadata()});
        parseBody(true);
        current->branch(step);
        current->loops.pop_back();
        current->start(step);
        const std::string currentValue=current->temp();
        current->line(currentValue+" = load i64, i64* "+slot);
        const std::string next=current->temp();
        current->line(next+" = add nsw i64 "+currentValue+", 1");
        current->line("store i64 "+next+", i64* "+slot);
        current->branch(condition);
        current->start(end);
    }
    void parseFor(bool eachPrefix=false) {
        current->releaseInt64StorageProofLocals.clear();
        current->releaseZeroStartIntLocals.clear();
        if(!eachPrefix) take();
        matchWord("each");
        Token item=expectName("Dongu degiskeni bekleniyordu.");
        if(!matchWord("in")) throw CompileError(lineMessage(token().line,"for dongusunde in/icin bekleniyordu."));
        const std::string itemName=cppIdentifier(item.text);
        if(current->isConstLocal(itemName)) throw CompileError(lineMessage(item.line,"Dongu degiskeni const yerel degiskeni golgeleyemez: "+itemName));
        if(matchWord("range")) {
            expect(Kind::LParen,"range(...) icinde '(' bekleniyordu.");
            NativeExpr first=expression();
            expect(Kind::Comma,"range(start, end) icinde ',' bekleniyordu.");
            NativeExpr limit=expression();
            expect(Kind::RParen,"range(...) icinde ')' bekleniyordu.");
            parseRangeFor(item,itemName,std::move(first),std::move(limit));
            return;
        }
        NativeExpr first=expression();
        if(match(Kind::Range)) {
            NativeExpr limit=expression();
            parseRangeFor(item,itemName,std::move(first),std::move(limit));
            return;
        }
        NativeExpr listExpression=std::move(first);
        const bool nativeIntIteration=canonicalWord(listExpression.collectionElementType)=="int";
        std::string list=valueOf(std::move(listExpression));
        const bool colon=is(Kind::Colon);
        const bool useNativeIntIteration=nativeIntIteration&&!current->locals.contains(itemName);
        if(tryParseReleaseIntListSumFor(itemName,list,useNativeIntIteration))return;
        const std::string iter=call(useNativeIntIteration?"pts_iter_begin_i64":"pts_iter_begin","i8* "+list);
        const bool directNativeIntIteration=useNativeIntIteration&&releaseNativeIntLoopBodySafe(itemName);
        const std::string itemSlot="%local"+std::to_string(current->local++);
        current->allocas<<"  "<<itemSlot<<" = alloca "<<(useNativeIntIteration?"i64":"i8*")<<"\n";
        const std::string envValueCacheSlot="%local"+std::to_string(current->local++);
        current->allocas<<"  "<<envValueCacheSlot<<" = alloca i8*\n";
        current->line("store i8* null, i8** "+envValueCacheSlot);
        if(directNativeIntIteration) {
            const std::string dataSlot="%local"+std::to_string(current->local++);
            const std::string countSlot="%local"+std::to_string(current->local++);
            const std::string startSlot="%local"+std::to_string(current->local++);
            const std::string rangeSlot="%local"+std::to_string(current->local++);
            const std::string fastSlot="%local"+std::to_string(current->local++);
            const std::string indexSlot="%local"+std::to_string(current->local++);
            const std::string hadItemSlot="%local"+std::to_string(current->local++);
            current->allocas<<"  "<<dataSlot<<" = alloca i64*\n";
            current->allocas<<"  "<<countSlot<<" = alloca i64\n";
            current->allocas<<"  "<<startSlot<<" = alloca i64\n";
            current->allocas<<"  "<<rangeSlot<<" = alloca i1\n";
            current->allocas<<"  "<<fastSlot<<" = alloca i1\n";
            current->allocas<<"  "<<indexSlot<<" = alloca i64\n";
            current->allocas<<"  "<<hadItemSlot<<" = alloca i1\n";
            const std::string fastView=current->temp();
            current->line(fastView+" = call i1 @pts_list_i64_fast_view(i8* "+list+
                ", i64** "+dataSlot+", i64* "+countSlot+", i64* "+startSlot+
                ", i1* "+rangeSlot+")");
            current->line("store i1 "+fastView+", i1* "+fastSlot);
            current->line("store i64 0, i64* "+indexSlot);
            current->line("store i1 false, i1* "+hadItemSlot);
            const std::string cond=current->newLabel("for_direct_cond_");
            const std::string fastCond=current->newLabel("for_direct_fast_cond_");
            const std::string slowCond=current->newLabel("for_direct_slow_cond_");
            const std::string fastValue=current->newLabel("for_direct_fast_value_");
            const std::string rangeValue=current->newLabel("for_direct_range_value_");
            const std::string arrayValue=current->newLabel("for_direct_array_value_");
            const std::string body=current->newLabel("for_direct_body_");
            const std::string end=current->newLabel("for_direct_end_");
            const std::string publish=current->newLabel("for_direct_publish_");
            const std::string finish=current->newLabel("for_direct_finish_");
            current->branch(cond);
            current->start(cond);
            const std::string fastMode=current->temp();
            current->line(fastMode+" = load i1, i1* "+fastSlot);
            current->line("br i1 "+fastMode+", label %"+fastCond+", label %"+slowCond);
            current->terminated=true;
            current->start(fastCond);
            const std::string index=current->temp();
            current->line(index+" = load i64, i64* "+indexSlot);
            const std::string count=current->temp();
            current->line(count+" = load i64, i64* "+countSlot);
            const std::string hasFast=current->temp();
            current->line(hasFast+" = icmp slt i64 "+index+", "+count);
            current->line("br i1 "+hasFast+", label %"+fastValue+", label %"+end);
            current->terminated=true;
            current->start(slowCond);
            const std::string hasSlow=current->temp();
            current->line(hasSlow+" = call i1 @pts_iter_next_env_i64(i8* "+iter+", i8* "+
                current->env+", "+cstrArg(itemName)+", i8** "+envValueCacheSlot+
                ", i64* "+itemSlot+")");
            current->line("br i1 "+hasSlow+", label %"+body+", label %"+end);
            current->terminated=true;
            current->start(fastValue);
            const std::string isRange=current->temp();
            current->line(isRange+" = load i1, i1* "+rangeSlot);
            current->line("br i1 "+isRange+", label %"+rangeValue+", label %"+arrayValue);
            current->terminated=true;
            current->start(rangeValue);
            const std::string rangeStart=current->temp();
            current->line(rangeStart+" = load i64, i64* "+startSlot);
            const std::string rangeItem=current->temp();
            current->line(rangeItem+" = add i64 "+rangeStart+", "+index);
            current->line("store i64 "+rangeItem+", i64* "+itemSlot);
            const std::string rangeNext=current->temp();
            current->line(rangeNext+" = add i64 "+index+", 1");
            current->line("store i64 "+rangeNext+", i64* "+indexSlot);
            current->branch(body);
            current->start(arrayValue);
            const std::string data=current->temp();
            current->line(data+" = load i64*, i64** "+dataSlot);
            const std::string elementPointer=current->temp();
            current->line(elementPointer+" = getelementptr i64, i64* "+data+", i64 "+index);
            const std::string arrayItem=current->temp();
            current->line(arrayItem+" = load i64, i64* "+elementPointer);
            current->line("store i64 "+arrayItem+", i64* "+itemSlot);
            const std::string arrayNext=current->temp();
            current->line(arrayNext+" = add i64 "+index+", 1");
            current->line("store i64 "+arrayNext+", i64* "+indexSlot);
            current->branch(body);
            current->start(body);
            current->line("store i1 true, i1* "+hadItemSlot);
            current->dynamicLocals.insert(itemName);
            current->iterValueSlots.erase(itemName);
            current->iterNativeIntSlots[itemName]=itemSlot;
            current->iterNativeIntEnvCacheSlots[itemName]=envValueCacheSlot;
            current->loops.push_back({end,cond,createLoopMetadata(),iter});
            parseBody(colon);
            current->branch(cond);
            current->loops.pop_back();
            current->iterNativeIntSlots.erase(itemName);
            current->iterNativeIntEnvCacheSlots.erase(itemName);
            current->start(end);
            const std::string hadItem=current->temp();
            current->line(hadItem+" = load i1, i1* "+hadItemSlot);
            current->line("br i1 "+hadItem+", label %"+publish+", label %"+finish);
            current->terminated=true;
            current->start(publish);
            const std::string finalItem=current->temp();
            current->line(finalItem+" = load i64, i64* "+itemSlot);
            current->line("call void @pts_iter_publish_i64(i8* "+current->env+", "+
                cstrArg(itemName)+", i8** "+envValueCacheSlot+", i64 "+finalItem+")");
            current->branch(finish);
            current->start(finish);
            current->line("call void @pts_iter_end(i8* "+iter+")");
            current->releaseInt64StorageProofLocals.clear();
            current->releaseZeroStartIntLocals.clear();
            return;
        }
        const std::string cond=current->newLabel("for_cond_"), body=current->newLabel("for_body_"), end=current->newLabel("for_end_");
        current->branch(cond);
        current->start(cond);
        const std::string has=current->temp();
        std::string itemValue;
        if(useNativeIntIteration)
            current->line(has+" = call i1 @pts_iter_next_env_i64(i8* "+iter+", i8* "+current->env+", "+cstrArg(itemName)+", i8** "+envValueCacheSlot+", i64* "+itemSlot+")");
        else {
            itemValue=call("pts_iter_next_env","i8* "+iter+", i8* "+current->env+", "+cstrArg(itemName)+", i8** "+envValueCacheSlot);
            current->line(has+" = icmp ne i8* "+itemValue+", null");
        }
        current->line("br i1 "+has+", label %"+body+", label %"+end);
        current->terminated=true;
        current->start(body);
        current->dynamicLocals.insert(itemName);
        if(useNativeIntIteration) {
            current->iterValueSlots.erase(itemName);
            current->iterNativeIntSlots[itemName]=itemSlot;
            current->iterNativeIntEnvCacheSlots[itemName]=envValueCacheSlot;
        } else {
            current->line("store i8* "+itemValue+", i8** "+itemSlot);
            current->iterNativeIntSlots.erase(itemName);
            current->iterNativeIntEnvCacheSlots.erase(itemName);
            current->iterValueSlots[itemName]=itemSlot;
        }
        current->loops.push_back({end,cond,createLoopMetadata(),iter});
        parseBody(colon);
        current->branch(cond);
        current->loops.pop_back();
        if(useNativeIntIteration) {
            current->iterNativeIntSlots.erase(itemName);
            current->iterNativeIntEnvCacheSlots.erase(itemName);
        } else if(const auto slot=current->iterValueSlots.find(itemName);slot!=current->iterValueSlots.end()&&slot->second==itemSlot)
            current->iterValueSlots.erase(slot);
        current->start(end);
        current->line("call void @pts_iter_end(i8* "+iter+")");
        current->releaseInt64StorageProofLocals.clear();
        current->releaseZeroStartIntLocals.clear();
    }
    void parseEach() {
        current->releaseInt64StorageProofLocals.clear();
        current->releaseZeroStartIntLocals.clear();
        take();
        Token item=expectName("Dongu degiskeni bekleniyordu.");
        if(!matchWord("in")) throw CompileError(lineMessage(token().line,"'her' dongusunde 'icin' bekleniyordu."));
        NativeExpr listExpression=expression();
        const bool nativeIntIteration=canonicalWord(listExpression.collectionElementType)=="int";
        std::string list=valueOf(std::move(listExpression));
        const std::string itemName=cppIdentifier(item.text);
        if(current->isConstLocal(itemName)) throw CompileError(lineMessage(item.line,"Dongu degiskeni const yerel degiskeni golgeleyemez: "+itemName));
        const bool useNativeIntIteration=nativeIntIteration&&!current->locals.contains(itemName);
        const std::string iter=call(useNativeIntIteration?"pts_iter_begin_i64":"pts_iter_begin","i8* "+list);
        const std::string itemSlot="%local"+std::to_string(current->local++);
        current->allocas<<"  "<<itemSlot<<" = alloca "<<(useNativeIntIteration?"i64":"i8*")<<"\n";
        const std::string envValueCacheSlot="%local"+std::to_string(current->local++);
        current->allocas<<"  "<<envValueCacheSlot<<" = alloca i8*\n";
        current->line("store i8* null, i8** "+envValueCacheSlot);
        const std::string cond=current->newLabel("each_cond_"), body=current->newLabel("each_body_"), end=current->newLabel("each_end_");
        current->branch(cond);
        current->start(cond);
        const std::string has=current->temp();
        std::string itemValue;
        if(useNativeIntIteration)
            current->line(has+" = call i1 @pts_iter_next_env_i64(i8* "+iter+", i8* "+current->env+", "+cstrArg(itemName)+", i8** "+envValueCacheSlot+", i64* "+itemSlot+")");
        else {
            itemValue=call("pts_iter_next_env","i8* "+iter+", i8* "+current->env+", "+cstrArg(itemName)+", i8** "+envValueCacheSlot);
            current->line(has+" = icmp ne i8* "+itemValue+", null");
        }
        current->line("br i1 "+has+", label %"+body+", label %"+end);
        current->terminated=true;
        current->start(body);
        current->dynamicLocals.insert(itemName);
        if(useNativeIntIteration) {
            current->iterValueSlots.erase(itemName);
            current->iterNativeIntSlots[itemName]=itemSlot;
            current->iterNativeIntEnvCacheSlots[itemName]=envValueCacheSlot;
        } else {
            current->line("store i8* "+itemValue+", i8** "+itemSlot);
            current->iterNativeIntSlots.erase(itemName);
            current->iterNativeIntEnvCacheSlots.erase(itemName);
            current->iterValueSlots[itemName]=itemSlot;
        }
        current->loops.push_back({end,cond,createLoopMetadata(),iter});
        parseBody(false);
        current->branch(cond);
        current->loops.pop_back();
        if(useNativeIntIteration) {
            current->iterNativeIntSlots.erase(itemName);
            current->iterNativeIntEnvCacheSlots.erase(itemName);
        } else if(const auto slot=current->iterValueSlots.find(itemName);slot!=current->iterValueSlots.end()&&slot->second==itemSlot)
            current->iterValueSlots.erase(slot);
        current->start(end);
        current->line("call void @pts_iter_end(i8* "+iter+")");
        current->releaseInt64StorageProofLocals.clear();
        current->releaseZeroStartIntLocals.clear();
    }    void parseMainFlow() { const Token name=take();addFunction(modulePrefix.empty()?"main":"main_flow",{},false,false,NativeType::Dynamic,64,false,name.line); }
    static int compileTimeIntegerPrecedence(Kind kind) {
        if(kind==Kind::Plus||kind==Kind::Minus)return 1;
        if(kind==Kind::Star||kind==Kind::Slash||kind==Kind::Percent)return 2;
        return 0;
    }
    static std::int64_t parseCompileTimeIntegerExpression(
        const std::vector<Token>& tokens,std::size_t& cursor,int minPrecedence=1) {
        const auto tokenAt=[&](std::size_t index)->const Token& {
            return tokens[std::min(index,tokens.size()-1)];
        };
        const auto parsePrimary=[&]() -> std::int64_t {
            const Token& current=tokenAt(cursor);
            if(current.kind==Kind::Plus||current.kind==Kind::Minus) {
                const bool negative=current.kind==Kind::Minus;
                ++cursor;
                const std::int64_t value=parseCompileTimeIntegerExpression(tokens,cursor,3);
                if(negative&&value==std::numeric_limits<std::int64_t>::min())
                    throw CompileError(lineMessage(current.line,"Derleme zamani tamsayi ifadesi tasiyor."));
                return negative?-value:value;
            }
            if(current.kind==Kind::LParen) {
                ++cursor;
                const std::int64_t value=parseCompileTimeIntegerExpression(tokens,cursor);
                if(tokenAt(cursor).kind!=Kind::RParen)
                    throw CompileError(lineMessage(tokenAt(cursor).line,"Derleme zamani ifadesinde ')' bekleniyordu."));
                ++cursor;
                return value;
            }
            if(current.kind!=Kind::Number||current.text.find_first_of(".eE")!=std::string::npos)
                throw CompileError(lineMessage(current.line,"Sabit dizi boyutu yalnizca tam sayi sabit ifadelerinden olusabilir."));
            std::int64_t value=0;
            const auto parsed=std::from_chars(current.text.data(),current.text.data()+current.text.size(),value,10);
            if(parsed.ec!=std::errc{}||parsed.ptr!=current.text.data()+current.text.size())
                throw CompileError(lineMessage(current.line,"Derleme zamani tamsayi sabiti gecersiz veya tasiyor."));
            ++cursor;
            return value;
        };
        std::int64_t left=parsePrimary();
        while(true) {
            const Kind operation=tokenAt(cursor).kind;
            const int precedence=compileTimeIntegerPrecedence(operation);
            if(precedence<minPrecedence||precedence==0)break;
            const Token operatorToken=tokenAt(cursor++);
            const std::int64_t right=parseCompileTimeIntegerExpression(tokens,cursor,precedence+1);
            std::int64_t result=0;
            if(operation==Kind::Plus) {
                if((right>0&&left>std::numeric_limits<std::int64_t>::max()-right)||
                   (right<0&&left<std::numeric_limits<std::int64_t>::min()-right))
                    throw CompileError(lineMessage(operatorToken.line,"Derleme zamani tamsayi ifadesi tasiyor."));
                result=left+right;
            } else if(operation==Kind::Minus) {
                if((right<0&&left>std::numeric_limits<std::int64_t>::max()+right)||
                   (right>0&&left<std::numeric_limits<std::int64_t>::min()+right))
                    throw CompileError(lineMessage(operatorToken.line,"Derleme zamani tamsayi ifadesi tasiyor."));
                result=left-right;
            } else if(operation==Kind::Star) {
                const auto max=std::numeric_limits<std::int64_t>::max();
                const auto min=std::numeric_limits<std::int64_t>::min();
                bool overflow=false;
                if(left>0)overflow=right>0?left>max/right:right<min/left;
                else if(left<0)overflow=right>0?left<min/right:(right<0&&right<max/left);
                if(overflow)throw CompileError(lineMessage(operatorToken.line,"Derleme zamani tamsayi ifadesi tasiyor."));
                result=left*right;
            } else {
                if(right==0)
                    throw CompileError(lineMessage(operatorToken.line,"Derleme zamani tamsayi ifadesinde sifira bolme."));
                if(left==std::numeric_limits<std::int64_t>::min()&&right==-1)
                    throw CompileError(lineMessage(operatorToken.line,"Derleme zamani tamsayi ifadesi tasiyor."));
                result=operation==Kind::Slash?left/right:left%right;
            }
            left=result;
        }
        return left;
    }
    void parseDeclaration() {
        const bool isConst=matchWord("const");
        const std::string declaredType=parseType();
        const std::optional<NativeFunctionSignature> declaredFunctionSignature=parsedFunctionTypeSignature;
        std::optional<std::size_t> fixedArrayLength;
        if(match(Kind::LBracket)) {
            const Token length=token();
            std::size_t cursor=pos;
            const std::int64_t parsed=parseCompileTimeIntegerExpression(tokens,cursor);
            if(cursor>=tokens.size()||tokens[cursor].kind!=Kind::RBracket) {
                const int errorLine=cursor<tokens.size()?tokens[cursor].line:length.line;
                throw CompileError(lineMessage(errorLine,"Sabit dizi boyutunda beklenmeyen ifade."));
            }
            pos=cursor;
            if(parsed<=0||parsed>8192)
                throw CompileError(lineMessage(length.line,"Sabit dizi boyutu 1 ile 8192 arasinda olmali."));
            fixedArrayLength=static_cast<std::size_t>(parsed);
            expect(Kind::RBracket,"Sabit dizi boyutundan sonra ']' bekleniyordu.");
        }
        Token name=expectName("Degisken adi bekleniyordu.");
        const std::string variable=cppIdentifier(name.text);
        if(current!=&initFunction&&current->isConstLocal(variable))
            throw CompileError(lineMessage(name.line,"const yerel degisken golgelenemez veya yeniden tanimlanamaz: "+variable));
        // ben yaptım opencode - 2026-11-11 - sabit dizi baslatma ve const korumasi
        if(fixedArrayLength) {
            if(current==&initFunction)
                throw CompileError(lineMessage(name.line,"Sabit diziler yalnizca fonksiyon icinde tanimlanabilir."));
            const NativeType elementType=valueType(declaredType);
            if(elementType!=NativeType::Int&&elementType!=NativeType::Float&&elementType!=NativeType::Bool)
                throw CompileError(lineMessage(name.line,"Sabit dizi elemanlari int/uint, float/double veya bool olmali."));
            if(current->locals.contains(variable)||current->fixedArrays.contains(variable)||
               current->dynamicLocals.contains(variable)||current->nativeStructLocals.contains(variable))
                throw CompileError(lineMessage(name.line,"Ayni adla baska bir yerel bildirim zaten var: "+variable));
            const IntegerTypeInfo integer=integerTypeInfo(declaredType);
            const int bits=integer.valid?integer.bits:64;
            const bool isUnsigned=integer.valid&&integer.isUnsigned;
            const bool hasInitializer=match(Kind::Assign);
            std::vector<std::string> elements;
            if(hasInitializer) {
                expect(Kind::LBracket,"Sabit dizi baslaticisi '[' ile baslamali.");
                if(!is(Kind::RBracket)) {
                    while(true) {
                        elements.push_back(fixedArrayInitializerElement(elementType,bits,isUnsigned,elements.size()));
                        if(!is(Kind::RBracket)&&!is(Kind::Comma))
                            throw CompileError(lineMessage(token().line,"Sabit dizi baslaticisinda yalnizca derleme zamaninda sabit scalar degerler kullanilabilir."));
                        if(!match(Kind::Comma)) break;
                        if(is(Kind::RBracket))
                            throw CompileError(lineMessage(token().line,"Sabit dizi baslaticisinda sondaki virgul desteklenmiyor."));
                    }
                }
                expect(Kind::RBracket,"Sabit dizi baslaticisi ']' ile kapanmali.");
                if(elements.size()!=*fixedArrayLength)
                    throw CompileError(lineMessage(name.line,"Sabit dizi baslaticisi tam "+std::to_string(*fixedArrayLength)+" eleman icermeli; "+std::to_string(elements.size())+" eleman verildi."));
            } else if(isConst) {
                throw CompileError(lineMessage(name.line,"const sabit dizi ilk degerle baslatilmalidir."));
            }
            const std::string elementLLVM=llvmType(elementType,bits);
            const std::string arrayLLVM="["+std::to_string(*fixedArrayLength)+" x "+elementLLVM+"]";
            const std::string slot="%local"+std::to_string(current->local++);
            const std::size_t elementBytes=elementType==NativeType::Bool?1:
                elementType==NativeType::Float?(elementLLVM=="float"?4u:8u):
                std::max<std::size_t>(1,static_cast<std::size_t>((bits+7)/8));
            const bool cacheAlign=releaseOptimizations&&
                *fixedArrayLength>=((64+elementBytes-1)/elementBytes);
            current->allocas<<"  "<<slot<<" = alloca "<<arrayLLVM;
            if(cacheAlign)current->allocas<<", align 64";
            current->allocas<<'\n';
            if(hasInitializer) {
                for(std::size_t i=0;i<elements.size();++i) {
                    const std::string pointer=current->temp();
                    current->line(pointer+" = getelementptr inbounds "+arrayLLVM+", "+arrayLLVM+"* "+slot+", i64 0, i64 "+std::to_string(i));
                    current->line("store "+elementLLVM+" "+elements[i]+", "+elementLLVM+"* "+pointer);
                }
            } else {
                current->line("store "+arrayLLVM+" zeroinitializer, "+arrayLLVM+"* "+slot);
            }
            current->fixedArrays.emplace(variable,NativeFixedArray{slot,elementType,bits,isUnsigned,*fixedArrayLength});
            current->staticObjectTypes.erase(variable);
            current->dynamicLocals.erase(variable);
            if(isConst)current->constBindings.insert(variable);
            endLine();
            return;
        }
        NativeExpr initial{NativeExpr::Kind::Value,"null",{}, {}};
        const bool hasInitial=match(Kind::Assign);
        if(hasInitial)initial=expression();
        std::string resolvedStructType=declaredType;
        if(!modulePrefix.empty()&&structDefinitions.contains(modulePrefix+"."+resolvedStructType))
            resolvedStructType=modulePrefix+"."+resolvedStructType;
        auto declaredStruct=structDefinitions.find(resolvedStructType);
        const bool structInitializer=hasInitial && (initial.kind==NativeExpr::Kind::StructValue || initial.structInstance);
        if(structInitializer || declaredStruct!=structDefinitions.end()) {
            if(isConst&&current==&initFunction)
                throw CompileError(lineMessage(name.line,"Dosya duzeyinde const struct degeri bu surumde desteklenmiyor."));
            if(structInitializer && declaredType!="auto" && declaredType!=initial.name &&
               !(initial.structInstance && declaredType==initial.structInstance->typeName))
                throw CompileError(lineMessage(name.line,"Struct atamasinda turler uyusmuyor."));
            if(declaredStruct!=structDefinitions.end() && hasInitial &&
               !(initial.kind==NativeExpr::Kind::StructValue && initial.name==resolvedStructType) &&
               !(initial.structInstance && initial.structInstance->typeName==resolvedStructType))
                throw CompileError(lineMessage(name.line,"Struct atamasinda turler uyusmuyor."));
            if(declaredStruct==structDefinitions.end() && !structInitializer)
                throw CompileError(lineMessage(name.line,"Struct degiskeni ilk degerle baslatilmali."));
            if(structInitializer) {
                const bool clone=initial.kind==NativeExpr::Kind::Variable;
                auto instance=copyStructValue(initial,clone);
                instance->temporary=false;
                current->nativeStructLocals[variable]=std::move(instance);
            } else {
                NativeExpr typeExpr{NativeExpr::Kind::StructType,{},resolvedStructType,{}};
                NativeExpr instance=invoke(std::move(typeExpr),{});
                instance.structInstance->temporary=false;
                current->nativeStructLocals[variable]=std::move(instance.structInstance);
            }
            current->staticObjectTypes.erase(variable);
            if(isConst)current->constBindings.insert(variable);
            endLine();
            return;
        }
        if(isConst&&!hasInitial)
            throw CompileError(lineMessage(name.line,"const degisken ilk degerle baslatilmalidir."));
        NativeType type=valueType(declaredType);
        std::string resolvedClassType=declaredType;
        if(!modulePrefix.empty()&&classNames.contains(modulePrefix+"."+resolvedClassType))
            resolvedClassType=modulePrefix+"."+resolvedClassType;
        const bool declaredClassType=classNames.contains(resolvedClassType);
        if(declaredClassType&&hasInitial&&!initial.staticClass.empty()&&
           initial.staticClass!=resolvedClassType)
            throw CompileError(lineMessage(name.line,"Sinif degiskeni turu ile ilk degerinin sinifi uyusmuyor."));
        const auto declaredInteger=integerTypeInfo(declaredType);
        int bits=declaredInteger.valid?declaredInteger.bits:64;
        bool isUnsigned=declaredInteger.valid&&declaredInteger.isUnsigned;
        if(declaredType=="auto" && hasInitial) {
            NativeExpr candidate=materialize(initial);
            if(candidate.kind==NativeExpr::Kind::Value && candidate.type!=NativeType::Dynamic) {
                initial=std::move(candidate);type=initial.type;bits=initial.bits;isUnsigned=initial.isUnsigned;
            }
        }
        if(type==NativeType::Function) {
            if(current==&initFunction)
                throw CompileError(lineMessage(name.line,"Function yerelleri yalnizca fonksiyon govdesinde tanimlanabilir."));
            if(!hasInitial)
                throw CompileError(lineMessage(name.line,"Function degiskeni bir fonksiyonla baslatilmalidir."));
            initial=materialize(std::move(initial));
            if(initial.kind!=NativeExpr::Kind::Value||initial.type!=NativeType::Function)
                throw CompileError(lineMessage(name.line,"Function degiskenine yalnizca fonksiyon adresi atanabilir."));
            if(declaredFunctionSignature&&(!initial.hasFunctionSignature||
                functionSignatureKey(*declaredFunctionSignature)!=functionSignatureKey(initial.functionSignature)))
                throw CompileError(lineMessage(name.line,"Function degiskeninin imzasi atanan fonksiyonla uyusmuyor veya dogrulanamiyor."));
            const std::string slot=current->addLocal(variable,NativeType::Function,64,false,"i8*");
            current->line("store i8* "+initial.value+", i8** "+slot);
            auto& local=current->locals.at(variable);
            if(declaredFunctionSignature) {
                local.functionSignature=*declaredFunctionSignature;
                local.hasFunctionSignature=true;
            } else if(initial.hasFunctionSignature) {
                local.functionSignature=initial.functionSignature;
                local.hasFunctionSignature=true;
            }
            if(isConst)current->constBindings.insert(variable);
            current->dynamicLocals.erase(variable);
            current->staticObjectTypes.erase(variable);
            endLine();
            return;
        }
        if(type!=NativeType::Dynamic && current!=&initFunction) {
            const std::string llvmTypeName=llvmType(type,bits);
            const std::string slot=current->addLocal(variable,type,bits,isUnsigned,llvmTypeName);
            const std::string value=hasInitial?convertValue(initial,type,bits,isUnsigned):(type==NativeType::Int?"0":type==NativeType::Float?"0.0":"false");
            current->line("store "+llvmTypeName+" "+value+", "+llvmTypeName+"* "+slot);
        } else if(type==NativeType::Dynamic && current!=&initFunction && hasInitial && !initial.staticClass.empty() &&
                  (!declaredClassType||initial.staticClass==resolvedClassType)) {
            // Keep both `auto x = Type()` and `Type x = Type()` on the cached native-data path.
            const std::string value=valueOf(initial);
            const std::string dataSlot=current->addPointerDataLocal(variable);
            const std::string data=scalarCall("i8*","pts_native_data","i8* "+value);
            envSet(current->env,variable,value);
            current->line("store i8* "+data+", i8** "+dataSlot);
        } else {
            std::string value;
            if(type!=NativeType::Dynamic) {
                const std::string raw=hasInitial?convertValue(initial,type,bits,isUnsigned):(type==NativeType::Int?"0":type==NativeType::Float?"0.0":"false");
                value=valueOf(NativeExpr{NativeExpr::Kind::Value,raw,{}, {},type,bits,isUnsigned});
            } else value=hasInitial?valueOf(initial):call("pts_null","");
            envSet(current->env,variable,value);
        }
        if(type==NativeType::Dynamic&&hasInitial&&valueType(initial.collectionElementType)==NativeType::Int)
            cacheListValueSlot(variable,current->env);
        if(hasInitial&&!initial.staticClass.empty())current->staticObjectTypes[variable]=initial.staticClass;
        else current->staticObjectTypes.erase(variable);
        if(current==&initFunction) {
            globalNames.insert(variable);
            if(isConst)globalConstNames.insert(variable);
        } else if(isConst)current->constBindings.insert(variable);
        if(type==NativeType::Dynamic)current->dynamicLocals.insert(variable);
        else current->dynamicLocals.erase(variable);
        current->releaseInt64StorageProofLocals.erase(variable);
        if(type==NativeType::Dynamic&&hasInitial&&initial.nativeInt64StorageCreated)
            current->releaseInt64StorageProofLocals.insert(variable);
        current->releaseZeroStartIntLocals.erase(variable);
        if(type==NativeType::Int&&bits==64&&!isUnsigned&&hasInitial&&
           initial.kind==NativeExpr::Kind::Value&&initial.value=="0")
            current->releaseZeroStartIntLocals.insert(variable);
        if(hasInitial&&!initial.collectionElementType.empty())current->listElementTypes[variable]=initial.collectionElementType;
        else current->listElementTypes.erase(variable);
        endLine();
    }
    void parseSimple() {
        if(startsDeclaration()){parseDeclaration();return;}
        if(matchWord("throw")||matchWord("raise")) {
            if(is(Kind::Newline)||is(Kind::Dedent)||is(Kind::End))
                throw CompileError(lineMessage(token().line,"throw/raise sonrasinda bir hata degeri bekleniyordu."));
            const std::string value=valueOf(expression());
            if(current->exceptionTargets.empty()) {
                callVoid("pts_exception_set","i8* "+value);
                for(auto loop=current->loops.rbegin();loop!=current->loops.rend();++loop)
                    if(!loop->iteratorHandle.empty())
                        current->line("call void @pts_iter_end(i8* "+loop->iteratorHandle+")");
                const std::string returnType=llvmType(current->returnType,current->returnBits);
                const std::string emptyValue=current->returnType==NativeType::Int?"0":
                    current->returnType==NativeType::Float?"0.0":
                    current->returnType==NativeType::Bool?"false":"null";
                current->line("ret "+returnType+" "+emptyValue);
                current->terminated=true;
            } else {
                const auto& target=current->exceptionTargets.back();
                current->line("store i8* "+value+", i8** "+target.errorSlot);
                for(std::size_t i=current->loops.size();i>target.loopDepth;--i) {
                    const auto& loop=current->loops[i-1];
                    if(!loop.iteratorHandle.empty())
                        current->line("call void @pts_iter_end(i8* "+loop.iteratorHandle+")");
                }
                current->branch(target.catchLabel);
            }
            endLine();
            return;
        }
        if(matchWord("break")){if(current->loops.empty())throw CompileError(lineMessage(token().line,"break dongu icinde olmali."));current->branch(current->loops.back().breakLabel);endLine();return;}
        if(matchWord("continue")){if(current->loops.empty())throw CompileError(lineMessage(token().line,"continue dongu icinde olmali."));current->branch(current->loops.back().continueLabel);endLine();return;}
        if(matchWord("return")){
            const bool hasActiveIterators=std::any_of(current->loops.begin(),current->loops.end(),
                [](const FunctionContext::LoopTarget& loop){return !loop.iteratorHandle.empty();});
            if(current->directNative) {
                const std::string type=llvmType(current->returnType,current->returnBits);
                const bool hasValue=!is(Kind::Newline)&&!is(Kind::Dedent)&&!is(Kind::End);
                const std::string result=hasValue
                    ? (current->returnType==NativeType::Dynamic?valueOf(expression()):
                        convertValue(expression(),current->returnType,current->returnBits,current->returnUnsigned))
                    : current->returnType==NativeType::Int?"0":current->returnType==NativeType::Float?"0.0":
                        current->returnType==NativeType::Bool?"false":"null";
                if(current->returnType==NativeType::Dynamic&&hasValue&&hasActiveIterators) {
                    const std::string owned=call("pts_box_copy","i8* "+result);
                    for(auto loop=current->loops.rbegin();loop!=current->loops.rend();++loop)
                        if(!loop->iteratorHandle.empty())
                            current->line("call void @pts_iter_end(i8* "+loop->iteratorHandle+")");
                    current->line("ret "+type+" "+owned);
                } else {
                    for(auto loop=current->loops.rbegin();loop!=current->loops.rend();++loop)
                        if(!loop->iteratorHandle.empty())
                            current->line("call void @pts_iter_end(i8* "+loop->iteratorHandle+")");
                    current->line("ret "+type+" "+result);
                }
            } else {
                std::string result="null";
                const bool hasValue=!is(Kind::Newline)&&!is(Kind::Dedent)&&!is(Kind::End);
                if(hasValue)result=valueOf(expression());
                if(hasValue&&hasActiveIterators)result=call("pts_box_copy","i8* "+result);
                if(!current->pinnedBoxSlots.empty()) {
                    if(hasValue)result=call("pts_box_copy","i8* "+result);
                    current->releasePinnedBoxes();
                }
                for(auto loop=current->loops.rbegin();loop!=current->loops.rend();++loop)
                    if(!loop->iteratorHandle.empty())
                        current->line("call void @pts_iter_end(i8* "+loop->iteratorHandle+")");
                current->line("ret i8* "+result);
            }
            current->terminated=true;endLine();return;
        }
        NativeExpr lhs=expression();std::string assign;
        if(is(Kind::Assign)||is(Kind::PlusAssign)||is(Kind::MinusAssign)||is(Kind::StarAssign)||is(Kind::SlashAssign)||is(Kind::PercentAssign)||is(Kind::BitAndAssign)||is(Kind::BitOrAssign)||is(Kind::BitXorAssign)||is(Kind::ShiftLeftAssign)||is(Kind::ShiftRightAssign)){
            Token op=take();
            assign=op.kind==Kind::Assign?"=":op.kind==Kind::PlusAssign?"+":op.kind==Kind::MinusAssign?"-":op.kind==Kind::StarAssign?"*":op.kind==Kind::SlashAssign?"/":op.kind==Kind::PercentAssign?"%":op.kind==Kind::BitAndAssign?"&":op.kind==Kind::BitOrAssign?"|":op.kind==Kind::BitXorAssign?"^":op.kind==Kind::ShiftLeftAssign?"<<":">>";
            if(lhs.kind==NativeExpr::Kind::Variable&&current->fixedArrays.contains(lhs.name))
                throw CompileError(lineMessage(op.line,"Sabit dizi degiskeninin tamamina atama yapilamaz; eleman indisi kullanin."));
            if(lhs.kind==NativeExpr::Kind::Variable&&current->isConstLocal(lhs.name))
                throw CompileError(lineMessage(op.line,"const ile tanimlanan yerel degiskene atama yapilamaz: "+lhs.name));
            // ben yaptım opencode - 2026-11-11 - sabit dizi baslatma ve const korumasi
            // ben yaptım codex - REJECT: Dosya duzeyi const, ayni isimdeki yerel sabit diziyi maskeleyince fixedArrays kontrol edilmiyor; yerel yazma yanlislikla reddediliyor.
            if(lhs.kind==NativeExpr::Kind::Member&&!lhs.baseName.empty()&&
               current->fixedArrays.contains(lhs.baseName)&&current->isConstLocal(lhs.baseName))
                throw CompileError(lineMessage(op.line,"const sabit dizi elemanina atama yapilamaz: "+lhs.baseName));
            if(lhs.kind==NativeExpr::Kind::Member&&!lhs.baseName.empty()&&current->isConstLocal(lhs.baseName))
                throw CompileError(lineMessage(op.line,"const ile tanimlanan degerin alani degistirilemez: "+lhs.baseName+"."+lhs.name));
            if(lhs.kind==NativeExpr::Kind::Variable&&globalConstNames.contains(lhs.name)) {
                const bool shadowed=current!=&initFunction&&
                    (current->locals.contains(lhs.name)||current->dynamicLocals.contains(lhs.name)||
                     current->nativeStructLocals.contains(lhs.name)||current->nativeObjectDataLocals.contains(lhs.name));
                if(!shadowed)
                    throw CompileError(lineMessage(op.line,"Dosya duzeyindeki const degiskene atama yapilamaz: "+lhs.name));
            }
            if(lhs.kind==NativeExpr::Kind::Member&&!lhs.baseName.empty()&&globalConstNames.contains(lhs.baseName)) {
                const bool shadowed=current!=&initFunction&&
                    (current->locals.contains(lhs.baseName)||current->dynamicLocals.contains(lhs.baseName)||
                     current->fixedArrays.contains(lhs.baseName)||
                     current->nativeStructLocals.contains(lhs.baseName)||current->nativeObjectDataLocals.contains(lhs.baseName));
                if(!shadowed)
                    throw CompileError(lineMessage(op.line,"Dosya duzeyindeki const degerin alani degistirilemez: "+lhs.baseName+"."+lhs.name));
            }
        }
        if(!assign.empty()){
            const auto lhsKind=lhs.kind;const std::string lhsName=lhs.name,lhsOwner=lhs.owner;const int lhsFieldIndex=lhs.fieldIndex;NativeExpr rhsExpr=materialize(expression());
            if(lhsKind==NativeExpr::Kind::Variable) {
                current->releaseInt64StorageProofLocals.erase(lhsName);
                current->releaseZeroStartIntLocals.erase(lhsName);
                auto nativeDataLocal=current->nativeObjectDataLocals.find(lhsName);
                if(nativeDataLocal!=current->nativeObjectDataLocals.end() && assign=="=") {
                    const std::string value=valueOf(rhsExpr);
                    envSet(current->env,lhsName,value);
                    current->dynamicLocals.insert(lhsName);
                    if(!rhsExpr.staticClass.empty()) {
                        const std::string data=scalarCall("i8*","pts_native_data","i8* "+value);
                        current->line("store i8* "+data+", i8** "+nativeDataLocal->second);
                        current->staticObjectTypes[lhsName]=rhsExpr.staticClass;
                    } else {
                        current->line("store i8* null, i8** "+nativeDataLocal->second);
                        current->staticObjectTypes.erase(lhsName);
                    }
                    endLine();
                    return;
                }
                auto structLocal=current->nativeStructLocals.find(lhsName);
                if(structLocal!=current->nativeStructLocals.end()) {
                    if(!(rhsExpr.kind==NativeExpr::Kind::StructValue || rhsExpr.structInstance) ||
                       !rhsExpr.structInstance || rhsExpr.structInstance->typeName!=structLocal->second->typeName)
                        throw CompileError(lineMessage(token().line,"Struct atamasinda ayni struct turu gerekli."));
                    if(rhsExpr.kind==NativeExpr::Kind::Variable) {
                        auto definition=structDefinitions.find(structLocal->second->typeName);
                        for(const auto& field:definition->second) {
                            auto& destination=structLocal->second->fields.at(field.name);
                            const auto& source=rhsExpr.structInstance->fields.at(field.name);
                            const std::string type=llvmType(field.type,field.bits),value=current->temp();
                            current->line(value+" = load "+type+", "+type+"* "+source.slot);
                            current->line("store "+type+" "+value+", "+type+"* "+destination.slot);
                        }
                    } else structLocal->second=rhsExpr.structInstance;
                    current->staticObjectTypes.erase(lhsName);
                    endLine();
                    return;
                }
                if((rhsExpr.kind==NativeExpr::Kind::StructValue || rhsExpr.structInstance) && rhsExpr.structInstance) {
                    current->nativeStructLocals[lhsName]=copyStructValue(rhsExpr,rhsExpr.kind==NativeExpr::Kind::Variable);
                    current->nativeStructLocals[lhsName]->temporary=false;
                    current->staticObjectTypes.erase(lhsName);
                    endLine();
                    return;
                }
                auto local=current->locals.find(lhsName);
                if(local!=current->locals.end()) {
                    if(local->second.type==NativeType::Function) {
                        if(assign!="=")
                            throw CompileError(lineMessage(token().line,"Function degiskenlerinde yalnizca '=' atamasi kullanilabilir."));
                        if(rhsExpr.kind!=NativeExpr::Kind::Value||rhsExpr.type!=NativeType::Function)
                            throw CompileError(lineMessage(token().line,"Function degiskenine yalnizca fonksiyon adresi atanabilir."));
                        if(local->second.hasFunctionSignature&&(!rhsExpr.hasFunctionSignature||
                            functionSignatureKey(local->second.functionSignature)!=functionSignatureKey(rhsExpr.functionSignature)))
                            throw CompileError(lineMessage(token().line,"Function atamasinda fonksiyon imzalari uyusmuyor veya dogrulanamiyor."));
                        if(!local->second.hasFunctionSignature&&rhsExpr.hasFunctionSignature) {
                            local->second.functionSignature=rhsExpr.functionSignature;
                            local->second.hasFunctionSignature=true;
                        }
                        current->line("store i8* "+rhsExpr.value+", i8** "+local->second.slot);
                        current->dynamicLocals.erase(lhsName);
                        current->staticObjectTypes.erase(lhsName);
                        endLine();
                        return;
                    }
                    NativeExpr assigned=std::move(rhsExpr);
                    if(assign!="=")assigned=binaryValue(assign,NativeExpr{NativeExpr::Kind::Variable,{},lhsName,{}},std::move(assigned));
                    const std::string type=llvmType(local->second.type,local->second.bits);
                    const std::string value=convertValue(std::move(assigned),local->second.type,local->second.bits,local->second.isUnsigned);
                    if(local->second.pinnedBox) {
                        current->line("call void @pts_box_pin(i8* "+value+")");
                        const std::string previous=current->temp();
                        current->line(previous+" = load i8*, i8** "+local->second.slot);
                        current->line("call void @pts_box_unpin(i8* "+previous+")");
                    }
                    current->line("store "+type+" "+value+", "+type+"* "+local->second.slot);
                } else if(const auto iterIntSlot=current->iterNativeIntSlots.find(lhsName);iterIntSlot!=current->iterNativeIntSlots.end()) {
                    NativeExpr assigned=std::move(rhsExpr);
                    if(assign!="=")assigned=binaryValue(assign,NativeExpr{NativeExpr::Kind::Variable,{},lhsName,{}},std::move(assigned));
                    const std::string value=convertValue(std::move(assigned),NativeType::Int,64,false);
                    current->line("store i64 "+value+", i64* "+iterIntSlot->second);
                    const std::string boxed=call("pts_int","i64 "+value);
                    const auto envCacheSlot=current->iterNativeIntEnvCacheSlots.find(lhsName);
                    if(envCacheSlot!=current->iterNativeIntEnvCacheSlots.end())
                        callVoid("pts_env_set_iter_slot","i8* "+current->env+", "+cstrArg(lhsName)+", i8* "+boxed+", i8** "+envCacheSlot->second);
                    else
                        callVoid("pts_env_set","i8* "+current->env+", "+cstrArg(lhsName)+", i8* "+boxed);
                } else if(current!=&initFunction && assign=="=" && rhsExpr.kind==NativeExpr::Kind::Value && rhsExpr.type!=NativeType::Dynamic) {
                    const NativeType type=rhsExpr.type;const std::string llvmTypeName=llvmType(type,rhsExpr.bits);const std::string slot=current->addLocal(lhsName,type,rhsExpr.bits,rhsExpr.isUnsigned,llvmTypeName);
                    current->line("store "+llvmTypeName+" "+rhsExpr.value+", "+llvmTypeName+"* "+slot);
                } else {
                    std::string rhs=valueOf(rhsExpr);
                    if(assign!="="){std::string old=valueOf(lhs);rhs=call("pts_binary",cstrArg(assign)+", i8* "+old+", i8* "+rhs);}
                    envSet(current->env,lhsName,rhs);
                    if(current==&initFunction)globalNames.insert(lhsName);
                    if(assign=="="&&valueType(rhsExpr.collectionElementType)==NativeType::Int)
                        cacheListValueSlot(lhsName,current->env);
                    if(assign=="="&&!rhsExpr.collectionElementType.empty())current->listElementTypes[lhsName]=rhsExpr.collectionElementType;
                    else current->listElementTypes.erase(lhsName);
                    current->dynamicLocals.insert(lhsName);
                }
                if(assign=="="&&!rhsExpr.staticClass.empty())current->staticObjectTypes[lhsName]=rhsExpr.staticClass;
                else current->staticObjectTypes.erase(lhsName);
            } else if(lhsKind==NativeExpr::Kind::Member) {
                if((lhsFieldIndex==-2 || lhsFieldIndex==-3) && lhs.type!=NativeType::Dynamic) {
                    NativeExpr assigned=std::move(rhsExpr);
                    if(assign!="=")assigned=binaryValue(assign,materialize(lhs),std::move(assigned));
                    const std::string type=llvmType(lhs.type,lhs.bits);
                    const std::string value=convertValue(std::move(assigned),lhs.type,lhs.bits,lhs.isUnsigned);
                    current->line("store "+type+" "+value+", "+type+"* "+lhsOwner);
                } else if(lhsFieldIndex>=0 && lhs.type!=NativeType::Dynamic) {
                    NativeExpr assigned=std::move(rhsExpr);
                    if(assign!="=")assigned=binaryValue(assign,materialize(lhs),std::move(assigned));
                    std::string nativeValue=convertValue(std::move(assigned),lhs.type,lhs.bits,lhs.isUnsigned);
                    if(lhs.type==NativeType::Int) {
                        if(lhs.bits<64) {
                            const std::string wide=current->temp();
                            current->line(wide+" = "+std::string(lhs.isUnsigned?"zext ":"sext ")+llvmType(NativeType::Int,lhs.bits)+" "+nativeValue+" to i64");
                            nativeValue=wide;
                        }
                        callVoid(lhs.isUnsigned?"pts_set_member_u64":"pts_set_member_i64","i8* "+lhsOwner+", i64 "+std::to_string(lhsFieldIndex)+", i64 "+nativeValue);
                    } else if(lhs.type==NativeType::Float)
                        callVoid("pts_set_member_f64","i8* "+lhsOwner+", i64 "+std::to_string(lhsFieldIndex)+", double "+nativeValue);
                    else if(lhs.type==NativeType::Bool)
                        callVoid("pts_set_member_bool","i8* "+lhsOwner+", i64 "+std::to_string(lhsFieldIndex)+", i1 "+nativeValue);
                } else {
                    std::string rhs=valueOf(rhsExpr);
                    if(assign!="="){std::string old=valueOf(lhs);rhs=call("pts_binary",cstrArg(assign)+", i8* "+old+", i8* "+rhs);}
                    if(lhsFieldIndex>=0)callVoid("pts_set_member_index","i8* "+lhsOwner+", i64 "+std::to_string(lhsFieldIndex)+", i8* "+rhs);
                    else callVoid("pts_set_member","i8* "+lhsOwner+", "+cstrArg(lhsName)+", i8* "+rhs);
                }
            } else if(lhsKind==NativeExpr::Kind::Index) {
                std::string rhs=valueOf(rhsExpr);
                if(assign!="="){std::string old=valueOf(lhs);rhs=call("pts_binary",cstrArg(assign)+", i8* "+old+", i8* "+rhs);}
                callVoid("pts_index_set","i8* "+lhsOwner+", i8* "+lhsName+", i8* "+rhs);
            } else throw CompileError(lineMessage(token().line,"Atama solinda degisken veya alan bekleniyordu."));
        } else { (void)valueOf(lhs); }
        endLine();
    }
    void statement() {
        current->sourceLine=token().line;
        if(word("import")){parseImport();return;}if(word("configure")){parseConfigure();return;}if(word("class")){parseClass();return;}if(word("struct")){parseStruct();return;}if(word("process")){parseProcess();return;}if(word("action")){parseAction();return;}if(word("fn")){parseFunction();return;}if(word("main_flow")){parseMainFlow();return;}if(word("if")){parseIf();return;}if(word("match")||word("switch")){parseMatch();return;}if(word("try")){parseTry();return;}if(word("while")){parseWhile();return;}if(word("for")){parseFor();return;}if(word("each")){parseEach();return;}parseSimple();
    }
    static const char* declarations() {
        return R"IR(declare void @pts_bootstrap()
declare i8* @pts_env_create(i8*, i8*)
declare i8* @pts_global_env()
declare void @pts_env_set(i8*, i8*, i8*)
declare void @pts_env_set_iter_slot(i8*, i8*, i8*, i8**)
declare i8* @pts_env_get(i8*, i8*)
declare i8* @pts_env_value_slot(i8*, i8*)
declare i8* @pts_env_list_value(i8*, i8*)
declare i8* @pts_arg(i8**, i32)
declare void @pts_box_pin(i8*)
declare void @pts_box_unpin(i8*)
declare void @pts_env_destroy(i8*) nounwind
declare i8* @pts_box_copy(i8*)
declare i64 @pts_as_int(i8*) nounwind readonly willreturn
declare i64 @pts_as_uint(i8*) nounwind readonly willreturn
declare double @pts_as_float(i8*) nounwind readonly willreturn
declare i1 @pts_as_bool(i8*) nounwind readonly willreturn
declare i64 @pts_int_div(i64, i64) nounwind readonly willreturn
declare i64 @pts_int_mod(i64, i64) nounwind readonly willreturn
declare i64 @pts_uint_div(i64, i64) nounwind readonly willreturn
declare i64 @pts_uint_mod(i64, i64) nounwind readonly willreturn
declare i8* @pts_null()
declare i8* @pts_int(i64)
declare i8* @pts_uint(i64)
declare i8* @pts_float(double)
declare i8* @pts_bool(i1)
declare i8* @pts_string(i8*)
declare i8* @pts_color(i8*)
declare i8* @pts_color_call(i8*, i8**, i32)
declare i64 @pts_color_count() nounwind readonly willreturn
declare i64 @pts_color_generated_count()
declare i8* @pts_binary(i8*, i8*, i8*)
declare i8* @pts_unary(i8*, i8*)
declare i1 @pts_truthy(i8*) nounwind readonly willreturn
declare i8* @pts_to_string(i8*)
declare i8* @pts_get_member(i8*, i8*)
declare void @pts_set_member(i8*, i8*, i8*)
declare i8* @pts_get_member_index(i8*, i64)
declare void @pts_set_member_index(i8*, i64, i8*)
declare i64 @pts_get_member_i64(i8*, i64)
declare i64 @pts_get_member_u64(i8*, i64)
declare double @pts_get_member_f64(i8*, i64)
declare i1 @pts_get_member_bool(i8*, i64)
declare void @pts_set_member_i64(i8*, i64, i64)
declare void @pts_set_member_u64(i8*, i64, i64)
declare void @pts_set_member_f64(i8*, i64, double)
declare void @pts_set_member_bool(i8*, i64, i1)
declare i8* @pts_list_new(i1)
declare i8* @pts_list_new_i64(i1)
declare void @pts_list_add_i64(i8*, i64)
declare void @pts_list_add_i64_slot(i8*, i64)
declare i64 @pts_list_add_i64_range_slot(i8*, i64, i64)
declare i64* @pts_list_i64_append_prepare_slot(i8*, i64, i64)
declare i64 @pts_list_size_i64_slot(i8*)
declare i1 @pts_list_i64_fast_view(i8*, i64**, i64*, i64*, i1*)
declare i8* @pts_index_get(i8*, i8*)
declare void @pts_index_set(i8*, i8*, i8*)
declare void @pts_array_bounds_fail(i64, i64) noreturn
declare i8* @pts_iter_begin(i8*)
declare i8* @pts_iter_begin_i64(i8*)
declare void @pts_iter_end(i8*)
declare i8* @pts_iter_next(i8*)
declare i8* @pts_iter_next_env(i8*, i8*, i8*, i8**)
declare i1 @pts_iter_next_env_i64(i8*, i8*, i8*, i8**, i64*)
declare void @pts_iter_publish_i64(i8*, i8*, i8**, i64)
declare i64 @pts_list_sum_i64_slot(i8*, i8*, i8*, i8**)
declare void @pts_register_function(i8*, i8*)
declare void @pts_register_class(i8*)
declare void @pts_class_field(i8*, i8*, i8*, i32, i1, i32)
declare i8* @pts_native_data(i8*) nounwind readonly willreturn
declare void @pts_register_method(i8*, i8*, i8*)
declare i8* @pts_make(i8*, i8**, i32)
declare i32 @pts_main_exit_code(i8*)
declare void @pts_exception_set(i8*)
declare i1 @pts_exception_pending()
declare i8* @pts_exception_take()
declare i8* @pts_call_global(i8*, i8*, i8**, i32)
declare i8* @pts_call_method(i8*, i8*, i8**, i32)
declare i8* @pts_engine_call(i8*, i8**, i32)
declare i8* @pts_engine3d_call(i8*, i8**, i32)
declare i8* @pts_ui_call(i8*, i8**, i32)
declare i8* @pts_file_call(i8*, i8**, i32)
declare i8* @pts_console_call(i8*, i8**, i32)
declare i8* @pts_math_call(i8*, i8**, i32)
declare double @llvm.fabs.f64(double)
declare double @llvm.sin.f64(double)
declare double @llvm.cos.f64(double)
declare double @llvm.sqrt.f64(double)
declare double @llvm.exp.f64(double)
declare double @llvm.log.f64(double)
declare double @llvm.log10.f64(double)
declare double @llvm.floor.f64(double)
declare double @llvm.ceil.f64(double)
declare double @llvm.round.f64(double)
declare double @llvm.pow.f64(double, double)
declare double @tan(double)
declare double @asin(double)
declare double @acos(double)
declare double @atan(double)
declare double @atan2(double, double)
declare i8* @pts_system_call(i8*, i8**, i32)
declare i8* @pts_string_call(i8*, i8**, i32)
; ben yaptim opencode - 2026-11-14 - stdlib runtime bildirimi
declare i8* @pts_stdlib_call(i8*, i8*, i8**, i32)
declare i8* @pts_random_call(i8*, i8**, i32)
declare i8* @pts_arena_call(i8*, i8**, i32)
declare i8* @pts_call_namespace(i8*, i8*, i8**, i32)
declare void @pts_print(i8**, i32)
)IR";
    }
public:
    NativeIRParser(std::vector<Token> input, fs::path path, bool releaseMode, bool debugMode, bool testExecutionMode)
        : tokens(std::move(input)), sourcePath(path), primarySourcePath(std::move(path)),
          releaseOverflowUndefined(releaseMode), debugInfoEnabled(debugMode), testMode(testExecutionMode) {
        releaseOptimizations = releaseMode;
        current=&initFunction;initFunction.start("entry");initFunction.env="%global";
        if(debugInfoEnabled) {
            primaryDebugFileId=debugFile(primarySourcePath);
            debugCompileUnitId=nextDebugMetadataId++;
            debugMetadata<<'!'<<debugCompileUnitId
                <<" = distinct !DICompileUnit(language: DW_LANG_C_plus_plus_14, file: !"
                <<primaryDebugFileId
                <<", producer: \"PRCYTERAS\", isOptimized: "<<(releaseMode?"true":"false")
                <<", runtimeVersion: 0, emissionKind: FullDebug)\n";
        }
    }
    std::string createLoopMetadata() {
        if (!releaseOptimizations) return {};
        const unsigned loopId = nextLoopMetadataId;
        nextLoopMetadataId += 3;
        loopMetadata << "!" << loopId << " = distinct !{!" << loopId << ", !" << loopId + 1
                     << ", !" << loopId + 2 << "}\n";
        loopMetadata << "!" << loopId + 1 << " = !{!\"llvm.loop.vectorize.enable\", i1 true}\n";
        loopMetadata << "!" << loopId + 2 << " = !{!\"llvm.loop.interleave.count\", i32 4}\n";
        return "!" + std::to_string(loopId);
    }
    const std::unordered_set<std::string>& usedStandardLibraryModules() const {
        return usedStdlibModules;
    }
    std::string parse(bool windowed, const std::string& targetTriple = "x86_64-w64-windows-gnu") {
        supportsReleaseRangeFusion=targetTriple!="aarch64-linux-android";
        preloadConfiguredScalars();
        while(!is(Kind::End)){skipLines();if(is(Kind::End))break;if(is(Kind::Indent)||is(Kind::Dedent))throw CompileError(lineMessage(token().line,"Beklenmeyen girinti."));statement();}
        if(!mainSymbol.empty()){}
        for(const auto& [name,symbol]:functionRegistrationCandidates)if(dynamicFunctionCalls.contains(name))
            callVoid("pts_register_function",cstrArg(name)+", i8* "+functionPointer(symbol));
        initFunction.line("ret void");initFunction.body<<"}\n";
        std::string initBody=initFunction.body.str();
        if(initBody.find("%global")!=std::string::npos) {
            const size_t firstLine=initBody.find('\n');
            if(firstLine!=std::string::npos)initBody.insert(firstLine+1,"  %global = call i8* @pts_global_env()\n");
        }
        std::ostringstream out;out<<"target triple = \""<<targetTriple<<"\"\n"<<declarations()<<'\n'<<strings.str()<<'\n';
        for(const auto& f:registrations.str())(void)f;
        out<<functionsIR.str();
        out<<"define internal void @pts_init() {\n"<<initBody;
        out<<"define i32 @main() {\nentry:\n  call void @pts_init()\n";
        if(!mainSymbol.empty()) {
            if(mainNeedsEnvironment)out<<"  %main_env = call i8* @pts_global_env()\n  %main_result = call i8* @"<<mainSymbol<<"(i8* %main_env, i8** null, i32 0)\n";
            else out<<"  %main_result = call i8* @"<<mainSymbol<<"(i8* null, i8** null, i32 0)\n";
            if(testMode)out<<"  %main_status = call i32 @pts_main_exit_code(i8* %main_result)\n  ret i32 %main_status\n}\n";
            else out<<"  ret i32 0\n}\n";
        } else {
            out<<"  ret i32 0\n}\n";
        }
        if(windowed) out<<"define i32 @WinMain(i8* %instance, i8* %previous, i8* %command, i32 %show) {\nentry:\n  %result = call i32 @main()\n  ret i32 %result\n}\n";
        out << loopMetadata.str();
        if(debugInfoEnabled) {
            const int dwarfFlag=nextDebugMetadataId++;
            const int versionFlag=nextDebugMetadataId++;
            out<<"!llvm.dbg.cu = !{!"<<debugCompileUnitId<<"}\n"
               <<"!llvm.module.flags = !{!"<<dwarfFlag<<", !"<<versionFlag<<"}\n"
               <<'!'<<dwarfFlag<<" = !{i32 2, !\"Dwarf Version\", i32 4}\n"
               <<'!'<<versionFlag<<" = !{i32 2, !\"Debug Info Version\", i32 3}\n"
               <<debugMetadata.str();
        }
        return out.str();
    }
};

static std::string jsonEscape(const std::string& value) {
    std::ostringstream result;
    for (unsigned char ch : value) {
        switch (ch) {
        case '"': result << "\\\""; break;
        case '\\': result << "\\\\"; break;
        case '\b': result << "\\b"; break;
        case '\f': result << "\\f"; break;
        case '\n': result << "\\n"; break;
        case '\r': result << "\\r"; break;
        case '\t': result << "\\t"; break;
        default:
            if (ch < 0x20) {
                static constexpr char hex[] = "0123456789abcdef";
                result << "\\u00" << hex[ch >> 4] << hex[ch & 0x0f];
            } else result << static_cast<char>(ch);
        }
    }
    return result.str();
}

static void appendUtf8(std::string& output, std::uint32_t codepoint) {
    if (codepoint <= 0x7f) output.push_back(static_cast<char>(codepoint));
    else if (codepoint <= 0x7ff) {
        output.push_back(static_cast<char>(0xc0 | (codepoint >> 6)));
        output.push_back(static_cast<char>(0x80 | (codepoint & 0x3f)));
    } else if (codepoint <= 0xffff) {
        output.push_back(static_cast<char>(0xe0 | (codepoint >> 12)));
        output.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3f)));
        output.push_back(static_cast<char>(0x80 | (codepoint & 0x3f)));
    } else {
        output.push_back(static_cast<char>(0xf0 | (codepoint >> 18)));
        output.push_back(static_cast<char>(0x80 | ((codepoint >> 12) & 0x3f)));
        output.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3f)));
        output.push_back(static_cast<char>(0x80 | (codepoint & 0x3f)));
    }
}

static std::optional<std::string> jsonStringField(const std::string& json, const std::string& key,
    std::size_t searchFrom = 0) {
    const std::string quotedKey = "\"" + key + "\"";
    const std::size_t keyPosition = json.find(quotedKey, searchFrom);
    if (keyPosition == std::string::npos) return std::nullopt;
    const std::size_t colon = json.find(':', keyPosition + quotedKey.size());
    if (colon == std::string::npos) return std::nullopt;
    std::size_t position = colon + 1;
    while (position < json.size() && std::isspace(static_cast<unsigned char>(json[position]))) ++position;
    if (position == json.size() || json[position++] != '"') return std::nullopt;
    std::string value;
    while (position < json.size()) {
        const char ch = json[position++];
        if (ch == '"') return value;
        if (ch != '\\') {
            value.push_back(ch);
            continue;
        }
        if (position == json.size()) return std::nullopt;
        const char escaped = json[position++];
        switch (escaped) {
        case '"': value.push_back('"'); break;
        case '\\': value.push_back('\\'); break;
        case '/': value.push_back('/'); break;
        case 'b': value.push_back('\b'); break;
        case 'f': value.push_back('\f'); break;
        case 'n': value.push_back('\n'); break;
        case 'r': value.push_back('\r'); break;
        case 't': value.push_back('\t'); break;
        case 'u': {
            if (position + 4 > json.size()) return std::nullopt;
            std::uint32_t codepoint = 0;
            for (int digit = 0; digit < 4; ++digit) {
                const char hex = json[position++];
                codepoint <<= 4;
                if (hex >= '0' && hex <= '9') codepoint |= static_cast<std::uint32_t>(hex - '0');
                else if (hex >= 'a' && hex <= 'f') codepoint |= static_cast<std::uint32_t>(hex - 'a' + 10);
                else if (hex >= 'A' && hex <= 'F') codepoint |= static_cast<std::uint32_t>(hex - 'A' + 10);
                else return std::nullopt;
            }
            appendUtf8(value, codepoint);
            break;
        }
        default: return std::nullopt;
        }
    }
    return std::nullopt;
}

static std::optional<std::string> jsonRawField(const std::string& json, const std::string& key) {
    const std::string quotedKey = "\"" + key + "\"";
    const std::size_t keyPosition = json.find(quotedKey);
    if (keyPosition == std::string::npos) return std::nullopt;
    const std::size_t colon = json.find(':', keyPosition + quotedKey.size());
    if (colon == std::string::npos) return std::nullopt;
    std::size_t begin = colon + 1;
    while (begin < json.size() && std::isspace(static_cast<unsigned char>(json[begin]))) ++begin;
    if (begin == json.size()) return std::nullopt;
    std::size_t end = begin;
    if (json[begin] == '"') {
        ++end;
        bool escaped = false;
        for (; end < json.size(); ++end) {
            if (!escaped && json[end] == '"') { ++end; break; }
            if (!escaped && json[end] == '\\') escaped = true;
            else escaped = false;
        }
    } else {
        while (end < json.size() && json[end] != ',' && json[end] != '}' &&
            !std::isspace(static_cast<unsigned char>(json[end]))) ++end;
    }
    return json.substr(begin, end - begin);
}

static fs::path documentPathFromUri(const std::string& uri) {
    if (!uri.starts_with("file:///"))
        throw std::runtime_error("LSP currently supports file:// document URIs only.");
    std::string decoded = uri.substr(8);
    std::string path;
    path.reserve(decoded.size());
    for (std::size_t i = 0; i < decoded.size(); ++i) {
        if (decoded[i] == '%' && i + 2 < decoded.size()) {
            const auto nibble = [](char hex) -> int {
                if (hex >= '0' && hex <= '9') return hex - '0';
                if (hex >= 'a' && hex <= 'f') return hex - 'a' + 10;
                if (hex >= 'A' && hex <= 'F') return hex - 'A' + 10;
                return -1;
            };
            const int high = nibble(decoded[i + 1]);
            const int low = nibble(decoded[i + 2]);
            if (high >= 0 && low >= 0) {
                path.push_back(static_cast<char>((high << 4) | low));
                i += 2;
                continue;
            }
        }
        path.push_back(decoded[i]);
    }
    std::replace(path.begin(), path.end(), '/', '\\');
    std::u8string utf8Path;
    utf8Path.reserve(path.size());
    for (unsigned char ch : path) utf8Path.push_back(static_cast<char8_t>(ch));
    return fs::path(utf8Path);
}

static void writeLspMessage(const std::string& payload) {
    std::cout << "Content-Length: " << payload.size() << "\r\n\r\n" << payload;
    std::cout.flush();
}

static std::string compileDiagnostics(const fs::path& path, const std::string& source) {
    std::ostringstream ignoredWarnings;
    std::streambuf* previousErrorBuffer = std::cerr.rdbuf(ignoredWarnings.rdbuf());
    std::string diagnostic;
    try {
        std::vector<Token> tokens = Lexer(source).scan();
        scanForMaliciousCode(tokens);
        NativeIRParser parser(std::move(tokens), path, false, false, false);
        (void)parser.parse(false);
    } catch (const std::exception& error) {
        std::string message = error.what();
        int line = 1;
        const std::size_t prefix = message.find("Satir ");
        if (prefix != std::string::npos) {
            const std::size_t numberStart = prefix + 6;
            const std::size_t colon = message.find(':', numberStart);
            if (colon != std::string::npos) {
                try { line = std::max(1, std::stoi(message.substr(numberStart, colon - numberStart))); }
                catch (...) { line = 1; }
                message = message.substr(colon + 1);
                while (!message.empty() && message.front() == ' ') message.erase(message.begin());
            }
        }
        diagnostic = "[{\"range\":{\"start\":{\"line\":" + std::to_string(line - 1) +
            ",\"character\":0},\"end\":{\"line\":" + std::to_string(line - 1) +
            ",\"character\":1}},\"severity\":1,\"source\":\"pts\",\"message\":\"" +
            jsonEscape(message) + "\"}]";
    }
    std::cerr.rdbuf(previousErrorBuffer);
    return diagnostic.empty() ? "[]" : diagnostic;
}

static std::string hoverForWord(const std::string& word) {
    static const std::unordered_map<std::string, std::string> help = {
        {"fn","Declares a function or method. Parameters may use `name: type` or `type name`."},
        {"class","Declares a reference-type class. Instances use shared strong ownership."},
        {"struct","Declares a value struct with numeric and boolean fields."},
        {"for","Iterates over a list or a half-open integer range such as `0..10`."},
        {"match","Selects a `case` arm, with an optional final `default` arm."},
        {"try","Begins a block whose explicit PTS `throw`/`raise` values can be caught."},
        {"throw","Raises an explicit PTS error value; it propagates to the nearest surrounding catch."},
        {"int","Signed 64-bit integer. Fixed widths from 4 through 64 bits are also supported."},
        {"double","64-bit floating-point value."},
        {"string","UTF-8 string value."},
        {"auto","Infers a local's representation from its initializer."},
        {"List","Resizable list. Copies of list values share the same underlying collection."},
        {"Engine","Built-in namespace for 2D input and drawing."},
        {"Engine3D","Built-in namespace for Direct3D 11 3D rendering."},
        {"File","Built-in namespace for filesystem operations."},
        {"Math","Built-in namespace for mathematical functions."},
        {"Json","Built-in JSON parser and serializer namespace."},
        {"UnitTest","Built-in test assertions and test summary namespace."}
    };
    const auto found = help.find(word);
    if (found == help.end()) return {};
    return "{\"contents\":{\"kind\":\"markdown\",\"value\":\"**`" + jsonEscape(word) +
        "`**\\n\\n" + jsonEscape(found->second) + "\"}}";
}

static bool runLanguageServer() {
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    struct Document {
        fs::path path;
        std::string text;
    };
    std::unordered_map<std::string, Document> documents;
    for (;;) {
        std::string header;
        std::size_t contentLength = 0;
        bool hasLength = false;
        while (std::getline(std::cin, header)) {
            if (!header.empty() && header.back() == '\r') header.pop_back();
            if (header.empty()) break;
            const std::string prefix = "Content-Length:";
            if (header.rfind(prefix, 0) == 0) {
                try {
                    contentLength = static_cast<std::size_t>(std::stoull(header.substr(prefix.size())));
                    hasLength = true;
                } catch (...) { return false; }
            }
        }
        if (!std::cin || !hasLength || contentLength > 16 * 1024 * 1024) return false;
        std::string message(contentLength, '\0');
        std::cin.read(message.data(), static_cast<std::streamsize>(contentLength));
        if (static_cast<std::size_t>(std::cin.gcount()) != contentLength) return false;

        const std::string method = jsonStringField(message, "method").value_or("");
        const std::string id = jsonRawField(message, "id").value_or("");
        const auto uriValue = jsonStringField(message, "uri");
        if (method == "exit") return true;
        if (method == "initialize") {
            writeLspMessage("{\"jsonrpc\":\"2.0\",\"id\":" + id +
                ",\"result\":{\"capabilities\":{\"textDocumentSync\":1,"
                "\"completionProvider\":{\"triggerCharacters\":[\".\"]},\"hoverProvider\":true},"
                "\"serverInfo\":{\"name\":\"PRCYTERAS\",\"version\":\"1.0\"}}}");
        } else if (method == "shutdown") {
            writeLspMessage("{\"jsonrpc\":\"2.0\",\"id\":" + id + ",\"result\":null}");
        } else if (method == "textDocument/didOpen" || method == "textDocument/didChange" ||
            method == "textDocument/didSave") {
            if (!uriValue) continue;
            const std::string uri = *uriValue;
            auto document = documents.find(uri);
            if (method == "textDocument/didOpen" || document == documents.end()) {
                const std::string text = jsonStringField(message, "text").value_or("");
                documents[uri] = Document{documentPathFromUri(uri), text};
                document = documents.find(uri);
            } else if (method == "textDocument/didChange") {
                const std::string text = jsonStringField(message, "text").value_or("");
                document->second.text = text;
            }
            const std::string diagnostics = compileDiagnostics(document->second.path, document->second.text);
            writeLspMessage("{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/publishDiagnostics\","
                "\"params\":{\"uri\":\"" + jsonEscape(uri) + "\",\"diagnostics\":" + diagnostics + "}}");
        } else if (method == "textDocument/didClose") {
            if (uriValue) {
                documents.erase(*uriValue);
                writeLspMessage("{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/publishDiagnostics\","
                    "\"params\":{\"uri\":\"" + jsonEscape(*uriValue) + "\",\"diagnostics\":[]}}");
            }
        } else if (method == "textDocument/completion") {
            static constexpr const char* words[] = {
                "fn","class","struct","if","elif","else","while","for","each","in","match",
                "case","default","try","catch","throw","return","break","continue","import",
                "int","double","float","bool","string","auto","List","Function","Engine","File",
                "System","Math","Json","UnitTest","true","false","null"
            };
            std::ostringstream items;
            items << '[';
            for (std::size_t i = 0; i < std::size(words); ++i) {
                if (i) items << ',';
                items << "{\"label\":\"" << words[i] << "\",\"kind\":14,\"detail\":\"PTS symbol\"}";
            }
            items << ']';
            writeLspMessage("{\"jsonrpc\":\"2.0\",\"id\":" + id +
                ",\"result\":{\"isIncomplete\":false,\"items\":" + items.str() + "}}");
        } else if (method == "textDocument/hover") {
            std::string hover;
            if (uriValue) {
                const auto document = documents.find(*uriValue);
                const int lineNumber = jsonRawField(message, "line")
                    ? std::max(0, std::stoi(*jsonRawField(message, "line"))) : 0;
                const int character = jsonRawField(message, "character")
                    ? std::max(0, std::stoi(*jsonRawField(message, "character"))) : 0;
                if (document != documents.end()) {
                    std::size_t lineStart = 0;
                    for (int line = 0; line < lineNumber && lineStart < document->second.text.size(); ++line) {
                        const std::size_t newline = document->second.text.find('\n', lineStart);
                        lineStart = newline == std::string::npos ? document->second.text.size() : newline + 1;
                    }
                    const std::size_t newline = document->second.text.find('\n', lineStart);
                    const std::size_t lineEnd = newline == std::string::npos
                        ? document->second.text.size() : newline;
                    std::size_t cursor = std::min(lineStart + static_cast<std::size_t>(character), lineEnd);
                    const auto identifierByte = [](unsigned char ch) {
                        return std::isalnum(ch) || ch == '_' || ch >= 0x80;
                    };
                    std::size_t begin = cursor, end = cursor;
                    while (begin > lineStart && identifierByte(
                        static_cast<unsigned char>(document->second.text[begin - 1]))) --begin;
                    while (end < lineEnd && identifierByte(
                        static_cast<unsigned char>(document->second.text[end]))) ++end;
                    if (begin == end && begin > lineStart && identifierByte(
                        static_cast<unsigned char>(document->second.text[begin - 1]))) {
                        --begin;
                        while (begin > lineStart && identifierByte(
                            static_cast<unsigned char>(document->second.text[begin - 1]))) --begin;
                    }
                    hover = hoverForWord(document->second.text.substr(begin, end - begin));
                }
            }
            writeLspMessage("{\"jsonrpc\":\"2.0\",\"id\":" + id + ",\"result\":" +
                (hover.empty() ? std::string("null") : hover) + "}");
        } else if (!id.empty()) {
            writeLspMessage("{\"jsonrpc\":\"2.0\",\"id\":" + id +
                ",\"error\":{\"code\":-32601,\"message\":\"Method not supported\"}}");
        }
    }
}

static std::string applyReleaseIRHints(const std::string& ir, bool releaseMode) {
    if (!releaseMode) return ir;
    std::istringstream input(ir);
    std::vector<std::string> lines;
    std::unordered_map<std::string, unsigned> localAllocaAlignment;
    std::string line;
    const std::array<std::string_view, 7> floatingOpcodes = {
        "fadd", "fsub", "fmul", "fdiv", "frem", "fcmp", "fneg"
    };
    //ben yaptım codex: derive array alignment from its element type; pointer arrays need pointer ABI alignment, not unconditional 32-byte alignment.
    const auto naturalAllocaAlignment = [](const std::string& irLine, std::size_t allocaPosition) {
        std::size_t typeStart = allocaPosition + std::string(" = alloca ").size();
        while (typeStart < irLine.size() && std::isspace(static_cast<unsigned char>(irLine[typeStart]))) ++typeStart;
        std::size_t typeEnd = typeStart;
        if (typeStart < irLine.size() && (irLine[typeStart] == '[' || irLine[typeStart] == '<')) {
            const char open = irLine[typeStart];
            const char close = open == '[' ? ']' : '>';
            unsigned depth = 0;
            for (; typeEnd < irLine.size(); ++typeEnd) {
                if (irLine[typeEnd] == open) ++depth;
                else if (irLine[typeEnd] == close && --depth == 0) { ++typeEnd; break; }
            }
        } else {
            while (typeEnd < irLine.size() && !std::isspace(static_cast<unsigned char>(irLine[typeEnd])) && irLine[typeEnd] != ',') ++typeEnd;
        }
        const std::string type = irLine.substr(typeStart, typeEnd - typeStart);
        std::function<unsigned(std::string_view)> alignmentOf;
        alignmentOf = [&](std::string_view llvmType) -> unsigned {
            while (!llvmType.empty() && std::isspace(static_cast<unsigned char>(llvmType.front()))) llvmType.remove_prefix(1);
            while (!llvmType.empty() && std::isspace(static_cast<unsigned char>(llvmType.back()))) llvmType.remove_suffix(1);
            if (llvmType.starts_with("[")) {
                const std::size_t separator = llvmType.find(" x ");
                if (separator != std::string_view::npos && llvmType.size() > separator + 4)
                    return alignmentOf(llvmType.substr(separator + 3, llvmType.size() - separator - 4));
                return 8u;
            }
            if (llvmType.starts_with("<")) return 32u;
            if (llvmType == "double" || llvmType == "i64" || llvmType.ends_with("*")) return 8u;
            if (llvmType == "float" || llvmType == "i32") return 4u;
            if (llvmType == "i16") return 2u;
            if (llvmType == "i1" || llvmType == "i8") return 1u;
            return 8u;
        };
        return alignmentOf(type);
    };
    while (std::getline(input, line)) {
        const std::size_t allocaPosition = line.find(" = alloca ");
        if (allocaPosition != std::string::npos &&
            line.find(", align ") == std::string::npos) {
            line += ", align " + std::to_string(naturalAllocaAlignment(line, allocaPosition));
        }
        if (allocaPosition != std::string::npos) {
            std::string local = line.substr(0, allocaPosition);
            const std::size_t first = local.find_first_not_of(" \t");
            const std::size_t last = local.find_last_not_of(" \t");
            if (first != std::string::npos) {
                const std::size_t alignPosition = line.find(", align ", allocaPosition);
                unsigned alignment = naturalAllocaAlignment(line, allocaPosition);
                if (alignPosition != std::string::npos)
                    alignment = static_cast<unsigned>(std::stoul(line.substr(alignPosition + 8)));
                localAllocaAlignment[local.substr(first, last - first + 1)] = alignment;
            }
        }
        if ((line.find(" = load ") != std::string::npos || line.rfind("  store ", 0) == 0) &&
            line.find(", align ") == std::string::npos) {
            const std::size_t pointerPosition = line.rfind('%');
            if (pointerPosition != std::string::npos) {
                std::size_t end = pointerPosition + 1;
                while (end < line.size() && (std::isalnum(static_cast<unsigned char>(line[end])) ||
                       line[end] == '_' || line[end] == '.' || line[end] == '$' || line[end] == '-')) ++end;
                const std::string pointer = line.substr(pointerPosition, end - pointerPosition);
                if (const auto alignment = localAllocaAlignment.find(pointer);
                    alignment != localAllocaAlignment.end()) {
                    const std::string alignmentText = ", align " + std::to_string(alignment->second);
                    const std::size_t debugAttachment = line.find(", !dbg ");
                    if (debugAttachment == std::string::npos) line += alignmentText;
                    else line.insert(debugAttachment, alignmentText);
                }
            }
        }
        for (const std::string_view opcode : floatingOpcodes) {
            const std::string needle = " = " + std::string(opcode);
            const std::size_t position = line.find(needle);
            if (position == std::string::npos) continue;
            const std::size_t flagPosition = position + needle.size();
            if (line.compare(flagPosition, 5, " fast") != 0 &&
                line.compare(flagPosition, 9, " contract") != 0) {
                line.insert(flagPosition, " fast");
            }
        }
        const std::string callNeedle = " = call double @";
        if (const std::size_t callPosition = line.find(callNeedle); callPosition != std::string::npos)
            line.insert(callPosition + 8, "fast ");
        lines.push_back(std::move(line));
    }
    for (std::size_t i = 0; i + 1 < lines.size(); ++i) {
        const std::string callMarker = " = call fastcc ";
        const std::size_t callPosition = lines[i].find(callMarker);
        if (callPosition == std::string::npos) continue;
        const std::string result = lines[i].substr(2, callPosition - 2);
        const std::string returnPrefix = "  ret ";
        if (lines[i + 1].rfind(returnPrefix, 0) != 0) continue;
        const std::size_t lastSpace = lines[i + 1].find_last_of(' ');
        if (lastSpace == std::string::npos || lines[i + 1].substr(lastSpace + 1) != result) continue;
        lines[i].insert(callPosition + 3, "tail ");
    }
    std::ostringstream output;
    for (const std::string& outputLine : lines) output << outputLine << '\n';
    return output.str();
}

static std::wstring quoteArg(const std::wstring& value) {
    std::wstring result = L"\"";
    size_t slashes = 0;
    for (wchar_t c : value) {
        if (c == L'\\') { ++slashes; continue; }
        if (c == L'"') { result.append(slashes * 2 + 1, L'\\'); result.push_back(c); }
        else { result.append(slashes, L'\\'); result.push_back(c); }
        slashes = 0;
    }
    result.append(slashes * 2, L'\\');
    result.push_back(L'"');
    return result;
}

static std::wstring psLiteral(std::wstring value) {
    std::wstring escaped;
    for (wchar_t character : value) {
        if (character == L'\'') escaped += L"''";
        else escaped.push_back(character);
    }
    return L"'" + escaped + L"'";
}

static std::wstring executablePath() {
    std::wstring buffer(32768, L'\0');
    DWORD size = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (size == 0 || size >= buffer.size()) throw std::runtime_error("Derleyici dosyasinin yolu okunamadi.");
    buffer.resize(size);
    return buffer;
}

static void configureZigCacheDefaults() {
    const bool needLocal=GetEnvironmentVariableW(L"ZIG_LOCAL_CACHE_DIR",nullptr,0)==0;
    const bool needGlobal=GetEnvironmentVariableW(L"ZIG_GLOBAL_CACHE_DIR",nullptr,0)==0;
    if(!needLocal&&!needGlobal)return;

    std::vector<wchar_t> buffer(32768);
    const DWORD length=GetEnvironmentVariableW(L"LOCALAPPDATA",buffer.data(),static_cast<DWORD>(buffer.size()));
    if(length==0||length>=buffer.size())throw std::runtime_error("Zig onbellegi icin LOCALAPPDATA bulunamadi.");
    const fs::path cacheRoot=fs::path(std::wstring(buffer.data(),length))/L"PRCYTERAS";
    std::error_code error;
    fs::create_directories(cacheRoot,error);
    if(error)throw std::runtime_error("Zig onbellegi klasoru olusturulamadi: "+cacheRoot.string());
    const fs::path local=cacheRoot/L"zig-cache";
    const fs::path global=cacheRoot/L"zig-global-cache";
    if(needLocal) {
        fs::create_directories(local,error);
        if(error||!SetEnvironmentVariableW(L"ZIG_LOCAL_CACHE_DIR",local.c_str()))
            throw std::runtime_error("Zig yerel onbellegi ayarlanamadi.");
    }
    if(needGlobal) {
        error.clear();
        fs::create_directories(global,error);
        if(error||!SetEnvironmentVariableW(L"ZIG_GLOBAL_CACHE_DIR",global.c_str()))
            throw std::runtime_error("Zig genel onbellegi ayarlanamadi.");
    }
}

static DWORD runProcess(const std::wstring& app, const std::wstring& args) {
    std::wstring command = quoteArg(app) + L" " + args;
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(app.c_str(), command.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &startup, &process))
        throw std::runtime_error("Derleme araci baslatilamadi: " + fs::path(app).filename().string());
    CloseHandle(process.hThread);
    WaitForSingleObject(process.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(process.hProcess, &code);
    CloseHandle(process.hProcess);
    return code;
}

static int runTestSuite(const fs::path& requestedPath) {
    fs::path testPath = requestedPath.empty() ? fs::current_path() / L"tests" : requestedPath;
    if (!fs::exists(testPath))
        throw std::runtime_error("Test yolu bulunamadi: " + testPath.string());

    std::vector<fs::path> sources;
    if (fs::is_regular_file(testPath)) {
        if (testPath.extension() != L".pts")
            throw std::runtime_error("Test dosyasi .pts uzantisini kullanmali.");
        sources.push_back(fs::absolute(testPath));
    } else if (fs::is_directory(testPath)) {
        std::error_code iterationError;
        for (fs::recursive_directory_iterator it(testPath, iterationError), end;
             !iterationError && it != end; it.increment(iterationError)) {
            if (it->is_regular_file(iterationError) && it->path().extension() == L".pts")
                sources.push_back(fs::absolute(it->path()));
        }
        if (iterationError)
            throw std::runtime_error("Test klasoru taranamadi: " + iterationError.message());
    } else {
        throw std::runtime_error("Test yolu normal bir dosya veya klasor olmali.");
    }
    std::sort(sources.begin(), sources.end());
    if (sources.empty())
        throw std::runtime_error("Test yolunda .pts dosyasi bulunamadi.");

    const fs::path outputRoot = fs::temp_directory_path() /
        (L"prcyteras-test-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
         std::to_wstring(GetTickCount64()));
    fs::create_directories(outputRoot);
    struct OutputCleanup {
        fs::path directory;
        ~OutputCleanup() {
            std::error_code ignored;
            fs::remove_all(directory, ignored);
        }
    } cleanup{outputRoot};

    const std::wstring compiler = executablePath();
    std::size_t passed = 0;
    std::size_t failed = 0;
    for (std::size_t index = 0; index < sources.size(); ++index) {
        const fs::path executable = outputRoot / (std::to_wstring(index + 1) + L".exe");
        const std::wstring compileArgs = L"cargo " + quoteArg(sources[index].wstring()) +
            L" --test-mode -o " + quoteArg(executable.wstring());
        DWORD result = 1;
        try {
            result = runProcess(compiler, compileArgs);
            if (result == 0) result = runProcess(executable.wstring(), L"");
        } catch (const std::exception& error) {
            std::cerr << "TEST-FAIL " << sources[index].string() << ": " << error.what() << "\n";
            ++failed;
            continue;
        }
        if (result == 0) {
            std::wcout << L"TEST-PASS " << sources[index].filename().wstring() << L"\n";
            ++passed;
        } else {
            std::wcout << L"TEST-FAIL " << sources[index].filename().wstring()
                       << L" (exit " << result << L")\n";
            ++failed;
        }
    }
    std::wcout << L"Test sonucu: " << passed << L"/" << sources.size()
               << L" basarili, " << failed << L" basarisiz.\n";
    return failed == 0 ? 0 : 1;
}

static void appendLe16(std::vector<std::uint8_t>& output, std::uint16_t value) {
    output.push_back(static_cast<std::uint8_t>(value & 0xff));
    output.push_back(static_cast<std::uint8_t>(value >> 8));
}

static void appendLe32(std::vector<std::uint8_t>& output, std::uint32_t value) {
    for (unsigned shift = 0; shift < 32; shift += 8)
        output.push_back(static_cast<std::uint8_t>((value >> shift) & 0xff));
}

static void patchLe32(std::vector<std::uint8_t>& output, std::size_t offset, std::uint32_t value) {
    for (unsigned shift = 0; shift < 32; shift += 8)
        output.at(offset + shift / 8) = static_cast<std::uint8_t>((value >> shift) & 0xff);
}

static void appendXmlStringLength(std::vector<std::uint8_t>& output, std::size_t length) {
    if (length > 0x7f) {
        output.push_back(static_cast<std::uint8_t>((length >> 8) | 0x80));
        output.push_back(static_cast<std::uint8_t>(length & 0xff));
    } else {
        output.push_back(static_cast<std::uint8_t>(length));
    }
}

static std::vector<std::uint8_t> makeAndroidManifest(const std::string& packageName) {
    const std::vector<std::string> strings = {
        "android", "http://schemas.android.com/apk/res/android", "manifest", "package", packageName,
        "uses-sdk", "minSdkVersion", "targetSdkVersion", "application", "label", "PTS Beta 1.1",
        "hasCode", "allowBackup", "extractNativeLibs", "activity", "name", "android.app.NativeActivity",
        "exported", "intent-filter", "action", "android.intent.action.MAIN", "category",
        "android.intent.category.LAUNCHER", "meta-data", "android.app.lib_name", "value", "pts", "true", "false"
    };
    std::unordered_map<std::string, std::uint32_t> indices;
    for (std::size_t i = 0; i < strings.size(); ++i)
        indices.emplace(strings[i], static_cast<std::uint32_t>(i));
    constexpr std::uint32_t noIndex = 0xffffffffu;
    auto stringIndex = [&](const std::string& value) {
        const auto found = indices.find(value);
        if (found == indices.end()) throw std::runtime_error("Android manifest string is missing: " + value);
        return found->second;
    };

    std::vector<std::uint8_t> output;
    appendLe16(output, 0x0003);
    appendLe16(output, 8);
    appendLe32(output, 0);

    std::vector<std::uint8_t> pool;
    appendLe16(pool, 0x0001);
    appendLe16(pool, 28);
    appendLe32(pool, 0);
    appendLe32(pool, static_cast<std::uint32_t>(strings.size()));
    appendLe32(pool, 0);
    appendLe32(pool, 0x100);
    appendLe32(pool, static_cast<std::uint32_t>(28 + strings.size() * 4));
    appendLe32(pool, 0);
    std::vector<std::uint8_t> stringData;
    for (const std::string& value : strings) {
        appendLe32(pool, static_cast<std::uint32_t>(stringData.size()));
        appendXmlStringLength(stringData, value.size());
        appendXmlStringLength(stringData, value.size());
        stringData.insert(stringData.end(), value.begin(), value.end());
        stringData.push_back(0);
    }
    pool.insert(pool.end(), stringData.begin(), stringData.end());
    while ((pool.size() & 3) != 0) pool.push_back(0);
    patchLe32(pool, 4, static_cast<std::uint32_t>(pool.size()));
    output.insert(output.end(), pool.begin(), pool.end());

    const std::unordered_map<std::string, std::uint32_t> attributeIds = {
        {"label", 0x01010001}, {"hasCode", 0x0101000c}, {"name", 0x01010003},
        {"exported", 0x01010010}, {"value", 0x01010024}, {"minSdkVersion", 0x0101020c},
        {"targetSdkVersion", 0x01010270}, {"allowBackup", 0x01010280},
        {"extractNativeLibs", 0x010104ea}
    };
    std::vector<std::uint8_t> resourceMap;
    appendLe16(resourceMap, 0x0180);
    appendLe16(resourceMap, 8);
    appendLe32(resourceMap, static_cast<std::uint32_t>(8 + strings.size() * 4));
    for (const std::string& value : strings) {
        const auto id = attributeIds.find(value);
        appendLe32(resourceMap, id == attributeIds.end() ? 0 : id->second);
    }
    output.insert(output.end(), resourceMap.begin(), resourceMap.end());

    auto appendNodeHeader = [&](std::uint16_t type, std::uint32_t line) {
        const std::size_t start = output.size();
        appendLe16(output, type);
        appendLe16(output, 16);
        appendLe32(output, 0);
        appendLe32(output, line);
        appendLe32(output, noIndex);
        return start;
    };
    auto finishChunk = [&](std::size_t start) {
        patchLe32(output, start + 4, static_cast<std::uint32_t>(output.size() - start));
    };
    auto appendNamespace = [&](std::uint16_t type) {
        const std::size_t start = appendNodeHeader(type, 1);
        appendLe32(output, noIndex);
        appendLe32(output, stringIndex("android"));
        appendLe32(output, stringIndex("http://schemas.android.com/apk/res/android"));
        finishChunk(start);
    };
    struct Attribute {
        std::uint32_t ns;
        std::uint32_t name;
        std::uint32_t raw;
        std::uint8_t type;
        std::uint32_t data;
    };
    auto appendElement = [&](std::uint16_t type, const std::string& name, const std::vector<Attribute>& attributes) {
        const std::size_t start = appendNodeHeader(type, 1);
        appendLe32(output, noIndex);
        appendLe32(output, stringIndex(name));
        if (type == 0x0102) {
            appendLe16(output, 20);
            appendLe16(output, 20);
            appendLe16(output, static_cast<std::uint16_t>(attributes.size()));
            appendLe16(output, 0);
            appendLe16(output, 0);
            appendLe16(output, 0);
            for (const Attribute& attribute : attributes) {
                appendLe32(output, attribute.ns);
                appendLe32(output, attribute.name);
                appendLe32(output, attribute.raw);
                appendLe16(output, 8);
                output.push_back(0);
                output.push_back(attribute.type);
                appendLe32(output, attribute.data);
            }
        }
        finishChunk(start);
    };
    const std::uint32_t androidNs = stringIndex("http://schemas.android.com/apk/res/android");
    const std::uint8_t stringType = 0x03;
    const std::uint8_t intType = 0x10;
    const std::uint8_t boolType = 0x12;
    auto plain = [&](const std::string& name, const std::string& value) {
        return Attribute{noIndex, stringIndex(name), stringIndex(value), stringType, stringIndex(value)};
    };
    auto androidString = [&](const std::string& name, const std::string& value) {
        return Attribute{androidNs, stringIndex(name), stringIndex(value), stringType, stringIndex(value)};
    };
    auto androidBoolean = [&](const std::string& name, bool value) {
        return Attribute{androidNs, stringIndex(name), stringIndex(value ? "true" : "false"),
                         boolType, value ? 1u : 0u};
    };
    auto androidInteger = [&](const std::string& name, std::uint32_t value) {
        return Attribute{androidNs, stringIndex(name), noIndex, intType, value};
    };
    auto endElement = [&](const std::string& name) { appendElement(0x0103, name, {}); };

    appendNamespace(0x0100);
    appendElement(0x0102, "manifest", {plain("package", packageName)});
    appendElement(0x0102, "uses-sdk", {
        androidInteger("minSdkVersion", 21), androidInteger("targetSdkVersion", 28)
    });
    endElement("uses-sdk");
    appendElement(0x0102, "application", {
        androidString("label", "PTS Beta 1.1"), androidBoolean("hasCode", false),
        androidBoolean("allowBackup", false), androidBoolean("extractNativeLibs", true)
    });
    appendElement(0x0102, "activity", {
        androidString("name", "android.app.NativeActivity"), androidBoolean("exported", true)
    });
    appendElement(0x0102, "intent-filter", {});
    appendElement(0x0102, "action", {androidString("name", "android.intent.action.MAIN")});
    endElement("action");
    appendElement(0x0102, "category", {androidString("name", "android.intent.category.LAUNCHER")});
    endElement("category");
    endElement("intent-filter");
    appendElement(0x0102, "meta-data", {
        androidString("name", "android.app.lib_name"), androidString("value", "pts")
    });
    endElement("meta-data");
    endElement("activity");
    endElement("application");
    endElement("manifest");
    appendNamespace(0x0101);
    patchLe32(output, 4, static_cast<std::uint32_t>(output.size()));
    return output;
}

static std::wstring findProgram(const wchar_t* name) {
    std::vector<wchar_t> path(32768);
    const DWORD length = SearchPathW(nullptr, name, nullptr, static_cast<DWORD>(path.size()), path.data(), nullptr);
    if (length == 0 || length >= path.size()) return {};
    return std::wstring(path.data(), length);
}

static fs::path findBundledProfdata(const fs::path& executableDirectory) {
    const std::array<fs::path, 4> candidates = {
        executableDirectory / L"llvm" / L"bin" / L"llvm-profdata.exe",
        executableDirectory / L"zig" / L"lib" / L"llvm" / L"bin" / L"llvm-profdata.exe",
        executableDirectory / L"llvm-profdata.exe",
        executableDirectory / L"tools" / L"llvm-profdata.exe"
    };
    for (const auto& candidate : candidates) if (fs::exists(candidate)) return candidate;
    const std::wstring path = findProgram(L"llvm-profdata.exe");
    return path.empty() ? fs::path{} : fs::path(path);
}

static void writeBinaryFile(const fs::path& path, const std::vector<std::uint8_t>& data) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output) throw std::runtime_error("Android manifest dosyasi olusturulamadi.");
    output.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    if (!output) throw std::runtime_error("Android manifest dosyasi yazilamadi.");
}

static void writePowerShellScript(const fs::path& path, const std::wstring& script) {
    const int byteCount = WideCharToMultiByte(CP_UTF8, 0, script.data(), static_cast<int>(script.size()),
                                               nullptr, 0, nullptr, nullptr);
    if (byteCount <= 0) throw std::runtime_error("APK paketleme betigi UTF-8'e donusturulemedi.");
    std::string utf8(static_cast<std::size_t>(byteCount), '\0');
    WideCharToMultiByte(CP_UTF8, 0, script.data(), static_cast<int>(script.size()),
                        utf8.data(), byteCount, nullptr, nullptr);
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    const char bom[] = {static_cast<char>(0xef), static_cast<char>(0xbb), static_cast<char>(0xbf)};
    output.write(bom, sizeof(bom));
    output.write(utf8.data(), static_cast<std::streamsize>(utf8.size()));
    if (!output) throw std::runtime_error("APK paketleme betigi yazilamadi.");
}

static std::string androidPackageName(const fs::path& sourcePath) {
    std::wstring stem = sourcePath.stem().wstring();
    std::string suffix;
    for (wchar_t character : stem) {
        if (character >= L'A' && character <= L'Z') character = static_cast<wchar_t>(character - L'A' + L'a');
        if ((character >= L'a' && character <= L'z') || (character >= L'0' && character <= L'9'))
            suffix.push_back(static_cast<char>(character));
        else if (!suffix.empty() && suffix.back() != '_')
            suffix.push_back('_');
        if (suffix.size() >= 48) break;
    }
    while (!suffix.empty() && suffix.back() == '_') suffix.pop_back();
    if (suffix.empty()) suffix = "app";
    return "org.prcyteras.app_" + suffix;
}

static void rejectUnsupportedAndroidCalls(const std::string& ir) {
    const std::array<std::string_view, 5> unsupported = {
        "@pts_file_call(", "@pts_system_call(",
        "@pts_stdlib_call(", "@pts_arena_call(",
        "@pts_call_namespace("
    };
    for (const std::string_view symbol : unsupported) {
        std::size_t position = ir.find(symbol);
        while (position != std::string::npos) {
            const std::size_t lineStart = ir.rfind('\n', position);
            const std::string_view line(ir.data() + (lineStart == std::string::npos ? 0 : lineStart + 1),
                                        position - (lineStart == std::string::npos ? 0 : lineStart + 1));
            if (line.find("call ") != std::string_view::npos)
                throw std::runtime_error("Android hedefinde bu PTS API'si henuz desteklenmiyor. Engine, Engine3D ve UI temel grafik API'leri desteklenir; dosya ve diger platform API'leri icin Android modulu gerekir.");
            position = ir.find(symbol, position + symbol.size());
        }
    }
}

static DWORD runPowerShellScript(const fs::path& scriptPath) {
    const std::wstring powershell = findProgram(L"powershell.exe");
    if (powershell.empty()) throw std::runtime_error("APK paketlemek icin Windows PowerShell bulunamadi.");
    return runProcess(powershell, L"-NoProfile -NonInteractive -ExecutionPolicy Bypass -File " + quoteArg(scriptPath.wstring()));
}

static DWORD buildAndroidApk(const fs::path& zigCompiler, const fs::path& androidRuntime,
                             const fs::path& sourcePath,
                             const fs::path& tempDir, const fs::path& outputPath,
                             const std::string& ir,
                             bool releaseMode, const fs::path& optTool, const fs::path& pollyPlugin) {
    rejectUnsupportedAndroidCalls(ir);
    if (!fs::exists(androidRuntime))
        throw std::runtime_error("Android runtime pts_android_runtime.c bulunamadi.");
    const std::wstring keytool = findProgram(L"keytool.exe");
    const std::wstring jarsigner = findProgram(L"jarsigner.exe");
    if (keytool.empty() || jarsigner.empty())
        throw std::runtime_error("APK imzalamak icin JDK keytool ve jarsigner PATH'te bulunmali.");

    const fs::path androidWork = tempDir / L"android";
    const fs::path nativeDirectory = androidWork / L"lib" / L"arm64-v8a";
    const fs::path linkSupport = tempDir / L"android-link-support";
    fs::create_directories(nativeDirectory);
    fs::create_directories(linkSupport);
    writeBinaryFile(androidWork / L"AndroidManifest.xml", makeAndroidManifest(androidPackageName(sourcePath)));
    const fs::path projectAssets = sourcePath.parent_path() / L"assets";
    if (fs::is_directory(projectAssets)) {
        std::error_code assetCopyError;
        fs::copy(projectAssets, androidWork / L"assets", fs::copy_options::recursive | fs::copy_options::overwrite_existing, assetCopyError);
        if (assetCopyError) throw std::runtime_error("Android assets klasoru APK paketine kopyalanamadi: " + assetCopyError.message());
    }
    const fs::path stubSource = linkSupport / L"android_link_stub.c";
    {
        std::ofstream stub(stubSource, std::ios::binary | std::ios::trunc);
        stub << "void pts_android_link_stub(void) {}\n";
        if (!stub) throw std::runtime_error("Android linker yardimci dosyasi olusturulamadi.");
    }
    for (const std::wstring& library : {L"android", L"EGL", L"GLESv2", L"z", L"m", L"c"}) {
        const fs::path stubLibrary = linkSupport / (L"lib" + library + L".so");
        const std::wstring soname = L"-Wl,-soname,lib" + library + L".so";
        const std::wstring args = L"cc -target aarch64-linux-android -fPIC -shared -nostdlib " +
            quoteArg(stubSource.wstring()) + L" " + quoteArg(soname) + L" -o " + quoteArg(stubLibrary.wstring());
        const DWORD code = runProcess(zigCompiler.wstring(), args);
        if (code != 0) return code;
    }

    fs::path irPath = tempDir / L"main.android.ll";
    {
        std::ofstream irFile(irPath, std::ios::binary | std::ios::trunc);
        if (!irFile) throw std::runtime_error("Android LLVM IR dosyasi olusturulamadi.");
        irFile.write(ir.data(), static_cast<std::streamsize>(ir.size()));
        if (!irFile) throw std::runtime_error("Android LLVM IR dosyasi yazilamadi.");
    }
    if (releaseMode) {
        const fs::path optimizedIR = tempDir / L"main.android.polly.ll";
        const std::wstring optArgs = quoteArg((L"-load-pass-plugin=" + pollyPlugin.wstring())) +
            L" -polly -polly-vectorizer=stripmine -passes=default<O3>,polly " +
            quoteArg(irPath.wstring()) + L" -S -o " + quoteArg(optimizedIR.wstring());
        const DWORD code = runProcess(optTool.wstring(), optArgs);
        if (code != 0) return code;
        irPath = optimizedIR;
    }

    const fs::path libraryPath = nativeDirectory / L"libpts.so";
    std::wstring linkArgs = L"cc -target aarch64-linux-android -O3 -fPIC -shared -nostdlib "
        L"-Wl,-soname,libpts.so -Wl,--no-as-needed ";
    if (releaseMode) linkArgs += L"-flto=full -Wl,-s ";
    linkArgs +=
        quoteArg((linkSupport / L"libandroid.so").wstring()) + L" " +
        quoteArg((linkSupport / L"libEGL.so").wstring()) + L" " +
        quoteArg((linkSupport / L"libGLESv2.so").wstring()) + L" " +
        quoteArg((linkSupport / L"libz.so").wstring()) + L" " +
        quoteArg((linkSupport / L"libm.so").wstring()) + L" " +
        quoteArg((linkSupport / L"libc.so").wstring()) + L" " +
        quoteArg(irPath.wstring()) + L" " + quoteArg(androidRuntime.wstring()) +
        L" -o " + quoteArg(libraryPath.wstring());
    const DWORD linkCode = runProcess(zigCompiler.wstring(), linkArgs);
    if (linkCode != 0) return linkCode;

    const fs::path unsignedApk = tempDir / L"application-unsigned.apk";
    const fs::path zipScript = tempDir / L"package-apk.ps1";
    const std::wstring zipScriptText =
        L"$ErrorActionPreference='Stop';Add-Type -AssemblyName System.IO.Compression;Add-Type -AssemblyName System.IO.Compression.FileSystem;"
        L"$root=" + psLiteral(androidWork.wstring()) + L";$out=" + psLiteral(unsignedApk.wstring()) +
        L";$zip=[IO.Compression.ZipFile]::Open($out,[IO.Compression.ZipArchiveMode]::Create);"
        LR"PS(try { Get-ChildItem -LiteralPath $root -Recurse -File | ForEach-Object {
  $relative=$_.FullName.Substring($root.Length+1).Replace('\','/');
  $entry=$zip.CreateEntry($relative,[IO.Compression.CompressionLevel]::Optimal);
  $source=[IO.File]::OpenRead($_.FullName);$target=$entry.Open();
  try {$source.CopyTo($target)} finally {$target.Dispose();$source.Dispose()}
}} finally {$zip.Dispose()}
)PS";
    writePowerShellScript(zipScript, zipScriptText);
    const DWORD packageCode = runPowerShellScript(zipScript);
    if (packageCode != 0) return packageCode;

    const fs::path keystore = tempDir / L"android-debug.keystore";
    const fs::path signedApk = tempDir / L"application-signed.apk";
    const std::wstring keyArgs = L"-genkeypair -noprompt -keystore " + quoteArg(keystore.wstring()) +
        L" -storepass changeit -keypass changeit -alias pts-debug -keyalg RSA -keysize 2048 -validity 3650 "
        L"-dname \"CN=PTS Beta 1.1, O=PRCYTERAS, C=US\"";
    const DWORD keyCode = runProcess(keytool, keyArgs);
    if (keyCode != 0) return keyCode;
    const std::wstring signArgs = L"-keystore " + quoteArg(keystore.wstring()) +
        L" -storepass changeit -keypass changeit -digestalg SHA-256 -sigalg SHA256withRSA -signedjar " +
        quoteArg(signedApk.wstring()) + L" " + quoteArg(unsignedApk.wstring()) + L" pts-debug";
    const DWORD signCode = runProcess(jarsigner, signArgs);
    if (signCode != 0) return signCode;

    const fs::path absoluteOutput = fs::absolute(outputPath);
    fs::create_directories(absoluteOutput.parent_path());
    std::error_code copyError;
    fs::copy_file(signedApk, absoluteOutput, fs::copy_options::overwrite_existing, copyError);
    if (copyError) throw std::runtime_error("Imzali APK hedef konuma kopyalanamadi.");
    return 0;
}

static int usage() {
    const fs::path packageRoot = bundledPackagesRoot();
    std::size_t bundledCount = 0;
    std::error_code packageError;
    if (!packageRoot.empty() && fs::is_directory(packageRoot, packageError)) {
        for (fs::directory_iterator it(packageRoot, packageError), end; !packageError && it != end; it.increment(packageError)) {
            if (it->is_directory(packageError) && !packageError) ++bundledCount;
        }
    }
    std::cout << "C+ (PTS / PRCYTERAS) Beta 1.1 (yerel paket katalogi: " << bundledCount << " paket)\n"
              << "Kullanim: pts cargo <kaynak.pts> [-o <herhangi-bir-konum\\cikti.exe>] [--release] [--portable] [--windowed]\n"
              << "          [--toml [pts.toml]] veya --toml=<yol> (istege bagli proje/release ayarlari)\n"
              << "          pts cargo <kaynak.pts> --debug  (kaynak satiri hata ayiklama bilgisi)\n"
              << "          pts test [klasor|test.pts]  (test dosyalarini derle ve calistir)\n"
              << "          pts doc [paket]  (yerel standart kutuphane belgeleri)\n"
              << "          pts lsp  (stdio ile LSP: tamamlama, hover, diagnostics)\n"
              << "          pts cargo <kaynak.pts> --release-max [--pgo-use=<profdata>]\n"
              << "          pts cargo <kaynak.pts> --pgo-generate | --pgo-use=<profdata>\n"
              << "          pts cargo pgo-merge <cikti.profdata> <girdi.profraw...>\n"
              << "          pts cargo install <paket>  (dagitim paketini kurar; varsa upstream'i indirir)\n"
              << "          pts cargo install <paket1> <paket2> ...\n"
              << "          pts cargo install --all  (dagitimdaki tum PTS paketlerini kurar)\n"
              << "          pts cargo list\n"
              << "          pts cargo search\n"
              << "          pts cargo uninstall <paket>\n"
              << "          pts cargo uninstall --all  (LOCALAPPDATA\\PRCYTERAS\\packages altindaki tum kurulu paketleri kaldirir)\n"
              << "Ornek: pts cargo merhaba.pts\n"
              << "Oyun: pts cargo oyun.pts --windowed --release\n"
              << "Android APK: pts cargo uygulama.pts --android [-o uygulama.apk]\n"
              << "iOS IPA derlemesi macOS ve Xcode gerektirir.\n"
              << "Baska konuma: pts cargo \"C:\\Projeler\\oyun.pts\" -o \"D:\\Derlemeler\\oyun.exe\" --windowed --release\n"
              << "Paket kur: pts cargo install <paket> | tum paketler: pts cargo install --all\n"
              << "Indirme yuzdesi yalnizca manifestteki upstream dosyalari icin gercek aktarilan baytlardan hesaplanir.\n"
              << "Upstream bulunmayan PTS modulleri dagitim paketinden kurulur; sahte indirme gosterilmez.\n"
              << "Kurulu paketler: %LOCALAPPDATA%\\PRCYTERAS\\packages\n"
              << "--release\n"
              << "PCY\n"
              << "Zig/LLVM\n"
              << "LLVM Clang++\n"
              << "LLD\n"
              << "LLVM opt\n"
              << "Polly\n"
              << "prcyteras-polly.dll\n"
              << "GNU OpenMP/libgomp\n"
              << "LLVM PGO\n"
              << "clang.exe\n"
              << "llvm-profdata.exe\n"
              << "libclang_rt.profile-x86_64.a\n"
              << "mimalloc\n"
              << "-O3\n"
              << "-flto=full\n"
              << "-march=native\n"
              << "-mtune=native\n"
              << "-mcpu=native\n"
              << "-fno-rtti\n"
              << "-fomit-frame-pointer\n"
              << "-ffunction-sections\n"
              << "-fdata-sections\n"
              << "-Wl,--gc-sections\n"
              << "-Wl,-s\n"
              << "fast-math\n"
              << "fastcc\n"
              << "tail calls\n"
              << "noalias/nocapture\n"
              << "loop vectorization\n"
              << "loop interleaving\n"
              << "64-byte alignment\n"
              << "default<O3>\n"
              << "polly\n"
              << "-polly-vectorizer=stripmine\n"
              << "-polly-parallel\n"
              << "-polly-omp-backend=GNU\n"
              << "-fopenmp=libgomp\n"
              << "pgo-instr-gen\n"
              << "pgo-instr-use-pipeline\n"
              << "-fprofile-instr-use\n"
              << "-fprofile-instr-generate\n"
              << "PTS_RUNTIME_OPENMP\n";
    return 0;
}

int wmain(int argc, wchar_t** argv) {
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
    fs::path diagnosticSourcePath;
    std::string diagnosticSource;
    if (argc < 2 || std::wstring(argv[1]) == L"--yardim" || std::wstring(argv[1]) == L"--help") return usage();
    if (std::wstring(argv[1]) == L"lsp") {
        if (argc != 2) {
            std::wcerr << L"Kullanim: pts lsp\n";
            return 1;
        }
        return runLanguageServer() ? 0 : 1;
    }
    if (std::wstring(argv[1]) == L"test" || std::wstring(argv[1]) == L"testler") {
        if (argc > 3) {
            std::wcerr << L"Kullanim: pts test [klasor|test.pts]\n";
            return 1;
        }
        try {
            return runTestSuite(argc == 3 ? fs::path(argv[2]) : fs::path{});
        } catch (const std::exception& error) {
            std::cerr << "PRCYTERAS test hatasi: " << error.what() << "\n";
            return 1;
        }
    }
    if (std::wstring(argv[1]) == L"doc" || std::wstring(argv[1]) == L"docs") {
        if (argc > 3) {
            std::wcerr << L"Kullanim: pts doc [paket]\n";
            return 1;
        }
        try {
            return showPackageDocumentation(argc == 3 ? std::wstring(argv[2]) : std::wstring{});
        } catch (const std::exception& error) {
            std::cerr << "PRCYTERAS dokumantasyon hatasi: " << error.what() << "\n";
            return 1;
        }
    }
    // ben yaptım opencode - 2026-11-14 - paket CLI komutlari
    if (std::wstring(argv[1]) == L"cargo" && argc >= 3) {
        const std::wstring command(argv[2]);
        if (command == L"--help" || command == L"-h" || command == L"--yardim")
            return usage();
        if (command == L"pgo-merge") {
            if (argc < 5) {
                std::wcerr << L"Kullanim: pts cargo pgo-merge <cikti.profdata> <girdi.profraw...>\n";
                return 1;
            }
            const fs::path profdata = findBundledProfdata(fs::path(executablePath()).parent_path());
            if (profdata.empty()) {
                std::wcerr << L"llvm-profdata.exe bulunamadi; LLVM araclarini kurulum dizinine ekleyin.\n";
                return 1;
            }
            std::wstring args = L"merge -o " + quoteArg(fs::absolute(fs::path(argv[3])).wstring()) + L" ";
            for (int i = 4; i < argc; ++i) args += quoteArg(fs::path(argv[i]).wstring()) + L" ";
            return static_cast<int>(runProcess(profdata.wstring(), args));
        }
        if (command == L"install" || command == L"kur") {
            try {
                if (argc == 3) {
                    std::wcerr << L"Kullanim: pts cargo install <paket> | tum paketler icin: pts cargo install --all\n";
                    return 1;
                }
                if (argc == 4 && std::wstring(argv[3]) == L"--all") return installAllBundledPackages();
                for (int i = 3; i < argc; ++i) installBundledPackage(argv[i]);
                return 0;
            } catch (const std::exception& e) {
                std::cerr << "PRCYTERAS paket hatasi: " << e.what() << "\n";
                return 1;
            }
        }
        if (command == L"list" || command == L"liste") {
            try { return listInstalledPackages(); }
            catch (const std::exception& e) { std::cerr << "PRCYTERAS paket hatasi: " << e.what() << "\n"; return 1; }
        }
        if (command == L"search" || command == L"ara") {
            try { return searchBundledPackages(); }
            catch (const std::exception& e) { std::cerr << "PRCYTERAS paket hatasi: " << e.what() << "\n"; return 1; }
        }
        if (command == L"uninstall" || command == L"kaldir") {
            if (argc < 4) {
                std::wcerr << L"Kullanim: pts cargo uninstall <paket> | pts cargo uninstall --all\n";
                return 1;
            }
            try {
                if (argc == 4 && std::wstring(argv[3]) == L"--all") return uninstallAllPackages();
                for (int i = 3; i < argc; ++i) {
                    if (std::wstring(argv[i]) == L"--all") {
                        std::wcerr << L"HATA: --all diger paket adlariyla birlikte kullanilamaz.\n";
                        return 1;
                    }
                }
                for (int i = 3; i < argc; ++i) uninstallPackage(argv[i]);
                return 0;
            } catch (const std::exception& e) {
                std::cerr << "PRCYTERAS paket hatasi: " << e.what() << "\n";
                return 1;
            }
        }
    }
    if (std::wstring(argv[1]) != L"cargo" || argc < 3) return usage();
    try {
        fs::path sourcePath(argv[2]);
        diagnosticSourcePath = sourcePath;
        std::wstring extension = sourcePath.extension().wstring();
        std::transform(extension.begin(), extension.end(), extension.begin(), towlower);
        if (extension != L".pts") throw std::runtime_error("Kaynak dosyasi .pts uzantisini kullanmali.");
        fs::path outputPath = sourcePath;
        outputPath.replace_extension(L".exe");
        bool releaseMode = false;
        bool debugMode = false;
        bool testExecutionMode = false;
        bool portableMode = false;
        bool windowed = false;
        bool androidMode = false;
        bool iosMode = false;
        bool releaseMax = false;
        bool cliRelease = false;
        bool cliReleaseMax = false;
        bool cliPortable = false;
        bool cliWindowed = false;
        bool tomlEnabled = false;
        std::optional<fs::path> tomlPath;
        std::optional<PtsTomlConfig> tomlConfig;
        bool pgoGenerate = false;
        fs::path pgoUsePath;
        fs::path pgoGeneratePath;
        for (int i = 3; i < argc; ++i) {
            if (std::wstring(argv[i]) == L"-o" && i + 1 < argc) outputPath = fs::path(argv[++i]);
            else if (std::wstring(argv[i]) == L"--release") { releaseMode = true; cliRelease = true; }
            else if (std::wstring(argv[i]) == L"--debug" || std::wstring(argv[i]) == L"-g") debugMode = true;
            else if (std::wstring(argv[i]) == L"--test-mode") testExecutionMode = true;
            else if (std::wstring(argv[i]) == L"--release-max") { releaseMode = true; releaseMax = true; cliReleaseMax = true; }
            else if (std::wstring(argv[i]) == L"--pgo-generate") { releaseMode = true; pgoGenerate = true; }
            else if (std::wstring(argv[i]).rfind(L"--pgo-use=", 0) == 0) {
                const std::wstring profile = std::wstring(argv[i]).substr(10);
                if (profile.empty()) throw std::runtime_error("--pgo-use= sonrasinda .profdata dosyasi verin.");
                releaseMode = true;
                pgoUsePath = fs::path(profile);
            }
            else if (std::wstring(argv[i]) == L"--toml") {
                tomlEnabled = true;
                if (i + 1 < argc && std::wstring(argv[i + 1]).rfind(L"-", 0) != 0)
                    tomlPath = fs::path(argv[++i]);
            }
            else if (std::wstring(argv[i]).rfind(L"--toml=", 0) == 0) {
                const std::wstring path = std::wstring(argv[i]).substr(7);
                if (path.empty()) throw std::runtime_error("--toml= sonrasinda pts.toml yolu verin.");
                tomlEnabled = true;
                tomlPath = fs::path(path);
            }
            else if (std::wstring(argv[i]) == L"--portable") { portableMode = true; cliPortable = true; }
            else if (std::wstring(argv[i]) == L"--windowed" || std::wstring(argv[i]) == L"--no-console") {
                windowed = true;
                cliWindowed = true;
            }
            else if (std::wstring(argv[i]) == L"--android") androidMode = true;
            else if (std::wstring(argv[i]) == L"--ios" || std::wstring(argv[i]) == L"--ıos") iosMode = true;
            else throw std::runtime_error("Bilinmeyen veya eksik derleme secenegi.");
        }
        if (tomlEnabled) {
            if (!tomlPath) tomlPath = sourcePath.parent_path() / L"pts.toml";
            if (!fs::exists(*tomlPath))
                throw std::runtime_error("pts.toml dosyasi bulunamadi: " + tomlPath->string());
            if (!fs::is_regular_file(*tomlPath))
                throw std::runtime_error("pts.toml normal bir dosya olmali: " + tomlPath->string());
            tomlConfig = readPtsToml(*tomlPath);
            portableMode = tomlConfig->portable.value_or(false) || cliPortable;
            windowed = tomlConfig->windowed.value_or(false) || cliWindowed;
            if (tomlConfig->hasRelease) {
                if (cliRelease || cliReleaseMax)
                    std::cerr << "Uyari: zaten optimizasyon kullaniliyor! --release/--release-max yerine pts.toml [release] ayarlari kullaniliyor.\n";
                releaseMode = true;
                releaseMax = false;
                pgoGenerate = false;
                pgoUsePath = tomlConfig->pgoProfile.value_or(fs::path{});
            }
        }
        if (pgoGenerate && !pgoUsePath.empty())
            throw std::runtime_error("--pgo-generate ve --pgo-use ayni derlemede kullanilamaz.");
        if (iosMode) throw std::runtime_error("--ios/--ıos IPA derlemesi Windows'ta kullanilamaz; macOS ve Xcode gereklidir.");
        if (androidMode && debugMode)
            throw std::runtime_error("--debug su anda yalnizca Windows x64 ciktilarinda desteklenir.");
        if (androidMode && (pgoGenerate || !pgoUsePath.empty()))
            throw std::runtime_error("PGO su anda Windows x64 hedefinde desteklenir; Android derlemesi degistirilmeden birakildi.");
        if (androidMode && windowed) throw std::runtime_error("--android ile --windowed kullanilamaz; Android uygulamasi kendi penceresinde calisir.");
        if (androidMode && portableMode) throw std::runtime_error("--portable yalnizca Windows x64 --release ciktisi icin kullanilabilir.");
        if (portableMode && !releaseMode) throw std::runtime_error("--portable secenegi --release ile birlikte kullanilmali.");
        if (androidMode) outputPath.replace_extension(L".apk");
        else outputPath.replace_extension(L".exe");
        fs::path absoluteOutput = fs::absolute(outputPath);
        configureZigCacheDefaults();
        std::ifstream input(sourcePath, std::ios::binary);
        if (!input) throw std::runtime_error("Kaynak dosyasi acilamadi: " + sourcePath.string());
        std::string source((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
        diagnosticSource = source;
        Lexer lexer(source);
        std::vector<Token> sourceTokens=lexer.scan();
        scanForMaliciousCode(sourceTokens);
        DWORD pid = GetCurrentProcessId();
        fs::path tempDir = fs::temp_directory_path() /
            ("prcyteras_" + std::to_string(pid) + "_" + std::to_string(GetTickCount64()));
        fs::create_directories(tempDir);
        NativeIRParser parser(std::move(sourceTokens), sourcePath, releaseMode, debugMode, testExecutionMode);
        std::string generated = applyReleaseIRHints(parser.parse(windowed, androidMode ? "aarch64-linux-android" : "x86_64-w64-windows-gnu"), releaseMode);
        std::string pcyOptimizedIR,pcySummary,pcyError;
        if(!pcy_optimize_llvm_ir(generated,pcyOptimizedIR,pcySummary,pcyError))
            throw std::runtime_error("PCY LLVM IR optimizasyonu basarisiz: "+pcyError);
        generated=std::move(pcyOptimizedIR);
        std::cout<<"PCY LLVM IR ("<<(releaseMode?"--release":"normal")<<"): "<<pcySummary<<"\n";
        fs::path tempSource = tempDir / L"main.ll";
        {
            std::ofstream ir(tempSource, std::ios::binary | std::ios::trunc);
            if (!ir) throw std::runtime_error("Gecici LLVM IR dosyasi olusturulamadi.");
            ir.write(generated.data(), static_cast<std::streamsize>(generated.size()));
        }
        std::vector<wchar_t> irDumpPath(32768);
        const DWORD irDumpLength=GetEnvironmentVariableW(L"PRCYTERAS_DUMP_IR",irDumpPath.data(),static_cast<DWORD>(irDumpPath.size()));
        if(irDumpLength>0&&irDumpLength<irDumpPath.size())
            fs::copy_file(tempSource,fs::path(std::wstring(irDumpPath.data(),irDumpLength)),fs::copy_options::overwrite_existing);
        const fs::path originalGeneratedIR = tempSource;
        const fs::path executableDirectory = fs::path(executablePath()).parent_path();
        fs::path compiler = executableDirectory / L"zig" / L"zig.exe";
        fs::path ltoCompiler;
        fs::path ucrtRoot;
        fs::path ucrtGccLib;
        bool useNativeLto = false;
        fs::path optTool;
        fs::path pollyPlugin;
        fs::path configuredCompiler;
        const bool tomlReleaseActive = tomlConfig && tomlConfig->hasRelease;
        bool configuredOptTool = tomlReleaseActive && tomlConfig->optTool.has_value();
        bool configuredPasses = tomlReleaseActive && tomlConfig->passes.has_value();
        bool configuredFlags = tomlReleaseActive && tomlConfig->flags.has_value();
        bool configuredReleaseTools = configuredOptTool || (tomlReleaseActive && tomlConfig->compiler.has_value());
        std::vector<std::wstring> releaseFlags;
        std::wstring configuredPassPipeline;
        bool forceZigFallback = false;
        if (tomlReleaseActive) {
            if (tomlConfig->flags) {
                for (const std::string& flag : *tomlConfig->flags)
                    releaseFlags.push_back(tomlUtf8Path(flag).wstring());
            }
            if (tomlConfig->passes) {
                for (const std::string& pass : *tomlConfig->passes) {
                    if (!configuredPassPipeline.empty()) configuredPassPipeline += L",";
                    configuredPassPipeline += tomlUtf8Path(pass).wstring();
                }
            }
            if (androidMode && (configuredOptTool || configuredPasses ||
                                (tomlConfig->compiler && !tomlConfig->compiler->empty()) || configuredFlags))
                throw std::runtime_error("ozel [release] araclari/passes/flags su anda yalnizca Windows x64 derlemesinde desteklenir.");
        }
        const bool hadTomlReleaseOverrides = tomlReleaseActive &&
            (configuredReleaseTools || configuredPasses || configuredFlags || tomlConfig->pgoProfile.has_value());
        if (!fs::exists(compiler)) throw std::runtime_error("LLVM arac zinciri bulunamadi. PRCYTERAS kurulumunu onarin.");
        if (androidMode && releaseMode) {
            const fs::path llvmDirectory = executableDirectory / L"llvm";
            optTool = llvmDirectory / L"bin" / L"opt.exe";
            pollyPlugin = llvmDirectory / L"bin" / L"prcyteras-polly.dll";
            if (!fs::exists(optTool) || !fs::exists(pollyPlugin))
                throw std::runtime_error("Android --release icin LLVM Polly araclari eksik. PRCYTERAS kurulumunu onarin.");
        } else if (releaseMode) {
            const fs::path llvmDirectory = executableDirectory / L"llvm";
            const fs::path candidateOpt = llvmDirectory / L"bin" / L"opt.exe";
            const fs::path candidatePolly = llvmDirectory / L"bin" / L"prcyteras-polly.dll";
            ltoCompiler = llvmDirectory / L"bin" / L"clang++.exe";
            if (fs::exists(candidateOpt)) optTool = candidateOpt;
            if (!optTool.empty() && fs::exists(candidatePolly)) {
                pollyPlugin = candidatePolly;
            }
            std::vector<fs::path> ucrtCandidates;
            std::vector<wchar_t> msysRoot(32768);
            const DWORD msysRootLength = GetEnvironmentVariableW(L"PRCYTERAS_MSYS2_ROOT", msysRoot.data(),
                static_cast<DWORD>(msysRoot.size()));
            if (msysRootLength > 0 && msysRootLength < msysRoot.size())
                ucrtCandidates.push_back(fs::path(std::wstring(msysRoot.data(), msysRootLength)) / L"ucrt64");
            ucrtCandidates.emplace_back(L"C:/msys64/ucrt64");
            for (const fs::path& candidate : ucrtCandidates) {
                const fs::path gccRoot = candidate / L"lib" / L"gcc" / L"x86_64-w64-mingw32";
                if (!fs::exists(candidate / L"include" / L"c++") ||
                    !fs::exists(candidate / L"lib" / L"libstdc++.a") ||
                    !fs::exists(candidate / L"lib" / L"libwinpthread.a") ||
                    !fs::exists(gccRoot)) continue;
                std::error_code versionError;
                fs::path newestGcc;
                for (const auto& entry : fs::directory_iterator(gccRoot, versionError)) {
                    if (!entry.is_directory()) continue;
                    if (newestGcc.empty() || entry.path().filename().wstring() > newestGcc.filename().wstring())
                        newestGcc = entry.path();
                }
                if (versionError || newestGcc.empty() || !fs::exists(newestGcc / L"libgcc.a")) continue;
                ucrtRoot = candidate;
                ucrtGccLib = newestGcc;
                break;
            }
            useNativeLto = fs::exists(ltoCompiler) && !ucrtRoot.empty();
            if (releaseMode && !useNativeLto)
                std::wcerr << L"Not: UCRT64/LLVM 23 LTO araclari bulunamadi; Full LTO/LLD kullanilamayacak, Zig/LLVM -O3 yedek yolu kullanilacak.\n";
        }
        if (releaseMode && tomlReleaseActive) {
            if (tomlConfig->optTool) {
                if (fs::is_regular_file(*tomlConfig->optTool)) optTool = *tomlConfig->optTool;
                else {
                    std::wcerr << L"Uyari: pts.toml opt_tool bulunamadi; Zig/LLVM -O3 yedek yolu kullanilacak: "
                               << tomlConfig->optTool->wstring() << L"\n";
                    forceZigFallback = true;
                }
            }
            if (tomlConfig->compiler) {
                if (fs::is_regular_file(*tomlConfig->compiler)) configuredCompiler = *tomlConfig->compiler;
                else {
                    std::wcerr << L"Uyari: pts.toml compiler bulunamadi; Zig/LLVM -O3 yedek yolu kullanilacak: "
                               << tomlConfig->compiler->wstring() << L"\n";
                    forceZigFallback = true;
                }
                if (!configuredCompiler.empty()) {
                    ltoCompiler = configuredCompiler;
                    useNativeLto = !ucrtRoot.empty();
                }
            }
            if (configuredPasses && optTool.empty()) {
                std::wcerr << L"Uyari: pts.toml passes icin LLVM opt araci bulunamadi; Zig/LLVM -O3 yedek yolu kullanilacak.\n";
                forceZigFallback = true;
            }
            if (forceZigFallback) {
                configuredCompiler.clear();
                useNativeLto = false;
                optTool.clear();
                pollyPlugin.clear();
                releaseFlags.clear();
                configuredPassPipeline.clear();
                pgoUsePath.clear();
                pgoGenerate = false;
            }
        }
        bool openmpRuntimeAvailable=releaseMode&&useNativeLto&&
            fs::exists(ucrtRoot/L"lib"/L"libgomp.a");
        const bool hasGeneratedLoops=generated.find("!llvm.loop")!=std::string::npos;
        bool enablePollyParallel=openmpRuntimeAvailable&&hasGeneratedLoops&&!pollyPlugin.empty();
        bool enableThreadedListReduction=openmpRuntimeAvailable&&
            generated.find("call i64 @pts_list_sum_i64_slot(")!=std::string::npos;
        bool enableOpenMP=enablePollyParallel||enableThreadedListReduction;
        fs::path pgoNativeObject;
        auto enterZigFallback = [&](const std::string& reason) {
            if (!reason.empty())
                std::cerr << "Uyari: " << reason << "; Zig/LLVM -O3 yedek yoluna geciliyor.\n";
            forceZigFallback = true;
            configuredCompiler.clear();
            configuredOptTool = false;
            configuredPasses = false;
            configuredFlags = false;
            configuredReleaseTools = false;
            useNativeLto = false;
            optTool.clear();
            pollyPlugin.clear();
            releaseFlags.clear();
            configuredPassPipeline.clear();
            pgoUsePath.clear();
            pgoGenerate = false;
            pgoGeneratePath.clear();
            pgoNativeObject.clear();
            tempSource = originalGeneratedIR;
            openmpRuntimeAvailable = false;
            enablePollyParallel = false;
            enableThreadedListReduction = false;
            enableOpenMP = false;
        };
        if (forceZigFallback) enterZigFallback({});
        if (releaseMode && !tomlReleaseActive && !forceZigFallback && !pgoGenerate && pgoUsePath.empty()) {
            const fs::path defaultProfile = executableDirectory / L"profiles" / L"default.profdata";
            if (fs::exists(defaultProfile)) pgoUsePath = defaultProfile;
            else if (releaseMax) std::wcout << L"Not: PGO profili yok; Full LTO ve sabit optimizasyonlarla devam edilecek.\n";
            else std::wcout << L"Not: varsayilan PGO profili yok; PGO icin --pgo-use=<profdata> verin.\n";
        }
        const std::wstring windowsOptTargetArgs = L"-mtriple=x86_64-w64-windows-gnu -mcpu=" +
            std::wstring(portableMode ? L"x86-64" : L"native");
        if (!pgoUsePath.empty()) {
            pgoUsePath = fs::absolute(pgoUsePath);
            if (!fs::exists(pgoUsePath)) throw std::runtime_error("PGO profili bulunamadi: " + pgoUsePath.string());
        }
        if (pgoGenerate) {
            pgoGeneratePath = absoluteOutput;
            pgoGeneratePath.replace_extension(L".profraw");
        }
        fs::path mimallocInclude;
        fs::path mimallocLibrary;
        if (releaseMode && !androidMode) {
            const fs::path mimallocRoot = executableDirectory / L"mimalloc";
            const fs::path header = mimallocRoot / L"include" / L"mimalloc-new-delete.h";
            const std::array<fs::path, 4> candidates = {
                mimallocRoot / L"lib" / L"mimalloc.lib",
                mimallocRoot / L"lib" / L"mimalloc-static.lib",
                mimallocRoot / L"lib" / L"libmimalloc.a",
                mimallocRoot / L"lib" / L"libmimalloc-static.a"
            };
            if (fs::exists(header)) {
                for (const auto& candidate : candidates) {
                    if (fs::exists(candidate)) { mimallocInclude = header.parent_path(); mimallocLibrary = candidate; break; }
                }
            }
        }
        const bool customOptPipeline = configuredPasses || configuredOptTool;
        if (releaseMode && !forceZigFallback && !androidMode && !pgoGenerate && pgoUsePath.empty() &&
            !optTool.empty() && (customOptPipeline || !pollyPlugin.empty())) {
            const fs::path optimizedIR = tempDir / L"main.windows.optimized.ll";
            const bool pipelineRequestsPolly = configuredPasses &&
                configuredPassPipeline.find(L"polly") != std::wstring::npos;
            const bool loadPollyPlugin = !pollyPlugin.empty() &&
                (!customOptPipeline || pipelineRequestsPolly);
            const std::wstring passPipeline = configuredPasses ? configuredPassPipeline :
                (configuredOptTool ? L"default<O3>" : L"default<O3>,polly");
            std::wstring optArgs;
            if (loadPollyPlugin)
                optArgs += quoteArg(L"-load-pass-plugin=" + pollyPlugin.wstring()) + L" ";
            optArgs += windowsOptTargetArgs + L" ";
            if (!customOptPipeline || pipelineRequestsPolly)
                optArgs += L"-polly -polly-vectorizer=stripmine ";
            if (enablePollyParallel && (!customOptPipeline || pipelineRequestsPolly))
                optArgs += L"-polly-parallel -polly-omp-backend=GNU ";
            optArgs += L"-passes=" + passPipeline + L" " +
                quoteArg(tempSource.wstring()) + L" -S -o " + quoteArg(optimizedIR.wstring());
            DWORD optCode = 1;
            try {
                optCode = runProcess(optTool.wstring(), optArgs);
            } catch (const std::exception& error) {
                std::cerr << "Uyari: pts.toml LLVM opt araci baslatilamadi: " << error.what() << "\n";
            }
            if (optCode == 0) {
                tempSource = optimizedIR;
                if (!customOptPipeline)
                    std::wcout << L"Windows --release: Polly dongu iyilestirmeleri uygulandi.\n";
            } else if (customOptPipeline) {
                enterZigFallback("pts.toml LLVM opt/passes islemi basarisiz");
            } else {
                std::wcerr << L"Uyari: Polly bu IR icin calismadi; O3 derlemesiyle devam ediliyor.\n";
            }
        }
        if (!pgoUsePath.empty() && pgoUsePath.extension() != L".profdata")
            throw std::runtime_error("--pgo-use, llvm-profdata ile birlestirilmis .profdata dosyasi bekler.");
        if (!pgoUsePath.empty()) {
            if (!fs::exists(pgoUsePath)) throw std::runtime_error("PGO profdata dosyasi bulunamadi: " + pgoUsePath.string());
        }
        fs::path runtimeSource = executableDirectory / L"pts_runtime.cpp";
        if (!fs::exists(runtimeSource)) throw std::runtime_error("PRCYTERAS yerlesik calisma kutuphanesi bulunamadi. Kurulumu yenileyin.");
        fs::path iconResource = executableDirectory / L"pts.res";
        const bool upstreamArgon2Used = parser.usedStandardLibraryModules().count("Argon2") != 0;
        const fs::path argon2SourceRoot = installedPackagesRoot() / L"argon2" / L"upstream" /
            L"phc-winner-argon2-f57e61e19229e23c4445b85494dbf7c07de721cb";
        const fs::path argon2Source = argon2SourceRoot / L"src";
        const fs::path argon2Library = argon2SourceRoot / L"lib" / L"libargon2.a";
        const std::array<fs::path, 6> argon2Sources = {
            argon2Source / L"argon2.c", argon2Source / L"core.c", argon2Source / L"blake2" / L"blake2b.c",
            argon2Source / L"thread.c", argon2Source / L"encoding.c", argon2Source / L"ref.c"};
        if (upstreamArgon2Used) {
            if (androidMode)
                throw std::runtime_error("PHC Argon2 upstream baglantisi su an Windows x64 derleme hedefi icindir; Android runtime destegi yok.");
            if (!fs::is_regular_file(argon2SourceRoot / L"include" / L"argon2.h") || !fs::is_regular_file(argon2Library) ||
                !std::all_of(argon2Sources.begin(), argon2Sources.end(), [](const fs::path& source) { return fs::is_regular_file(source); }))
                throw std::runtime_error("Argon2 upstream kaynagi kurulu degil. Once pts cargo install argon2 calistirin.");
        }

        // PGO profile data is LLVM-version-specific. Zig 0.17 embeds Clang 22,
        // while the shipped profiling tools are LLVM 23. Run PGO IR passes with
        // the matching LLVM 23 tools; use Clang 23 for LTO when UCRT64 is present.
        if (!forceZigFallback && (pgoGenerate ||
            (!pgoUsePath.empty() && (!useNativeLto || configuredPasses || configuredOptTool)))) {
            const fs::path llvmDirectory = executableDirectory / L"llvm";
            const fs::path profileClang = llvmDirectory / L"bin" / L"clang.exe";
            if (!fs::is_regular_file(profileClang) || optTool.empty()) {
                if (tomlReleaseActive) {
                    enterZigFallback("pts.toml PGO araci bulunamadi");
                } else if (!fs::is_regular_file(profileClang)) {
                    throw std::runtime_error("PGO icin LLVM profilleme araclari bulunamadi: llvm\\bin\\clang.exe gerekli.");
                } else {
                    throw std::runtime_error("PGO icin uyumlu llvm\\bin\\opt.exe gerekli.");
                }
            }

            if (!forceZigFallback) {
            const fs::path pgoInputIR = tempDir / (pgoGenerate ? L"main.pgo-instrumented.ll" : L"main.pgo-use.ll");
            pgoNativeObject = tempDir / L"main.pgo.obj";
            std::wstring pgoOptArgs;
            const bool pgoUsesConfiguredPipeline = configuredPasses || configuredOptTool;
            const std::wstring pgoPassPipeline = configuredPasses ? configuredPassPipeline : L"default<O3>";
            if (pgoGenerate && useNativeLto) {
                // Clang instruments every module at the Full-LTO link. Do not
                // pre-instrument this IR with opt or the counters are duplicated.
                pgoOptArgs = L"-passes=" + pgoPassPipeline;
            } else if (pgoGenerate) {
                pgoOptArgs = L"-passes=pgo-instr-gen," + pgoPassPipeline;
            } else {
                pgoOptArgs = L"-pgo-kind=pgo-instr-use-pipeline " +
                    quoteArg(L"-profile-file=" + pgoUsePath.wstring()) + L" -passes=" + pgoPassPipeline;
            }
            const bool pgoPipelineRequestsPolly = configuredPasses &&
                configuredPassPipeline.find(L"polly") != std::wstring::npos;
            const bool loadPgoPolly = !pollyPlugin.empty() &&
                (!pgoUsesConfiguredPipeline || pgoPipelineRequestsPolly);
            if (loadPgoPolly) {
                pgoOptArgs = quoteArg(L"-load-pass-plugin=" + pollyPlugin.wstring()) + L" " + pgoOptArgs;
                if (!pgoUsesConfiguredPipeline)
                    pgoOptArgs += L",polly -polly -polly-vectorizer=stripmine";
                else if (pgoPipelineRequestsPolly)
                    pgoOptArgs += L" -polly -polly-vectorizer=stripmine";
                if(enablePollyParallel && (!pgoUsesConfiguredPipeline || pgoPipelineRequestsPolly))
                    pgoOptArgs+=L" -polly-parallel -polly-omp-backend=GNU";
            }
            pgoOptArgs += L" " + windowsOptTargetArgs;
            pgoOptArgs += L" -S " + quoteArg(tempSource.wstring()) + L" -o " + quoteArg(pgoInputIR.wstring());
            DWORD pgoOptCode = 1;
            try {
                pgoOptCode = runProcess(optTool.wstring(), pgoOptArgs);
            } catch (const std::exception& error) {
                if (!tomlReleaseActive) throw;
                std::cerr << "Uyari: pts.toml PGO opt araci baslatilamadi: " << error.what() << "\n";
            }
            if (pgoOptCode != 0) {
                if (!tomlReleaseActive)
                    throw std::runtime_error("LLVM PGO IR islemi basarisiz oldu; profil/arac surumlerini ve Polly eklentisini kontrol edin.");
                enterZigFallback("pts.toml PGO LLVM opt islemi basarisiz");
            }

            if (!forceZigFallback && useNativeLto && !pgoGenerate && pgoUsesConfiguredPipeline)
                pgoUsePath.clear();
            if (!forceZigFallback && useNativeLto) {
                // Keep PGO-bearing IR intact for Clang 23's LTO link so runtime
                // functions can be optimized in the same link-time pipeline.
                tempSource = pgoInputIR;
                pgoNativeObject.clear();
            } else if (!forceZigFallback) {
                // The opt pipeline above performs release optimization. Keep
                // codegen at O0 to preserve the CFG used for profile matching.
                std::wstring profileCodegenArgs = L"-target x86_64-w64-windows-gnu -O0 -c ";
                if (pgoGenerate)
                    profileCodegenArgs += quoteArg(L"-fprofile-instr-generate=" + pgoGeneratePath.wstring()) + L" ";
                if (releaseMode && !portableMode) profileCodegenArgs += L"-march=native -mtune=native ";
                profileCodegenArgs += quoteArg(pgoInputIR.wstring()) + L" -o " + quoteArg(pgoNativeObject.wstring());
                DWORD profileCodegen = 1;
                try {
                    profileCodegen = runProcess(profileClang.wstring(), profileCodegenArgs);
                } catch (const std::exception& error) {
                    if (!tomlReleaseActive) throw;
                    std::cerr << "Uyari: pts.toml PGO kod araci baslatilamadi: " << error.what() << "\n";
                }
                if (profileCodegen != 0) {
                    if (!tomlReleaseActive)
                        throw std::runtime_error("LLVM PGO kod uretimi basarisiz oldu; arac ve profil surumlerini kontrol edin.");
                    enterZigFallback("pts.toml PGO kod uretimi basarisiz");
                }
            }
            }
        }

        std::ifstream runtimeInput(runtimeSource, std::ios::binary);
        if (!runtimeInput) throw std::runtime_error("PRCYTERAS runtime kaynagi okunamadi.");
        const std::string runtimeText((std::istreambuf_iterator<char>(runtimeInput)), std::istreambuf_iterator<char>());
        const fs::path runtimeVisibilityHeader = tempDir / L"pts_runtime_visibility.h";
        std::ofstream visibility(runtimeVisibilityHeader, std::ios::binary | std::ios::trunc);
        if (!visibility) throw std::runtime_error("Runtime baglanti haritasi olusturulamadi.");
        visibility << "#pragma once\n";
        visibility << "#define PTS_RELEASE_BUILD " << (releaseMode ? 1 : 0) << '\n';
        for (const std::string& module : stdlibNamespaces()) {
            const bool used = !releaseMode || parser.usedStandardLibraryModules().count(module) != 0;
            visibility << "#define PTS_MOD_USED_" << module << ' ' << (used ? 1 : 0) << '\n';
        }
        const std::string apiMarker = "PTS_RUNTIME_API(";
        std::size_t apiPosition = 0;
        std::size_t apiCount = 0;
        bool runtimeRequired = false;
        while ((apiPosition = runtimeText.find(apiMarker, apiPosition)) != std::string::npos) {
            const std::size_t nameStart = apiPosition + apiMarker.size();
            const std::size_t nameEnd = runtimeText.find(')', nameStart);
            if (nameEnd == std::string::npos) throw std::runtime_error("Runtime API isaretlemesi hatali.");
            const std::string name = runtimeText.substr(nameStart, nameEnd - nameStart);
            const std::string irName = "@" + name;
            std::size_t irPosition = 0;
            std::size_t references = 0;
            while ((irPosition = generated.find(irName, irPosition)) != std::string::npos) {
                const std::size_t afterName = irPosition + irName.size();
                if (afterName == generated.size() ||
                    !(std::isalnum(static_cast<unsigned char>(generated[afterName])) || generated[afterName] == '_')) {
                    ++references;
                }
                irPosition += irName.size();
            }
            const bool used = references > 1;
            runtimeRequired = runtimeRequired || used;
            visibility << "#define PTS_RUNTIME_USED_" << name << ' ' << (used ? 1 : 0) << '\n';
            ++apiCount;
            apiPosition = nameEnd + 1;
        }
        visibility.close();
        if (apiCount == 0) throw std::runtime_error("Runtime API baglanti isaretleri bulunamadi.");

        if (!absoluteOutput.parent_path().empty()) fs::create_directories(absoluteOutput.parent_path());
        DWORD result = 0;
        if (androidMode) {
            std::wcout << L"PTS Android ARM64 APK olusturuluyor...\n";
            try {
                result = buildAndroidApk(compiler, executableDirectory / L"pts_android_runtime.c",
                    sourcePath, tempDir, absoluteOutput, generated, releaseMode, optTool, pollyPlugin);
            } catch (...) {
                std::error_code ignored;
                fs::remove_all(tempDir, ignored);
                throw;
            }
        } else {
            fs::path finalCompiler = compiler;
            auto buildCompilerArguments = [&](bool forceBuiltin) {
                const bool nativeLto = useNativeLto && !forceBuiltin;
                const bool directConfiguredCompiler = !configuredCompiler.empty() && !nativeLto && !forceBuiltin;
                std::wstring args;
                if (nativeLto) {
                    finalCompiler = ltoCompiler;
                    args = L"--target=x86_64-w64-windows-gnu --sysroot=" + quoteArg(ucrtRoot.generic_wstring()) +
                        L" -stdlib=libstdc++ -B " + quoteArg((ucrtRoot / L"bin").generic_wstring()) +
                        L" -L " + quoteArg((ucrtRoot / L"lib").generic_wstring()) +
                        L" -L " + quoteArg(ucrtGccLib.generic_wstring()) +
                        L" -fuse-ld=lld -std=c++20 -O3 -static -I " + quoteArg(tempDir.wstring()) +
                        L" -lgdi32 -luser32 -lwinmm -lmsimg32 -ld3d11 -ldxgi -ld3dcompiler_47 -lwindowscodecs"
                        L" -lole32 -loleaut32 -luuid -lmfplat -lmfreadwrite -lmfuuid -lshell32 -ladvapi32"
                        L" -lbcrypt -lwininet -lws2_32 -liphlpapi -lcomdlg32 -flto=full ";
                } else if (directConfiguredCompiler) {
                    finalCompiler = configuredCompiler;
                    args = L"-target x86_64-windows-gnu -O3 -I " + quoteArg(tempDir.wstring()) +
                        L" -std=c++20 -static -lgdi32 -luser32 -lwinmm -lmsimg32 -ld3d11 -ldxgi -ld3dcompiler_47 -lwindowscodecs"
                        L" -lole32 -loleaut32 -luuid -lmfplat -lmfreadwrite -lmfuuid -lshell32 -ladvapi32 -lbcrypt -lwininet -lws2_32 -liphlpapi -lcomdlg32 ";
                } else {
                    finalCompiler = compiler;
                    args = L"c++ -target x86_64-windows-gnu -O3 -I " +
                        quoteArg(tempDir.wstring()) +
                        L" -std=c++20 -static -lgdi32 -luser32 -lwinmm -lmsimg32 -ld3d11 -ldxgi -ld3dcompiler_47 -lwindowscodecs -lole32 -loleaut32 -luuid -lmfplat -lmfreadwrite -lmfuuid -lshell32 -ladvapi32 -lbcrypt -lwininet -lws2_32 -liphlpapi -lcomdlg32 ";
                }
                if (releaseMode) {
                    args += L"-fno-rtti ";
                    args += debugMode?L"-fno-omit-frame-pointer ":L"-fomit-frame-pointer ";
                    args += L"-ffunction-sections -fdata-sections -Wl,--gc-sections ";
                    if (!debugMode) args += L"-Wl,-s ";
                    if (!mimallocLibrary.empty() &&
                        (!nativeLto || mimallocLibrary.extension() == L".a")) {
                        args += L"-DPTS_USE_MIMALLOC=1 -I " + quoteArg(mimallocInclude.wstring()) + L" ";
                    }
                    if (debugMode) args += L"-g ";
                }
                if (upstreamArgon2Used)
                    args += L"-DPTS_USE_UPSTREAM_ARGON2=1 -DARGON2_NO_THREADS -I " +
                        quoteArg((argon2SourceRoot / L"include").wstring()) + L" -I " + quoteArg(argon2Source.wstring()) + L" ";
                if (releaseMode && !portableMode)
                    args += (nativeLto || directConfiguredCompiler)
                        ? L"-march=native -mtune=native " : L"-mcpu=native ";
                if(enableOpenMP && nativeLto)args+=L"-fopenmp=libgomp ";
                if(enableThreadedListReduction && nativeLto)args+=L"-DPTS_RUNTIME_OPENMP=1 ";
                if (windowed) args += (nativeLto || directConfiguredCompiler)
                    ? L"-Wl,--subsystem,windows " : L"-Wl,--subsystem=windows ";
                if (!pgoUsePath.empty() && nativeLto)
                    args += quoteArg(L"-fprofile-instr-use=" + pgoUsePath.generic_wstring()) + L" ";
                if (configuredFlags && !forceBuiltin)
                    for (const std::wstring& flag : releaseFlags) args += quoteArg(flag) + L" ";
                args += quoteArg(pgoNativeObject.empty() ? tempSource.wstring() : pgoNativeObject.wstring()) + L" ";
                if (runtimeRequired) args += quoteArg(runtimeSource.wstring()) + L" ";
                if (upstreamArgon2Used) args += quoteArg(argon2Library.wstring()) + L" ";
                if (fs::exists(iconResource)) args += quoteArg(iconResource.wstring()) + L" ";
                if (pgoGenerate && nativeLto)
                    args += quoteArg(L"-fprofile-instr-generate=" + pgoGeneratePath.generic_wstring()) + L" ";
                if (pgoGenerate && !nativeLto) {
                    const fs::path profileRuntime = executableDirectory / L"llvm" / L"lib" / L"clang" /
                        L"23" / L"lib" / L"windows" / L"libclang_rt.profile-x86_64.a";
                    if (!fs::exists(profileRuntime))
                        throw std::runtime_error("PGO profil runtime'i bulunamadi; PRCYTERAS llvm\\lib\\clang\\23 klasorunu denetleyin.");
                    args += quoteArg(profileRuntime.wstring()) + L" ";
                }
                if (!mimallocLibrary.empty() &&
                    (!nativeLto || mimallocLibrary.extension() == L".a"))
                    args += quoteArg(mimallocLibrary.wstring()) + L" ";
                if (nativeLto && (runtimeRequired||enableOpenMP)) args += L"-lwinpthread ";
                args += L"-o " + quoteArg(absoluteOutput.wstring());
                return args;
            };
            const wchar_t* optimizationLabel = !releaseMode ? L"LLVM arka ucuyla" :
                (useNativeLto ? L"LLVM -O3 + Full LTO + LLD ile" : L"Zig/LLVM -O3 yedek yoluyla");
            std::wcout << L"PRCYTERAS: " << sourcePath.wstring() << L" " << optimizationLabel
                       << L" native EXE'ye derleniyor...\n";
            if (releaseMode && pgoGenerate)
                std::wcout << L"PGO olcum modu: programi farkli senaryolarda calistirin; ham profil " << pgoGeneratePath.wstring() << L" konumuna yazilir.\n";
            if (releaseMode && !pgoUsePath.empty())
                std::wcout << L"PGO profili kullaniliyor: " << pgoUsePath.wstring() << L"\n";
            std::wstring args = buildCompilerArguments(false);
            try {
                result = runProcess(finalCompiler.wstring(), args);
            } catch (const std::exception& error) {
                if (!hadTomlReleaseOverrides || forceZigFallback) throw;
                std::cerr << "Uyari: pts.toml derleyicisi baslatilamadi: " << error.what() << "\n";
                result = 1;
            }
            if (result != 0 && hadTomlReleaseOverrides && !forceZigFallback) {
                enterZigFallback("pts.toml release derlemesi hata koduyla sonlandi");
                args = buildCompilerArguments(true);
                try {
                    result = runProcess(compiler.wstring(), args);
                } catch (const std::exception& error) {
                    throw std::runtime_error(std::string("Zig/LLVM -O3 yedek derlemesi baslatilamadi: ") + error.what());
                }
            }
        }
        std::error_code ignored;
        fs::remove_all(tempDir, ignored);
        if (result != 0) return static_cast<int>(result);
        std::wcout << L"Tamamlandi: " << absoluteOutput.wstring() << L"\n";
        return 0;
    } catch (const MaliciousCodeError&) {
        std::cerr << maliciousCodeDiagnostic << "\n";
        return 1;
    } catch (const CompileError& e) {
        printDiagnostic(diagnosticSourcePath, diagnosticSource, e.what());
        return 1;
    } catch (const std::exception& e) {
        std::cerr << "PRCYTERAS hatasi: " << e.what() << "\n";
        return 1;
    }
}

