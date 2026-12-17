#include <gui/gui_server.hpp>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <chess.hpp>
#include <json.hpp>

#include <core/config/config.hpp>
#include <engine/compliance.hpp>
#include <engine/uci_engine.hpp>

namespace fastchess::gui {

namespace {

using json = nlohmann::json;

std::mutex g_outMutex;
std::ostream* g_out = nullptr;

void emit(const json& j) {
    std::lock_guard<std::mutex> lock(g_outMutex);
    (*g_out) << j.dump(-1, ' ', false, json::error_handler_t::replace) << '\n';
    g_out->flush();
}

json errorReply(const json& req, const std::string& message) {
    return json{{"event", "reply"}, {"id", req.value("id", json())}, {"ok", false}, {"error", message}};
}

json okReply(const json& req) {
    return json{{"event", "reply"}, {"id", req.value("id", json())}, {"ok", true}};
}

std::string sideName(chess::Color c) { return c == chess::Color::WHITE ? "white" : "black"; }

std::string reasonName(chess::GameResultReason r) {
    switch (r) {
        case chess::GameResultReason::CHECKMATE: return "checkmate";
        case chess::GameResultReason::STALEMATE: return "stalemate";
        case chess::GameResultReason::INSUFFICIENT_MATERIAL: return "insufficient_material";
        case chess::GameResultReason::FIFTY_MOVE_RULE: return "fifty_move_rule";
        case chess::GameResultReason::THREEFOLD_REPETITION: return "threefold_repetition";
        default: return "none";
    }
}

std::string optionTypeName(UCIOption::Type t) {
    switch (t) {
        case UCIOption::Type::Button: return "button";
        case UCIOption::Type::Check: return "check";
        case UCIOption::Type::Combo: return "combo";
        case UCIOption::Type::Spin: return "spin";
        case UCIOption::Type::String: return "string";
    }
    return "string";
}

// --- PGN visitor for import_pgn -------------------------------------------

class GuiPgnVisitor : public chess::pgn::Visitor {
   public:
    std::string start_fen = chess::constants::STARTPOS;
    std::vector<std::string> uci_moves;
    bool ok = false;

    void startPgn() override { first_ = !started_; started_ = true; }
    void header(std::string_view key, std::string_view value) override {
        if (key == "FEN") start_fen = std::string(value);
    }
    void startMoves() override {
        if (!first_) return;
        if (!board_.setFen(start_fen)) { ok = false; skipPgn(true); return; }
        ok = true;
    }
    void move(std::string_view move, std::string_view) override {
        if (!first_ || !ok) return;
        if (move.empty()) return;
        try {
            auto m = chess::uci::parseSan(board_, move);
            uci_moves.push_back(chess::uci::moveToUci(m));
            board_.makeMove<true>(m);
            if (board_.isGameOver().second != chess::GameResult::NONE) skipPgn(true);
        } catch (...) {
            ok = false;
            skipPgn(true);
        }
    }
    void endPgn() override { done_ = true; }

    bool firstGameParsed() const { return done_ && ok; }

   private:
    chess::Board board_;
    bool first_ = false;
    bool started_ = false;
    bool done_ = false;
};

// --- interactive session --------------------------------------------------

class GuiSession {
   public:
    GuiSession() { board_.setFen(chess::constants::STARTPOS); }

    json handle(const json& req) {
        const std::string cmd = req.value("cmd", "");
        if (cmd == "ping") return okReply(req);
        if (cmd == "state") return stateReply(req);
        if (cmd == "set_position") return setPosition(req);
        if (cmd == "apply_move") return applyMove(req);
        if (cmd == "import_pgn") return importPgn(req);
        if (cmd == "export_pgn") return exportPgn(req);
        if (cmd == "engine_load") return engineLoad(req);
        if (cmd == "engine_newgame") return engineNewGame(req);
        if (cmd == "engine_setoption") return engineSetOption(req);
        if (cmd == "engine_go") return engineGo(req);
        if (cmd == "engine_ponderhit") return enginePonderHit(req);
        if (cmd == "engine_stop") return engineStop(req);
        if (cmd == "engine_unload") return engineUnload(req);
        if (cmd == "engine_compliance") return engineCompliance(req);
        return errorReply(req, "unknown command: " + cmd);
    }

    void shutdown() {
        for (auto& [id, s] : engines_) stopEngine(*s);
        engines_.clear();
    }

   private:
    struct EngineSession {
        std::string id;
        std::unique_ptr<engine::UciEngine> engine;
        std::thread search;
        std::atomic<bool> searching{false};
        std::atomic<bool> pondering{false};
        std::mutex writeMutex;
    };

    chess::Board board_;
    std::string start_fen_ = chess::constants::STARTPOS;
    std::vector<std::string> moves_;
    std::map<std::string, std::unique_ptr<EngineSession>> engines_;

    json stateJson() const {
        chess::Movelist legal;
        chess::movegen::legalmoves(legal, board_);
        json legal_uci = json::array();
        json legal_san = json::array();
        for (const auto& m : legal) {
            legal_uci.push_back(chess::uci::moveToUci(m));
            try {
                legal_san.push_back(chess::uci::moveToSan(board_, m));
            } catch (...) {
                legal_san.push_back(chess::uci::moveToUci(m));
            }
        }
        // Full played history from the start position, so the GUI can show
        // SAN notation and scrub plies without extra round-trips.
        json history = json::array();
        chess::Board replay;
        if (replay.setFen(start_fen_)) {
            for (const auto& mv : moves_) {
                try {
                    const auto m = chess::uci::uciToMove(replay, mv);
                    const auto san = chess::uci::moveToSan(replay, m);
                    replay.makeMove<true>(m);
                    history.push_back(json{{"uci", mv}, {"san", san}, {"fen", replay.getFen()}});
                } catch (...) {
                    break;
                }
            }
        }
        auto over = board_.isGameOver();
        return json{
            {"fen", board_.getFen()},
            {"start_fen", start_fen_},
            {"side", sideName(board_.sideToMove())},
            {"in_check", board_.inCheck()},
            {"game_over", over.second != chess::GameResult::NONE},
            {"result", over.second == chess::GameResult::NONE ? "ongoing" : resultString()},
            {"termination", reasonName(over.first)},
            {"legal_moves", legal_uci},
            {"legal_san", legal_san},
            {"history", history},
        };
    }

    std::string resultString() const {
        const auto over = board_.isGameOver();
        if (over.second == chess::GameResult::NONE) return "*";
        if (over.second == chess::GameResult::DRAW) return "1/2-1/2";
        return board_.sideToMove() == chess::Color::WHITE ? "0-1" : "1-0";
    }

    json stateReply(const json& req) {
        auto r = okReply(req);
        r.update(stateJson());
        return r;
    }

    json setPosition(const json& req) {
        const std::string fen = req.value("fen", std::string(chess::constants::STARTPOS));
        chess::Board next;
        if (!next.setFen(fen)) return errorReply(req, "invalid fen");
        // Store the canonical 6-field FEN (strips EPD opcodes / extra whitespace)
        // so `position fen <start_fen_>` is always valid for strict UCI engines like Lc0.
        const std::string canonical_start = next.getFen();
        std::vector<std::string> applied;
        if (req.contains("moves") && req["moves"].is_array()) {
            for (const auto& mv : req["moves"]) {
                if (!mv.is_string()) return errorReply(req, "moves must be strings");
                auto m = tryMove(next, mv.get<std::string>());
                if (!m.has_value()) return errorReply(req, "illegal move: " + mv.get<std::string>());
                next.makeMove<true>(*m);
                applied.push_back(mv.get<std::string>());
            }
        }
        board_ = next;
        start_fen_ = canonical_start;
        moves_ = std::move(applied);
        return stateReply(req);
    }

    json applyMove(const json& req) {
        if (!req.contains("move") || !req["move"].is_string()) return errorReply(req, "missing move");
        const auto mv = req["move"].get<std::string>();
        auto m = tryMove(board_, mv);
        if (!m.has_value()) return errorReply(req, "illegal move: " + mv);
        std::string san;
        try { san = chess::uci::moveToSan(board_, *m); } catch (...) { san = mv; }
        board_.makeMove<true>(*m);
        moves_.push_back(mv);
        auto r = stateReply(req);
        r["move"] = mv;
        r["san"] = san;
        return r;
    }

    std::optional<chess::Move> tryMove(const chess::Board& b, const std::string& uci) const {
        try {
            const auto m = chess::uci::uciToMove(b, uci);
            if (m == chess::Move::NO_MOVE) return std::nullopt;
            chess::Movelist legal;
            chess::movegen::legalmoves(legal, b);
            for (const auto& candidate : legal)
                if (candidate == m) return m;
            return std::nullopt;
        } catch (...) {
            return std::nullopt;
        }
    }

    json importPgn(const json& req) {
        if (!req.contains("pgn") || !req["pgn"].is_string()) return errorReply(req, "missing pgn");
        std::istringstream input(req["pgn"].get<std::string>());
        GuiPgnVisitor vis;
        try {
            chess::pgn::StreamParser parser(input);
            parser.readGames(vis);
        } catch (const std::exception& e) {
            return errorReply(req, std::string("pgn parse failed: ") + e.what());
        }
        if (!vis.ok) return errorReply(req, "no playable game found in pgn");
        if (vis.uci_moves.empty() && vis.start_fen == std::string(chess::constants::STARTPOS))
            return errorReply(req, "no playable game found in pgn");
        std::string fen = vis.start_fen;
        chess::Board next;
        if (!next.setFen(fen)) return errorReply(req, "invalid FEN in pgn");
        const std::string canonical_start = next.getFen();
        for (const auto& m : vis.uci_moves) {
            try { next.makeMove<true>(chess::uci::uciToMove(next, m)); }
            catch (const std::exception& e) { return errorReply(req, std::string("bad pgn move: ") + e.what()); }
        }
        board_ = next;
        start_fen_ = canonical_start;
        moves_ = vis.uci_moves;
        return stateReply(req);
    }

    json exportPgn(const json& req) const {
        chess::Board b;
        if (!b.setFen(start_fen_)) return errorReply(req, "invalid start position");
        auto tag = [&](const char* key, const std::string& fallback) -> std::string {
            const std::string raw = req.contains(key) && req[key].is_string()
                                        ? req[key].get<std::string>()
                                        : fallback;
            std::string escaped;
            escaped.reserve(raw.size());
            for (char c : raw) {
                if (c == '\r' || c == '\n') continue;
                if (c == '"') escaped += "\\\"";
                else escaped += c;
            }
            return escaped;
        };
        const std::string result = tag("result", resultString());
        const std::string start_fen = start_fen_;
        std::ostringstream pgn;
        pgn << "[Event \"" << tag("event", "FastChess GUI") << "\"]\n"
            << "[Site \"?\"]\n[Date \"????.??.??\"]\n[Round \"?\"]\n"
            << "[White \"" << tag("white", "?") << "\"]\n"
            << "[Black \"" << tag("black", "?") << "\"]\n"
            << "[Result \"" << result << "\"]\n";
        if (start_fen != std::string(chess::constants::STARTPOS)) {
            pgn << "[SetUp \"1\"]\n[FEN \"" << start_fen << "\"]\n";
        }
        pgn << "\n";
        bool white_to_move = b.sideToMove() == chess::Color::WHITE;
        int number = b.fullMoveNumber();
        for (size_t i = 0; i < moves_.size(); i++) {
            const auto m = chess::uci::uciToMove(b, moves_[i]);
            std::string san;
            try { san = chess::uci::moveToSan(b, m); } catch (...) { san = moves_[i]; }
            if (white_to_move) pgn << number << ". ";
            else if (i == 0) pgn << number << "... ";
            pgn << san << " ";
            b.makeMove<true>(m);
            if (!white_to_move) number++;
            white_to_move = !white_to_move;
        }
        pgn << result << "\n";
        auto r = okReply(req);
        r["pgn"] = pgn.str();
        return r;
    }

    // --- engines ---------------------------------------------------------

    json engineLoad(const json& req) {
        if (!req.contains("engine_id") || !req["engine_id"].is_string()) return errorReply(req, "missing engine_id");
        if (!req.contains("path") || !req["path"].is_string()) return errorReply(req, "missing engine path");
        const std::string id = req["engine_id"].get<std::string>();
        if (engines_.count(id)) return errorReply(req, "engine_id already loaded: " + id);

        EngineConfiguration cfg;
        cfg.name = req.value("name", id);
        cfg.cmd = req["path"].get<std::string>();
        cfg.args = req.value("args", "");
        cfg.dir = req.value("dir", "");
        if (req.contains("options") && req["options"].is_object()) {
            for (auto it = req["options"].begin(); it != req["options"].end(); ++it) {
                const auto value = it.value().is_string() ? it.value().get<std::string>() : it.value().dump();
                cfg.options.emplace_back(it.key(), value);
            }
        }

        auto session = std::make_unique<EngineSession>();
        session->id = id;
        session->engine = std::make_unique<engine::UciEngine>(cfg, false);
        try {
            auto started = session->engine->start(std::nullopt);
            if (!started) return errorReply(req, "engine failed to start: " + started.error());
        } catch (const std::exception& e) {
            return errorReply(req, std::string("engine failed to start: ") + e.what());
        }

        // Apply all configured UCI options (Threads first, matching UciEngine::refreshUci),
        // and auto-enable WDL / EPS / MovesLeft when advertised unless explicitly configured.
        auto hasExplicitOpt = [&](const std::string& optName) {
            for (const auto& kv : cfg.options) {
                if (kv.first.size() == optName.size() &&
                    std::equal(kv.first.begin(), kv.first.end(), optName.begin(),
                               [](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); })) {
                    return true;
                }
            }
            return false;
        };
        auto orderedOpts = cfg.options;
        std::stable_partition(orderedOpts.begin(), orderedOpts.end(),
                              [](const auto& kv) { return kv.first == "Threads"; });
        bool sentOpt = false;
        for (const auto& kv : orderedOpts) {
            send(*session, "setoption name " + kv.first + " value " + kv.second);
            sentOpt = true;
        }
        for (const auto& opt : session->engine->uciOptions().getOptions()) {
            const auto& nm = opt->getName();
            if ((nm == "UCI_ShowWDL" || nm == "UCI_ShowEPS" || nm == "UCI_ShowMovesLeft") &&
                !hasExplicitOpt(nm)) {
                send(*session, "setoption name " + nm + " value true");
                sentOpt = true;
            }
        }
        if (sentOpt) {
            (void)session->engine->isready();
        }

        json options = json::array();
        for (const auto& opt : session->engine->uciOptions().getOptions()) {
            json o{
                {"name", opt->getName()},
                {"type", optionTypeName(opt->getType())},
                {"value", opt->getValue()},
            };
            const auto mn = opt->getMin();
            const auto mx = opt->getMax();
            if (!mn.empty()) o["min"] = mn;
            if (!mx.empty()) o["max"] = mx;
            const auto choices = opt->getChoices();
            if (!choices.empty()) o["vars"] = choices;
            options.push_back(std::move(o));
        }
        json r = okReply(req);
        r["engine"] = id;
        r["name"] = session->engine->idName().value_or(cfg.name);
        r["author"] = session->engine->idAuthor().value_or("");
        r["options"] = options;
        engines_[id] = std::move(session);
        return r;
    }

    EngineSession* findEngine(const json& req) {
        if (!req.contains("engine_id") || !req["engine_id"].is_string()) return nullptr;
        auto it = engines_.find(req["engine_id"].get<std::string>());
        return it == engines_.end() ? nullptr : it->second.get();
    }

    bool send(EngineSession& s, const std::string& line) {
        std::lock_guard<std::mutex> lock(s.writeMutex);
        return s.engine->writeEngine(line);
    }

    json engineSetOption(const json& req) {
        auto* s = findEngine(req);
        if (!s) return errorReply(req, "unknown engine id");
        if (s->searching.load()) return errorReply(req, "cannot set option while searching: " + s->id);
        if (s->search.joinable()) s->search.join();
        if (!req.contains("name") || !req.contains("value")) return errorReply(req, "missing name/value");
        const auto name = req["name"].get<std::string>();
        const auto value = req["value"].is_string() ? req["value"].get<std::string>() : req["value"].dump();
        if (!send(*s, "setoption name " + name + " value " + value))
            return errorReply(req, "failed to write setoption");
        if (s->engine->isready().code != engine::process::Status::OK)
            return errorReply(req, "engine did not become ready after setoption");
        return okReply(req);
    }

    json engineNewGame(const json& req) {
        auto* s = findEngine(req);
        if (!s) return errorReply(req, "unknown engine id");
        if (s->searching.load()) return errorReply(req, "cannot start new game while searching: " + s->id);
        if (s->search.joinable()) s->search.join();
        if (!s->engine->ucinewgame()) return errorReply(req, "engine failed ucinewgame");
        if (s->engine->isready().code != engine::process::Status::OK)
            return errorReply(req, "engine did not become ready after ucinewgame");
        return okReply(req);
    }

    json engineGo(const json& req) {
        auto* s = findEngine(req);
        if (!s) return errorReply(req, "unknown engine id");
        if (s->searching.load()) return errorReply(req, "engine is already searching: " + s->id);
        // A completed timed search leaves a joinable thread behind; joining it
        // before assigning a new one prevents std::terminate() on move 2.
        if (s->search.joinable()) s->search.join();

        const bool ponder = req.value("ponder", false);
        const std::string ponder_move = req.value("ponder_move", std::string());

        std::string go = ponder ? "go ponder" : "go";
        if (req.contains("wtime") || req.contains("btime")) {
            if (req.contains("wtime")) go += " wtime " + req["wtime"].dump();
            if (req.contains("btime")) go += " btime " + req["btime"].dump();
            if (req.contains("winc")) go += " winc " + req["winc"].dump();
            if (req.contains("binc")) go += " binc " + req["binc"].dump();
            if (req.contains("movestogo")) go += " movestogo " + req["movestogo"].dump();
        } else if (req.contains("movetime")) {
            go += " movetime " + req["movetime"].dump();
        } else if (req.contains("depth")) {
            go += " depth " + req["depth"].dump();
        } else if (req.contains("nodes")) {
            go += " nodes " + req["nodes"].dump();
        } else if (req.value("infinite", false)) {
            if (!ponder) go += " infinite";
        } else {
            if (!ponder) go += " infinite";
        }
        if (req.contains("multipv")) {
            if (!send(*s, "setoption name MultiPV value " + req["multipv"].dump()))
                return errorReply(req, "failed to set MultiPV");
            if (s->engine->isready().code != engine::process::Status::OK)
                return errorReply(req, "engine did not become ready after MultiPV");
        }

        // Full move history: engines need it for repetition detection and
        // lc0's history planes. Never replace it with a bare current FEN.
        // Optional `ply` analyzes a prefix without mutating board_ / moves_.
        size_t move_count = moves_.size();
        bool custom_ply = false;
        if (req.contains("ply") && req["ply"].is_number_integer()) {
            const int64_t p = req["ply"].get<int64_t>();
            move_count = static_cast<size_t>(std::clamp<int64_t>(p, 0, static_cast<int64_t>(moves_.size())));
            custom_ply = (move_count != moves_.size());
        }

        std::string position = start_fen_ == std::string(chess::constants::STARTPOS)
                                   ? "position startpos"
                                   : "position fen " + start_fen_;
        if (move_count > 0 || (ponder && !ponder_move.empty())) {
            position += " moves";
            for (size_t i = 0; i < move_count; ++i) position += " " + moves_[i];
            if (ponder && !ponder_move.empty()) position += " " + ponder_move;
        }

        chess::Board searchBoard = board_;
        if (custom_ply) {
            chess::Board prefixBoard;
            if (prefixBoard.setFen(start_fen_)) {
                for (size_t i = 0; i < move_count; ++i) {
                    auto m = tryMove(prefixBoard, moves_[i]);
                    if (!m.has_value()) break;
                    prefixBoard.makeMove<true>(*m);
                }
                searchBoard = prefixBoard;
            }
        }
        if (ponder && !ponder_move.empty()) {
            auto pm = tryMove(searchBoard, ponder_move);
            if (!pm.has_value()) return errorReply(req, "illegal ponder_move: " + ponder_move);
            searchBoard.makeMove<true>(*pm);
        }
        const chess::Color stm = searchBoard.sideToMove();
        const std::string id = s->id;

        // Install reader + line callback BEFORE sending anything so an instant
        // reply (fast mates, nodes 1) cannot arrive before we are listening.
        s->engine->setupReadEngine();
        s->engine->setLineCallback([id, stm, searchBoard](const std::string& line) {
            if (line.rfind("info ", 0) != 0 || line.find("info string") != std::string::npos) return;
            const auto info = engine::UciEngine::parseInfo(line);
            if (!info.score.has_value()) return;
            const auto& sc = *info.score;
            const int64_t value = stm == chess::Color::BLACK ? -sc.value : sc.value;
            json ev{
                {"event", "engine_info"}, {"engine", id},
                {"depth", info.depth.value_or(0)},
                {"score", sc.isMate() ? json{{"mate", value}} : json{{"cp", value}}},
                {"pv", info.pv},
            };
            try {
                chess::Board b = searchBoard;
                json pv_san = json::array();
                for (const auto& mv : info.pv) {
                    const auto m = chess::uci::uciToMove(b, mv);
                    if (m == chess::Move::NO_MOVE) break;
                    pv_san.push_back(chess::uci::moveToSan(b, m));
                    b.makeMove<true>(m);
                }
                if (!pv_san.empty()) ev["pv_san"] = pv_san;
            } catch (...) {
            }
            if (info.seldepth) ev["seldepth"] = *info.seldepth;
            if (info.nodes) ev["nodes"] = *info.nodes;
            if (info.nps) ev["nps"] = *info.nps;
            if (info.eps) ev["eps"] = *info.eps;
            if (info.movesleft) ev["movesleft"] = *info.movesleft;
            if (info.wdl) {
                const auto& wdl = *info.wdl;
                // Normalize WDL to White POV to match score orientation.
                if (stm == chess::Color::BLACK)
                    ev["wdl"] = json::array({wdl[2], wdl[1], wdl[0]});
                else
                    ev["wdl"] = json::array({wdl[0], wdl[1], wdl[2]});
            }
            if (info.time) ev["time_ms"] = *info.time;
            if (info.multipv) ev["multipv"] = *info.multipv;
            if (info.hashfull) ev["hashfull"] = *info.hashfull;
            if (info.tbhits) ev["tbhits"] = *info.tbhits;
            if (info.lowerbound) ev["bound"] = "lower";
            if (info.upperbound) ev["bound"] = "upper";
            emit(ev);
        });

        if (!send(*s, position)) {
            s->engine->setLineCallback({});
            return errorReply(req, "failed to send position");
        }
        if (!send(*s, go)) {
            s->engine->setLineCallback({});
            return errorReply(req, "failed to send go");
        }

        s->pondering.store(ponder);
        s->searching.store(true);
        auto* raw = s;
        s->search = std::thread([raw, id, go] {
            auto& eng = *raw->engine;
            const auto status = eng.readEngine("bestmove", std::chrono::milliseconds(0));
            eng.setLineCallback({});
            std::string best;
            std::string ponder_out;
            {
                std::lock_guard<std::mutex> lock(raw->writeMutex);
                best = eng.bestmove(false).value_or("");
                const auto lines = eng.getStdoutLines();
                if (!lines.empty()) {
                    std::istringstream iss(lines.back()->line);
                    std::string tok;
                    while (iss >> tok) {
                        if (tok == "ponder") {
                            iss >> ponder_out;
                            break;
                        }
                    }
                }
            }
            const bool ended_as_ponder = raw->pondering.exchange(false);
            json ev{{"event", "bestmove"}, {"engine", id}, {"move", best}, {"ok", status.code == engine::process::Status::OK}};
            if (!ponder_out.empty() && ponder_out != "(none)") ev["ponder"] = ponder_out;
            if (ended_as_ponder) ev["was_ponder"] = true;
            if (go == "go infinite") ev["infinite"] = true;
            // Clear searching BEFORE emitting bestmove so an immediate follow-up
            // engine_go/engine_newgame from the GUI cannot race with this flag.
            raw->searching.store(false);
            emit(ev);
        });
        return okReply(req);
    }

    json enginePonderHit(const json& req) {
        auto* s = findEngine(req);
        if (!s) return errorReply(req, "unknown engine id");
        if (!s->searching.load() || !s->pondering.load())
            return errorReply(req, "engine is not pondering: " + s->id);
        s->pondering.store(false);
        if (!send(*s, "ponderhit")) return errorReply(req, "failed to send ponderhit");
        return okReply(req);
    }

    json engineStop(const json& req) {
        auto* s = findEngine(req);
        if (!s) return errorReply(req, "unknown engine id");
        stopEngine(*s);
        return okReply(req);
    }

    void stopEngine(EngineSession& s) {
        if (s.searching.load()) {
            send(s, "stop");
            if (s.search.joinable()) s.search.join();
        } else if (s.search.joinable()) {
            s.search.join();
        }
    }

    json engineUnload(const json& req) {
        auto* s = findEngine(req);
        if (!s) return errorReply(req, "unknown engine id");
        const std::string id = s->id;
        stopEngine(*s);
        engines_.erase(id);
        return okReply(req);
    }

    json engineCompliance(const json& req) {
        auto* s = findEngine(req);
        if (!s) return errorReply(req, "unknown engine id");
        if (s->searching.load()) return errorReply(req, "cannot run compliance while searching");
        if (s->search.joinable()) s->search.join();
        try { s->engine->refreshUci(); } catch (...) {}
        const auto nm = s->engine->idName();
        auto r = okReply(req);
        r["compliant"] = s->engine->isready().code == engine::process::Status::OK &&
                         nm.has_value() && !nm->empty();
        return r;
    }
};

}  // namespace

int runGuiServer() {
    // Keep stdout exclusively for NDJSON: route all fastchess logging to stderr.
    static std::ostream protoOut(std::cout.rdbuf());
    g_out = &protoOut;
    std::cout.rdbuf(std::cerr.rdbuf());

    if (!config::TournamentConfig)
        config::TournamentConfig = std::make_unique<config::Tournament>(config::Tournament{});
    if (!config::EngineConfigs)
        config::EngineConfigs = std::make_unique<std::vector<EngineConfiguration>>();
    Logger::setLevel(Logger::Level::ERR);

    GuiSession session;
    emit(json{{"event", "hello"}, {"protocol", "fastchess-gui/1"}, {"version", "alpha 1.8.3"}});

    std::string line;
    while (std::getline(std::cin, line)) {
        if (line.empty()) continue;
        json req;
        try {
            req = json::parse(line);
        } catch (const std::exception& e) {
            emit(json{{"event", "reply"}, {"id", nullptr}, {"ok", false}, {"error", std::string("bad json: ") + e.what()}});
            continue;
        }
        try {
            auto r = session.handle(req);
            emit(r);
        } catch (const std::exception& e) {
            emit(errorReply(req, std::string("exception: ") + e.what()));
        }
    }
    session.shutdown();
    return 0;
}

}  // namespace fastchess::gui
