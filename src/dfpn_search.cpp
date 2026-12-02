#include "omok/dfpn_search.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <vector>

namespace omok {

namespace {

constexpr std::uint32_t kInf = DfpnVctSearcher::kInf;
constexpr std::uint32_t kTimeCheckMask = 7U;
constexpr std::uint8_t kFlagProbed = 1U;  // OR node: the bounded VCF probe already failed here.
constexpr std::uint8_t kFlagVcfWin = 2U;  // OR node proven by the bounded VCF probe.
constexpr int kPvCap = 64;

inline int cellIndex(Move m) noexcept { return m.r * kBoardSize + m.c; }

inline std::uint32_t satAdd(std::uint32_t a, std::uint32_t b) noexcept {
    const std::uint64_t s = static_cast<std::uint64_t>(a) + b;
    return s >= kInf ? kInf : static_cast<std::uint32_t>(s);
}

inline std::uint32_t clampInf(std::uint64_t v) noexcept {
    return v >= kInf ? kInf : static_cast<std::uint32_t>(v);
}

inline std::uint64_t mix64(std::uint64_t x) noexcept {
    x ^= x >> 30U;
    x *= 0xBF58476D1CE4E5B9ULL;
    x ^= x >> 27U;
    x *= 0x94D049BB133111EBULL;
    x ^= x >> 31U;
    return x;
}

// Zobrist keys of the Board, recovered once so that child hashes can be formed without moves.
const std::array<std::array<std::uint64_t, 2>, kBoardCells>& cellKeys() {
    static const auto table = [] {
        std::array<std::array<std::uint64_t, 2>, kBoardCells> t{};
        Board b;
        for (int r = 0; r < kBoardSize; ++r) {
            for (int c = 0; c < kBoardSize; ++c) {
                b.makeMove({r, c}, Stone::Black);
                t[static_cast<std::size_t>(r * kBoardSize + c)][0] = b.zobristHash();
                b.unmakeMove();
                b.makeMove({r, c}, Stone::White);
                t[static_cast<std::size_t>(r * kBoardSize + c)][1] = b.zobristHash();
                b.unmakeMove();
            }
        }
        return t;
    }();
    return table;
}

inline std::uint64_t childHash(std::uint64_t h, Move m, Stone s) {
    return h ^ cellKeys()[static_cast<std::size_t>(cellIndex(m))][s == Stone::Black ? 0U : 1U];
}

// Largest number of `side` stones inside the +-4 window (center excluded: the cell is empty) of
// any axis through `m`. Exact pre-filter: a four needs >= 3, a three or a shape move needs >= 2.
inline int maxAxisStones(const Board& board, Move m, Stone side) noexcept {
    const bool isBlack = (side == Stone::Black);
    int best = 0;
    for (int dir = 0; dir < 4; ++dir) {
        const std::uint64_t u = board.window11(m.r, m.c, dir) >> 2U;
        const std::uint64_t own =
            isBlack ? (u & ~(u >> 1U) & 0x15555ULL) : ((u >> 1U) & ~u & 0x15555ULL);
        best = std::max(best, std::popcount(own));
    }
    return best;
}

// Number of new "three stones inside one stone-free 5-window" lines that placing `side` on `m`
// creates (the only way a quiet move can give birth to a new four-capable line).
int quietShape(const Board& board, Move m, Stone side) {
    int score = 0;
    for (const auto& [dr, dc] : kDirections) {
        std::array<int, 9> v{};  // 0 empty, 1 own, 2 blocked
        for (int off = -4; off <= 4; ++off) {
            if (off == 0) {
                v[4] = 1;
                continue;
            }
            const int r = m.r + off * dr;
            const int c = m.c + off * dc;
            int x = 2;
            if (Board::isInBounds(r, c)) {
                const Stone s = board.atUnchecked(r, c);
                x = (s == Stone::Empty) ? 0 : (s == side ? 1 : 2);
            }
            v[static_cast<std::size_t>(off + 4)] = x;
        }
        for (int start = -4; start <= 0; ++start) {
            int cnt = 0;
            bool blocked = false;
            for (int k = 0; k < 5; ++k) {
                const int x = v[static_cast<std::size_t>(start + k + 4)];
                if (x == 2) {
                    blocked = true;
                    break;
                }
                cnt += x;
            }
            if (!blocked && cnt == 3) {
                ++score;
            }
        }
    }
    return score;
}

}  // namespace

DfpnVctSearcher::DfpnVctSearcher(VcfSearcher& vcfSearcher, const WinChecker& winChecker,
                                 const RenjuRuleChecker& renjuChecker)
    : vcfSearcher_(vcfSearcher), winChecker_(winChecker), renjuChecker_(renjuChecker) {}

void DfpnVctSearcher::ensureStorage() {
    if (tt_.empty()) {
        tt_.resize(kTtBuckets);
    }
    if (frames_.empty()) {
        frames_.resize(static_cast<std::size_t>(kMaxLevel) + 1U);
    }
}

void DfpnVctSearcher::newTurn() noexcept {
    if (expCache_.size() > 60000U) {
        expCache_.clear();
    }
    ++generation_;
    if (generation_ == 0U) {
        for (auto& b : tt_) {
            b = TtBucket{};
        }
        generation_ = 1U;
    }
}

bool DfpnVctSearcher::checkAbort() noexcept {
    if (timedOut_ || nodeLimitHit_) {
        return true;
    }
    if (maxNodes_ > 0ULL && nodes_ >= maxNodes_) {
        nodeLimitHit_ = true;
        return true;
    }
    if (deadline_ != TimePoint{} && (ticks_ & kTimeCheckMask) == 0U) {
        if (Clock::now() >= deadline_) {
            timedOut_ = true;
            return true;
        }
    }
    return false;
}

std::uint64_t DfpnVctSearcher::nodeKey(std::uint64_t boardHash, bool isOr, int rem) const noexcept {
    const std::uint64_t k =
        boardHash ^ paramSalt_ ^ (isOr ? 0x2545F4914F6CDD1DULL : 0x9E3779B97F4A7C15ULL) ^
        (static_cast<std::uint64_t>(rem + 1) * 0xD6E8FEB86659FD93ULL);
    const std::uint64_t m = mix64(k);
    return m == 0ULL ? 1ULL : m;
}

const DfpnVctSearcher::TtEntry* DfpnVctSearcher::probeTt(std::uint64_t key) const noexcept {
    const TtBucket& b = tt_[static_cast<std::size_t>(key) & (kTtBuckets - 1U)];
    if (b.slots[0].key == key) {
        return &b.slots[0];
    }
    if (b.slots[1].key == key) {
        return &b.slots[1];
    }
    return nullptr;
}

void DfpnVctSearcher::storeTt(std::uint64_t key, std::uint32_t pn, std::uint32_t dn,
                              std::uint32_t work, Move best, std::uint8_t flags) noexcept {
    TtBucket& b = tt_[static_cast<std::size_t>(key) & (kTtBuckets - 1U)];
    TtEntry* slot = nullptr;
    if (b.slots[0].key == key) {
        slot = &b.slots[0];
    } else if (b.slots[1].key == key) {
        slot = &b.slots[1];
    } else {
        // Victim: empty, else older generation, else less work (finished entries are kept longer).
        auto score = [this](const TtEntry& e) {
            if (e.key == 0ULL) {
                return std::uint64_t{0};
            }
            const std::uint64_t fresh = (e.generation == generation_) ? (1ULL << 40U) : 0ULL;
            const std::uint64_t done = (e.pn == 0U || e.dn == 0U) ? (1ULL << 32U) : 0ULL;
            return 1ULL + fresh + done + e.work;
        };
        slot = score(b.slots[0]) <= score(b.slots[1]) ? &b.slots[0] : &b.slots[1];
    }
    slot->key = key;
    slot->pn = pn;
    slot->dn = dn;
    slot->work = work;
    slot->generation = generation_;
    slot->bestR = static_cast<std::int8_t>(best.r);
    slot->bestC = static_cast<std::int8_t>(best.c);
    slot->flags = flags;
}

VcfResult DfpnVctSearcher::runVcf(Board& board) {
    VcfLimits l{};
    l.maxPlies = subPlies_;
    l.deadline = deadline_;
    std::uint64_t cap = subNodes_;
    bool shrunk = false;
    if (maxNodes_ > 0ULL) {
        if (nodes_ >= maxNodes_) {
            nodeLimitHit_ = true;
            return VcfResult{};
        }
        if (maxNodes_ - nodes_ < cap) {
            cap = maxNodes_ - nodes_;
            shrunk = true;
        }
    }
    l.maxNodes = cap;
    VcfResult r = vcfSearcher_.findWinningVcfInPlace(board, attacker_, l);
    nodes_ += std::max<std::uint64_t>(r.nodes, 1ULL);
    if (r.timedOut) {
        timedOut_ = true;
    } else if (shrunk && !r.found) {
        nodeLimitHit_ = true;  // a budget-truncated probe is not a reusable negative result
    }
    return r;
}

// Distinct cells (max 2 reported) where `stone` completes a legal five on the lines through `last`.
// The forbidden colour needs an exact five; the other colour wins with overlines too.
int DfpnVctSearcher::fiveCells(const Board& board, Move last, Stone stone,
                               std::array<Move, 2>& out) const {
    out = {kInvalidMove, kInvalidMove};
    if (!last.isValid() || stone == Stone::Empty) {
        return 0;
    }
    const bool exactFive = (stone == renjuChecker_.ruleConfig().forbiddenStone);
    int found = 0;
    for (const auto& [dr, dc] : kDirections) {
        for (int offset = -4; offset <= 4; ++offset) {
            if (offset == 0) {
                continue;
            }
            const int pr = last.r + offset * dr;
            const int pc = last.c + offset * dc;
            if (!Board::isInBounds(pr, pc) || !board.isEmpty(pr, pc)) {
                continue;
            }
            int count = 1;
            int r = pr + dr;
            int c = pc + dc;
            while (Board::isInBounds(r, c) && board.atUnchecked(r, c) == stone) {
                ++count;
                r += dr;
                c += dc;
            }
            r = pr - dr;
            c = pc - dc;
            while (Board::isInBounds(r, c) && board.atUnchecked(r, c) == stone) {
                ++count;
                r -= dr;
                c -= dc;
            }
            if (exactFive ? count == 5 : count >= 5) {
                const Move p{pr, pc};
                if (found == 0) {
                    out[0] = p;
                    found = 1;
                } else if (!(out[0] == p)) {
                    out[1] = p;
                    return 2;
                }
            }
        }
    }
    return found;
}

bool DfpnVctSearcher::legalFor(const Board& board, Move m, Stone side) const {
    if (!board.isEmpty(m)) {
        return false;
    }
    return !(side == renjuChecker_.ruleConfig().forbiddenStone &&
             renjuChecker_.isForbidden(board, m, side));
}

// Upper bound on the number of true open-three axes through `m`: directions that hold at least
// two other `side` stones within +-3 cells. A true three needs three stones inside a 4-run.
int DfpnVctSearcher::rawThreeAxes(const Board& board, Move m, Stone side) const {
    int axes = 0;
    for (const auto& [dr, dc] : kDirections) {
        int cnt = 0;
        for (int off = -3; off <= 3; ++off) {
            if (off == 0) {
                continue;
            }
            const int r = m.r + off * dr;
            const int c = m.c + off * dc;
            if (Board::isInBounds(r, c) && board.atUnchecked(r, c) == side) {
                ++cnt;
            }
        }
        if (cnt >= 2) {
            ++axes;
        }
    }
    return axes;
}

bool DfpnVctSearcher::replayVcf(Board& board, const std::vector<Move>& pv, bool* risky) const {
    const std::size_t n = pv.size();
    int placed = 0;
    bool ok = false;
    for (std::size_t i = 0; i < n; i += 2) {
        const Move a = pv[i];
        if (!board.isEmpty(a)) {
            break;
        }
        const MoveThreatInfo info = VcfSearcher::analyzeMoveThreats(board, a, attacker_, attFbd_);
        if (info.isImmediateWin) {
            ok = true;
            break;
        }
        if (attFbd_) {
            if (renjuChecker_.isForbidden(board, a, attacker_)) {
                break;
            }
            if (risky != nullptr && rawThreeAxes(board, a, attacker_) >= 2) {
                *risky = true;
            }
        }
        if (info.threatCount >= 2) {
            ok = true;
            break;
        }
        if (info.threatCount != 1) {
            break;
        }
        const Move def = info.threats[0];
        if (!board.isEmpty(def) || !board.makeMove(a, attacker_)) {
            break;
        }
        ++placed;
        if (defFbd_ && renjuChecker_.isForbidden(board, def, defender_)) {
            if (risky != nullptr) {
                *risky = true;  // trap: a far-away defender stone could un-forbid `def`
            }
            ok = true;
            break;
        }
        if (i + 1 >= n || winChecker_.wouldWin(board, def, defender_) ||
            !board.makeMove(def, defender_)) {
            break;
        }
        ++placed;
        std::array<Move, 2> counter{};
        const int nc = fiveCells(board, def, defender_, counter);
        if (nc >= 2) {
            break;
        }
        if (nc == 1 && (i + 2 >= n || !(pv[i + 2] == counter[0]))) {
            break;
        }
    }
    while (placed-- > 0) {
        board.unmakeMove();
    }
    return ok;
}

bool DfpnVctSearcher::certificateHolds(Board& board, const Certificate& cert) const {
    for (int i = 0; i < cert.winCount; ++i) {
        const Move w = cert.wins[static_cast<std::size_t>(i)];
        if (!board.isEmpty(w)) {
            continue;
        }
        const MoveThreatInfo info = VcfSearcher::analyzeMoveThreats(board, w, attacker_, attFbd_);
        if (info.isImmediateWin ||
            (info.threatCount >= 2 && !(attFbd_ && renjuChecker_.isForbidden(board, w, attacker_)))) {
            return true;
        }
    }
    if (!cert.pv.empty()) {
        return replayVcf(board, cert.pv);
    }
    return false;
}

void DfpnVctSearcher::addRegion(Certificate& cert, Move center) const {
    if (!center.isValid()) {
        return;
    }
    for (const auto& [dr, dc] : kDirections) {
        for (int off = -4; off <= 4; ++off) {
            const int r = center.r + off * dr;
            const int c = center.c + off * dc;
            if (Board::isInBounds(r, c)) {
                cert.region[static_cast<std::size_t>(r * kBoardSize + c)] = 1U;
            }
        }
    }
}

DfpnVctSearcher::Expand DfpnVctSearcher::expandOr(Board& board, Move last, int rem, int level,
                                                  bool probed, Frame& frame, Move& best,
                                                  std::uint8_t& flags) {
    frame.n = 0;
    const std::uint64_t hash = board.zobristHash();

    // The defender's last move may have made a four: the attacker's only move is the block.
    if (last.isValid()) {
        std::array<Move, 2> g{};
        const int ng = fiveCells(board, last, defender_, g);
        if (ng >= 2) {
            return Expand::Disproven;
        }
        if (ng == 1) {
            const Move gm = g[0];
            const MoveThreatInfo gi = VcfSearcher::analyzeMoveThreats(board, gm, attacker_, attFbd_);
            if (gi.isImmediateWin) {
                best = gm;
                return Expand::Proven;
            }
            if (attFbd_ && renjuChecker_.isForbidden(board, gm, attacker_)) {
                return Expand::Disproven;
            }
            Child& c = frame.ch[0];
            c = Child{};
            c.move = gm;
            c.key = nodeKey(childHash(hash, gm, attacker_), false, rem);
            frame.n = 1;
            return Expand::Children;
        }
    }

    if (!probed) {
        const VcfResult v = runVcf(board);
        if (timedOut_ || nodeLimitHit_) {
            return Expand::Disproven;  // caller discards: aborted
        }
        flags |= kFlagProbed;
        if (v.found && v.firstMove.isValid()) {
            best = v.firstMove;
            flags |= kFlagVcfWin;
            return Expand::Proven;
        }
    }
    if (rem <= 0) {
        return Expand::Disproven;
    }

    const std::uint64_t cacheKey = nodeKey(hash, true, rem);
    if (level > 0) {
        const auto it = expCache_.find(cacheKey);
        if (it != expCache_.end()) {
            int cn = 0;
            for (const std::uint16_t packed : it->second) {
                Child& ch = frame.ch[static_cast<std::size_t>(cn++)];
                ch = Child{};
                ch.move = Move{(packed & 0xFFU) / kBoardSize, (packed & 0xFFU) % kBoardSize};
                ch.kind = static_cast<int>(packed >> 8U);
                ch.cost = ch.kind > 0 ? 1 : 0;
                ch.key = nodeKey(childHash(hash, ch.move, attacker_), false, rem - ch.cost);
                ch.pn = 1U + static_cast<std::uint32_t>(ch.kind);
                if (const TtEntry* e = probeTt(ch.key)) {
                    ch.pn = e->pn;
                    ch.dn = e->dn;
                }
            }
            frame.n = cn;
            return cn > 0 ? Expand::Children : Expand::Disproven;
        }
    }

    struct Quiet {
        Move m;
        int prio;
    };
    std::array<Quiet, 96> quiet{};
    int quietN = 0;

    int n = 0;
    for (int r = 0; r < kBoardSize; ++r) {
        unsigned int mask =
            static_cast<unsigned int>(board.emptyRowMask(r) & board.dist2RowMask(r));
        while (mask != 0U) {
            const int c = std::countr_zero(mask);
            mask &= (mask - 1U);
            const Move m{r, c};
            if (maxAxisStones(board, m, attacker_) < 2) {
                continue;
            }
            const MoveThreatInfo info =
                VcfSearcher::analyzeMoveThreats(board, m, attacker_, attFbd_);
            if (info.isImmediateWin) {
                best = m;
                return Expand::Proven;
            }
            int prio = 0;
            int cost = 0;
            int kind = 0;
            if (info.threatCount > 0) {
                if (info.threatCount != 1) {
                    continue;  // legal open four / double four would already be a VCF win
                }
                prio = 30000 + info.openThreeCount * 4000;
            } else if (info.openThreeCount > 0) {
                prio = 20000 + (info.openThreeCount - 1) * 4000;
                cost = 1;
                kind = 1;
            } else if (quiet_) {
                const int shape = quietShape(board, m, attacker_);
                if (shape > 0 && quietN < static_cast<int>(quiet.size())) {
                    int p = 10000 + shape * 600;
                    if (last.isValid()) {
                        p += std::max(0, 6 - std::max(std::abs(m.r - last.r), std::abs(m.c - last.c))) * 120;
                    }
                    p += (7 - std::max(std::abs(m.r - 7), std::abs(m.c - 7))) * 10;
                    quiet[static_cast<std::size_t>(quietN++)] = Quiet{m, p};
                }
                continue;
            } else {
                continue;
            }
            if (attFbd_ && renjuChecker_.isForbidden(board, m, attacker_)) {
                continue;
            }
            if (last.isValid()) {
                prio += std::max(0, 6 - std::max(std::abs(m.r - last.r), std::abs(m.c - last.c))) * 300;
            }
            prio += (7 - std::max(std::abs(m.r - 7), std::abs(m.c - 7))) * 10;
            if (level == 0 && hints_ != nullptr &&
                std::find(hints_->begin(), hints_->end(), m) != hints_->end()) {
                prio += 8000;
            }
            Child& ch = frame.ch[static_cast<std::size_t>(n++)];
            ch = Child{};
            ch.move = m;
            ch.prio = prio;
            ch.cost = cost;
            ch.kind = kind;
        }
    }

    // Quiet "VCF threat" candidates: only the best few are taken (each costs a VCF probe later).
    if (quietN > 0) {
        const int cap = (rem >= 2) ? 14 : 8;
        std::sort(quiet.begin(), quiet.begin() + quietN,
                  [](const Quiet& a, const Quiet& b) { return a.prio > b.prio; });
        int taken = 0;
        for (int i = 0; i < quietN && taken < cap; ++i) {
            const Move m = quiet[static_cast<std::size_t>(i)].m;
            if (attFbd_ && renjuChecker_.isForbidden(board, m, attacker_)) {
                continue;
            }
            int prio = quiet[static_cast<std::size_t>(i)].prio;
            if (level == 0 && hints_ != nullptr &&
                std::find(hints_->begin(), hints_->end(), m) != hints_->end()) {
                prio += 8000;
            }
            Child& ch = frame.ch[static_cast<std::size_t>(n++)];
            ch = Child{};
            ch.move = m;
            ch.prio = prio;
            ch.cost = 1;
            ch.kind = 2;
            ++taken;
        }
    }

    std::stable_sort(frame.ch.begin(), frame.ch.begin() + n,
                     [](const Child& a, const Child& b) { return a.prio > b.prio; });
    for (int i = 0; i < n; ++i) {
        Child& c = frame.ch[static_cast<std::size_t>(i)];
        c.key = nodeKey(childHash(hash, c.move, attacker_), false, rem - c.cost);
        c.pn = 1U + static_cast<std::uint32_t>(c.kind);
        if (const TtEntry* e = probeTt(c.key)) {
            c.pn = e->pn;
            c.dn = e->dn;
        }
    }
    frame.n = n;
    if (level > 0) {
        std::vector<std::uint16_t>& list = expCache_[cacheKey];
        list.clear();
        list.reserve(static_cast<std::size_t>(n));
        for (int i = 0; i < n; ++i) {
            const Child& c = frame.ch[static_cast<std::size_t>(i)];
            list.push_back(static_cast<std::uint16_t>(cellIndex(c.move) | (c.kind << 8)));
        }
    }
    return n > 0 ? Expand::Children : Expand::Disproven;
}

DfpnVctSearcher::Expand DfpnVctSearcher::expandAnd(Board& board, Move last, int rem, Frame& frame,
                                                   std::vector<Move>* certLine) {
    frame.n = 0;
    const std::uint64_t hash = board.zobristHash();

    // 1. The attacker's last move made fours: the defender is forced.
    std::array<Move, 2> five{};
    const int nf = fiveCells(board, last, attacker_, five);
    if (nf >= 2) {
        if (certLine != nullptr) {
            certLine->push_back(five[0]);
        }
        return Expand::Proven;  // two distinct five cells and the defender has no five itself
    }
    if (nf == 1) {
        const Move f = five[0];
        if (defFbd_ && renjuChecker_.isForbidden(board, f, defender_)) {
            if (certLine != nullptr) {
                certLine->push_back(f);
            }
            return Expand::Proven;  // the only block is a forbidden point
        }
        if (winChecker_.wouldWin(board, f, defender_)) {
            return Expand::Disproven;
        }
        Child& c = frame.ch[0];
        c = Child{};
        c.move = f;
        c.key = nodeKey(childHash(hash, f, defender_), true, rem);
        if (const TtEntry* e = probeTt(c.key)) {
            c.pn = e->pn;
            c.dn = e->dn;
        }
        frame.n = 1;
        return Expand::Children;
    }

    // 2. Free defence. Build a threat certificate for the attacker.
    const std::uint64_t cacheKey = nodeKey(hash, false, rem);
    if (certLine == nullptr) {
        const auto it = expCache_.find(cacheKey);
        if (it != expCache_.end()) {
            int cn = 0;
            for (const std::uint16_t packed : it->second) {
                Child& ch = frame.ch[static_cast<std::size_t>(cn++)];
                ch = Child{};
                ch.move = Move{(packed & 0xFFU) / kBoardSize, (packed & 0xFFU) % kBoardSize};
                ch.key = nodeKey(childHash(hash, ch.move, defender_), true, rem);
                if (const TtEntry* e = probeTt(ch.key)) {
                    ch.pn = e->pn;
                    ch.dn = e->dn;
                }
            }
            frame.n = cn;
            return Expand::Children;
        }
    }
    Certificate cert;
    for (int r = 0; r < kBoardSize; ++r) {
        unsigned int mask =
            static_cast<unsigned int>(board.emptyRowMask(r) & board.dist2RowMask(r));
        while (mask != 0U) {
            const int c = std::countr_zero(mask);
            mask &= (mask - 1U);
            const Move w{r, c};
            if (cert.winCount >= static_cast<int>(cert.wins.size()) ||
                maxAxisStones(board, w, attacker_) < 3) {
                continue;
            }
            const MoveThreatInfo wi = VcfSearcher::analyzeMoveThreats(board, w, attacker_, attFbd_);
            if ((wi.isImmediateWin || wi.threatCount >= 2) &&
                !(attFbd_ && !wi.isImmediateWin && renjuChecker_.isForbidden(board, w, attacker_))) {
                cert.wins[static_cast<std::size_t>(cert.winCount++)] = w;
            }
        }
    }

    Move anchor = kInvalidMove;
    if (cert.winCount > 0) {
        // A far-away defender stone can only matter through Black's false-three rule, which needs
        // at least two three-capable axes through the winning cell.
        for (int i = 0; i < cert.winCount && !anchor.isValid(); ++i) {
            const Move w = cert.wins[static_cast<std::size_t>(i)];
            if (!attFbd_ || rawThreeAxes(board, w, attacker_) <= 1) {
                anchor = w;
            }
        }
        if (anchor.isValid()) {
            addRegion(cert, anchor);
        } else {
            cert.all = true;
        }
        cert.anchor = anchor.isValid() ? anchor : cert.wins[0];
    } else {
        if (!quiet_) {
            return Expand::Disproven;
        }
        const VcfResult v = runVcf(board);
        if (timedOut_ || nodeLimitHit_ || !v.found || v.pv.empty()) {
            return Expand::Disproven;
        }
        bool risky = false;
        if (!replayVcf(board, v.pv, &risky)) {
            return Expand::Disproven;
        }
        cert.pv = v.pv;
        cert.all = risky;
        for (const Move m : cert.pv) {
            addRegion(cert, m);
        }
        for (int i = 0; i < v.finalThreatCount && i < 2; ++i) {
            addRegion(cert, v.finalThreats[static_cast<std::size_t>(i)]);
        }
        cert.anchor = cert.pv[0];
    }

    // 3. Defender counter-fours (any of them forces the attacker to answer).
    std::array<std::uint8_t, kBoardCells> isFour{};
    for (int r = 0; r < kBoardSize; ++r) {
        unsigned int mask =
            static_cast<unsigned int>(board.emptyRowMask(r) & board.dist2RowMask(r));
        while (mask != 0U) {
            const int c = std::countr_zero(mask);
            mask &= (mask - 1U);
            const Move m{r, c};
            if (maxAxisStones(board, m, defender_) < 3) {
                continue;
            }
            const MoveThreatInfo ci = VcfSearcher::analyzeMoveThreats(board, m, defender_, defFbd_);
            if (ci.isImmediateWin) {
                return Expand::Disproven;  // the defender already has a five available
            }
            if (ci.threatCount == 0) {
                continue;
            }
            if (defFbd_ && renjuChecker_.isForbidden(board, m, defender_)) {
                continue;
            }
            isFour[static_cast<std::size_t>(cellIndex(m))] = 1U;
        }
    }

    // 4. Every other reply that is not provably harmless becomes a child.
    int n = 0;
    for (int r = 0; r < kBoardSize; ++r) {
        for (int c = 0; c < kBoardSize; ++c) {
            if (!board.isEmpty(r, c)) {
                continue;
            }
            const Move m{r, c};
            const std::size_t idx = static_cast<std::size_t>(cellIndex(m));
            const bool four = isFour[idx] != 0U;
            if (!four) {
                if (!cert.all && cert.region[idx] == 0U) {
                    continue;  // outside the certificate's influence region
                }
                board.makeMove(m, defender_);
                const bool held = certificateHolds(board, cert);
                board.unmakeMove();
                if (held) {
                    continue;  // the attacker still wins after this reply
                }
                if (defFbd_ && renjuChecker_.isForbidden(board, m, defender_)) {
                    continue;  // illegal for the defender
                }
            }
            Child& ch = frame.ch[static_cast<std::size_t>(n++)];
            ch = Child{};
            ch.move = m;
            ch.prio = four ? 100000 : 50000 - std::max(std::abs(m.r - cert.anchor.r), std::abs(m.c - cert.anchor.c));
            ch.key = nodeKey(childHash(hash, m, defender_), true, rem);
            if (const TtEntry* e = probeTt(ch.key)) {
                ch.pn = e->pn;
                ch.dn = e->dn;
            }
        }
    }
    frame.n = n;
    if (n == 0) {
        if (certLine != nullptr) {
            if (!cert.pv.empty()) {
                *certLine = cert.pv;
            } else {
                certLine->push_back(cert.anchor);
            }
        }
        return Expand::Proven;
    }
    std::stable_sort(frame.ch.begin(), frame.ch.begin() + n,
                     [](const Child& a, const Child& b) { return a.prio > b.prio; });
    if (certLine == nullptr) {
        std::vector<std::uint16_t>& list = expCache_[cacheKey];
        list.clear();
        list.reserve(static_cast<std::size_t>(n));
        for (int i = 0; i < n; ++i) {
            list.push_back(static_cast<std::uint16_t>(cellIndex(frame.ch[static_cast<std::size_t>(i)].move)));
        }
    }
    return Expand::Children;
}

DfpnVctSearcher::PnDn DfpnVctSearcher::mid(Board& board, bool isOr, Move last, int rem,
                                           std::uint32_t thPn, std::uint32_t thDn, int level) {
    ++nodes_;
    ++ticks_;
    maxLevelReached_ = std::max(maxLevelReached_, level + 1);
    if (checkAbort()) {
        return PnDn{1U, 1U};
    }

    const std::uint64_t key = nodeKey(board.zobristHash(), isOr, rem);
    std::uint8_t flags = 0U;
    if (const TtEntry* e = probeTt(key)) {
        if (e->pn == 0U || e->dn == 0U || e->pn >= thPn || e->dn >= thDn) {
            if (level == 0 && e->pn == 0U) {
                rootBest_ = Move{e->bestR, e->bestC};
            }
            return PnDn{e->pn, e->dn};
        }
        flags = e->flags;
    }
    if (level >= kMaxLevel - 1) {
        return PnDn{kInf, 0U};
    }

    const std::uint64_t nodes0 = nodes_;
    auto workOf = [&]() { return clampInf(nodes_ - nodes0); };

    Frame& frame = frames_[static_cast<std::size_t>(level)];
    Move best = kInvalidMove;
    const Expand ex = isOr ? expandOr(board, last, rem, level, (flags & kFlagProbed) != 0U, frame,
                                      best, flags)
                           : expandAnd(board, last, rem, frame);
    if (timedOut_ || nodeLimitHit_) {
        return PnDn{1U, 1U};
    }
    if (ex == Expand::Proven) {
        storeTt(key, 0U, kInf, workOf(), best, flags);
        if (level == 0) {
            rootBest_ = best;
        }
        return PnDn{0U, kInf};
    }
    if (ex == Expand::Disproven) {
        storeTt(key, kInf, 0U, workOf(), kInvalidMove, flags);
        return PnDn{kInf, 0U};
    }

    const Stone mover = isOr ? attacker_ : defender_;
    std::uint32_t pn = 1U;
    std::uint32_t dn = 1U;
    for (;;) {
        // Combine children.
        std::uint32_t minPn = kInf;
        std::uint32_t minDn = kInf;
        std::uint32_t sumPn = 0U;
        std::uint32_t sumDn = 0U;
        for (int i = 0; i < frame.n; ++i) {
            const Child& c = frame.ch[static_cast<std::size_t>(i)];
            minPn = std::min(minPn, c.pn);
            minDn = std::min(minDn, c.dn);
            sumPn = satAdd(sumPn, c.pn);
            sumDn = satAdd(sumDn, c.dn);
        }
        if (isOr) {
            pn = minPn;
            dn = sumDn;
        } else {
            pn = sumPn;
            dn = minDn;
        }
        if (pn == 0U || dn == 0U || pn >= thPn || dn >= thDn) {
            break;
        }

        // Select the most promising child and derive its thresholds.
        int sel = -1;
        std::uint32_t second = kInf;
        std::uint32_t bestVal = kInf;
        for (int i = 0; i < frame.n; ++i) {
            const Child& c = frame.ch[static_cast<std::size_t>(i)];
            const std::uint32_t v = isOr ? c.pn : c.dn;
            if (v < bestVal) {
                second = bestVal;
                bestVal = v;
                sel = i;
            } else if (v < second) {
                second = v;
            }
        }
        if (sel < 0) {
            break;
        }
        Child& c = frame.ch[static_cast<std::size_t>(sel)];
        std::uint32_t cThPn = 0U;
        std::uint32_t cThDn = 0U;
        const std::uint64_t eps = (second >= kInf) ? kInf : (second + second / 4U + 1ULL);
        if (isOr) {
            cThPn = clampInf(std::min<std::uint64_t>(thPn, eps));
            cThDn = clampInf(static_cast<std::uint64_t>(thDn) - dn + c.dn);
        } else {
            cThDn = clampInf(std::min<std::uint64_t>(thDn, eps));
            cThPn = clampInf(static_cast<std::uint64_t>(thPn) - pn + c.pn);
        }

        const int childRem = isOr ? rem - c.cost : rem;
        board.makeMove(c.move, mover);
        const PnDn r = mid(board, !isOr, c.move, childRem, cThPn, cThDn, level + 1);
        board.unmakeMove();
        if (timedOut_ || nodeLimitHit_) {
            return PnDn{pn, dn};
        }
        c.pn = r.pn;
        c.dn = r.dn;
        if (isOr && r.pn == 0U) {
            best = c.move;
        }
    }

    if (isOr && pn == 0U) {
        for (int i = 0; i < frame.n; ++i) {
            if (frame.ch[static_cast<std::size_t>(i)].pn == 0U) {
                best = frame.ch[static_cast<std::size_t>(i)].move;
                break;
            }
        }
        if (level == 0) {
            rootBest_ = best;
        }
    }
    storeTt(key, pn, dn, workOf(), best, flags);
    return PnDn{pn, dn};
}

void DfpnVctSearcher::extractPv(Board& board, bool isOr, Move last, int rem, int level,
                                std::vector<Move>& pv) {
    if (level >= kMaxLevel - 2 || static_cast<int>(pv.size()) >= kPvCap) {
        return;
    }
    if (timedOut_ || nodeLimitHit_ || (maxNodes_ > 0ULL && nodes_ >= maxNodes_) ||
        (deadline_ != TimePoint{} && Clock::now() >= deadline_)) {
        return;
    }
    const TtEntry* e = probeTt(nodeKey(board.zobristHash(), isOr, rem));
    if (e == nullptr || e->pn != 0U) {
        return;
    }
    Frame& frame = frames_[static_cast<std::size_t>(level)];
    if (isOr) {
        if ((e->flags & kFlagVcfWin) != 0U) {
            VcfLimits l{};
            l.maxPlies = subPlies_;
            l.deadline = deadline_;
            std::uint64_t cap = 20000ULL;
            if (maxNodes_ > 0ULL) {
                if (nodes_ >= maxNodes_) {
                    return;
                }
                cap = std::min(cap, maxNodes_ - nodes_);
            }
            l.maxNodes = cap;
            const VcfResult v = vcfSearcher_.findWinningVcfInPlace(board, attacker_, l);
            nodes_ += v.nodes;
            if (v.timedOut) {
                timedOut_ = true;
            }
            if (v.found) {
                pv.insert(pv.end(), v.pv.begin(), v.pv.end());
            }
            return;
        }
        Move best = kInvalidMove;
        std::uint8_t flags = e->flags;
        const Expand ex = expandOr(board, last, rem, level, true, frame, best, flags);
        if (timedOut_ || nodeLimitHit_) {
            return;
        }
        if (ex == Expand::Proven) {
            if (best.isValid()) {
                pv.push_back(best);
            }
            return;
        }
        if (ex != Expand::Children) {
            return;
        }
        for (int i = 0; i < frame.n; ++i) {
            const Child c = frame.ch[static_cast<std::size_t>(i)];
            const TtEntry* ce = probeTt(c.key);
            if (ce == nullptr || ce->pn != 0U) {
                continue;
            }
            pv.push_back(c.move);
            board.makeMove(c.move, attacker_);
            extractPv(board, false, c.move, rem - c.cost, level + 1, pv);
            board.unmakeMove();
            return;
        }
        return;
    }

    std::vector<Move> certLine;
    const Expand ex = expandAnd(board, last, rem, frame, &certLine);
    if (timedOut_ || nodeLimitHit_) {
        return;
    }
    if (ex == Expand::Proven) {
        pv.insert(pv.end(), certLine.begin(), certLine.end());
        return;
    }
    if (ex != Expand::Children) {
        return;
    }
    int pick = -1;
    std::uint32_t pickWork = 0U;
    for (int i = 0; i < frame.n; ++i) {
        const Child& c = frame.ch[static_cast<std::size_t>(i)];
        const TtEntry* ce = probeTt(c.key);
        if (ce == nullptr || ce->pn != 0U) {
            continue;
        }
        if (pick < 0 || ce->work > pickWork) {
            pick = i;
            pickWork = ce->work;
        }
    }
    if (pick < 0) {
        return;
    }
    const Child c = frame.ch[static_cast<std::size_t>(pick)];
    pv.push_back(c.move);
    board.makeMove(c.move, defender_);
    extractPv(board, true, c.move, rem, level + 1, pv);
    board.unmakeMove();
}

VcfResult DfpnVctSearcher::search(Board& board, Stone attacker, const std::vector<Move>& hints,
                                  const VcfLimits& limits) {
    VcfResult res{};
    if (attacker == Stone::Empty || board.isFull() || board.moveCount() < 5) {
        return res;
    }
    if (limits.deadline != TimePoint{} && Clock::now() >= limits.deadline) {
        res.timedOut = true;
        return res;
    }

    Move oppWin = kInvalidMove;
    if (vcfSearcher_.hasImmediateWin(board, opposite(attacker), oppWin)) {
        return res;
    }
    Move ownWin = kInvalidMove;
    if (vcfSearcher_.hasImmediateWin(board, attacker, ownWin)) {
        res.found = true;
        res.firstMove = ownWin;
        res.pv = {ownWin};
        res.nodes = 1ULL;
        res.maxDepthReached = 1;
        return res;
    }

    ensureStorage();
    attacker_ = attacker;
    defender_ = opposite(attacker);
    const Stone fbd = renjuChecker_.ruleConfig().forbiddenStone;
    attFbd_ = (attacker == fbd);
    defFbd_ = (defender_ == fbd);
    subPlies_ = std::clamp(limits.maxPlies, 4, 12);
    subNodes_ = 1000ULL;
    hints_ = &hints;
    deadline_ = limits.deadline;
    maxNodes_ = limits.maxNodes;
    nodes_ = 0ULL;
    ticks_ = 0U;
    maxLevelReached_ = 0;
    timedOut_ = false;
    nodeLimitHit_ = false;
    rootBest_ = kInvalidMove;

    // Phase 1 proves with fours / open threes only (cheap, usually decisive); phase 2 adds the
    // quiet "VCF threat" moves. Both phases share the node and time budget.
    const int rem = std::clamp(limits.maxVctDepth, 0, VcfSearcher::kMaxVctDepth);
    PnDn root{1U, 1U};
    for (int phase = 0; phase < 2; ++phase) {
        quiet_ = (phase == 1);
        if (quiet_ && !limits.enableQuietVcfThreats) {
            break;
        }
        paramSalt_ = mix64(static_cast<std::uint64_t>(attacker) * 0x9E3779B97F4A7C15ULL ^
                           (static_cast<std::uint64_t>(subPlies_) << 8U) ^
                           (quiet_ ? 0x51ED2701ULL : 0ULL));
        root = mid(board, true, kInvalidMove, rem, kInf, kInf, 0);
        if (root.pn == 0U || timedOut_ || nodeLimitHit_) {
            break;
        }
    }

    res.nodes = nodes_;
    res.timedOut = timedOut_;
    res.nodeLimitHit = nodeLimitHit_;
    res.maxDepthReached = maxLevelReached_;
    if (root.pn != 0U || timedOut_ || nodeLimitHit_) {
        hints_ = nullptr;
        return res;
    }

    // Proof complete: extract a display / hint line while respecting the original deadline and
    // node budget; if extraction runs out of budget, fall back to the already-proven `rootBest_`.
    std::vector<Move> pv;
    extractPv(board, true, kInvalidMove, rem, 0, pv);
    hints_ = nullptr;
    res.nodes = nodes_;
    const Move first =
        (!pv.empty() && pv[0].isValid() && board.isEmpty(pv[0])) ? pv[0] : rootBest_;
    if (first.isValid() && board.isEmpty(first)) {
        res.found = true;
        res.firstMove = first;
        if (pv.empty()) {
            pv.push_back(first);
        }
        res.pv = std::move(pv);
        res.maxDepthReached = std::max(res.maxDepthReached, static_cast<int>(res.pv.size()));
    }
    return res;
}

}  // namespace omok
