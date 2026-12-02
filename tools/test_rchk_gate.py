#!/usr/bin/env python3

import unittest

from rchk_gate import findings


SUMMARY = "Analyzed 123 functions, traversed 456 states."
R_ERRORS = """ERROR: too many states (abstraction error?) in function strptime_internal
ERROR: too many states (abstraction error?) in function bcEval_loop
ERROR: too many states (abstraction error?) in function RunGenCollect"""


class RchkGateTests(unittest.TestCase):
    def test_clean_log_with_exact_r_internal_noise(self):
        log = f"==== rchk bcheck =========================================\n{R_ERRORS}\n{SUMMARY}"
        self.assertEqual(findings(log), [])

    def test_package_function_block_fails(self):
        log = f"==== rchk bcheck ===\nFunction mizu_read\n  unprotected variable x while calling allocating function f\n{SUMMARY}"
        self.assertIn("package finding block: Function mizu_read", findings(log))

    def test_up_or_pb_marker_fails_without_a_function_header(self):
        log = f"==== rchk bcheck ===\n  [UP] unprotected variable x\n{SUMMARY}"
        self.assertTrue(any("[UP]" in problem for problem in findings(log)))

    def test_unknown_too_many_states_fails(self):
        log = f"==== rchk bcheck ===\nERROR: too many states (abstraction error?) in function mizu_big\n{SUMMARY}"
        self.assertTrue(any("mizu_big" in problem for problem in findings(log)))

    def test_missing_summary_fails(self):
        self.assertIn("no 'Analyzed N functions, traversed N states.' summary", findings(""))

    def test_zero_analyzed_functions_fails(self):
        self.assertTrue(findings("Analyzed 0 functions, traversed 0 states."))


if __name__ == "__main__":
    unittest.main()
