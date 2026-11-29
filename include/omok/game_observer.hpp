#pragma once

#include <iostream>
#include <string>
#include <string_view>

#include "omok/board.hpp"
#include "omok/types.hpp"

namespace omok {

class IGameObserver {
public:
    virtual ~IGameObserver() = default;

    virtual void onGameStart(Stone botStone, Stone humanStone) = 0;
    virtual void onMovePlayed(const Board& board, Move move, Stone stone,
                              const SearchStats* stats) = 0;
    virtual void onInvalidInput(std::string_view reason) = 0;
    virtual void onGameOver(const Board& board, std::string_view resultMsg) = 0;
};

class StderrMetricsObserver : public IGameObserver {
public:
    explicit StderrMetricsObserver(std::ostream& err = std::cerr) noexcept : err_(err) {}

    void onGameStart(Stone botStone, Stone humanStone) override;
    void onMovePlayed(const Board& board, Move move, Stone stone,
                      const SearchStats* stats) override;
    void onInvalidInput(std::string_view reason) override;
    void onGameOver(const Board& board, std::string_view resultMsg) override;

    static std::string formatMetricsJson(Move move, Stone stone, const SearchStats& stats);

private:
    std::ostream& err_;
};

class ConsoleBoardObserver : public IGameObserver {
public:
    explicit ConsoleBoardObserver(std::ostream& err = std::cerr) noexcept : err_(err) {}

    void onGameStart(Stone botStone, Stone humanStone) override;
    void onMovePlayed(const Board& board, Move move, Stone stone,
                      const SearchStats* stats) override;
    void onInvalidInput(std::string_view reason) override;
    void onGameOver(const Board& board, std::string_view resultMsg) override;

private:
    void renderBoard(const Board& board, Move lastMove) const;

    std::ostream& err_;
};

}  // namespace omok
