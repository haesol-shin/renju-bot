#pragma once

#include <string_view>

#include "omok/board.hpp"
#include "omok/types.hpp"

namespace omok {

class IMoveStrategy {
public:
    virtual ~IMoveStrategy() = default;

    virtual std::string_view name() const noexcept = 0;
    virtual SearchResult chooseMove(const Board& board, Stone sideToMove,
                                    const SearchContext& ctx) = 0;
};

}  // namespace omok
