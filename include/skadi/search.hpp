#pragma once

#include "skadi/chess.hpp"
#include "skadi/transposition.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace skadi {

struct SearchLimits {
    int depth = 64;
    int time_ms = -1;           // hard limit, -1 = none
    int soft_time_ms = -1;      // target time, scaled by how settled the search looks
    std::uint64_t nodes = 0;    // 0 = none
    int mate = 0;               // "go mate N": stop once a mate in at most N moves is proven
    bool has_search_moves = false;
    std::vector<Move> search_moves;   // the root moves allowed by "go searchmoves"
};

struct SearchInfo {
    int depth = 0;
    int seldepth = 0;
    int multipv = 0;            // 0 = not reported
    int score_cp = 0;           // mate scores are +/- (30000 - plies)
    std::uint64_t nodes = 0;
    std::int64_t elapsed_ms = 0;
    int hashfull = 0;           // per mille
    std::vector<Move> pv;
};
using InfoCallback = std::function<void(const SearchInfo&)>;

struct SearchResult {
    Move best{};
    bool has_move = false;
    int completed_depth = 0;
    int score_cp = 0;
    std::uint64_t nodes = 0;    // quiescence nodes included
    std::vector<Move> pv;
};

// Shared between the UCI thread and a running search, for "go ponder" and "ponderhit". While `pondering` is true no time
// limit applies; after ponderhit the clock starts at `ponderhit_ms`.
struct SearchControl {
    std::atomic<bool> pondering{false};
    std::atomic<std::int64_t> ponderhit_ms{0};
};

// A proven score: a mate, or an exact value from the engine's own endgame tables.
bool score_is_proven(int score_cp);

// Which result of a multi-threaded search is played. A helper replaces the main thread's result only with a strictly deeper
// finished iteration, and never when the main thread has proven its score: a helper one ply ahead may not have seen the mate.
const SearchResult& choose_smp_result(const SearchResult& main_result, const std::vector<SearchResult>& helper_results);

// Builds the endgame tables at engine start instead of in the middle of a game, in the background, so that the engine can
// start thinking at once. elton_endgame_wait_ready waits until they are ready ("bench", and "go" with few men left).
void elton_endgame_warmup();
void elton_endgame_wait_ready();

class Search {
public:
    explicit Search(int hash_mb = 16) : tt_(hash_mb) {}
    SearchResult run(Position position, const SearchLimits& limits, const std::atomic<bool>& stop,
                     const InfoCallback& on_info);

    void set_hash_mb(int megabytes) { tt_.resize(megabytes); }
    void clear_hash() { active_tt().clear(); }
    // Several searches can share one table. The owner calls next_generation() on it before each search.
    void set_shared_tt(std::shared_ptr<TranspositionTable> shared) { shared_tt_ = std::move(shared); }
    void set_node_counter(std::atomic<std::uint64_t>* counter) { node_counter_ = counter; }
    void set_multipv(int lines) { multipv_ = lines < 1 ? 1 : lines > 64 ? 64 : lines; }
    void set_helper_id(int id) { helper_id_ = id; }   // 0 = the main thread
    void set_search_control(const SearchControl* control) { control_ = control; }
    // Forgets the learned move ordering and correction statistics (a new game).
    void clear_learned_state();

    // The learned mean |search score - static evaluation| per depth, in centipawns. For tests.
    std::array<int, 16> learned_error_cp() const {
        std::array<int, 16> out{};
        for (std::size_t i = 0; i < out.size(); ++i) out[i] = elton_sigma_[i] / 16;
        return out;
    }

private:
    static constexpr int PLY_SLOTS = 96;
    static constexpr int FRAME_OFFSET = 4;   // frames for ply -4 .. -1 exist too

    // ----- Hash table, counters, limits -----
    TranspositionTable tt_;
    std::shared_ptr<TranspositionTable> shared_tt_;
    TranspositionTable& active_tt() { return shared_tt_ ? *shared_tt_ : tt_; }
    const TranspositionTable& active_tt() const { return shared_tt_ ? *shared_tt_ : tt_; }
    std::atomic<std::uint64_t>* node_counter_ = nullptr;
    std::uint64_t nodes_ = 0;
    bool aborted_ = false;
    SearchLimits limits_{};
    const std::atomic<bool>* stop_ = nullptr;
    const SearchControl* control_ = nullptr;
    std::chrono::steady_clock::time_point start_{};
    int multipv_ = 1;
    int helper_id_ = 0;

    // ----- Static evaluation, cached by position -----
    struct EvaluationEntry {
        std::uint64_t key = 0;
        int score = 0;
        bool valid = false;
    };
    static constexpr std::size_t EVAL_CACHE_SIZE = 1u << 15;
    std::vector<EvaluationEntry> eval_cache_{EVAL_CACHE_SIZE};
    int evaluate(const Position& p);

    // ----- One frame per ply -----
    struct Frame {
        Move move{};                  // the move being searched at this ply
        int piece = -1;               // 0..11, the piece that moves; -1 = null move or none
        int static_eval = 0;
        std::array<Move, 2> killers{};
        // Context History: the opponent's attacks, cumulative by attacker: pawns, + minors, + rooks, + queen and king.
        // Filled when the first quiet move of the node is scored.
        mutable std::array<std::uint64_t, 4> ec_threat{};
        mutable bool ec_ready = false;
        Move excluded{};              // Elton Singular: the move left out of this node's search
        int ext_used = 0;             // plies of extension used on the path from the root
    };
    std::array<Frame, PLY_SLOTS + FRAME_OFFSET + 4> frames_{};
    Frame& frame(int ply) { return frames_[static_cast<std::size_t>(ply + FRAME_OFFSET)]; }
    const Frame& frame(int ply) const { return frames_[static_cast<std::size_t>(ply + FRAME_OFFSET)]; }
    // Principal variations: every ply owns the best line found below it.
    std::array<std::array<Move, PLY_SLOTS>, PLY_SLOTS> pv_table_{};
    std::array<int, PLY_SLOTS + 1> pv_length_{};

    // ----- Root -----
    struct RootLine {
        Move move{};
        int score = -32000;
        int lead_depth = 0;           // the iteration in which this move last took the lead and kept it (0 = none)
        int seldepth = 0;
        std::uint64_t nodes = 0;
        std::vector<Move> pv;
    };
    std::vector<RootLine> root_lines_;
    std::size_t root_history_size_ = 0;
    int root_depth_ = 0;
    int pv_index_ = 0;
    int seldepth_ = 0;
    void root_new_leader(std::size_t index, int score);
    void root_best_lead_first();
    void root_place_line(std::size_t line);
    bool root_singular(Position& p, Move best, int score, int depth);
    // Elton Kalman Aspiration: one filter per PV line, reset for every search.
    struct KalmanFilter { double x = 0, p = 0, q = 0; int n = 0; };
    std::array<KalmanFilter, 64> kalman_{};

    // ----- Learned statistics, allocated at the first search -----
    std::vector<std::int16_t> capture_history_;   // [piece][to][victim]
    std::vector<std::int16_t> ec_weights_;        // Elton Context History
    std::vector<std::int32_t> pawn_corr_;         // correction history: [side][pawn structure]
    std::vector<std::int32_t> nonpawn_corr_;      // [side][colour][pieces of that colour]
    std::vector<std::int32_t> cont_corr_;         // [side][last move][move two or four plies back]
    std::array<std::int32_t, 16> elton_sigma_{};  // mean |search score - static evaluation| per depth, x16
    void ensure_tables();
    int elton_sigma(int depth) const;
    int elton_unit() const;
    void elton_learn_sigma(int depth, int error);
    void elton_ctx_prepare(const Position& p, int ply) const;
    int elton_ctx_index(const Position& p, Move m, int ply, int (&idx)[8]) const;
    int elton_ctx_logit(const Position& p, Move m, int ply) const;
    void elton_ctx_learn(const Position& p, Move m, int ply, int depth, bool cutoff);
    int quiet_score(const Position& p, Move m, int ply) const;
    void update_capture(const Position& p, Move m, int bonus);
    int table_correction(const Position& p, std::size_t on_move) const;
    int correction(const Position& p, int ply) const;
    void update_correction(const Position& p, int raw_eval, int score, int depth, int ply);

    // ----- Knowledge and pruning helpers -----
    int elton_endgame_eval(const Position& p, int raw, bool& exact, bool* table = nullptr) const;
    int elton_fifty_fade(const Position& p, int value) const;
    bool elton_fifty_unfade(const Position& p, int value, int& out) const;
    bool elton_can_lift(const Position& p, int need) const;
    int elton_waiting_moves(const Position& p, int enough) const;

    // ----- The search itself -----
    int meja_node(Position& p, int alpha, int beta, int depth, int ply, bool cut_node);
    int meja_qsearch(Position& p, int alpha, int beta, int ply, bool pv_node);
    std::int64_t elapsed() const;
    bool should_stop();
    bool visit();
    friend class MejaMovePicker;
};

} // namespace skadi
