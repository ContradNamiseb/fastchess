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
        if (cmd == "engine_setoption") return engineSetOption(req);
        if (cmd == "engine_go") return engineGo(req);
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
        std::mutex writeMutex;
    };

    chess::Board board_;
    std::string start_fen_ = chess::constants::STARTPOS;
    std::vector<std::string> moves_;
    std::map<std::string, std::unique_ptr<EngineSession>> engines_;

    json stateJson() const {
        chess::Movelist legal;
        chess::movegen::legalmoves(legal, board_);
        json uci_moves = json::array();
        json san_moves = json::array();
        for (const auto& m : legal) {
            uci_moves.push_back(chess::uci::moveToUci(m));
            try {
                san_moves.push_back(chess::uci::moveToSan(board_, m));
            } catch (...) {
                san_moves.push_back(chess::uci::moveToUci(m));
            }
        }
        auto over = board_.isGameOver();
        return json{
            {"fen", board_.getFen()},
            {"side", sideName(board_.sideToMove())},
            {"in_check", board_.inCheck()},
            {"game_over", over.second != chess::GameResult::NONE},
            {"result", over.second == chess::GameResult::NONE
                           ? "ongoing"
                           : (over.second == chess::GameResult::DRAW
                                  ? "1/2-1/2"
                                  : (board_.sideToMove() == chess::Color::WHITE ? "0-1" : "1-0"))},
            {"termination", reasonName(over.first)},
            {"legal_moves", uci_moves},
            {"san_moves", san_moves},
        };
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
        start_fen_ = fen;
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
        if (!vis.ok || vis.uci_moves.empty()) return errorReply(req, "no playable game found in pgn");
        std::string fen = vis.start_fen;
        chess::Board next;
        if (!next.setFen(fen)) return errorReply(req, "invalid FEN in pgn");
        for (const auto& m : vis.uci_moves) next.makeMove<true>(chess::uci::uciToMove(next, m));
        board_ = next;
        start_fen_ = fen;
        moves_ = vis.uci_moves;
        return stateReply(req);
    }

    json exportPgn(const json& req) const {
        chess::Board b;
        b.setFen(start_fen_);
        std::ostringstream pgn;
        pgn << "[Event \"FastChess GUI\"]\n[Site \"?\"]\n[Date \"????.??.??\"]\n[Round \"?\"]\n"
            << "[White \"?\"]\n[Black \"?\"]\n[Result \"*\"]\n";
        if (start_fen_ != std::string(chess::constants::STARTPOS)) {
            pgn << "[SetUp \"1\"]\n[FEN \"" << start_fen_ << "\"]\n";
        }
        pgn << "\n";
        bool white_to_move = b.sideToMove() == chess::Color::WHITE;
        int number = 1;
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
        pgn << "*\n";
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
            for (auto it = req["options"].begin(); it != req["options"].end(); ++it)
                cfg.options.emplace_back(it.key(), it.value().dump());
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

        json options = json::array();
        for (const auto& opt : session->engine->uciOptions().getOptions()) {
            options.push_back(json{
                {"name", opt->getName()},
                {"type", optionTypeName(opt->getType())},
                {"value", opt->getValue()},
            });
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
        if (!req.contains("name") || !req.contains("value")) return errorReply(req, "missing name/value");
        const auto name = req["name"].get<std::string>();
        const auto value = req["value"].is_string() ? req["value"].get<std::string>() : req["value"].dump();
        if (!send(*s, "setoption name " + name + " value " + value))
            return errorReply(req, "failed to write setoption");
        return okReply(req);
    }

    json engineGo(const json& req) {
        auto* s = findEngine(req);
        if (!s) return errorReply(req, "unknown engine id");
        if (s->searching.load()) return errorReply(req, "engine is already searching: " + s->id);

        std::string go = "go";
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
            go += " infinite";
        } else {
            go += " infinite";
        }
        if (req.contains("multipv")) {
            if (!send(*s, "setoption name MultiPV value " + req["multipv"].dump()))
                return errorReply(req, "failed to set MultiPV");
        }

        const std::string fen = board_.getFen();
        const chess::Color stm = board_.sideToMove();
        if (!send(*s, "position fen " + fen)) return errorReply(req, "failed to send position");
        if (!send(*s, go)) return errorReply(req, "failed to send go");

        s->searching.store(true);
        const std::string id = s->id;
        auto* raw = s;
        s->search = std::thread([this, raw, id, stm, go] {
            auto& eng = *raw->engine;
            eng.setupReadEngine();
            eng.setLineCallback([id, stm](const std::string& line) {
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
                if (info.seldepth) ev["seldepth"] = *info.seldepth;
                if (info.nodes) ev["nodes"] = *info.nodes;
                if (info.nps) ev["nps"] = *info.nps;
                if (info.time) ev["time_ms"] = *info.time;
                if (info.multipv) ev["multipv"] = *info.multipv;
                if (info.hashfull) ev["hashfull"] = *info.hashfull;
                if (info.tbhits) ev["tbhits"] = *info.tbhits;
                if (info.lowerbound) ev["bound"] = "lower";
                if (info.upperbound) ev["bound"] = "upper";
                emit(ev);
            });
            const auto status = eng.readEngine("bestmove", std::chrono::milliseconds(0));
            eng.setLineCallback({});
            std::string best;
            {
                std::lock_guard<std::mutex> lock(raw->writeMutex);
                best = eng.bestmove(false).value_or("");
            }
            json ev{{"event", "bestmove"}, {"engine", id}, {"move", best}, {"ok", status.code == engine::process::Status::OK}};
            if (go == "go infinite") ev["infinite"] = true;
            emit(ev);
            raw->searching.store(false);
        });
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
        try { s->engine->refreshUci(); } catch (...) {}
        auto r = okReply(req);
        r["compliant"] = s->engine->isready().code == engine::process::Status::OK && !s->engine->idName()->empty();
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
