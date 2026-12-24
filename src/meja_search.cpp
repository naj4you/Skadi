// Skadi's search.
//
// Principal variation search with iterative deepening. The parts, each explained where it stands:
//   * staged move picker; quiet moves ordered by Elton Context History, captures by value and capture history
//   * hash table cutoffs, mate distance pruning, repetition and fifty-move draws
//   * correction history (pawns, pieces, move pairs), Elton Fifty Fade
//   * Elton Endgame: own three- and four-man tables and draw scales
//   * Elton Lift, reverse futility pruning, null move with a waiting-move test, internal iterative reduction
//   * Margin LMP, futility, Logit History Prune, SEE Margin
//   * Elton Singular, Low Depth Extension, check extension
//   * Own LMR with a Context History term
//   * quiescence search with SEE Delta
//   * Elton Kalman Aspiration, MultiPV, time control, Root Singular
// Where the ideas come from: docs/HISTORY_AND_CREDITS.md.
#include "skadi/search.hpp"

#include "skadi/bitboard.hpp"
#include "skadi/elton_endgame.hpp"
#include "skadi/nnue.hpp"
#include "skadi/parameters.hpp"
#include "skadi/see.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <mutex>
#include <thread>

namespace skadi {
namespace {
constexpr int MATE = 30000;
constexpr int INFINITE = 32000;
constexpr int PLY_LIMIT = 92;              // below Search::PLY_SLOTS
constexpr int MATE_BOUND = MATE - 96;      // scores beyond this are mates
constexpr int NO_EVAL = 32001;             // fits the hash table's 16-bit evaluation field
constexpr int HISTORY_MAX = 16384;
constexpr std::size_t CORR_SIZE = 16384;
constexpr int CORR_GRAIN = 256;
constexpr int VALUE[7] = {0, 100, 320, 330, 500, 900, 0};

constexpr Color other(Color c) { return c == WHITE ? BLACK : WHITE; }
int piece_index(int signed_piece) {
    return signed_piece > 0 ? signed_piece - 1 : 6 + (-signed_piece) - 1;
}
int loss_at(int ply) { return -MATE + ply; }
int win_at(int ply) { return MATE - ply; }

// Wins from the engine's own endgame tables are scored as EG_KNOWN_WIN minus the distance to mate, measured from the root
// like real mates. No evaluation comes near TABLE_BOUND.
constexpr int EG_KNOWN_WIN = 20000;
constexpr int TABLE_BOUND = 19000;
int table_score_at(int score, int ply) { return score > 0 ? score - ply : score < 0 ? score + ply : 0; }

// The hash table stores such distances relative to the node, so that they are right wherever the position is met again.
int to_tt(int score, int ply) {
    return score >= TABLE_BOUND ? score + ply : score <= -TABLE_BOUND ? score - ply : score;
}
int from_tt(int score, int ply) {
    return score >= TABLE_BOUND ? score - ply : score <= -TABLE_BOUND ? score + ply : score;
}

// A hash value was found with some other fifty-move counter, and the counter is not in the key. It is used only while the
// search it replaces could not have reached the fifty-move draw: the counter, the depth still to search and a little room
// for extensions and quiescence together stay below 100 plies.
constexpr int FIFTY_HASH_ROOM = 8;
bool fifty_out_of_reach(const Position& p, int depth) { return p.halfmove_clock() + depth + FIFTY_HASH_ROOM < 100; }

// History update that pulls the entry back towards zero in proportion to its size.
void gravity(std::int16_t& entry, int bonus) {
    const int value = entry + bonus - entry * std::abs(bonus) / HISTORY_MAX;
    entry = static_cast<std::int16_t>(std::clamp(value, -HISTORY_MAX, HISTORY_MAX));
}
// Own Capture Bonus: grows with depth on a Hill curve, 1800 * d^2 / (d^2 + 6^2).
int capture_bonus(int depth) {
    const int d = std::clamp(depth, 0, 64);
    return 1800 * d * d / (d * d + 36);
}
int captured_type(const Position& p, Move m) {
    return (m.flags & EN_PASSANT) ? PAWN : std::abs(p.piece_at(m.to));
}

// Root move order before the first iteration: hash move, captures by SEE and by most valuable victim, promotions, then the
// quiet moves. All quiet moves score 0 and std::sort is not stable, so their order depends on the standard library. The
// bench number in the README is for libstdc++ (GCC, also MinGW).
void order_root_moves(const Position& p, MoveBuffer& moves, Move tt_move) {
    static constexpr int values[] = {0, 100, 320, 330, 500, 900, 20000};
    const auto score = [&](Move m) {
        if (m == tt_move) return 1'000'000;
        if (p.is_capture(m)) {
            const int see = static_exchange_eval(p, m);
            return (see >= 0 ? 120'000 : 10'000) + 16 * values[captured_type(p, m)] -
                   values[std::abs(p.piece_at(m.from))] + std::clamp(see, -5000, 5000) +
                   (m.promotion ? values[m.promotion] : 0);
        }
        if (m.promotion) return 90'000 + values[m.promotion];
        return 0;
    };
    struct ScoredMove { int score; Move move; };
    std::array<ScoredMove, 256> ranked{};
    for (int i = 0; i < moves.count; ++i) ranked[i] = ScoredMove{score(moves.moves[i]), moves.moves[i]};
    std::sort(ranked.begin(), ranked.begin() + moves.count,
              [](const ScoredMove& a, const ScoredMove& b) { return a.score > b.score; });
    for (int i = 0; i < moves.count; ++i) moves.moves[i] = ranked[i].move;
}

// Own LMR works in 1/1024 ply: every reason has its own weight, and the sum is rounded once at the end.
struct LogProduct {
    std::array<std::array<int, 64>, 64> v{};   // ln(depth) * ln(move number) * 1024
    LogProduct() {
        for (int d = 1; d < 64; ++d)
            for (int n = 1; n < 64; ++n)
                v[d][n] = static_cast<int>(std::lround(std::log(d) * std::log(n) * 1024.0));
    }
};
int base_reduction(int depth, int move_number) {
    static const LogProduct table;
    return param::olmr_base +
           table.v[std::clamp(depth, 1, 63)][std::clamp(move_number, 1, 63)] * 100 / param::olmr_div;
}
int round_to_plies(int x) { return (x + 512) >> 10; }   // floor, also for negative x

constexpr int SIGMA_PRIOR = 100;   // centipawns, the error assumed before anything is learned

std::uint64_t nonpawn_key(const Position& p, Color c) {
    std::uint64_t x = 0x6a09e667f3bcc909ULL ^ static_cast<std::uint64_t>(c);
    for (int t = KNIGHT; t <= KING; ++t) {
        x ^= p.pieces(c, static_cast<PieceType>(t)) * (0x9e3779b97f4a7c15ULL + 2ULL * t);
        x = (x ^ (x >> 29)) * 0xbf58476d1ce4e5b9ULL;
    }
    return x ^ (x >> 32);
}

// Margin LMP: how many quiet moves to try when the static evaluation is not below alpha, for depth 1 to 8. Measured on
// 13.8 million nodes of Hel's own searches with this pruning switched off. [rising][depth]
constexpr int MLMP_BASE[2][9] = {
    {0, 1, 3, 6, 9, 15, 19, 27, 37},
    {0, 4, 6, 11, 19, 29, 41, 65, 79},
};
} // namespace

bool score_is_proven(int score_cp) { return std::abs(score_cp) >= TABLE_BOUND; }

const SearchResult& choose_smp_result(const SearchResult& main_result, const std::vector<SearchResult>& helper_results) {
    if (main_result.has_move && score_is_proven(main_result.score_cp)) return main_result;
    const SearchResult* chosen = &main_result;
    for (const auto& alternative : helper_results)
        if (alternative.has_move && alternative.completed_depth > chosen->completed_depth) chosen = &alternative;
    return *chosen;
}

// ---------------------------------------------------------------------------
// Move picker: hash move, good captures, killers, quiet moves, losing captures
// ---------------------------------------------------------------------------
class MejaMovePicker {
public:
    MejaMovePicker(const Position& p, const Search& s, Move tt_move, int ply, bool qsearch, bool in_check)
        : p_(p), s_(s), ply_(ply), qsearch_(qsearch), in_check_(in_check) {
        if (tt_move != Move{} && p.is_pseudo_legal(tt_move) &&
            (!qsearch || in_check || p.is_capture(tt_move) || tt_move.promotion))
            tt_ = tt_move;
        if (!qsearch) killers_ = s_.frame(ply).killers;
        stage_ = tt_ != Move{} ? TT : GEN_CAPTURES;
    }

    // Returns pseudo-legal moves; the caller checks that they are legal.
    bool next(Move& out, bool skip_quiets) {
        for (;;) {
            switch (stage_) {
            case TT:
                stage_ = GEN_CAPTURES;
                out = tt_;
                return true;
            case GEN_CAPTURES:
                p_.pseudo_legal_moves(list_, MoveKind::TACTICAL);
                for (int i = 0; i < list_.count; ++i) scores_[i] = capture_score(list_.moves[i]);
                index_ = 0;
                stage_ = GOOD_CAPTURES;
                break;
            case GOOD_CAPTURES:
                while (index_ < list_.count) {
                    const Move m = take_highest();
                    if (m == tt_) continue;
                    // Quiescence search gets every capture here; its own loop prunes by SEE.
                    if (qsearch_ || (scores_[index_ - 1] > -100000 && see_at_least(p_, m, 0))) {
                        out = m;
                        return true;
                    }
                    if (bad_count_ < static_cast<int>(bad_.size())) bad_[bad_count_++] = m;
                }
                stage_ = qsearch_ ? (in_check_ ? GEN_QUIETS : DONE) : KILLER1;
                break;
            case KILLER1:
            case KILLER2: {
                const Stage current = stage_;
                const Move m = current == KILLER1 ? killers_[0] : killers_[1];
                stage_ = static_cast<Stage>(current + 1);
                if (skip_quiets || m == Move{} || m == tt_) break;
                if (current == KILLER2 && m == killers_[0]) break;
                if (!p_.is_pseudo_legal(m) || p_.is_capture(m) || m.promotion) break;
                out = m;
                return true;
            }
            case GEN_QUIETS:
                if (skip_quiets && !qsearch_) { stage_ = BAD_CAPTURES; break; }
                p_.pseudo_legal_moves(list_, MoveKind::QUIET);
                index_ = 0;
                if (king_hunt_) keep_king_hunt();
                for (int i = 0; i < list_.count; ++i) scores_[i] = s_.quiet_score(p_, list_.moves[i], ply_);
                index_ = 0;
                stage_ = TRY_QUIETS;
                break;
            case TRY_QUIETS:
                if (skip_quiets && !qsearch_) { stage_ = BAD_CAPTURES; break; }
                while (index_ < list_.count) {
                    const Move m = take_highest();
                    if (m == tt_) continue;
                    if (!qsearch_ && (m == killers_[0] || m == killers_[1])) continue;
                    out = m;
                    return true;
                }
                stage_ = qsearch_ ? DONE : BAD_CAPTURES;
                break;
            case BAD_CAPTURES:
                while (bad_index_ < bad_count_) {
                    const Move m = bad_[bad_index_++];
                    if (m == tt_) continue;
                    out = m;
                    return true;
                }
                stage_ = DONE;
                break;
            case DONE:
                return false;
            }
        }
    }
    // Meja King Hunt: from now on only quiet moves that give check or go to a square next to the enemy king (and the killer
    // moves, which the search tests itself).
    void only_king_hunt() {
        if (king_hunt_) return;
        king_hunt_ = true;
        if (stage_ == TRY_QUIETS) keep_king_hunt();
    }
    // True when the move just returned is a losing capture.
    bool in_bad_captures() const { return stage_ == BAD_CAPTURES || stage_ == DONE; }

private:
    enum Stage { TT, GEN_CAPTURES, GOOD_CAPTURES, KILLER1, KILLER2, GEN_QUIETS, TRY_QUIETS, BAD_CAPTURES, DONE };
    int capture_score(Move m) const {
        if (m.promotion && m.promotion != QUEEN) return -200000;   // underpromotions last
        const int victim = captured_type(p_, m);
        int score = 16 * VALUE[victim] + (m.promotion ? 8 * VALUE[QUEEN] : 0);
        if (victim) {
            const int pc = piece_index(p_.piece_at(m.from));
            score += s_.capture_history_[static_cast<std::size_t>((pc * 64 + m.to) * 7 + victim)] / 16;
        }
        return score;
    }
    // Removes the other moves from the rest of the list. delivers_check is slow, so it is only asked when the move goes to a
    // square from which the piece can give check, or leaves a line to the king (a discovered check).
    void keep_king_hunt() {
        const Color own = p_.side_to_move(), rival = own == WHITE ? BLACK : WHITE;
        const int king = p_.king_square(rival);
        const Bitboard around = bb::king_attacks(king), diagonal = bb::bishop_attacks(king, p_.all_occupied()),
                       straight = bb::rook_attacks(king, p_.all_occupied());
        const Bitboard from[7] = {0, bb::pawn_attacks(rival, king), bb::knight_attacks(king), diagonal, straight,
                                  diagonal | straight, 0};
        int kept = index_;
        for (int i = index_; i < list_.count; ++i) {
            const Move m = list_.moves[i];
            const Bitboard to = 1ULL << m.to;
            const int piece = std::abs(p_.piece_at(m.from));
            const bool may_check = (from[piece] & to) || ((diagonal | straight) & (1ULL << m.from)) || (m.flags & CASTLE);
            if (!(around & to) && !(may_check && p_.delivers_check(m))) continue;
            list_.moves[kept] = m;
            scores_[kept++] = scores_[i];
        }
        list_.count = kept;
    }
    Move take_highest() {
        int best = index_;
        for (int i = index_ + 1; i < list_.count; ++i)
            if (scores_[i] > scores_[best]) best = i;
        std::swap(list_.moves[best], list_.moves[index_]);
        std::swap(scores_[best], scores_[index_]);
        return list_.moves[index_++];
    }
    const Position& p_;
    const Search& s_;
    int ply_;
    bool qsearch_;
    bool in_check_;
    bool king_hunt_ = false;
    Stage stage_ = TT;
    Move tt_{};
    std::array<Move, 2> killers_{};
    MoveBuffer list_;
    std::array<int, 256> scores_{};
    int index_ = 0;
    std::array<Move, 64> bad_{};
    int bad_count_ = 0;
    int bad_index_ = 0;
};

// ---------------------------------------------------------------------------
// Elton Context History
//
// The score of a quiet move is the log odds that it is the move that cuts the node, written as a sum of the weights of eight
// small contexts:
//   A  [side][from][to]                                              where the move goes
//   B  [piece][to][from threatened][to threatened]                   threats by cheaper enemies
//   C  [side][their last piece][our piece][delta last.to -> to]      the shape of the reply
//   D  [side][their last piece][our piece][delta last.to -> from]    the shape of the escape
//   E  [side][our last piece][our piece][same piece][delta last.to -> to]   the plan
//   F  [ply mod 32][piece][to]                                       what cuts in sibling nodes
//   G  [side][their last piece][last.to][our piece][to]              the reply to the exact square
//   H  [side][our last piece][last.to][our piece][to]                the follow-up of our own move
// The deltas (file and rank difference, 15 x 15) describe the geometry instead of the squares, so one learned "knight hits
// the piece that just moved" holds over the whole board.
//
// Learning is online logistic regression. After a quiet beta cutoff each quiet move tried there gets the label y (1 for the
// move that cut, 0 for the others), p = sigmoid(sum of weights), and every context of the move takes a step
// eta(depth) * (y - p). A context that is already right stops moving, and the contexts share the error, so they do not all
// count the same evidence. There is no decay towards zero.
// ---------------------------------------------------------------------------
namespace {
constexpr int EC_A = 0;
constexpr int EC_B = EC_A + 2 * 64 * 64;
constexpr int EC_C = EC_B + 12 * 64 * 6;
constexpr int EC_D = EC_C + 2 * 36 * 225;
constexpr int EC_E = EC_D + 2 * 36 * 225;
constexpr int EC_F = EC_E + 2 * 36 * 2 * 225;
constexpr int EC_G = EC_F + 32 * 12 * 64;
constexpr int EC_H = EC_G + 2 * 6 * 64 * 6 * 64;
constexpr int EC_TOTAL = EC_H + 2 * 6 * 64 * 6 * 64;
constexpr int EC_MAX_CTX = 8;
constexpr int EC_ONE = 1024;               // one logit
constexpr int EC_LIMIT = 8 * EC_ONE;       // largest weight
constexpr int EC_ETA_PER_DEPTH = 32;       // step per ply of depth, in 1/1024 logit
constexpr int EC_ETA_MAX_DEPTH = 12;
constexpr int EC_SCALE = 10000;            // quiet_score units per logit

int ec_delta(int a, int b) { return ((b >> 3) - (a >> 3) + 7) * 15 + ((b & 7) - (a & 7) + 7); }

// sigmoid(x / EC_ONE) in 1/4096, for x within +/-16 logits, in steps of 1/64 logit.
struct Sigmoid {
    std::array<std::uint16_t, 2049> t{};
    Sigmoid() {
        for (int i = 0; i <= 2048; ++i)
            t[i] = static_cast<std::uint16_t>(std::lround(4096.0 / (1.0 + std::exp(-(i - 1024) / 64.0))));
    }
    int operator()(int x) const { return t[static_cast<std::size_t>(std::clamp(x / 16 + 1024, 0, 2048))]; }
};
} // namespace

void Search::elton_ctx_prepare(const Position& p, int ply) const {
    const Color rival = other(p.side_to_move());
    const Bitboard occ = p.all_occupied();
    const Frame& f = frame(ply);
    auto& t = f.ec_threat;
    f.ec_ready = true;
    Bitboard a = bb::pawn_attack_map(rival, p.pieces(rival, PAWN));
    t[0] = a;
    for (Bitboard b = p.pieces(rival, KNIGHT); b; b &= b - 1) a |= bb::knight_attacks(std::countr_zero(b));
    for (Bitboard b = p.pieces(rival, BISHOP); b; b &= b - 1) a |= bb::bishop_attacks(std::countr_zero(b), occ);
    t[1] = a;
    for (Bitboard b = p.pieces(rival, ROOK); b; b &= b - 1) a |= bb::rook_attacks(std::countr_zero(b), occ);
    t[2] = a;
    for (Bitboard b = p.pieces(rival, QUEEN); b; b &= b - 1) a |= bb::queen_attacks(std::countr_zero(b), occ);
    for (Bitboard b = p.pieces(rival, KING); b; b &= b - 1) a |= bb::king_attacks(std::countr_zero(b));
    t[3] = a;
}

int Search::elton_ctx_index(const Position& p, Move m, int ply, int (&idx)[EC_MAX_CTX]) const {
    const int on_move = p.side_to_move();
    const int pc = piece_index(p.piece_at(m.from));
    const int type = pc % 6;   // 0 pawn .. 5 king
    const Frame& here = frame(ply);
    if (!here.ec_ready) elton_ctx_prepare(p, ply);
    const auto& t = here.ec_threat;
    // Enemies cheaper than the moving piece: none for a pawn, pawns for a minor, + minors for a rook, + rooks for a queen,
    // anything for the king.
    const Bitboard cheaper = type == 0 ? 0 : type <= 2 ? t[0] : type == 3 ? t[1] : type == 4 ? t[2] : t[3];
    const int from_threat = static_cast<int>((cheaper >> m.from) & 1);
    const int to_threat = ((cheaper >> m.to) & 1) ? 2 : ((t[3] >> m.to) & 1) ? 1 : 0;
    int n = 0;
    idx[n++] = EC_A + (on_move * 64 + m.from) * 64 + m.to;
    idx[n++] = EC_B + (pc * 64 + m.to) * 6 + from_threat * 3 + to_threat;
    idx[n++] = EC_F + ((ply & 31) * 12 + pc) * 64 + m.to;
    const Frame& f1 = frame(ply - 1);
    if (f1.piece >= 0) {
        const int last = on_move * 6 + f1.piece % 6;
        const int pair = last * 6 + type;
        idx[n++] = EC_C + pair * 225 + ec_delta(f1.move.to, m.to);
        idx[n++] = EC_D + pair * 225 + ec_delta(f1.move.to, m.from);
        idx[n++] = EC_G + ((last * 64 + f1.move.to) * 6 + type) * 64 + m.to;
    }
    const Frame& f2 = frame(ply - 2);
    if (f2.piece >= 0) {
        const int last = on_move * 6 + f2.piece % 6;
        const int same = f2.move.to == m.from ? 1 : 0;
        idx[n++] = EC_E + ((last * 6 + type) * 2 + same) * 225 + ec_delta(f2.move.to, m.to);
        idx[n++] = EC_H + ((last * 64 + f2.move.to) * 6 + type) * 64 + m.to;
    }
    return n;
}

int Search::elton_ctx_logit(const Position& p, Move m, int ply) const {
    int idx[EC_MAX_CTX];
    const int n = elton_ctx_index(p, m, ply, idx);
    int sum = 0;
    for (int i = 0; i < n; ++i) sum += ec_weights_[static_cast<std::size_t>(idx[i])];
    return sum;
}

void Search::elton_ctx_learn(const Position& p, Move m, int ply, int depth, bool cutoff) {
    static const Sigmoid sigmoid;
    int idx[EC_MAX_CTX];
    const int n = elton_ctx_index(p, m, ply, idx);
    int sum = 0;
    for (int i = 0; i < n; ++i) sum += ec_weights_[static_cast<std::size_t>(idx[i])];
    const int error = (cutoff ? 4096 : 0) - sigmoid(sum);   // (y - p) x 4096
    const int eta = EC_ETA_PER_DEPTH * std::clamp(depth, 1, EC_ETA_MAX_DEPTH);
    const int step = error * eta / 4096;
    for (int i = 0; i < n; ++i) {
        auto& w = ec_weights_[static_cast<std::size_t>(idx[i])];
        w = static_cast<std::int16_t>(std::clamp(w + step, -EC_LIMIT, EC_LIMIT));
    }
}

int Search::quiet_score(const Position& p, Move m, int ply) const {
    return elton_ctx_logit(p, m, ply) * EC_SCALE / EC_ONE;
}

void Search::update_capture(const Position& p, Move m, int bonus) {
    const int victim = captured_type(p, m);
    if (!victim) return;
    const int pc = piece_index(p.piece_at(m.from));
    gravity(capture_history_[static_cast<std::size_t>((pc * 64 + m.to) * 7 + victim)], bonus);
}

// ---------------------------------------------------------------------------
// Learned tables and the error unit
// ---------------------------------------------------------------------------
void Search::ensure_tables() {
    if (!ec_weights_.empty()) return;
    capture_history_.assign(12 * 64 * 7, 0);
    pawn_corr_.assign(2 * CORR_SIZE, 0);
    nonpawn_corr_.assign(4 * CORR_SIZE, 0);
    cont_corr_.assign(2 * 768 * 768, 0);
    ec_weights_.assign(EC_TOTAL, 0);
    elton_sigma_.fill(16 * SIGMA_PRIOR);
}

void Search::clear_learned_state() {
    capture_history_.clear();
    pawn_corr_.clear();
    nonpawn_corr_.clear();
    cont_corr_.clear();
    ec_weights_.clear();
}

int Search::elton_sigma(int depth) const {
    return elton_sigma_[static_cast<std::size_t>(std::clamp(depth, 1, 15))] / 16;
}

// The error unit: the mean learned error over depths 1 to 8. The margins of the search are counted in it, so they follow
// the quality of the evaluation and how tactical the game is, while the depth sets the shape.
int Search::elton_unit() const {
    int sum = 0;
    for (int d = 1; d <= 8; ++d) sum += elton_sigma_[static_cast<std::size_t>(d)];
    return std::clamp(sum / (8 * 16), 40, 250);
}

// Slow running mean, never below 8 centipawns.
void Search::elton_learn_sigma(int depth, int error) {
    auto& entry = elton_sigma_[static_cast<std::size_t>(std::clamp(depth, 1, 15))];
    entry += (std::min(error, 1000) * 16 - entry) / 64;
    entry = std::max(entry, 16 * 8);
}

// ---------------------------------------------------------------------------
// Correction history (the idea: Caissa). What the static evaluation usually gets wrong, learned for the pawn structure, for
// the pieces of each side and for pairs of moves: (last move, our move two plies back) and (last move, our move four plies
// back). The move pairs are stacked on top of the other two: they learn the error those leave.
// ---------------------------------------------------------------------------
int Search::table_correction(const Position& p, std::size_t on_move) const {
    const std::int64_t sum =
        2LL * pawn_corr_[on_move * CORR_SIZE + (p.pawn_hash() & (CORR_SIZE - 1))] +
        nonpawn_corr_[(on_move * 2 + 0) * CORR_SIZE + (nonpawn_key(p, WHITE) & (CORR_SIZE - 1))] +
        nonpawn_corr_[(on_move * 2 + 1) * CORR_SIZE + (nonpawn_key(p, BLACK) & (CORR_SIZE - 1))];
    return static_cast<int>(sum / (4 * CORR_GRAIN));
}

int Search::correction(const Position& p, int ply) const {
    const std::size_t on_move = static_cast<std::size_t>(p.side_to_move());
    const int base = table_correction(p, on_move);
    const Frame& f1 = frame(ply - 1);
    if (f1.piece < 0) return base;
    const std::size_t row = on_move * 768 * 768 + static_cast<std::size_t>(f1.piece * 64 + f1.move.to) * 768;
    std::int64_t sum = 0;
    int count = 0;
    for (int back : {2, 4}) {
        const Frame& fb = frame(ply - back);
        if (fb.piece < 0) continue;
        sum += cont_corr_[row + static_cast<std::size_t>(fb.piece * 64 + fb.move.to)];
        ++count;
    }
    return count ? base + static_cast<int>(sum / (static_cast<std::int64_t>(count) * CORR_GRAIN)) : base;
}

void Search::update_correction(const Position& p, int raw_eval, int score, int depth, int ply) {
    const int weight = std::min(depth + 1, 16);
    const auto blend = [&](std::int32_t& entry, int target) {
        entry = static_cast<std::int32_t>((static_cast<std::int64_t>(entry) * (256 - weight) +
                                           static_cast<std::int64_t>(target) * weight) / 256);
    };
    const std::size_t on_move = static_cast<std::size_t>(p.side_to_move());
    const Frame& f1 = frame(ply - 1);
    if (f1.piece >= 0) {
        const int left = std::clamp(score - raw_eval - table_correction(p, on_move), -400, 400) * CORR_GRAIN;
        const std::size_t row = on_move * 768 * 768 + static_cast<std::size_t>(f1.piece * 64 + f1.move.to) * 768;
        for (int back : {2, 4}) {
            const Frame& fb = frame(ply - back);
            if (fb.piece >= 0) blend(cont_corr_[row + static_cast<std::size_t>(fb.piece * 64 + fb.move.to)], left);
        }
    }
    const int error = std::clamp(score - raw_eval, -400, 400) * CORR_GRAIN;
    blend(pawn_corr_[on_move * CORR_SIZE + (p.pawn_hash() & (CORR_SIZE - 1))], error);
    blend(nonpawn_corr_[(on_move * 2 + 0) * CORR_SIZE + (nonpawn_key(p, WHITE) & (CORR_SIZE - 1))], error);
    blend(nonpawn_corr_[(on_move * 2 + 1) * CORR_SIZE + (nonpawn_key(p, BLACK) & (CORR_SIZE - 1))], error);
}

// ---------------------------------------------------------------------------
// Elton Fifty Fade
//
// The fifty-move counter threatens a draw only when the side that is ahead cannot make progress. The evaluation fades along
// a straight line to 0 at ply 100, where the game is a draw. While the side ahead still has a pawn that can step forward it
// can reset the counter, so the counter then runs at reduced speed.
// ---------------------------------------------------------------------------
namespace {
int fifty_left(const Position& p, int value) {   // 100 = no fade, 0 = a draw
    const Color own = p.side_to_move();
    const Color leader = value > 0 ? own : other(own);
    const Bitboard pawns = p.pieces(leader, PAWN);
    const Bitboard ahead = leader == WHITE ? pawns << 8 : pawns >> 8;
    int used = p.halfmove_clock();
    if (ahead & ~p.all_occupied()) used = used * param::fifty_pawn_slow / 100;
    return 100 - std::min(used, 100);
}
} // namespace

int Search::elton_fifty_fade(const Position& p, int value) const {
    if (p.halfmove_clock() <= 0 || value == 0) return value;
    return value * fifty_left(p, value) / 100;
}

// The inverse, for a search score: correction history learns the error of the evaluation before the fade. Returns false
// when more than three quarters have faded, where the inverse would only blow up noise.
bool Search::elton_fifty_unfade(const Position& p, int value, int& out) const {
    out = value;
    if (p.halfmove_clock() <= 0 || value == 0) return true;
    const int left = fifty_left(p, value);
    if (left * 4 < 100) return false;
    out = static_cast<int>(static_cast<long long>(value) * 100 / left);
    return true;
}

// ---------------------------------------------------------------------------
// Elton Endgame
//
// 1. Positions with at most three men, and king, bishop and knight against king, are looked up in the engine's own tables.
//    They are computed in memory at start, no files are used. The value is exact.
// 2. Endgames with few men keep the evaluation but scale it towards a draw, with rules checked against exact tables.
// 3. King danger in rook endings with minor pieces, and the right corner in bishop and knight against king.
// ---------------------------------------------------------------------------
namespace {
const elton::egtb::Tablebase& small_tables() {
    // Never freed, since the builder may still run when the process exits.
    static elton::egtb::Tablebase& tables = *new elton::egtb::Tablebase;
    static std::once_flag once;
    std::call_once(once, [] {
        for (const char* m : {"KQvK", "KRvK", "KBvK", "KNvK", "KPvK"}) tables.generate(m);
    });
    return tables;
}

// All tables are built in a background thread, the small ones first (about 0.1 seconds). A search that needs a small table
// earlier waits for it. The bishop and knight table takes about 1.5 seconds; until it is ready the evaluation is used, and
// "go" waits for it only when few men are left. The table is never freed, since the builder may still run when the process
// exits.
std::atomic<const elton::egtb::Tablebase*> g_kbn_table{nullptr};
std::once_flag g_kbn_once;
std::mutex g_kbn_mutex;
std::condition_variable g_kbn_ready;

void start_kbn_table() {
    std::call_once(g_kbn_once, [] {
        std::thread([] {
            (void)small_tables();
            auto* table = new elton::egtb::Tablebase;
            table->generate("KBNvK");
            {
                std::lock_guard<std::mutex> lock(g_kbn_mutex);
                g_kbn_table.store(table, std::memory_order_release);
            }
            g_kbn_ready.notify_all();
        }).detach();
    });
}

const elton::egtb::Tablebase* kbn_table() {
    const auto* table = g_kbn_table.load(std::memory_order_acquire);
    if (!table) start_kbn_table();
    return table;
}

// The endgame module has its own piece order: king, queen, rook, bishop, knight, pawn.
constexpr PieceType EG_ORDER[6] = {KING, QUEEN, ROOK, BISHOP, KNIGHT, PAWN};
constexpr int EG_SLOT[7] = {5, 5, 4, 3, 2, 1, 0};
struct EndgameBoard {
    std::uint64_t bb[2][6];
    explicit EndgameBoard(const Position& p) {
        for (int c = 0; c < 2; ++c)
            for (int t = 0; t < 6; ++t) bb[c][t] = p.pieces(static_cast<Color>(c), EG_ORDER[t]);
    }
};

// King, bishop and knight against a bare king, either colour.
bool is_kbnk(const std::uint64_t bb[2][6]) {
    for (int s = 0; s < 2; ++s) {
        const int w = s ^ 1;
        if (std::popcount(bb[s][3]) == 1 && std::popcount(bb[s][4]) == 1 && !bb[s][1] && !bb[s][2] && !bb[s][5] &&
            !bb[w][1] && !bb[w][2] && !bb[w][3] && !bb[w][4] && !bb[w][5])
            return true;
    }
    return false;
}

constexpr int EG_MEN = 12;                   // the draw scales are used with at most this many men
constexpr int EG_KBN_CP_PER_POINT = 3;       // corner table 0..100 -> 0..300 centipawns

// Elton Endgame Captures. SEE Delta in the quiescence search skips a capture that cannot lift the evaluation to alpha. That
// is wrong when the capture leads into endgame knowledge: an own table, or a draw scale for the side that captures (wrong
// bishop with a rook pawn, no pawns left to win with). Returns true for such captures.
bool captures_into_knowledge(const Position& p, Move m) {
    const int men_after = std::popcount(p.all_occupied()) - 1;
    if (men_after > EG_MEN) return false;
    if (men_after <= 3) return true;
    const int own = p.side_to_move() == WHITE ? 0 : 1;
    const int rival = own ^ 1;
    const int victim_sq = (m.flags & EN_PASSANT) ? (own == 0 ? m.to - 8 : m.to + 8) : m.to;
    const int victim = std::abs(p.piece_at(victim_sq));
    const int mover = std::abs(p.piece_at(m.from));
    if (victim == 0 || mover == 0) return false;
    EndgameBoard after(p);
    after.bb[rival][EG_SLOT[victim]] &= ~(1ULL << victim_sq);
    after.bb[own][EG_SLOT[mover]] &= ~(1ULL << m.from);
    after.bb[own][EG_SLOT[m.promotion ? m.promotion : mover]] |= 1ULL << m.to;
    if (men_after == 4 && is_kbnk(after.bb)) return true;
    // The side that captures is behind, or the test would not be asked. Does the knowledge scale down the opponent's
    // advantage after the capture?
    return elton::endgame::scale_factor(after.bb, rival, rival) < elton::endgame::SCALE_NORMAL;
}
} // namespace

void elton_endgame_warmup() { start_kbn_table(); }

void elton_endgame_wait_ready() {
    start_kbn_table();
    std::unique_lock<std::mutex> lock(g_kbn_mutex);
    g_kbn_ready.wait(lock, [] { return g_kbn_table.load(std::memory_order_acquire) != nullptr; });
}

// The evaluation after endgame knowledge, for the side to move. `exact` is set for table values and for scaled values:
// neither is an evaluation error, so correction history must not touch them. `table` is set for table values only: they get
// no Fifty Fade, which would drown the distance to mate.
int Search::elton_endgame_eval(const Position& p, int raw, bool& exact, bool* table) const {
    exact = false;
    if (table) *table = false;
    const int men = std::popcount(p.all_occupied());
    if (men > EG_MEN) return raw;
    if (men <= 2) { exact = true; return 0; }
    const EndgameBoard board(p);
    const auto& bb = board.bb;
    const int on_move = p.side_to_move() == WHITE ? 0 : 1;

    const elton::egtb::Tablebase* tables = men == 3 ? &small_tables() : men == 4 && is_kbnk(bb) ? kbn_table() : nullptr;
    int score;
    if (tables && elton::endgame::tb_eval(*tables, bb, on_move, EG_KNOWN_WIN, score)) {
        exact = true;
        if (table) *table = true;
        // Without a pawn nothing can reset the fifty-move counter: the win is real only if the mate comes in time.
        if (score != 0 && !(bb[0][5] | bb[1][5])) {
            const int distance = EG_KNOWN_WIN - std::abs(score);
            if (p.halfmove_clock() + distance > 100) score = 0;
        }
        return score;
    }

    using namespace elton::endgame;
    const int strong = raw >= 0 ? on_move : on_move ^ 1;
    const int weak = strong ^ 1;
    int scale = scale_factor(bb, strong, on_move);
    // Wrong bishop, and the bare king stands on the promotion file in front of the pawns. 97.3 % draws in the table, so a
    // soft scale.
    if (scale == SCALE_NORMAL) {
        const int promo = wrong_bishop_promo(bb, strong);
        if (promo >= 0) {
            const int king_at = lsb(bb[weak][K]);
            const std::uint64_t pawns = bb[strong][P];
            const int foremost = strong == 0 ? 63 - std::countl_zero(pawns) : lsb(pawns);
            if ((king_at & 7) == (promo & 7) &&
                (strong == 0 ? (king_at >> 3) > (foremost >> 3) : (king_at >> 3) < (foremost >> 3)))
                scale = 8;
        }
    }
    // A minor piece and one pawn against a minor piece: mostly a draw.
    if (scale == SCALE_NORMAL && popc(bb[strong][P]) == 1 && !bb[weak][P] &&
        npm(bb, strong) == 3 && npm(bb, weak) == 3)
        scale = 24;
    int value = raw * scale / SCALE_NORMAL;
    if (scale != SCALE_NORMAL) exact = true;
    // In rook against minor piece, and rook and minor piece against rook, the scale also flattens where the weak king
    // stands. The king's danger, from the engine's own tables, is added outside the scale.
    const int rook_side = rook_minor_ending(bb);
    if (rook_side >= 0) {
        const int danger = rook_minor_danger(bb, rook_side);
        value += rook_side == on_move ? danger : -danger;
    }
    // Bishop and knight against king, until the table is ready: guide the bare king to the right corner.
    if (men == 4 && popc(bb[strong][B]) == 1 && popc(bb[strong][N]) == 1) {
        const int bonus = kbn_corner(bb, strong) * EG_KBN_CP_PER_POINT;
        value += strong == on_move ? bonus : -bonus;
    }
    return value;
}

// ---------------------------------------------------------------------------
// Null move: reduction and zugzwang test
// ---------------------------------------------------------------------------
namespace {
// R = 1 + round(1.5 * sqrt(depth) + lift). The first part grows like the square root of the depth, so the reduction is
// clearly smaller deep in the tree, where a missed reply costs the most. The lift grows with how far the evaluation stands
// above beta, on a Hill curve: 4 * s^2 / (s^2 + 5^2) plies, with the surplus s in error units.
struct SquareRoots {
    std::array<int, 64> v{};   // sqrt(depth) x 1000
    SquareRoots() {
        for (int d = 0; d < 64; ++d) v[d] = static_cast<int>(std::lround(1000.0 * std::sqrt(static_cast<double>(d))));
    }
};
int null_move_reduction(int depth, int surplus, int unit) {
    static const SquareRoots roots;
    const long long half = std::max(1, param::nm2_surplus_half * unit / 100);
    const long long s2 = static_cast<long long>(surplus) * surplus;
    const int lift = static_cast<int>(400000 * s2 / (s2 + half * half));   // 4 plies at most, x100000
    return 1 + (param::nm2_sqrt_scale * roots.v[static_cast<std::size_t>(std::clamp(depth, 0, 63))] + lift + 50000) / 100000;
}
} // namespace

// Legal quiet moves that do not lose material. A side with several such waiting moves is very unlikely to be in zugzwang.
// Stops counting at `enough`.
int Search::elton_waiting_moves(const Position& p, int enough) const {
    MoveBuffer quiets;
    p.pseudo_legal_moves(quiets, MoveKind::QUIET);
    int n = 0;
    for (int i = 0; i < quiets.count && n < enough; ++i)
        if (p.is_legal(quiets.moves[i]) && see_at_least(p, quiets.moves[i], 0)) ++n;
    return n;
}

// Elton Lift: is there a legal capture or promotion that wins at least `need` centipawns in the exchange on its target
// square? The plain value of the victim is checked first, since it bounds the gain.
bool Search::elton_can_lift(const Position& p, int need) const {
    MoveBuffer tactical;
    p.pseudo_legal_moves(tactical, MoveKind::TACTICAL);
    for (int i = 0; i < tactical.count; ++i) {
        const Move m = tactical.moves[i];
        const int most = see_piece_value(captured_type(p, m)) +
                         (m.promotion ? see_piece_value(m.promotion) - see_piece_value(PAWN) : 0);
        if (most >= need && see_at_least(p, m, need) && p.is_legal(m)) return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// Evaluation, clock and node count
// ---------------------------------------------------------------------------
int Search::evaluate(const Position& p) {
    auto& entry = eval_cache_[p.key() & (EVAL_CACHE_SIZE - 1)];
    if (entry.valid && entry.key == p.key()) return entry.score;
    const int score = nnue::evaluate(p);
    entry = EvaluationEntry{p.key(), score, true};
    return score;
}

std::int64_t Search::elapsed() const {
    const auto ms = [](std::chrono::steady_clock::time_point t) {
        return std::chrono::duration_cast<std::chrono::milliseconds>(t.time_since_epoch()).count();
    };
    std::int64_t origin = ms(start_);
    if (control_) origin = std::max<std::int64_t>(origin, control_->ponderhit_ms.load(std::memory_order_relaxed));
    return ms(std::chrono::steady_clock::now()) - origin;
}

bool Search::should_stop() {
    if (stop_->load(std::memory_order_relaxed)) return true;
    if (limits_.nodes != 0 && nodes_ >= limits_.nodes) return true;
    if (control_ && control_->pondering.load(std::memory_order_relaxed)) return false;
    return limits_.time_ms >= 0 && elapsed() >= limits_.time_ms;
}

// Counts a node and looks at the clock every 1024 nodes. Returns false when the search must end.
bool Search::visit() {
    ++nodes_;
    if ((nodes_ & 1023U) == 0) {
        if (node_counter_) node_counter_->store(nodes_, std::memory_order_relaxed);
        if (should_stop()) aborted_ = true;
    }
    return !aborted_;
}

// ---------------------------------------------------------------------------
// Quiescence search
// ---------------------------------------------------------------------------
int Search::meja_qsearch(Position& p, int alpha, int beta, int ply, bool pv_node) {
    pv_length_[static_cast<std::size_t>(ply)] = ply;
    if (!visit()) return 0;
    seldepth_ = std::max(seldepth_, ply);
    const bool in_check = p.checking_pieces() != 0;
    if (p.is_search_repetition(root_history_size_) || p.insufficient_material() ||
        (p.halfmove_clock() >= 100 && !in_check))
        return 0;
    if (ply >= PLY_LIMIT) return in_check ? 0 : evaluate(p);
    if (std::popcount(p.all_occupied()) <= 4) {   // a position in the own tables has its exact value
        bool exact = false, table = false;
        const int v = elton_endgame_eval(p, 0, exact, &table);
        if (table) return table_score_at(v, ply);
    }

    const std::uint64_t key = p.key();
    const auto hash_hit = active_tt().probe(key);
    Move tt_move{};
    int tt_score = 0;
    if (hash_hit) {
        tt_move = hash_hit->move;
        tt_score = from_tt(hash_hit->score, ply);
        if (!pv_node && fifty_out_of_reach(p, 0) &&
            (hash_hit->bound == Bound::EXACT ||
             (hash_hit->bound == Bound::LOWER && tt_score >= beta) ||
             (hash_hit->bound == Bound::UPPER && tt_score <= alpha)))
            return tt_score;
    }
    const bool tt_pv = pv_node || (hash_hit && hash_hit->pv);

    int raw_eval = NO_EVAL;
    int best = -INFINITE;
    int stand_pat = -INFINITE;
    if (!in_check) {
        raw_eval = hash_hit && hash_hit->eval != NO_EVAL ? hash_hit->eval : evaluate(p);
        bool exact = false, table = false;
        int value = elton_endgame_eval(p, raw_eval, exact, &table);
        if (table) value = table_score_at(value, ply);
        stand_pat = std::clamp(value + (exact ? 0 : correction(p, ply)), -MATE_BOUND + 1, MATE_BOUND - 1);
        if (!table) stand_pat = elton_fifty_fade(p, stand_pat);
        best = stand_pat;
        if (hash_hit && std::abs(tt_score) < MATE_BOUND &&
            ((hash_hit->bound == Bound::LOWER && tt_score > best) ||
             (hash_hit->bound == Bound::UPPER && tt_score < best)))
            best = tt_score;
        if (best >= beta) {
            if (!hash_hit) active_tt().store(key, -1, to_tt(best, ply), Bound::LOWER, Move{}, raw_eval, tt_pv);
            return best;
        }
        alpha = std::max(alpha, best);
    }

    Frame& here = frame(ply);
    here.ec_ready = false;
    MejaMovePicker picker(p, *this, tt_move, ply, true, in_check);
    Move best_move{};
    int move_count = 0;
    Move m{};
    while (picker.next(m, false)) {
        if (!p.is_legal(m)) continue;
        ++move_count;
        if (!in_check && best > -MATE_BOUND) {
            // SEE Delta: skip a capture whose whole exchange cannot lift the evaluation, plus a margin, up to alpha. Not for
            // checks, and not for captures that lead into endgame knowledge.
            const bool into_knowledge = p.is_capture(m) && captures_into_knowledge(p, m);
            if (!m.promotion && !into_knowledge && !p.delivers_check(m) &&
                !see_at_least(p, m, alpha - stand_pat - param::see_delta_margin + 1))
                continue;
            if (!see_at_least(p, m, -50)) continue;
        }
        here.move = m;
        here.piece = piece_index(p.piece_at(m.from));
        Undo undo;
        p.make_move(m, undo);
        active_tt().prefetch(p.key());
        const int score = -meja_qsearch(p, -beta, -alpha, ply + 1, pv_node);
        p.unmake_move(m, undo);
        if (aborted_) return 0;
        if (score > best) {
            best = score;
            if (score > alpha) {
                best_move = m;
                if (score >= beta) break;
                alpha = score;
            }
        }
    }
    if (in_check && move_count == 0) return loss_at(ply);
    const Bound bound = best >= beta ? Bound::LOWER : Bound::UPPER;
    active_tt().store(key, -1, to_tt(best, ply), bound, best_move, in_check ? NO_EVAL : raw_eval, tt_pv);
    return best;
}

// ---------------------------------------------------------------------------
// Main search
// ---------------------------------------------------------------------------
int Search::meja_node(Position& p, int alpha, int beta, int depth, int ply, bool cut_node) {
    const bool pv_node = beta - alpha > 1;
    const bool root = ply == 0;
    pv_length_[static_cast<std::size_t>(ply)] = ply;
    if (depth <= 0) return meja_qsearch(p, alpha, beta, ply, pv_node);
    if (!visit()) return 0;
    seldepth_ = std::max(seldepth_, ply);
    Frame& ss = frame(ply);
    const bool in_check = p.checking_pieces() != 0;
    const Color own = p.side_to_move();
    const Move excluded = ss.excluded;   // set while Elton Singular tests the hash move of this same ply

    if (!root) {
        if (p.is_search_repetition(root_history_size_) || p.insufficient_material()) return 0;
        if (p.halfmove_clock() >= 100) return !in_check || p.has_legal_move() ? 0 : loss_at(ply);
        if (ply >= PLY_LIMIT) return in_check ? 0 : evaluate(p);
        // Mate distance pruning: no line from here can beat a shorter mate.
        alpha = std::max(alpha, loss_at(ply));
        beta = std::min(beta, win_at(ply + 1));
        if (alpha >= beta) return alpha;
        // A position in the own tables has its exact value. Searching on below it would only let the pruning blur the
        // distance to mate.
        if (std::popcount(p.all_occupied()) <= 4) {
            bool exact = false, table = false;
            const int v = elton_endgame_eval(p, 0, exact, &table);
            if (table) return table_score_at(v, ply);
        }
    }

    const std::uint64_t key = p.key();
    const std::optional<HashEntry> hash_hit = active_tt().probe(key);
    const Move tt_move = root ? root_lines_[static_cast<std::size_t>(pv_index_)].move : (hash_hit ? hash_hit->move : Move{});
    const int tt_score = hash_hit ? from_tt(hash_hit->score, ply) : 0;
    if (!pv_node && excluded == Move{} && hash_hit && hash_hit->depth >= depth && fifty_out_of_reach(p, depth) &&
        (hash_hit->bound == Bound::EXACT ||
         (hash_hit->bound == Bound::LOWER && tt_score >= beta) ||
         (hash_hit->bound == Bound::UPPER && tt_score <= alpha)))
        return tt_score;
    // The node is, or has been, on a principal variation (remembered in the hash entry). Such nodes are reduced less.
    const bool tt_pv = pv_node || (hash_hit && hash_hit->pv);

    // ----- Static evaluation: endgame knowledge, learned correction, fifty-move fade -----
    int raw_eval = NO_EVAL;
    int eg_eval = NO_EVAL;
    bool eg_exact = false;
    int eval = NO_EVAL;      // the static evaluation, or the hash value where that says more
    bool rising = false;     // the static evaluation is higher than two plies ago
    if (in_check) {
        ss.static_eval = NO_EVAL;
    } else {
        raw_eval = hash_hit && hash_hit->eval != NO_EVAL ? hash_hit->eval : evaluate(p);
        bool table = false;
        eg_eval = elton_endgame_eval(p, raw_eval, eg_exact, &table);
        if (table) eg_eval = table_score_at(eg_eval, ply);
        int corrected = std::clamp(eg_eval + (eg_exact ? 0 : correction(p, ply)), -MATE_BOUND + 1, MATE_BOUND - 1);
        if (!table) corrected = elton_fifty_fade(p, corrected);
        ss.static_eval = eval = corrected;
        if (hash_hit && std::abs(tt_score) < MATE_BOUND &&
            ((hash_hit->bound == Bound::LOWER && tt_score > eval) ||
             (hash_hit->bound == Bound::UPPER && tt_score < eval) || hash_hit->bound == Bound::EXACT))
            eval = tt_score;
        const int before = frame(ply - 2).static_eval;
        rising = before != NO_EVAL && ss.static_eval > before;
    }
    frame(ply + 2).killers = {};

    // ----- Pruning of the whole node -----
    if (!pv_node && !in_check && excluded == Move{}) {
        const int unit = elton_unit();
        // Elton Lift: the node is hopeless when the evaluation lies below alpha by more than a margin, and no capture or
        // promotion wins enough in the exchange to lift it there.
        if (depth <= 4 && std::abs(alpha) < MATE_BOUND) {
            const int bar = alpha - param::lift_base * unit / 100 - param::lift_step * unit * depth / 100;
            if (eval < bar && !elton_can_lift(p, bar - eval)) return bar;
        }
        // Reverse futility: comfortably above beta at shallow depth. Half the margin when the evaluation is rising.
        const int rfp_margin = param::margin_rfp * unit * depth * (rising ? param::rfp_rising : 100) / 10000;
        if (depth <= 8 && eval < MATE_BOUND && beta > -MATE_BOUND && eval - rfp_margin >= beta) return eval;
        // Null move.
        if (depth >= 3 && eval >= beta && ss.static_eval >= beta && frame(ply - 1).piece >= 0 &&
            p.has_non_pawn_material(own) && beta > -MATE_BOUND) {
            const int r = null_move_reduction(depth, eval - beta, unit);
            ss.move = Move{};
            ss.piece = -1;
            frame(ply + 1).ext_used = ss.ext_used;
            NullUndo undo;
            p.make_null_move(undo);
            active_tt().prefetch(p.key());
            const int v = -meja_node(p, -beta, -beta + 1, depth - r, ply + 1, !cut_node);
            p.unmake_null_move(undo);
            if (aborted_) return 0;
            if (v >= beta && v < MATE_BOUND) {
                // The cutoff is trusted outside the endgame. With few pieces left it counts only if the side has enough
                // safe waiting moves; otherwise the node is searched normally.
                const int pieces = std::popcount(p.pieces(own, KNIGHT) | p.pieces(own, BISHOP) |
                                                 p.pieces(own, ROOK) | p.pieces(own, QUEEN));
                if (pieces > param::nm2_endgame_pieces ||
                    elton_waiting_moves(p, param::nm2_waiting) >= param::nm2_waiting)
                    return v;
            }
        }
    }

    // Internal iterative reduction: without a hash move the node is probably less important than it looks.
    if (!root && depth >= 4 && tt_move == Move{} && (pv_node || cut_node)) --depth;

    // ----- Move loop -----
    ss.ec_ready = false;
    MejaMovePicker picker(p, *this, root ? Move{} : tt_move, ply, false, in_check);
    std::array<Move, 100> failed_moves{};   // quiet moves and captures that did not become best, in the order tried
    int failed_count = 0;
    int quiet_seen = 0;
    int move_count = 0;
    int best_score = -INFINITE;
    Move best_move{};
    bool skip_quiets = false;
    std::size_t root_index = static_cast<std::size_t>(pv_index_);
    for (;;) {
        Move m{};
        if (root) {
            if (root_index >= root_lines_.size()) break;
            m = root_lines_[root_index++].move;
        } else {
            if (!picker.next(m, skip_quiets)) break;
            if (!p.is_legal(m) || m == excluded) continue;
        }
        ++move_count;
        const bool capture = p.is_capture(m);
        const bool quiet = !capture && !m.promotion;
        const bool delivers_check = p.delivers_check(m);
        const int history = quiet ? quiet_score(p, m, ply) * 100 / EC_SCALE : 0;   // x100 logit
        const bool refutation = m == ss.killers[0] || m == ss.killers[1];
        if (quiet) ++quiet_seen;

        // ----- Pruning of the move -----
        if (!root && best_score > -MATE_BOUND && p.has_non_pawn_material(own)) {
            const int unit = elton_unit();
            const int behind = ss.static_eval != NO_EVAL ? alpha - ss.static_eval : 0;
            if (quiet) {
                const int lmr_depth =
                    std::max(0, depth - 1 - std::max(0, round_to_plies(base_reduction(depth, move_count))));
                // Margin LMP: the further the static evaluation lies below alpha, the fewer quiet moves can still matter.
                if (!in_check && depth <= param::mlmp_max_depth) {
                    const int base = MLMP_BASE[rising ? 1 : 0][depth] * param::mlmp_scale / 100;
                    const int limit = std::max(1, base * param::mlmp_k / (param::mlmp_k + std::max(0, behind)));
                    if (quiet_seen > limit) {
                        // Meja King Hunt: moves against the enemy king are still searched.
                        picker.only_king_hunt();
                        const bool at_king =
                            (bb::king_attacks(p.king_square(own == WHITE ? BLACK : WHITE)) & (1ULL << m.to)) != 0;
                        if (!delivers_check && !at_king) continue;
                    }
                }
                // Futility.
                if (!in_check && !delivers_check && lmr_depth <= 8 &&
                    ss.static_eval + param::margin_futility * unit * (lmr_depth + 1) / 100 <= alpha) {
                    skip_quiets = true;
                    continue;
                }
                // Logit History Prune: Context History finds a cutoff unlikely for the depth the move would get.
                if (lmr_depth <= param::lhp_max_depth && !refutation &&
                    history < -(param::lhp_base + param::lhp_slope * lmr_depth))
                    continue;
                // SEE Margin: a move may lose material only as far as the evaluation stays above alpha by a margin.
                if (!see_at_least(p, m, std::min(0, behind - param::see_quiet * unit * (lmr_depth + 1) / 100))) continue;
            } else if (!delivers_check && depth <= 8) {
                if (!see_at_least(p, m, std::min(0, behind - param::see_capture * unit * depth / 100))) continue;
            }
        }

        // ----- Extensions -----
        int extension = 0;
        if (!root && ss.ext_used < root_depth_) {
            // Elton Singular: is the hash move clearly better than every other move? The others are searched without it, at
            // the depth Own LMR gives a late move, against the hash value minus a margin. The extension grows with how far
            // the others fall short. No multi-cut and no negative extension.
            if (excluded == Move{} && m == tt_move && hash_hit && depth >= 8 && hash_hit->depth >= depth - 2 &&
                (hash_hit->bound == Bound::LOWER || hash_hit->bound == Bound::EXACT) && std::abs(tt_score) < MATE_BOUND) {
                const int sigma = std::max(8, elton_sigma(depth));
                const int sbeta = std::max(tt_score - std::max(1, sigma * param::es_margin / 100), -MATE_BOUND + 1);
                const int sdepth = std::clamp(depth - 1 - round_to_plies(base_reduction(depth, 2 * depth)), 1, depth - 2);
                const int saved_eval = ss.static_eval;
                ss.excluded = m;
                const int v = meja_node(p, sbeta - 1, sbeta, sdepth, ply, cut_node);
                ss.excluded = Move{};
                ss.static_eval = saved_eval;
                if (aborted_) return 0;
                if (v < sbeta)
                    extension = 1 + std::min(pv_node ? 1 : 2, (sbeta - v) / std::max(1, sigma * param::es_step / 100));
            }
            if (delivers_check) extension = std::max(extension, 1);
            // Low Depth Extension: below the singular depth, a hash move that promises a cutoff although the static
            // evaluation is well below alpha.
            if (extension == 0 && excluded == Move{} && m == tt_move && hash_hit && depth < 8 && !in_check &&
                hash_hit->bound == Bound::LOWER && std::abs(tt_score) < MATE_BOUND) {
                const int margin = std::max(1, std::max(8, elton_sigma(depth)) * param::lde_margin / 100);
                if (ss.static_eval <= alpha - margin) extension = 1;
            }
        }
        const int new_depth = depth - 1 + extension;

        ss.move = m;
        ss.piece = piece_index(p.piece_at(m.from));
        frame(ply + 1).ext_used = ss.ext_used + extension;
        const std::uint64_t nodes_before = nodes_;
        Undo undo;
        p.make_move(m, undo);
        active_tt().prefetch(p.key());

        // ----- Search the move -----
        int score = -INFINITE;
        if (depth >= 2 && move_count > 1 + (pv_node ? 1 : 0) && (quiet || (!pv_node && picker.in_bad_captures()))) {
            // Own LMR.
            int R = base_reduction(depth, move_count);
            if (!rising) R += param::olmr_not_rising;
            if (cut_node) R += param::olmr_cut;
            if (pv_node) R -= param::olmr_pv;
            else if (tt_pv) R -= param::olmr_ttpv;
            if (delivers_check) R -= param::olmr_check;
            if (refutation) R -= param::olmr_refutation;
            if (quiet)
                R -= std::clamp(history * 1024 / param::llmr_scale, -param::llmr_max_more * 1024, param::llmr_max * 1024);
            const int reduced = std::clamp(new_depth - round_to_plies(R), 1, std::max(1, new_depth));
            score = -meja_node(p, -alpha - 1, -alpha, reduced, ply + 1, true);
            if (score > alpha && reduced < new_depth && !aborted_)
                score = -meja_node(p, -alpha - 1, -alpha, new_depth, ply + 1, !cut_node);
        } else if (!pv_node || move_count > 1) {
            score = -meja_node(p, -alpha - 1, -alpha, new_depth, ply + 1, !cut_node);
        }
        if (pv_node && (move_count == 1 || (score > alpha && !aborted_)))
            score = -meja_node(p, -beta, -alpha, new_depth, ply + 1, false);
        p.unmake_move(m, undo);
        if (aborted_) return 0;

        if (root) {
            root_lines_[root_index - 1].nodes += nodes_ - nodes_before;
            if (move_count == 1 || score > alpha) root_new_leader(root_index - 1, score);
            else root_lines_[root_index - 1].lead_depth = 0;   // a lead it had earlier in this iteration is gone
        }

        if (score > best_score) {
            best_score = score;
            if (score > alpha) {
                best_move = m;
                if (pv_node) {
                    auto& line = pv_table_[static_cast<std::size_t>(ply)];
                    const auto& below = pv_table_[static_cast<std::size_t>(ply + 1)];
                    const int end = std::clamp(pv_length_[static_cast<std::size_t>(ply + 1)], ply + 1, PLY_SLOTS);
                    line[static_cast<std::size_t>(ply)] = m;
                    for (int j = ply + 1; j < end; ++j) line[static_cast<std::size_t>(j)] = below[static_cast<std::size_t>(j)];
                    pv_length_[static_cast<std::size_t>(ply)] = end;
                }
                if (score >= beta) break;
                alpha = score;
            }
        }
        if (m != best_move && (quiet || capture) && failed_count < static_cast<int>(failed_moves.size()))
            failed_moves[static_cast<std::size_t>(failed_count++)] = m;
    }
    if (move_count == 0) return excluded != Move{} ? alpha : in_check ? loss_at(ply) : 0;

    // ----- Learning from a beta cutoff -----
    if (best_score >= beta && best_move != Move{}) {
        const int bonus = capture_bonus(depth);
        const bool quiet_cut = !p.is_capture(best_move) && !best_move.promotion;
        if (!quiet_cut) update_capture(p, best_move, bonus);
        // Captures that failed always lose. Quiet moves are judged only when a quiet move cut: label 0 for those that
        // failed, then 1 for the one that cut.
        for (int i = 0; i < failed_count; ++i) {
            const Move m = failed_moves[static_cast<std::size_t>(i)];
            if (p.is_capture(m)) update_capture(p, m, -bonus);
            else if (quiet_cut) elton_ctx_learn(p, m, ply, depth, false);
        }
        if (quiet_cut) {
            elton_ctx_learn(p, best_move, ply, depth, true);
            if (ss.killers[0] != best_move) {
                ss.killers[1] = ss.killers[0];
                ss.killers[0] = best_move;
            }
        }
    }

    // A search without the hash move says nothing about this node as a whole.
    if (excluded != Move{}) return best_score;
    const Bound bound = best_score >= beta ? Bound::LOWER
                      : (pv_node && best_move != Move{}) ? Bound::EXACT : Bound::UPPER;
    if (!(root && pv_index_ > 0))
        active_tt().store(key, depth, to_tt(best_score, ply), bound, best_move, in_check ? NO_EVAL : raw_eval, tt_pv);

    // ----- Learning the error of the static evaluation, where the bound says something about it -----
    if (!in_check && std::abs(best_score) < MATE_BOUND &&
        !(bound == Bound::LOWER && best_score <= ss.static_eval) &&
        !(bound == Bound::UPPER && best_score >= ss.static_eval)) {
        if (!root) elton_learn_sigma(depth, std::abs(best_score - ss.static_eval));
        int target = best_score;
        if (!eg_exact && (best_move == Move{} || (!p.is_capture(best_move) && !best_move.promotion)) &&
            elton_fifty_unfade(p, best_score, target))
            update_correction(p, eg_eval, target, depth, ply);
    }
    return best_score;
}

// ---------------------------------------------------------------------------
// Root order, "the leader goes first"
//
// The list is never sorted during the search. The first move searched, and every move that raises alpha, takes the lead and
// steps to the front at once; the moves it passes keep their order behind it. So the list always reads: the leader, the
// earlier leaders (latest first), then the moves that never led. Only leaders have a score and a line. The lines before
// pv_index_ are finished MultiPV lines and stay put.
// ---------------------------------------------------------------------------
void Search::root_new_leader(std::size_t index, int score) {
    const auto front = root_lines_.begin() + pv_index_;
    const auto found = root_lines_.begin() + static_cast<std::ptrdiff_t>(index);
    std::rotate(front, found, found + 1);
    front->score = score;
    front->lead_depth = root_depth_;
    front->seldepth = seldepth_;
    front->pv.assign(1, front->move);
    const auto& below = pv_table_[1];
    if (pv_length_[1] > 1) front->pv.insert(front->pv.end(), below.begin() + 1, below.begin() + pv_length_[1]);
}

// The clock stopped the search in the middle of an iteration. The move in front may be one that took the lead, was searched
// again with a wider window and fell back. Then the best lead of this iteration that still stands is the move to play.
void Search::root_best_lead_first() {
    const auto front = root_lines_.begin() + pv_index_;
    auto best = front;
    for (auto it = front; it != root_lines_.end(); ++it)
        if (it->lead_depth == root_depth_ && (best->lead_depth != root_depth_ || it->score > best->score)) best = it;
    std::rotate(front, best, best + 1);
}

// MultiPV: the line just finished climbs past the earlier lines it beats.
void Search::root_place_line(std::size_t line) {
    for (; line > 0 && root_lines_[line].score > root_lines_[line - 1].score; --line)
        std::swap(root_lines_[line], root_lines_[line - 1]);
}

// Root Singular (the idea: Caissa). Every root move except the best is searched at half depth against the score minus a
// threshold. If none reaches it, the best move is clearly singular and the time is better kept for later.
bool Search::root_singular(Position& p, Move best, int score, int depth) {
    const int threshold = std::max(param::rs_min, param::rs_max - param::rs_step * (depth - param::rs_min_depth));
    const int sbeta = score - threshold;
    const int sdepth = std::max(1, depth / 2);
    for (const RootLine& line : root_lines_) {
        if (line.move == best) continue;
        frame(0).move = line.move;
        frame(0).piece = piece_index(p.piece_at(line.move.from));
        frame(1).ext_used = 0;
        Undo undo;
        p.make_move(line.move, undo);
        const int v = -meja_node(p, -sbeta, -sbeta + 1, sdepth - 1, 1, true);
        p.unmake_move(line.move, undo);
        if (aborted_ || v >= sbeta) return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Iterative deepening
// ---------------------------------------------------------------------------
SearchResult Search::run(Position position, const SearchLimits& limits, const std::atomic<bool>& stop,
                         const InfoCallback& on_info) {
    start_ = std::chrono::steady_clock::now();
    nodes_ = 0;
    aborted_ = false;
    limits_ = limits;
    stop_ = &stop;
    kalman_.fill(KalmanFilter{});
    ensure_tables();
    for (auto& f : frames_) {
        f = Frame{};
        f.static_eval = NO_EVAL;
    }
    if (!shared_tt_) active_tt().next_generation();
    pv_table_ = {};
    pv_length_ = {};
    root_history_size_ = position.history_size();

    MoveBuffer legal;
    position.legal_moves(legal);
    if (limits.has_search_moves) {
        int kept = 0;
        for (int i = 0; i < legal.count; ++i)
            if (std::find(limits.search_moves.begin(), limits.search_moves.end(), legal.moves[i]) !=
                limits.search_moves.end())
                legal.moves[kept++] = legal.moves[i];
        legal.count = kept;
    }
    SearchResult result;
    if (!legal.count) return result;
    Move hint{};
    if (const auto entry = active_tt().probe(position.key())) hint = entry->move;
    order_root_moves(position, legal, hint);
    root_lines_.clear();
    for (int i = 0; i < legal.count; ++i) {
        root_lines_.emplace_back();
        root_lines_.back().move = legal.moves[i];
    }
    result.best = root_lines_[0].move;
    result.has_move = true;
    const int lines = std::min<int>(multipv_, static_cast<int>(root_lines_.size()));
    const int max_depth = std::clamp(limits.depth, 1, 64);

    Move last_best{};
    int stable_iterations = 0;
    int last_score = -INFINITE;
    for (int depth = 1; depth <= max_depth; ++depth) {
        if (should_stop()) break;
        // Each helper thread skips every third depth, so that the threads do not all walk the same tree in step.
        if (helper_id_ > 0 && depth > 3 && ((depth + helper_id_) % 3) == 0) continue;
        root_depth_ = depth;
        for (int line = 0; line < lines; ++line) {
            pv_index_ = line;
            seldepth_ = 0;
            // Elton Kalman Aspiration: the score is followed by a Kalman filter. The window is centred on the filtered
            // score, and its half width is a number of standard deviations of the surprise the filter expects. Until it has
            // seen two scores the window is full.
            KalmanFilter& kf = kalman_[static_cast<std::size_t>(line)];
            constexpr double noise = static_cast<double>(param::kasp_r) * param::kasp_r;
            int alpha = -INFINITE, beta = INFINITE, delta = 0;
            double width = 0;
            if (depth >= param::kasp_min_depth && kf.n >= 2 && std::abs(kf.x) < MATE_BOUND) {
                width = std::max<double>(param::kasp_min, param::kasp_z / 100.0 * std::sqrt(kf.p + kf.q + noise));
                const int centre = static_cast<int>(std::lround(kf.x));
                delta = static_cast<int>(std::lround(width));
                alpha = std::max(centre - delta, -INFINITE);
                beta = std::min(centre + delta, INFINITE);
            }
            int score = -INFINITE;
            for (;;) {
                score = meja_node(position, alpha, beta, depth, 0, false);
                if (aborted_) break;
                if (score <= alpha) alpha = std::max(score - delta, -INFINITE);
                else if (score >= beta) beta = std::min(score + delta, INFINITE);
                else break;
                width *= param::kasp_grow / 100.0;
                delta = static_cast<int>(std::min(2000.0, std::lround(width) * 1.0));
                if (delta > 1500) { alpha = -INFINITE; beta = INFINITE; }
            }
            if (aborted_) {
                root_best_lead_first();
            } else if (std::abs(score) >= MATE_BOUND) {
                kf = KalmanFilter{};   // full windows until the score is ordinary again
            } else if (kf.n == 0) {
                kf.x = score;
                kf.p = noise;
                kf.q = static_cast<double>(param::kasp_q0) * param::kasp_q0;
                kf.n = 1;
            } else {
                const double prior = kf.p + kf.q;
                const double variance = prior + noise;
                double surprise = static_cast<double>(score) - kf.x;
                const double gain = prior / variance;
                kf.x += gain * surprise;
                kf.p = (1.0 - gain) * prior;
                // The process noise is learned from the surprises, clipped so that a single jump does not rule.
                const double limit = param::kasp_clip / 100.0 * std::sqrt(variance);
                surprise = std::clamp(surprise, -limit, limit);
                const double observed = std::max(0.0, surprise * surprise - kf.p - noise);
                kf.q += param::kasp_rate / 100.0 * (observed - kf.q);
                ++kf.n;
            }
            if (root_lines_[static_cast<std::size_t>(line)].lead_depth == depth) root_place_line(static_cast<std::size_t>(line));
            if (aborted_) break;
        }
        const RootLine& best = root_lines_[0];
        if (aborted_) {   // an interrupted iteration may still have found a better move
            if (best.lead_depth == depth) {
                result.best = best.move;
                result.pv = best.pv;
            }
            break;
        }
        result.best = best.move;
        result.completed_depth = depth;
        result.score_cp = best.score;
        result.pv = best.pv;
        const auto millis = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - start_).count();
        for (int i = 0; i < lines; ++i) {
            const RootLine& line = root_lines_[static_cast<std::size_t>(i)];
            SearchInfo info;
            info.depth = depth;
            info.seldepth = std::max(line.seldepth, depth);
            info.multipv = lines > 1 ? i + 1 : 0;
            info.score_cp = line.score;
            info.nodes = nodes_;
            info.elapsed_ms = millis;
            info.hashfull = active_tt().hashfull();
            info.pv = line.pv;
            on_info(info);
        }
        if (limits.mate > 0 && best.score >= MATE - 2 * limits.mate) break;
        if (best.score >= MATE - depth) break;   // a mate this short cannot get better

        // The target time, scaled by how settled the search looks: how long the best move has stood, how much of the search
        // it took, and whether the score is falling. Only for clock-based searches.
        if (helper_id_ == 0 && limits.soft_time_ms >= 0 &&
            !(control_ && control_->pondering.load(std::memory_order_relaxed))) {
            stable_iterations = best.move == last_best ? stable_iterations + 1 : 0;
            last_best = best.move;
            const double stability = std::clamp(1.45 - 0.09 * stable_iterations, 0.75, 1.45);
            const double share = nodes_ ? static_cast<double>(best.nodes) / static_cast<double>(nodes_) : 0.5;
            const double effort = std::clamp(1.6 - share, 0.6, 1.4);
            const double trend =
                last_score == -INFINITE ? 1.0 : std::clamp(1.0 + (last_score - best.score) / 120.0, 0.85, 1.6);
            last_score = best.score;
            const double budget = limits.soft_time_ms * std::clamp(stability * effort * trend, 0.35, 2.5);
            if (static_cast<double>(elapsed()) >= budget) break;
            if (lines == 1 && root_lines_.size() > 1 && depth >= param::rs_min_depth && std::abs(best.score) < 1000 &&
                elapsed() >= static_cast<std::int64_t>(limits.soft_time_ms) * param::rs_time / 100) {
                if (root_singular(position, best.move, best.score, depth) || aborted_) break;
            }
        }
    }

    // The move to ponder on: from the line or, failing that, from the hash table.
    if (result.pv.size() < 2) {
        Position after = position;
        Undo undo;
        after.make_move(result.best, undo);
        if (const auto entry = active_tt().probe(after.key());
            entry && entry->move != Move{} && after.is_pseudo_legal(entry->move) && after.is_legal(entry->move))
            result.pv = {result.best, entry->move};
    }
    if (result.pv.empty()) result.pv.assign(1, result.best);
    result.nodes = nodes_;
    if (node_counter_) node_counter_->store(nodes_, std::memory_order_relaxed);
    return result;
}

} // namespace skadi
