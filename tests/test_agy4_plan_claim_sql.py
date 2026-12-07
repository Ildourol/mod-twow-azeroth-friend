#!/usr/bin/env python3
"""Static SQL contract and predicate tests for src/AzerothFriendPlanClaim.h."""

import pathlib
import re
import unittest

REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent
PLAN_CLAIM_H = REPO_ROOT / "src" / "AzerothFriendPlanClaim.h"
SCHEMA_SQL = REPO_ROOT / "data" / "sql" / "character" / "00000000_azeroth_friend_tables.sql"


def extract_function_body(source: str, signature_prefix: str) -> str:
    start = source.index(signature_prefix)
    brace_start = source.index("{", start)
    depth = 0
    for idx in range(brace_start, len(source)):
        ch = source[idx]
        if ch == "{":
            depth += 1
        elif ch == "}":
            depth -= 1
            if depth == 0:
                return source[brace_start : idx + 1]
    raise AssertionError(f"Unbalanced braces in {signature_prefix}")


def extract_table_columns_and_keys(schema_text: str, table_name: str) -> tuple[set[str], set[str]]:
    pattern = rf"CREATE TABLE IF NOT EXISTS `{table_name}`\s*\((.*?)\)\s*ENGINE="
    match = re.search(pattern, schema_text, re.DOTALL)
    assert match, f"Table {table_name} not found in schema"
    columns: set[str] = set()
    keys: set[str] = set()
    for raw_line in match.group(1).splitlines():
        line = raw_line.strip().rstrip(",")
        if not line or line.startswith("--"):
            continue
        if line.startswith("`"):
            col = line.split("`")[1]
            columns.add(col)
        else:
            key_match = re.search(r"(?:UNIQUE\s+)?KEY\s+`([^`]+)`", line)
            if key_match:
                keys.add(key_match.group(1))
    return columns, keys


class TestAzerothFriendPlanClaimSql(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.source = PLAN_CLAIM_H.read_text(encoding="utf-8")
        cls.schema = SCHEMA_SQL.read_text(encoding="utf-8")
        cls.cleanup_fn = extract_function_body(cls.source, "inline std::string BuildAzerothFriendPlanCleanupSql(")
        cls.claim_fn = extract_function_body(cls.source, "inline std::string BuildAzerothFriendPlanClaimSql(")

    def test_cleanup_avoids_null_safe_equals_and_non_sargable_step_math(self) -> None:
        self.assertNotIn("<=>", self.cleanup_fn)
        self.assertNotIn("prev.step_index + 1", self.cleanup_fn)
        self.assertIn("pending.step_index > 0", self.cleanup_fn)
        self.assertIn("prev.step_index = CAST(pending.step_index AS SIGNED) - 1", self.cleanup_fn)
        self.assertIn("member.plan_id = pending.plan_id", self.cleanup_fn)
        self.assertIn("member.control_revision = pending.control_revision", self.cleanup_fn)
        self.assertGreaterEqual(self.cleanup_fn.count("pending.plan_id IS NOT NULL"), 2)
        self.assertGreaterEqual(self.cleanup_fn.count("pending.control_revision IS NOT NULL"), 2)

    def test_claim_short_circuits_step_zero_predecessor_subquery(self) -> None:
        self.assertIn("p.step_index = 0", self.claim_fn)
        step_zero_pos = self.claim_fn.index("p.step_index = 0")
        subquery_pos = self.claim_fn.index("SELECT COUNT(DISTINCT predecessor.step_index)")
        self.assertLess(step_zero_pos, subquery_pos)
        self.assertIn("NOT EXISTS (", self.claim_fn)
        self.assertIn("LIMIT 1", self.claim_fn)
        self.assertIn("a.claim_token = '{1}'", self.claim_fn)

    def test_schema_columns_and_indexes_match_sql_predicates(self) -> None:
        action_cols, action_keys = extract_table_columns_and_keys(self.schema, "azeroth_friend_actions")
        bot_cols, bot_keys = extract_table_columns_and_keys(self.schema, "azeroth_friend_bots")

        for expected_key in ("idx_bot_pending", "idx_plan", "idx_actions_active", "idx_actions_claim_token"):
            self.assertIn(expected_key, action_keys)
        self.assertIn("idx_bridge_enabled", bot_keys)

        action_aliases = {"pending", "member", "prev", "a", "p", "running", "predecessor"}
        bot_aliases = {"control", "b"}

        for alias, col in re.findall(r"\b([a-z_]+)\.([a-z_]+)\b", self.source):
            if alias in action_aliases:
                self.assertIn(col, action_cols, f"Unknown azeroth_friend_actions column {alias}.{col}")
            elif alias in bot_aliases:
                self.assertIn(col, bot_cols, f"Unknown azeroth_friend_bots column {alias}.{col}")

    def test_format_placeholders_present(self) -> None:
        for placeholder in ("{0}", "{1}", "{2}", "{3}"):
            self.assertIn(placeholder, self.cleanup_fn)
        for placeholder in ("{0}", "{1}", "{2}", "{3}", "{4}", "{5}", "{6}"):
            self.assertIn(placeholder, self.claim_fn)


if __name__ == "__main__":
    unittest.main()
