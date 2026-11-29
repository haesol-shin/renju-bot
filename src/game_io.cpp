#include "omok/game_io.hpp"

#include <cctype>
#include <charconv>
#include <string>
#include <string_view>

namespace omok {

namespace {

std::string_view trimWhitespace(std::string_view sv) noexcept {
    while (!sv.empty()) {
        const unsigned char ch = static_cast<unsigned char>(sv.front());
        if (std::isspace(ch) != 0) {
            sv.remove_prefix(1);
        } else {
            break;
        }
    }
    while (!sv.empty()) {
        const unsigned char ch = static_cast<unsigned char>(sv.back());
        if (std::isspace(ch) != 0) {
            sv.remove_suffix(1);
        } else {
            break;
        }
    }
    return sv;
}

bool startsWithCaseInsensitive(std::string_view text, std::string_view prefix) noexcept {
    if (text.size() < prefix.size()) {
        return false;
    }
    for (std::size_t i = 0; i < prefix.size(); ++i) {
        const unsigned char a = static_cast<unsigned char>(text[i]);
        const unsigned char b = static_cast<unsigned char>(prefix[i]);
        if (std::tolower(a) != std::tolower(b)) {
            return false;
        }
    }
    return true;
}

bool parseStrictInt(std::string_view token, int& outValue) noexcept {
    token = trimWhitespace(token);
    if (token.empty()) {
        return false;
    }
    int parsed = 0;
    const char* begin = token.data();
    const char* end = token.data() + token.size();
    const auto [ptr, ec] = std::from_chars(begin, end, parsed);
    if (ec != std::errc{} || ptr != end) {
        return false;
    }
    outValue = parsed;
    return true;
}

}  // namespace

bool StdGameIO::parseFirstPlayerLine(std::string_view line, int& outFirst) noexcept {
    std::string_view sv = trimWhitespace(line);
    if (sv.empty()) {
        return false;
    }

    if (startsWithCaseInsensitive(sv, "first")) {
        sv.remove_prefix(5);
        // Require whitespace, ':', or ',' after "first" so "firstx 0" is rejected.
        if (sv.empty()) {
            return false;
        }
        const unsigned char firstAfter = static_cast<unsigned char>(sv.front());
        if (std::isspace(firstAfter) == 0 && sv.front() != ':' && sv.front() != ',') {
            return false;
        }
        sv = trimWhitespace(sv);
        if (!sv.empty() && (sv.front() == ':' || sv.front() == ',')) {
            sv.remove_prefix(1);
        }
        sv = trimWhitespace(sv);
    }

    int value = -1;
    if (!parseStrictInt(sv, value)) {
        return false;
    }
    if (value != 0 && value != 1) {
        return false;
    }
    outFirst = value;
    return true;
}

bool StdGameIO::parsePlayerMoveLine(std::string_view line, Move& outMove, std::string& errMsg) {
    std::string_view sv = trimWhitespace(line);
    if (sv.empty()) {
        errMsg = "empty move input";
        return false;
    }

    if (!startsWithCaseInsensitive(sv, "player")) {
        errMsg = "expected PLAYER prefix";
        return false;
    }
    sv.remove_prefix(6);

    // Skip optional spaces before delimiter ',' or ':'.
    while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t')) {
        sv.remove_prefix(1);
    }
    if (sv.empty() || (sv.front() != ',' && sv.front() != ':')) {
        errMsg = "expected ',' or ':' after PLAYER";
        return false;
    }
    sv.remove_prefix(1);

    const std::size_t commaPos = sv.find(',');
    if (commaPos == std::string_view::npos) {
        errMsg = "missing coordinate separator ','";
        return false;
    }

    const std::string_view rowToken = sv.substr(0, commaPos);
    const std::string_view colToken = sv.substr(commaPos + 1);

    // Reject extra commas or trailing fields.
    if (colToken.find(',') != std::string_view::npos) {
        errMsg = "unexpected extra coordinate fields";
        return false;
    }

    int r = -1;
    int c = -1;
    if (!parseStrictInt(rowToken, r) || !parseStrictInt(colToken, c)) {
        errMsg = "invalid integer coordinate";
        return false;
    }

    outMove = Move{r, c};
    errMsg.clear();
    return true;
}

IoStatus StdGameIO::readFirstPlayer(int& outFirst) {
    std::string line;
    if (!std::getline(in_, line)) {
        return IoStatus::Eof;
    }
    if (!parseFirstPlayerLine(line, outFirst)) {
        return IoStatus::Invalid;
    }
    return IoStatus::Ok;
}

IoStatus StdGameIO::readPlayerMove(Move& outMove, std::string& errMsg) {
    std::string line;
    if (!std::getline(in_, line)) {
        return IoStatus::Eof;
    }
    if (!parsePlayerMoveLine(line, outMove, errMsg)) {
        return IoStatus::Invalid;
    }
    return IoStatus::Ok;
}

void StdGameIO::writeCompMove(Move m) {
    out_ << "COMP, " << m.r << ", " << m.c << '\n' << std::flush;
}

void StdGameIO::writeError(std::string_view msg) {
    out_ << "ERROR: " << msg << '\n' << std::flush;
}

void StdGameIO::writeGameOver(std::string_view resultMsg) {
    out_ << resultMsg << '\n' << std::flush;
}

}  // namespace omok
