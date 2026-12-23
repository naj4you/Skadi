#include "skadi/uci.hpp"

#include "skadi/nnue.hpp"
#include "skadi/time_management.hpp"

#include <algorithm>
#include <bit>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <sstream>

namespace skadi {
namespace {
constexpr int WAIT_FOR_TABLES_MEN = 8;

std::vector<std::string> words(const std::string& text) {
    std::vector<std::string> result;
    std::istringstream input(text);
    std::string word;
    while (input >> word) result.push_back(word);
    return result;
}
int number(const std::string& s, int fallback) {
    try {
        std::size_t read = 0;
        const int n = std::stoi(s, &read);
        return read == s.size() ? n : fallback;
    } catch (...) { return fallback; }
}
std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
std::int64_t ms_since(std::chrono::steady_clock::time_point from) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - from).count();
}
std::string score_text(int score) {
    constexpr int MATE = 30000;
    const int size = std::abs(score);
    if (size < MATE - 96) return "cp " + std::to_string(score);
    return "mate " + std::to_string((score > 0 ? 1 : -1) * ((MATE - size + 1) / 2));
}
} // namespace

UciInterface::UciInterface() {
    nnue::load_embedded();
    elton_endgame_warmup();
    search_.set_search_control(&control_);
    apply_hash_size();
}

UciInterface::~UciInterface() { stop_search(); }

void UciInterface::write(const std::string& line) {
    std::lock_guard<std::mutex> guard(output_mutex_);
    std::cout << line << '\n' << std::flush;
}

void UciInterface::write_info(const SearchInfo& info, std::uint64_t nodes) {
    const auto ms = std::max<std::int64_t>(1, info.elapsed_ms);
    std::string line = "info depth " + std::to_string(info.depth);
    if (info.seldepth > 0) line += " seldepth " + std::to_string(info.seldepth);
    if (info.multipv > 0) line += " multipv " + std::to_string(info.multipv);
    line += " score " + score_text(info.score_cp) + " nodes " + std::to_string(nodes) + " time " +
            std::to_string(info.elapsed_ms) + " nps " + std::to_string(nodes * 1000 / static_cast<std::uint64_t>(ms)) +
            " hashfull " + std::to_string(info.hashfull) + " pv";
    for (Move m : info.pv) line += " " + m.uci();
    write(line);
}

void UciInterface::stop_search() {
    stop_requested_.store(true, std::memory_order_relaxed);
    if (worker_.joinable()) worker_.join();
}

// One thread uses the table of its own search. Several threads share one table of the full size.
void UciInterface::apply_hash_size() {
    search_.set_shared_tt({});
    shared_hash_.reset();
    if (threads_ > 1) {
        search_.set_hash_mb(0);
        shared_hash_ = std::make_shared<TranspositionTable>(hash_mb_);
        search_.set_shared_tt(shared_hash_);
    } else {
        search_.set_hash_mb(hash_mb_);
    }
}

void UciInterface::new_game() {
    stop_search();
    position_.startpos();
    position_valid_ = true;
    search_.clear_hash();
    search_.clear_learned_state();
    for (auto& helper : helpers_) helper->clear_learned_state();
    spend_ratio_ = -1.0;
}

void UciInterface::handle_position(const std::string& line) {
    stop_search();
    const auto tokens = words(line);
    if (tokens.size() < 2) return;
    // A rejected command leaves no position at all. Searching the previous one would give a move that is illegal for the GUI.
    position_valid_ = false;
    Position candidate;
    std::size_t i = 1;
    if (tokens[i] == "startpos") {
        ++i;
    } else if (tokens[i] == "fen") {
        ++i;
        // Four to six fields. Missing counters are "0 1", as tools built on EPD send them.
        std::vector<std::string> fields;
        while (i < tokens.size() && tokens[i] != "moves" && fields.size() < 6) fields.push_back(tokens[i++]);
        if (fields.size() < 4) { write("info string invalid FEN: at least four fields required"); return; }
        if (fields.size() == 4) fields.push_back("0");
        if (fields.size() == 5) fields.push_back("1");
        std::string fen;
        for (const auto& field : fields) fen += (fen.empty() ? "" : " ") + field;
        std::string error;
        if (!candidate.set_fen(fen, &error)) { write("info string invalid FEN: " + error); return; }
        if (candidate.in_check(candidate.side_to_move() == WHITE ? BLACK : WHITE)) {
            write("info string invalid FEN: side not to move is in check");
            return;
        }
    } else {
        write("info string invalid position command: startpos or fen expected");
        return;
    }
    if (i < tokens.size()) {
        if (tokens[i] != "moves") {
            write("info string invalid position command: unexpected " + tokens[i]);
            return;
        }
        for (++i; i < tokens.size(); ++i)
            if (!candidate.play_uci(tokens[i])) {
                write("info string illegal UCI move: " + tokens[i]);
                return;
            }
    }
    position_ = std::move(candidate);
    position_valid_ = true;
}

// Option names are compared without regard to case. Unknown options are ignored.
void UciInterface::handle_setoption(const std::string& line) {
    stop_search();
    helpers_.clear();
    const auto tokens = words(line);
    std::string name, value;
    std::string* part = nullptr;
    for (std::size_t i = 1; i < tokens.size(); ++i) {
        const std::string t = lower(tokens[i]);
        if (t == "name" && !part) part = &name;
        else if (t == "value" && part == &name) part = &value;
        else if (part) *part += (part->empty() ? "" : " ") + t;
    }
    if (name == "clear hash") search_.clear_hash();
    if (value.empty()) return;
    if (name == "move overhead") {
        move_overhead_ms_ = std::clamp(number(value, 100), 0, 1000);
    } else if (name == "hash") {
        hash_mb_ = std::clamp(number(value, 128), 1, 32768);
        apply_hash_size();
    } else if (name == "threads") {
        threads_ = std::clamp(number(value, 1), 1, 256);
        apply_hash_size();
    } else if (name == "multipv") {
        multipv_ = std::clamp(number(value, 1), 1, 64);
    }
    // "Ponder" needs no setting here: the GUI decides by sending "go ponder".
}

SearchLimits UciInterface::parse_limits(const std::string& line, bool& infinite, bool& ponder) const {
    SearchLimits limits;
    const auto tokens = words(line);
    int wtime = -1, btime = -1, winc = 0, binc = 0;
    int moves_to_go = 30;
    bool explicit_moves_to_go = false, has_movetime = false, has_depth = false;
    const auto is_keyword = [](const std::string& t) {
        for (const char* k : {"searchmoves", "depth", "movetime", "nodes", "wtime", "btime", "winc", "binc", "movestogo",
                              "infinite", "ponder", "mate"})
            if (t == k) return true;
        return false;
    };
    for (std::size_t i = 1; i < tokens.size(); ++i) {
        const std::string& t = tokens[i];
        if (t == "infinite") { infinite = true; continue; }
        if (t == "ponder") { ponder = true; continue; }
        if (t == "searchmoves") {
            limits.has_search_moves = true;
            MoveBuffer legal;
            Position copy = position_;
            copy.legal_moves(legal);
            for (; i + 1 < tokens.size() && !is_keyword(tokens[i + 1]); ++i)
                for (int j = 0; j < legal.count; ++j)
                    if (legal.moves[j].uci() == tokens[i + 1]) limits.search_moves.push_back(legal.moves[j]);
            continue;
        }
        if (i + 1 >= tokens.size()) break;
        const std::string& value = tokens[i + 1];
        if (t == "depth") { limits.depth = std::clamp(number(value, 1), 1, 64); has_depth = true; }
        else if (t == "movetime") { limits.time_ms = std::max(1, number(value, 1)); has_movetime = true; }
        else if (t == "mate") limits.mate = std::clamp(number(value, 1), 1, 100);
        else if (t == "nodes") {
            try { limits.nodes = std::max<std::uint64_t>(1, std::stoull(value)); }
            catch (...) { limits.nodes = 1; }
        }
        else if (t == "wtime") wtime = number(value, 0);
        else if (t == "btime") btime = number(value, 0);
        else if (t == "winc") winc = number(value, 0);
        else if (t == "binc") binc = number(value, 0);
        else if (t == "movestogo") { moves_to_go = std::max(1, number(value, 30)); explicit_moves_to_go = true; }
        else continue;   // an unknown word: look at the next one by itself
        ++i;
    }
    if (has_movetime) {
        limits.time_ms = std::max(1, limits.time_ms - std::min(move_overhead_ms_, limits.time_ms / 2));
        return limits;
    }
    if (infinite) return limits;
    const bool white = position_.side_to_move() == WHITE;
    Clock clock;
    clock.remaining_ms = white ? wtime : btime;
    clock.increment_ms = white ? winc : binc;
    clock.rival_remaining_ms = white ? btime : wtime;
    clock.rival_increment_ms = white ? binc : winc;
    clock.moves_to_go = moves_to_go;
    clock.explicit_moves_to_go = explicit_moves_to_go;
    clock.overhead_ms = move_overhead_ms_;
    if (clock.remaining_ms >= 0) {
        const TimeBudget budget = plan_time(position_, clock, spend_ratio_);
        limits.time_ms = budget.hard_ms;
        limits.soft_time_ms = budget.soft_ms;
    } else if (!has_depth && limits.nodes == 0 && limits.mate == 0) {
        limits.depth = 5;   // "go" without any limit
    }
    return limits;
}

void UciInterface::handle_perft(int depth) {
    if (depth == 0) { write("Nodes searched: 1"); return; }
    Position p = position_;
    MoveBuffer moves;
    p.legal_moves(moves);
    std::uint64_t total = 0;
    for (int i = 0; i < moves.count; ++i) {
        Undo undo;
        p.make_move(moves.moves[i], undo);
        const std::uint64_t count = perft(p, depth - 1);
        p.unmake_move(moves.moves[i], undo);
        write(moves.moves[i].uci() + ": " + std::to_string(count));
        total += count;
    }
    write("Nodes searched: " + std::to_string(total));
}

void UciInterface::handle_go(const std::string& line) {
    stop_search();
    const auto tokens = words(line);
    if (tokens.size() >= 3 && tokens[1] == "perft") {
        handle_perft(std::clamp(number(tokens[2], 0), 0, 8));
        return;
    }
    if (!position_valid_) {
        write("info string no valid position: the last position command was rejected");
        write("bestmove 0000");
        return;
    }
    // Only a position with few men can need the bishop and knight table in the first seconds after the start.
    if (std::popcount(position_.all_occupied()) <= WAIT_FOR_TABLES_MEN) elton_endgame_wait_ready();
    bool infinite = false, ponder = false;
    const SearchLimits limits = parse_limits(line, infinite, ponder);
    stop_requested_.store(false, std::memory_order_relaxed);
    control_.ponderhit_ms.store(0, std::memory_order_relaxed);
    control_.pondering.store(ponder, std::memory_order_relaxed);
    search_.set_multipv(multipv_);
    worker_ = std::thread([this, position = position_, limits, infinite, ponder] { think(position, limits, infinite, ponder); });
}

// Elton Spend Feedback: learns how much of the target time the search really uses. Searches that end early for other reasons
// (ponder, stop, a forced move, a mate) do not count.
void UciInterface::learn_spending(const Position& position, const SearchLimits& limits, const SearchResult& result,
                                  double used_ms) {
    if (!result.has_move || std::abs(result.score_cp) >= 29800) return;
    MoveBuffer moves;
    Position root = position;
    root.legal_moves(moves);
    if (moves.count > 1) spend_ratio_ = update_spend_ratio(spend_ratio_, used_ms / limits.soft_time_ms);
}

// One search from start to "bestmove", in the worker thread.
void UciInterface::think(const Position& position, const SearchLimits& limits, bool infinite, bool ponder) {
    const auto started = std::chrono::steady_clock::now();
    const int count = threads_;
    if (shared_hash_) shared_hash_->next_generation();

    // Every thread has its own node counter, with one writer each.
    const auto counters = std::make_unique<std::atomic<std::uint64_t>[]>(static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i) counters[i].store(0);
    search_.set_node_counter(&counters[0]);
    const auto helper_nodes = [&] {
        std::uint64_t sum = 0;
        for (int i = 1; i < count; ++i) sum += counters[i].load(std::memory_order_relaxed);
        return sum;
    };

    // The helpers search the same position until the main thread is done. Only the main thread looks at the clock.
    if (static_cast<int>(helpers_.size()) != count - 1) {
        helpers_.clear();
        for (int i = 1; i < count; ++i) {
            helpers_.push_back(std::make_unique<Search>(0));
            helpers_.back()->set_helper_id(i);
            helpers_.back()->set_shared_tt(shared_hash_);
        }
    }
    SearchLimits helper_limits = limits;
    helper_limits.time_ms = -1;
    helper_limits.soft_time_ms = -1;
    helper_limits.mate = 0;
    std::atomic<bool> helper_stop{false};
    std::vector<SearchResult> helper_results(helpers_.size());
    std::vector<std::thread> helper_threads;
    for (std::size_t i = 0; i < helpers_.size(); ++i) {
        helpers_[i]->set_node_counter(&counters[i + 1]);
        helper_threads.emplace_back([&, i] {
            helper_results[i] = helpers_[i]->run(position, helper_limits, helper_stop, [](const SearchInfo&) {});
        });
    }

    const SearchResult main_result = search_.run(position, limits, stop_requested_, [&](const SearchInfo& info) {
        write_info(info, info.nodes + helper_nodes());
    });
    if (limits.soft_time_ms > 0 && !ponder && !infinite && !stop_requested_.load(std::memory_order_relaxed))
        learn_spending(position, limits, main_result, static_cast<double>(ms_since(started)));

    helper_stop.store(true, std::memory_order_relaxed);
    for (auto& thread : helper_threads) thread.join();
    for (auto& helper : helpers_) helper->set_node_counter(nullptr);
    search_.set_node_counter(nullptr);

    // "bestmove" may not be sent before "stop" in infinite mode, or before "ponderhit" or "stop" while pondering, even if the
    // search itself has finished.
    while (!stop_requested_.load(std::memory_order_relaxed) &&
           (infinite || control_.pondering.load(std::memory_order_relaxed)))
        std::this_thread::sleep_for(std::chrono::milliseconds(1));

    const SearchResult& result =
        stop_requested_.load(std::memory_order_relaxed) ? main_result : choose_smp_result(main_result, helper_results);
    if (&result != &main_result && !result.pv.empty()) {   // a helper's move: show its line before the move
        SearchInfo info;
        info.depth = result.completed_depth;
        info.score_cp = result.score_cp;
        info.elapsed_ms = ms_since(started);
        info.hashfull = shared_hash_->hashfull();
        info.pv = result.pv;
        write_info(info, main_result.nodes + helper_nodes());
    }
    std::string best = "bestmove " + (result.has_move ? result.best.uci() : std::string("0000"));
    if (result.has_move && result.pv.size() >= 2 && result.pv.front() == result.best) best += " ponder " + result.pv[1].uci();
    write(best);
}

// "bench [depth]": searches fourteen positions to a fixed depth. The same node count means the same search.
void UciInterface::run_bench(int depth) {
    static const char* const positions[] = {
        "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1",
        "r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq - 0 1",
        "8/2p5/3p4/KP5r/1R3p1k/8/4P1P1/8 w - - 0 1",
        "r4rk1/1pp1qppp/p1np1n2/2b1p1B1/2B1P1b1/P1NP1N2/1PP1QPPP/R4RK1 w - - 0 10",
        "rnbq1k1r/pp1Pbppp/2p5/8/2B5/8/PPP1NnPP/RNBQK2R w KQ - 1 8",
        "r1bq1rk1/pp2ppbp/2np1np1/8/3NP3/2N1BP2/PPPQ2PP/R3KB1R w KQ - 3 9",
        "r2q1rk1/pb1nbppp/1p2pn2/2pp4/2PP4/1PN1PN2/PB2BPPP/R2Q1RK1 w - - 0 10",
        "2rq1rk1/pp1bppbp/3p1np1/4n3/3NP3/1BN1BP2/PPPQ2PP/2KR3R w - - 9 13",
        "r1bqk2r/ppp2ppp/2n5/2bpP3/3Pn3/5N2/PPP1BPPP/RNBQK2R b KQkq - 0 7",
        "8/8/3k4/3p4/3P4/3K4/8/8 w - - 0 1",
        "6k1/5p1p/6p1/8/8/1P4P1/5PKP/8 w - - 0 1",
        "8/5pk1/6p1/3R4/7P/6P1/r4PK1/8 b - - 0 40",
        "r1b2rk1/2q1bppp/p2p1n2/np2p3/3PP3/5N1P/PPBN1PP1/R1BQR1K1 w - - 1 13",
        "3r1rk1/p4ppp/1qp5/4P3/1p6/1P1Q1N2/P4PPP/3RR1K1 w - - 0 21",
    };
    elton_endgame_wait_ready();   // the same tables, and so the same node count, every time
    Search bench(16);
    std::uint64_t total = 0;
    const auto started = std::chrono::steady_clock::now();
    const std::atomic<bool> never{false};
    for (const char* fen : positions) {
        Position p;
        p.set_fen(fen);
        bench.clear_hash();
        SearchLimits limits;
        limits.depth = depth;
        const SearchResult r = bench.run(p, limits, never, [](const SearchInfo&) {});
        total += r.nodes;
        write("info string bench " + std::string(fen) + " bestmove " + r.best.uci() + " nodes " + std::to_string(r.nodes));
    }
    const auto ms = static_cast<std::uint64_t>(std::max<std::int64_t>(1, ms_since(started)));
    write("Nodes searched: " + std::to_string(total));
    write("Time (ms): " + std::to_string(ms));
    write("Nodes/second: " + std::to_string(total * 1000 / ms));
}

void UciInterface::loop() {
    std::string line;
    while (std::getline(std::cin, line)) {
        const auto tokens = words(line);
        if (tokens.empty()) continue;
        const std::string& command = tokens[0];
        if (command == "uci") {
            write("id name Skadi " SKADI_VERSION);
            write("id author Jan Nystrom");
            write("option name Move Overhead type spin default 100 min 0 max 1000");
            write("option name Hash type spin default 128 min 1 max 32768");
            write("option name Threads type spin default 1 min 1 max 256");
            write("option name MultiPV type spin default 1 min 1 max 64");
            write("option name Ponder type check default false");
            write("option name Clear Hash type button");
            write("uciok");
        } else if (command == "isready") {
            write("readyok");   // the endgame tables may still be under construction, see handle_go
        } else if (command == "ucinewgame") {
            new_game();
        } else if (command == "position") {
            handle_position(line);
        } else if (command == "setoption") {
            handle_setoption(line);
        } else if (command == "go") {
            handle_go(line);
        } else if (command == "stop") {
            stop_search();
        } else if (command == "ponderhit") {   // the search goes on with the clock running from now
            control_.ponderhit_ms.store(std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count(), std::memory_order_relaxed);
            control_.pondering.store(false, std::memory_order_relaxed);
        } else if (command == "quit") {
            break;
        } else if (command == "d") {           // the commands below are not part of UCI
            write("info string FEN " + position_.fen());
        } else if (command == "eval") {
            stop_search();
            write("info string static eval " + std::to_string(nnue::evaluate(position_)) + " cp (side to move)");
        } else if (command == "bench") {
            stop_search();
            run_bench(tokens.size() > 1 ? std::clamp(number(tokens[1], 12), 1, 30) : 12);
        }
    }
    stop_search();
}

} // namespace skadi
