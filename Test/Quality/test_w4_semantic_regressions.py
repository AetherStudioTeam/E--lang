"""Regression tests for W4 semantic analyzer/support cleanup."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
HARNESS_SOURCES = (
    "Re.KrtC/src/Compiler/Frontend/Semantic/SymbolTable.c",
    "Re.KrtC/src/Core/Memory/Allocator.c",
)


class SemanticCleanupRegressions(unittest.TestCase):
    def run_harness(self, source):
        compiler = os.environ.get("CC", "cc")
        with tempfile.TemporaryDirectory(prefix="kairote-w4-sem-") as directory:
            work = Path(directory)
            harness = work / "Harness.c"
            binary = work / "Harness"
            harness.write_text(source)
            includes = [ROOT / "Re.KrtC/src", ROOT / "Re.KrtC/src/Core", ROOT / "Re.KrtC/Shared"]
            command = [compiler, "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
                       *["-I" + str(path) for path in includes], str(harness),
                       *[str(ROOT / path) for path in HARNESS_SOURCES], "-lpthread", "-lm", "-o", str(binary)]
            try:
                build = subprocess.run(command, capture_output=True, text=True, timeout=120)
            except OSError as exc:
                self.skipTest(f"C compiler unavailable: {exc}")
            self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
            executed = subprocess.run([str(binary)], capture_output=True, text=True, timeout=30)
            self.assertEqual(executed.returncode, 0, executed.stdout + executed.stderr)

    def test_nested_scope_enter_and_exit(self):
        self.run_harness(r'''
#include "Compiler/Frontend/Semantic/SymbolTable.h"
#include <assert.h>

int main(void) {
    SymbolTable* table = symbol_table_create();
    assert(table);
    SymbolEntry* cls = symbol_table_declare(table, "Box", SYMBOL_CLASS, 1);
    assert(cls);
    SymbolScope* original = table->current_scope;
    assert(original != NULL);
    assert(symbol_table_enter_nested_scope(NULL, cls) == NULL);
    assert(symbol_table_enter_nested_scope(table, NULL) == NULL);
    SymbolScope* previous = symbol_table_enter_nested_scope(table, cls);
    assert(previous == original);
    assert(cls->nested_table != NULL);
    assert(table->current_scope == cls->nested_table->current_scope);
    SymbolEntry* member = symbol_table_declare(table, "Field", SYMBOL_FIELD, 2);
    assert(member != NULL);
    assert(symbol_table_lookup_current_scope(table, "Field") == member);
    assert(symbol_table_lookup(cls->nested_table, "Field") == member);
    symbol_table_exit_nested_scope(table, previous);
    assert(table->current_scope == original);
    SymbolScope* second = symbol_table_enter_nested_scope(table, cls);
    assert(second == original);
    assert(table->current_scope == cls->nested_table->current_scope);
    symbol_table_exit_nested_scope(table, second);
    symbol_table_exit_nested_scope(table, NULL);
    assert(table->current_scope == original);
    symbol_table_destroy(table);
    return 0;
}
''')


if __name__ == "__main__":
    unittest.main()
