#include "protocol.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace hc::airplay::detail {

namespace {

char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
}

bool same_text(std::string_view a, std::string_view b)
{
    if (a.size() != b.size()) {
        return false;
    }
    for (size_t i = 0; i < a.size(); i++) {
        if (lower(a[i]) != lower(b[i])) {
            return false;
        }
    }
    return true;
}

// the start of `needle` in `text` in any case, npos without
size_t find_text(std::string_view text, std::string_view needle)
{
    if (needle.empty() || needle.size() > text.size()) {
        return std::string_view::npos;
    }
    for (size_t i = 0; i + needle.size() <= text.size(); i++) {
        if (same_text(text.substr(i, needle.size()), needle)) {
            return i;
        }
    }
    return std::string_view::npos;
}

std::string_view trim(std::string_view text)
{
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) {
        text.remove_prefix(1);
    }
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r')) {
        text.remove_suffix(1);
    }
    return text;
}

// a decimal number at the start of `text` (after spaces): false without digits
bool leading_number(std::string_view text, uint32_t &out)
{
    text = trim(text);
    uint64_t value = 0;
    size_t digits = 0;
    while (digits < text.size() && text[digits] >= '0' && text[digits] <= '9') {
        value = value * 10 + static_cast<uint64_t>(text[digits] - '0');
        if (value > UINT32_MAX) {
            return false;
        }
        digits++;
    }
    if (digits == 0) {
        return false;
    }
    out = static_cast<uint32_t>(value);
    return true;
}

// the next line of `text` without its end (\r\n or \n); `text` goes on after it
std::string_view next_line(std::string_view &text)
{
    const size_t end = text.find('\n');
    std::string_view line = text.substr(0, end);
    text = end == std::string_view::npos ? std::string_view() : text.substr(end + 1);
    if (!line.empty() && line.back() == '\r') {
        line.remove_suffix(1);
    }
    return line;
}

uint32_t big32(const uint8_t *p)
{
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) | p[3];
}

void put32(uint8_t *p, uint32_t value)
{
    p[0] = static_cast<uint8_t>(value >> 24);
    p[1] = static_cast<uint8_t>(value >> 16);
    p[2] = static_cast<uint8_t>(value >> 8);
    p[3] = static_cast<uint8_t>(value);
}

// The fields of a DMAP list, looked into the containers RAOP puts the track in ("mlit").
void dmap_fields(const uint8_t *data, size_t size, Track &out, int depth)
{
    size_t at = 0;
    while (at + 8 <= size) {
        const std::string_view code(reinterpret_cast<const char *>(data + at), 4);
        const uint32_t length = big32(data + at + 4);
        if (length > size - at - 8) {
            return;
        }
        const uint8_t *value = data + at + 8;
        const std::string_view text(reinterpret_cast<const char *>(value), length);
        if (code == "mlit" && depth < 4) {
            dmap_fields(value, length, out, depth + 1);
        } else if (code == "minm") {
            out.title = text;
        } else if (code == "asar") {
            out.artist = text;
        } else if (code == "asal") {
            out.album = text;
        }
        at += 8 + length;
    }
}

int base64_value(char c)
{
    if (c >= 'A' && c <= 'Z') {
        return c - 'A';
    }
    if (c >= 'a' && c <= 'z') {
        return c - 'a' + 26;
    }
    if (c >= '0' && c <= '9') {
        return c - '0' + 52;
    }
    if (c == '+') {
        return 62;
    }
    if (c == '/') {
        return 63;
    }
    return -1;
}

constexpr char kBase64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

} // namespace

std::string_view Request::header(std::string_view name) const
{
    for (size_t i = 0; i < header_count; i++) {
        if (same_text(headers[i].name, name)) {
            return headers[i].value;
        }
    }
    return {};
}

Parse parse_request(std::string_view data, Request &out)
{
    out = Request{};
    size_t end = data.find("\r\n\r\n");
    size_t blank = 4;
    if (end == std::string_view::npos) {
        // a sender that ends its lines with \n alone
        end = data.find("\n\n");
        blank = 2;
    }
    if (end == std::string_view::npos) {
        return Parse::Incomplete;
    }
    out.head_size = end + blank;
    std::string_view head = data.substr(0, end);
    const std::string_view first = next_line(head);
    const size_t space = first.find(' ');
    const size_t second = space == std::string_view::npos ? space : first.find(' ', space + 1);
    if (space == std::string_view::npos || second == std::string_view::npos ||
        first.substr(second + 1).substr(0, 5) != "RTSP/") {
        return Parse::Bad;
    }
    out.method = first.substr(0, space);
    out.uri = first.substr(space + 1, second - space - 1);
    while (!head.empty()) {
        const std::string_view line = next_line(head);
        if (line.empty()) {
            continue;
        }
        const size_t colon = line.find(':');
        if (colon == std::string_view::npos) {
            return Parse::Bad;
        }
        if (out.header_count == kMaxHeaders) {
            return Parse::Bad;
        }
        out.headers[out.header_count++] = {trim(line.substr(0, colon)), trim(line.substr(colon + 1))};
    }
    const std::string_view length = out.header("Content-Length");
    if (!length.empty()) {
        uint32_t value = 0;
        if (!leading_number(length, value)) {
            return Parse::Bad;
        }
        out.content_length = value;
    }
    return Parse::Done;
}

uint32_t Announce::frames_per_packet() const
{
    return codec == Codec::Alac ? fmtp[1] : 352;
}

bool parse_announce(std::string_view sdp, Announce &out)
{
    out = Announce{};
    while (!sdp.empty()) {
        const std::string_view line = trim(next_line(sdp));
        if (line.substr(0, 2) != "a=") {
            continue;
        }
        const std::string_view attribute = line.substr(2);
        const size_t colon = attribute.find(':');
        if (colon == std::string_view::npos) {
            continue;
        }
        const std::string_view name = attribute.substr(0, colon);
        const std::string_view value = trim(attribute.substr(colon + 1));
        if (same_text(name, "rtpmap")) {
            // "96 AppleLossless" or "96 L16/44100/2"
            const size_t space = value.find(' ');
            const std::string_view encoding = space == std::string_view::npos ? value : trim(value.substr(space + 1));
            if (find_text(encoding, "AppleLossless") == 0) {
                out.codec = Codec::Alac;
            } else if (find_text(encoding, "L16") == 0) {
                out.codec = Codec::Pcm;
                const size_t rate = encoding.find('/');
                uint32_t number = 0;
                if (rate != std::string_view::npos && leading_number(encoding.substr(rate + 1), number)) {
                    out.rate = number;
                    const size_t channels = encoding.find('/', rate + 1);
                    if (channels != std::string_view::npos && leading_number(encoding.substr(channels + 1), number)) {
                        out.channels = static_cast<uint8_t>(number);
                    }
                }
            }
        } else if (same_text(name, "fmtp")) {
            std::string_view rest = value;
            out.fmtp_count = 0;
            while (!rest.empty() && out.fmtp_count < std::size(out.fmtp)) {
                rest = trim(rest);
                uint32_t number = 0;
                if (!leading_number(rest, number)) {
                    break;
                }
                out.fmtp[out.fmtp_count++] = number;
                const size_t space = rest.find(' ');
                rest = space == std::string_view::npos ? std::string_view() : rest.substr(space + 1);
            }
        } else if (same_text(name, "rsaaeskey")) {
            out.rsaaeskey = value;
        } else if (same_text(name, "aesiv")) {
            out.aesiv = value;
        }
    }
    if (out.codec == Codec::Alac) {
        if (out.fmtp_count < 12 || out.fmtp[1] == 0 || out.fmtp[1] > 4096 || out.fmtp[3] != 16 || out.fmtp[7] == 0 ||
            out.fmtp[7] > 2 || out.fmtp[11] == 0) {
            return false;
        }
        out.bits = 16;
        out.channels = static_cast<uint8_t>(out.fmtp[7]);
        out.rate = out.fmtp[11];
        return true;
    }
    return out.codec == Codec::Pcm && (out.channels == 1 || out.channels == 2) && out.rate > 0;
}

void alac_cookie(const Announce &announce, uint8_t (&out)[24])
{
    const uint32_t *f = announce.fmtp;
    put32(out + 0, f[1]);                    // frameLength
    out[4] = static_cast<uint8_t>(f[2]);     // compatibleVersion
    out[5] = static_cast<uint8_t>(f[3]);     // bitDepth
    out[6] = static_cast<uint8_t>(f[4]);     // pb
    out[7] = static_cast<uint8_t>(f[5]);     // mb
    out[8] = static_cast<uint8_t>(f[6]);     // kb
    out[9] = static_cast<uint8_t>(f[7]);     // numChannels
    out[10] = static_cast<uint8_t>(f[8] >> 8); // maxRun
    out[11] = static_cast<uint8_t>(f[8]);
    put32(out + 12, f[9]);  // maxFrameBytes
    put32(out + 16, f[10]); // avgBitRate
    put32(out + 20, f[11]); // sampleRate
}

bool header_number(std::string_view value, std::string_view key, uint32_t &out)
{
    size_t at = 0;
    while (at < value.size()) {
        const size_t found = find_text(value.substr(at), key);
        if (found == std::string_view::npos) {
            return false;
        }
        const size_t start = at + found;
        const size_t after = start + key.size();
        // the whole key: at the start or after a separator, and followed by '='
        const bool alone = start == 0 || value[start - 1] == ';' || value[start - 1] == ' ' || value[start - 1] == ',';
        if (alone && after < value.size() && value[after] == '=') {
            return leading_number(value.substr(after + 1), out);
        }
        at = start + 1;
    }
    return false;
}

bool parameter_float(std::string_view body, std::string_view name, float &out)
{
    while (!body.empty()) {
        const std::string_view line = next_line(body);
        const size_t colon = line.find(':');
        if (colon == std::string_view::npos || !same_text(trim(line.substr(0, colon)), name)) {
            continue;
        }
        char number[24];
        const std::string_view value = trim(line.substr(colon + 1));
        if (value.empty() || value.size() >= sizeof(number)) {
            return false;
        }
        std::memcpy(number, value.data(), value.size());
        number[value.size()] = 0;
        char *end = nullptr;
        const float parsed = std::strtof(number, &end);
        if (end == number || !std::isfinite(parsed)) {
            return false;
        }
        out = parsed;
        return true;
    }
    return false;
}

bool parse_progress(std::string_view body, uint32_t &start, uint32_t &now, uint32_t &end)
{
    while (!body.empty()) {
        const std::string_view line = next_line(body);
        const size_t colon = line.find(':');
        if (colon == std::string_view::npos || !same_text(trim(line.substr(0, colon)), "progress")) {
            continue;
        }
        std::string_view value = trim(line.substr(colon + 1));
        uint32_t numbers[3] = {};
        for (uint32_t &number : numbers) {
            if (!leading_number(value, number)) {
                return false;
            }
            const size_t slash = value.find('/');
            value = slash == std::string_view::npos ? std::string_view() : value.substr(slash + 1);
        }
        start = numbers[0];
        now = numbers[1];
        end = numbers[2];
        return true;
    }
    return false;
}

bool parse_dmap(std::string_view body, Track &out)
{
    out = Track{};
    if (body.size() < 8) {
        return false;
    }
    const auto *data = reinterpret_cast<const uint8_t *>(body.data());
    if (big32(data + 4) > body.size() - 8) {
        return false;
    }
    dmap_fields(data, body.size(), out, 0);
    return true;
}

int base64_decode(std::string_view in, uint8_t *out, size_t size)
{
    uint32_t bits = 0;
    int count = 0;
    size_t written = 0;
    for (const char c : in) {
        if (c == '=' || c == '\r' || c == '\n' || c == ' ') {
            continue;
        }
        const int value = base64_value(c);
        if (value < 0) {
            return -1;
        }
        bits = (bits << 6) | static_cast<uint32_t>(value);
        count += 6;
        if (count >= 8) {
            count -= 8;
            if (written == size) {
                return -1;
            }
            out[written++] = static_cast<uint8_t>(bits >> count);
        }
    }
    return static_cast<int>(written);
}

size_t base64_encode(const uint8_t *in, size_t size, char *out, size_t out_size)
{
    const size_t needed = (size * 4 + 2) / 3;
    if (out_size < needed + 1) {
        return 0;
    }
    size_t written = 0;
    uint32_t bits = 0;
    int count = 0;
    for (size_t i = 0; i < size; i++) {
        bits = (bits << 8) | in[i];
        count += 8;
        while (count >= 6) {
            count -= 6;
            out[written++] = kBase64[(bits >> count) & 0x3f];
        }
    }
    if (count > 0) {
        out[written++] = kBase64[(bits << (6 - count)) & 0x3f];
    }
    out[written] = 0;
    return written;
}

uint8_t volume_percent(float db)
{
    if (db <= -30.0f) {
        return 0;
    }
    if (db >= 0.0f) {
        return 100;
    }
    return static_cast<uint8_t>(std::lround((db + 30.0f) * 100.0f / 30.0f));
}

float volume_db(uint8_t percent)
{
    return (static_cast<float>(std::min<uint8_t>(percent, 100)) / 100.0f - 1.0f) * 30.0f;
}

} // namespace hc::airplay::detail
