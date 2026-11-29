#pragma once

#include <iostream>
#include <string>
#include <string_view>

#include "omok/types.hpp"

namespace omok {

class IGameIO {
public:
    virtual ~IGameIO() = default;

    virtual IoStatus readFirstPlayer(int& outFirst) = 0;
    virtual IoStatus readPlayerMove(Move& outMove, std::string& errMsg) = 0;
    virtual void writeCompMove(Move m) = 0;
    virtual void writeError(std::string_view msg) = 0;
    virtual void writeGameOver(std::string_view resultMsg) = 0;
};

class StdGameIO : public IGameIO {
public:
    explicit StdGameIO(std::istream& in = std::cin, std::ostream& out = std::cout) noexcept
        : in_(in), out_(out) {}

    IoStatus readFirstPlayer(int& outFirst) override;
    IoStatus readPlayerMove(Move& outMove, std::string& errMsg) override;
    void writeCompMove(Move m) override;
    void writeError(std::string_view msg) override;
    void writeGameOver(std::string_view resultMsg) override;

    static bool parseFirstPlayerLine(std::string_view line, int& outFirst) noexcept;
    static bool parsePlayerMoveLine(std::string_view line, Move& outMove, std::string& errMsg);

private:
    std::istream& in_;
    std::ostream& out_;
};

}  // namespace omok
