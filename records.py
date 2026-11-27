"""Storage and transfer of Build Rush round records."""

import json
import os
import re
import sqlite3
from contextlib import closing
from pathlib import Path


APP_DATA = Path(os.environ.get("LOCALAPPDATA") or Path.home() / ".local" / "share") / "BuildRush"
RULES = json.loads(Path(__file__).with_name("game_rules.json").read_text(encoding="utf-8"))
STUDENT_NUMBER = re.compile(r"[A-Z0-9]+(?:-[A-Z0-9]+)*", re.ASCII)
PRIZES = ("Class A", "Class B", "Class C")
PRIVACY_NOTICE_VERSION = 1


def student_number(value):
    value = value.strip()
    if len(value) > 24 or not re.fullmatch(r"[A-Za-z0-9]+(?:-[A-Za-z0-9]+)*", value, re.ASCII):
        raise ValueError("Enter a valid Student Number.")
    return value.upper()


def evaluate(mode, counts, target):
    if mode == "classic":
        raw_score = sum(count * points for count, points in zip(counts, RULES["points"], strict=True))
        score = min(raw_score, RULES["scoreCap"])
        prize = next((label for minimum, label in zip(RULES["thresholds"], PRIZES, strict=True) if score >= minimum), None)
        return score, prize, "won" if prize else "no_prize"
    if mode == "challenge":
        return (None, "Challenge prize", "won") if counts == target else (None, None, "no_match")
    return None, None, "completed"


def is_tally(value):
    return isinstance(value, list) and len(value) == 3 and all(type(count) is int and 0 <= count <= 99 for count in value)


def decode_record(row):
    if not isinstance(row, dict):
        raise ValueError("Expected a round record.")
    if not isinstance(row.get("id"), str) or not re.fullmatch(r"[a-f0-9]{32}", row["id"]):
        raise ValueError("Invalid round ID.")
    number = row.get("student_number")
    if not isinstance(number, str) or len(number) > 24 or not STUDENT_NUMBER.fullmatch(number):
        raise ValueError("Invalid Student Number in record.")
    mode = row.get("mode")
    if mode not in ("practice", "classic", "challenge"):
        raise ValueError("Invalid game mode in record.")
    if type(row.get("saved_at")) is not int or not 0 < row["saved_at"] <= 0xFFFFFFFF:
        raise ValueError("Invalid timestamp in record.")
    if mode == "practice" and row.get("counts") is not None or mode != "practice" and not is_tally(row.get("counts")):
        raise ValueError("Invalid block count in record.")
    if mode == "challenge" and not is_tally(row.get("target")) or mode != "challenge" and row.get("target") is not None:
        raise ValueError("Invalid Challenge target in record.")
    score = row.get("score")
    if mode == "classic" and (type(score) is not int or score < 0) or mode != "classic" and score is not None:
        raise ValueError("Invalid score in record.")
    outcomes = {"practice": ("completed",), "classic": ("won", "no_prize"), "challenge": ("won", "no_match")}
    outcome, prize = row.get("outcome"), row.get("prize")
    allowed_prizes = PRIZES if mode == "classic" else ("Challenge prize",)
    if outcome not in outcomes[mode] or (prize not in allowed_prizes if outcome == "won" else prize is not None):
        raise ValueError("Invalid outcome in record.")
    return {key: row.get(key) for key in ("id", "student_number", "mode", "saved_at", "counts", "target", "score", "prize", "outcome")}


class Records:
    def __init__(self, path):
        self.path = Path(path)
        self.path.parent.mkdir(parents=True, exist_ok=True)
        with closing(self.connect()) as db, db:
            db.executescript("""
                CREATE TABLE IF NOT EXISTS rounds (
                    id TEXT PRIMARY KEY, student_number TEXT NOT NULL, mode TEXT NOT NULL,
                    saved_at INTEGER NOT NULL, counts TEXT, target TEXT, score INTEGER,
                    prize TEXT, outcome TEXT NOT NULL
                );
                CREATE INDEX IF NOT EXISTS rounds_by_student ON rounds (student_number, saved_at);
                CREATE TABLE IF NOT EXISTS registrations (
                    id TEXT PRIMARY KEY, name TEXT NOT NULL, student TEXT NOT NULL, registeredAt INTEGER NOT NULL,
                    consentAt INTEGER NOT NULL DEFAULT 0, consentVersion INTEGER NOT NULL DEFAULT 0
                );
                CREATE TABLE IF NOT EXISTS admin_account (
                    id INTEGER PRIMARY KEY CHECK(id = 1), username TEXT NOT NULL, salt BLOB NOT NULL, hash BLOB NOT NULL
                );
                CREATE TABLE IF NOT EXISTS practice_usage (ticket TEXT PRIMARY KEY);
            """)
            columns = {column["name"] for column in db.execute("PRAGMA table_info(registrations)")}
            for field in ("consentAt", "consentVersion"):
                if field not in columns:
                    db.execute(f"ALTER TABLE registrations ADD COLUMN {field} INTEGER NOT NULL DEFAULT 0")

    def connect(self):
        db = sqlite3.connect(self.path)
        db.row_factory = sqlite3.Row
        db.execute("PRAGMA secure_delete = ON")
        return db

    @staticmethod
    def insert(db, row):
        data = dict(row)
        for key in ("counts", "target"):
            if data[key] is not None:
                data[key] = json.dumps(data[key])
        return db.execute("""
            INSERT INTO rounds (id, student_number, mode, saved_at, counts, target, score, prize, outcome)
            VALUES (:id, :student_number, :mode, :saved_at, :counts, :target, :score, :prize, :outcome)
            ON CONFLICT(id) DO NOTHING
        """, data).rowcount

    def save(self, row):
        with closing(self.connect()) as db, db:
            self.insert(db, row)
            return self.result(db, row["id"])

    def lookup(self, round_id):
        with closing(self.connect()) as db:
            return self.result(db, round_id)

    def add_registration(self, player):
        with closing(self.connect()) as db, db:
            db.execute("""
                INSERT INTO registrations (id, name, student, registeredAt, consentAt, consentVersion)
                VALUES (:id, :name, :student, :registeredAt, :consentAt, :consentVersion)
                ON CONFLICT(id) DO NOTHING
            """, player)
            return dict(db.execute("SELECT * FROM registrations WHERE id = ?", (player["id"],)).fetchone())

    def renew_registration_consent(self, ticket, consent_at):
        with closing(self.connect()) as db, db:
            db.execute("""
                UPDATE registrations SET consentAt = ?, consentVersion = ?
                WHERE id = ? AND (consentAt = 0 OR consentVersion != ?)
            """, (consent_at, PRIVACY_NOTICE_VERSION, ticket, PRIVACY_NOTICE_VERSION))
            return db.execute("SELECT 1 FROM registrations WHERE id = ?", (ticket,)).fetchone() is not None

    def delete_player_data(self, ticket=None):
        with closing(self.connect()) as db, db:
            db.execute("DELETE FROM rounds" if ticket is None else "DELETE FROM rounds WHERE id = ?", () if ticket is None else (ticket,))
            db.execute("DELETE FROM practice_usage" if ticket is None else "DELETE FROM practice_usage WHERE ticket = ?", () if ticket is None else (ticket,))
            db.execute("DELETE FROM registrations" if ticket is None else "DELETE FROM registrations WHERE id = ?", () if ticket is None else (ticket,))

    def registration(self, ticket):
        with closing(self.connect()) as db:
            row = db.execute("SELECT rowid AS queueOrder, * FROM registrations WHERE id = ?", (ticket,)).fetchone()
            return dict(row) if row else None

    def registrations(self):
        with closing(self.connect()) as db:
            return [{"player": dict(row), "result": self.result(db, row["id"])} for row in db.execute("SELECT rowid AS queueOrder, * FROM registrations ORDER BY rowid")]

    def admin_account(self):
        with closing(self.connect()) as db:
            return db.execute("SELECT username, salt, hash FROM admin_account WHERE id = 1").fetchone()

    def practice_used(self, ticket):
        with closing(self.connect()) as db:
            return db.execute("SELECT 1 FROM practice_usage WHERE ticket = ?", (ticket,)).fetchone() is not None

    def mark_practice_used(self, ticket):
        with closing(self.connect()) as db, db:
            return db.execute("INSERT INTO practice_usage VALUES (?) ON CONFLICT(ticket) DO NOTHING", (ticket,)).rowcount == 1

    def create_admin_account(self, username, salt, password_hash):
        with closing(self.connect()) as db, db:
            return db.execute("INSERT INTO admin_account VALUES (1, ?, ?, ?) ON CONFLICT(id) DO NOTHING",
                (username, salt, password_hash)).rowcount == 1

    @staticmethod
    def result(db, round_id):
        row = db.execute("SELECT mode, score, prize, outcome, counts FROM rounds WHERE id = ?", (round_id,)).fetchone()
        if row is None:
            return None
        data = dict(row)
        if data["counts"] is not None:
            data["counts"] = json.loads(data["counts"])
        return data

    def load_export(self, filename):
        count = 0
        with Path(filename).open(encoding="utf-8-sig") as source, closing(self.connect()) as db, db:
            for line_number, line in enumerate(source, start=1):
                if not line.strip():
                    continue
                try:
                    row = decode_record(json.loads(line))
                except ValueError as exc:
                    raise ValueError(f"Line {line_number}: {exc}") from exc
                count += self.insert(db, row)
        return count

    def export(self, filename, number=None):
        where, params = ("WHERE student_number = ?", (number,)) if number is not None else ("", ())
        with closing(self.connect()) as db, Path(filename).open("x", encoding="utf-8") as output:
            for row in db.execute(f"SELECT * FROM rounds {where} ORDER BY saved_at, id", params):
                data = dict(row)
                for key in ("counts", "target"):
                    if data[key] is not None:
                        data[key] = json.loads(data[key])
                output.write(json.dumps(data, separators=(",", ":")) + "\n")
