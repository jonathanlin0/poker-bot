#include "../include/server_db_util.hpp"
#include "../include/config.hpp"
#include "../include/poker_game_util.hpp"
#include "../include/util.hpp"
#include "crow/json.h"
#include <cmath>
#include <filesystem>
#include <iostream>
#include <regex>
#include <stdexcept>
#include <string>
#include <utility>

using std::array;
using std::optional;
using std::runtime_error;
using std::string;
using std::vector;
using crow::json::type;

sqlite3* db = nullptr;

const std::pair<string, std::regex> LEADERBOARD_USERNAME_RULES[] = {
    {"marco", std::regex("marco[0-9]+")},
    {"jlin",  std::regex("jlin[0-9]+")},
    {"jason", std::regex("jason[0-9]+")},
};

void init_db() {
    const char* sql = R"(
        CREATE TABLE IF NOT EXISTS players (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            username TEXT UNIQUE NOT NULL,
            created_at TEXT DEFAULT (datetime('now'))
        );
        CREATE TABLE IF NOT EXISTS hands (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            player_id INTEGER NOT NULL,
            player_seat INTEGER NOT NULL,
            player_cards TEXT NOT NULL,
            bot_cards TEXT NOT NULL,
            deck TEXT NOT NULL,
            board TEXT NOT NULL DEFAULT '[]',
            history TEXT NOT NULL DEFAULT '[[]]',
            is_complete INTEGER NOT NULL DEFAULT 0,
            bot_version TEXT NOT NULL,
            created_at TEXT DEFAULT (datetime('now')),
            FOREIGN KEY (player_id) REFERENCES players(id)
        );
    )";
    char* err = nullptr;
    sqlite3_exec(db, sql, nullptr, nullptr, &err);
    if (err) {
        string msg = err;
        sqlite3_free(err);
        throw runtime_error("Failed to create tables: " + msg);
    }
}

int upsert_player(const string& username) {
    sqlite3_stmt* stmt;
    sqlite3_prepare_v2(db, "SELECT id FROM players WHERE username = ?", -1, &stmt, nullptr);
    sqlite3_bind_text(stmt, 1, username.c_str(), -1, SQLITE_TRANSIENT);

    int player_id = -1;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        player_id = sqlite3_column_int(stmt, 0);
    }
    sqlite3_finalize(stmt);

    if (player_id != -1) { return player_id; }

    sqlite3_prepare_v2(db, "INSERT INTO players (username) VALUES (?)", -1, &stmt, nullptr);
    sqlite3_bind_text(stmt, 1, username.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    return static_cast<int>(sqlite3_last_insert_rowid(db));
}

int find_player_id(const string& username) {
    sqlite3_stmt* stmt;
    sqlite3_prepare_v2(db, "SELECT id FROM players WHERE username = ?", -1, &stmt, nullptr);
    sqlite3_bind_text(stmt, 1, username.c_str(), -1, SQLITE_TRANSIENT);
    int player_id = -1;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        player_id = sqlite3_column_int(stmt, 0);
    }
    sqlite3_finalize(stmt);
    return player_id;
}

int get_hand_count(int player_id) {
    sqlite3_stmt* stmt;
    sqlite3_prepare_v2(db, "SELECT COUNT(*) FROM hands WHERE player_id = ?", -1, &stmt, nullptr);
    sqlite3_bind_int(stmt, 1, player_id);
    int count = 0;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        count = sqlite3_column_int(stmt, 0);
    }
    sqlite3_finalize(stmt);
    return count;
}

static array<Card, 2> to_card_pair(const string& json) {
    auto v = deserialize_cards(json);
    return {v[0], v[1]};
}

static HandData load_hand_from_row(sqlite3_stmt* stmt, int player_id) {
    return HandData{
        sqlite3_column_int(stmt, 0),
        player_id,
        sqlite3_column_int(stmt, 1),
        to_card_pair(reinterpret_cast<const char*>(sqlite3_column_text(stmt, 2))),
        to_card_pair(reinterpret_cast<const char*>(sqlite3_column_text(stmt, 3))),
        deserialize_cards(reinterpret_cast<const char*>(sqlite3_column_text(stmt, 4))),
        deserialize_cards(reinterpret_cast<const char*>(sqlite3_column_text(stmt, 5))),
        deserialize_history(reinterpret_cast<const char*>(sqlite3_column_text(stmt, 6))),
        sqlite3_column_int(stmt, 7) != 0,
        reinterpret_cast<const char*>(sqlite3_column_text(stmt, 8))
    };
}

optional<HandData> get_active_hand(int player_id) {
    sqlite3_stmt* stmt;
    sqlite3_prepare_v2(db,
        "SELECT id, player_seat, player_cards, bot_cards, deck, board, history, is_complete, bot_version "
        "FROM hands WHERE player_id = ? AND is_complete = 0 LIMIT 1",
        -1, &stmt, nullptr);
    sqlite3_bind_int(stmt, 1, player_id);

    optional<HandData> result;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        result = load_hand_from_row(stmt, player_id);
    }
    sqlite3_finalize(stmt);
    return result;
}

HandData create_hand(int player_id) {
    int hand_count = get_hand_count(player_id);
    int player_seat = hand_count % 2;

    vector<Card> deck = get_new_deck(true);
    Card p0 = deck.back(); deck.pop_back();
    Card p1 = deck.back(); deck.pop_back();
    Card b0 = deck.back(); deck.pop_back();
    Card b1 = deck.back(); deck.pop_back();

    array<Card, 2> player_cards = {p0, p1};
    array<Card, 2> bot_cards = {b0, b1};

    string pc_json = serialize_cards(player_cards);
    string bc_json = serialize_cards(bot_cards);
    string deck_json = serialize_cards(deck);

    sqlite3_stmt* stmt;
    sqlite3_prepare_v2(db,
        "INSERT INTO hands (player_id, player_seat, player_cards, bot_cards, deck, board, history, is_complete, bot_version) "
        "VALUES (?, ?, ?, ?, ?, '[]', '[[]]', 0, ?)",
        -1, &stmt, nullptr);
    sqlite3_bind_int(stmt, 1, player_id);
    sqlite3_bind_int(stmt, 2, player_seat);
    sqlite3_bind_text(stmt, 3, pc_json.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 4, bc_json.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 5, deck_json.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 6, BOT_VERSION.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_step(stmt);
    sqlite3_finalize(stmt);

    return HandData{
        static_cast<int>(sqlite3_last_insert_rowid(db)), // safe due to mutex locking in server.cpp
        player_id, player_seat, player_cards, bot_cards,
        deck, {}, {{}}, false, BOT_VERSION
    };
}

void update_hand_db(const HandData& hand) {
    string history_json = serialize_history(hand.history);
    string board_json = serialize_cards(hand.board);
    string deck_json = serialize_cards(hand.deck);

    sqlite3_stmt* stmt;
    sqlite3_prepare_v2(db,
        "UPDATE hands SET history = ?, board = ?, deck = ?, is_complete = ? WHERE id = ?",
        -1, &stmt, nullptr);
    sqlite3_bind_text(stmt, 1, history_json.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, board_json.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 3, deck_json.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(stmt, 4, hand.is_complete ? 1 : 0);
    sqlite3_bind_int(stmt, 5, hand.hand_id);
    sqlite3_step(stmt);
    sqlite3_finalize(stmt);
}

vector<HandData> get_past_hands(int player_id, int limit) {
    vector<HandData> hands;
    sqlite3_stmt* stmt;
    sqlite3_prepare_v2(db,
        "SELECT id, player_seat, player_cards, bot_cards, deck, board, history, is_complete, bot_version "
        "FROM hands WHERE player_id = ? AND is_complete = 1 "
        "ORDER BY created_at DESC LIMIT ?",
        -1, &stmt, nullptr);
    sqlite3_bind_int(stmt, 1, player_id);
    sqlite3_bind_int(stmt, 2, limit);

    while (sqlite3_step(stmt) == SQLITE_ROW) {
        hands.push_back(load_hand_from_row(stmt, player_id));
    }
    sqlite3_finalize(stmt);
    return hands;
}

float get_total_profit(int player_id) {
    float total = 0.0f;
    sqlite3_stmt* stmt;
    sqlite3_prepare_v2(db,
        "SELECT player_seat, player_cards, bot_cards, deck, board, history "
        "FROM hands WHERE player_id = ? AND is_complete = 1",
        -1, &stmt, nullptr);
    sqlite3_bind_int(stmt, 1, player_id);

    while (sqlite3_step(stmt) == SQLITE_ROW) {
        int seat = sqlite3_column_int(stmt, 0);
        auto pc = to_card_pair(reinterpret_cast<const char*>(sqlite3_column_text(stmt, 1)));
        auto bc = to_card_pair(reinterpret_cast<const char*>(sqlite3_column_text(stmt, 2)));
        auto board = deserialize_cards(
            reinterpret_cast<const char*>(sqlite3_column_text(stmt, 4)));
        auto history = deserialize_history(
            reinterpret_cast<const char*>(sqlite3_column_text(stmt, 5)));

        auto cards = (seat == 0)
            ? array<array<Card, 2>, 2>{{{pc[0], pc[1]}, {bc[0], bc[1]}}}
            : array<array<Card, 2>, 2>{{{bc[0], bc[1]}, {pc[0], pc[1]}}};
        PokerKit game = build_game(cards, history, board);
        auto stacks = game.get_stacks();
        total += (static_cast<int16_t>(stacks[seat]) - static_cast<int16_t>(STARTING_STACK)) / 2.0f;
    }
    sqlite3_finalize(stmt);
    return total;
}

static string leaderboard_username(const string& username) {
    for (const auto& [display_name, pattern] : LEADERBOARD_USERNAME_RULES) {
        if (std::regex_match(username, pattern)) { return display_name; }
    }
    return username;
}

static void check_if_legacy_json_is_well_formed(const crow::json::rvalue& hands, const string& path) {
    if (!hands || hands.t() != type::List) {
        throw runtime_error("Expected a JSON array of legacy hands in " + path);
    }

    for (size_t i = 0; i < hands.size(); ++i) {
        const auto& hand = hands[i];
        const string hand_path = path + "[" + std::to_string(i) + "]";
        if (hand.t() != type::Object) {
            throw runtime_error(hand_path + " must be a JSON object");
        }
        if (!hand.has("username")) {
            throw runtime_error(hand_path + " is missing username");
        }
        if (hand["username"].t() != type::String) {
            throw runtime_error(hand_path + ".username must be a string");
        }
        const string username = hand["username"].s();
        if (username.empty()) {
            throw runtime_error(hand_path + ".username must be nonempty");
        }

        if (!hand.has("user_profit")) {
            throw runtime_error(hand_path + " is missing user_profit");
        }
        if (hand["user_profit"].t() != type::Number) {
            throw runtime_error(hand_path + ".user_profit must be a number in BB");
        }
        if (!std::isfinite(hand["user_profit"].d())) {
            throw runtime_error(hand_path + ".user_profit must be finite");
        }
    }
}

static TotalsIncludingLegacyHandsByUsername load_legacy_leaderboard_totals(const string& path) {
    if (!std::filesystem::exists(path)) {
        std::cout << "Legacy leaderboard export missing at " << std::filesystem::absolute(path) << std::endl;
        return {};
    }
    const auto hands = crow::json::load(read_file(path));
    check_if_legacy_json_is_well_formed(hands, path);

    TotalsIncludingLegacyHandsByUsername totals;
    for (const auto& hand : hands) {
        const string username = hand["username"].s();
        const double profit = hand["user_profit"].d();
        auto& total = totals[username];
        ++total.hands;
        total.profit += profit;
    }
    return totals;
}

vector<PlayerStats> get_leaderboard_stats(const string& legacy_hands_path) {
    TotalsIncludingLegacyHandsByUsername account_totals;
    sqlite3_stmt* stmt;
    sqlite3_prepare_v2(db, "SELECT id, username FROM players", -1, &stmt, nullptr);

    while (sqlite3_step(stmt) == SQLITE_ROW) {
        int player_id = sqlite3_column_int(stmt, 0);
        string username = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 1));
        account_totals[username] = {get_hand_count(player_id), get_total_profit(player_id)};
    }
    sqlite3_finalize(stmt);

    static const auto legacy_totals = load_legacy_leaderboard_totals(legacy_hands_path);
    for (const auto& [username, legacy] : legacy_totals) {
        auto& account = account_totals[username];
        account.hands += legacy.hands;
        account.profit += legacy.profit;
    }

    TotalsIncludingLegacyHandsByUsername totals;
    for (const auto& [username, account] : account_totals) {
        auto& display = totals[leaderboard_username(username)];
        display.hands += account.hands;
        display.profit += account.profit;
    }

    vector<PlayerStats> stats;
    stats.reserve(totals.size());
    for (const auto& [username, total] : totals) {
        stats.push_back({username, total.hands, total.profit});
    }
    return stats;
}
