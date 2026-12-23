"""Regression tests for Re.KrtC tokenizer and statement parser fixes."""
import os
from pathlib import Path
import resource
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
COMPILER = Path(os.environ.get("KRTC", ROOT / "Re.KrtC/build/KrtC")).resolve()
LEXER_SOURCES = (
    "Re.KrtC/src/Compiler/Frontend/Lexer/Tokenizer.c",
    "Re.KrtC/src/Accelerator.c",
    "Re.KrtC/src/Core/Memory/Arena.c",
    "Re.KrtC/src/Core/Memory/Allocator.c",
)

LEXER_HARNESS = r'''
#include "Compiler/Frontend/Lexer/Tokenizer.h"
#include <stdio.h>
#include <string.h>

static int failures;

#define CHECK(cond, ...)                                                                                               \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            fprintf(stderr, __VA_ARGS__);                                                                              \
            fprintf(stderr, "\n");                                                                                     \
            failures++;                                                                                                \
        }                                                                                                              \
    } while (0)

static void check_escapes(void) {
    Lexer* lexer = lexer_create("'\\x41'");
    Token token = lexer_next_token(lexer);
    CHECK(token.type == TOKEN_CHAR_LITERAL && token.value && token.value[0] == 'A', "hex char type=%d val=%d",
          (int)token.type, token.value ? token.value[0] : -1);
    CHECK(lexer->error_count == 0, "hex char errors=%d", lexer->error_count);
    CHECK(lexer->position == 6, "hex char position=%d", lexer->position);
    token = lexer_next_token(lexer);
    CHECK(token.type == TOKEN_EOF && lexer->error_count == 0, "hex char eof type=%d errors=%d", (int)token.type,
          lexer->error_count);
    lexer_destroy(lexer);

    lexer = lexer_create("'\\n' '\\'' '\\q'");
    token = lexer_next_token(lexer);
    CHECK(token.type == TOKEN_CHAR_LITERAL && token.value[0] == '\n', "newline char");
    token = lexer_next_token(lexer);
    CHECK(token.type == TOKEN_CHAR_LITERAL && token.value[0] == '\'', "quote char");
    token = lexer_next_token(lexer);
    CHECK(token.type == TOKEN_CHAR_LITERAL && token.value[0] == 'q', "unknown escape char");
    CHECK(lexer->error_count == 0, "escape errors=%d", lexer->error_count);
    lexer_destroy(lexer);

    lexer = lexer_create("'\\");
    token = lexer_next_token(lexer);
    CHECK(token.type == TOKEN_EOF && lexer->error_count == 1, "eof backslash type=%d errors=%d position=%d",
          (int)token.type, lexer->error_count, lexer->position);
    lexer_destroy(lexer);

    lexer = lexer_create("'\\x41");
    token = lexer_next_token(lexer);
    CHECK(token.type == TOKEN_EOF && lexer->error_count == 1, "eof hex type=%d errors=%d position=%d",
          (int)token.type, lexer->error_count, lexer->position);
    lexer_destroy(lexer);

    lexer = lexer_create("'a");
    token = lexer_next_token(lexer);
    CHECK(token.type == TOKEN_EOF && lexer->error_count == 1, "eof plain type=%d errors=%d position=%d",
          (int)token.type, lexer->error_count, lexer->position);
    lexer_destroy(lexer);
}

static void check_print_keyword(void) {
    Lexer* lexer = lexer_create("printer print_v print (");
    Token token = lexer_next_token(lexer);
    CHECK(token.type == TOKEN_IDENTIFIER && strcmp(token.value, "printer") == 0, "printer type=%d", (int)token.type);
    token = lexer_next_token(lexer);
    CHECK(token.type == TOKEN_IDENTIFIER && strcmp(token.value, "print_v") == 0, "print_v type=%d", (int)token.type);
    token = lexer_next_token(lexer);
    CHECK(token.type == TOKEN_PRINT && strcmp(token.value, "print") == 0, "print type=%d value=%s", (int)token.type,
          token.value ? token.value : "(null)");
    token = lexer_next_token(lexer);
    CHECK(token.type == TOKEN_LEFT_PAREN, "print lparen type=%d", (int)token.type);
    CHECK(lexer->error_count == 0, "print errors=%d", lexer->error_count);
    lexer_destroy(lexer);
}

static void check_unicode_string(const char* escape, int width, const unsigned char* expected) {
    char source[512];
    for (int n = 20; n <= 36; n++) {
        memset(source, 0, sizeof(source));
        source[0] = '"';
        for (int i = 0; i < n; i++) {
            source[1 + i] = 'a';
        }
        snprintf(source + 1 + n, sizeof(source) - (size_t)(1 + n), "%s\" xyz", escape);
        Lexer* lexer = lexer_create(source);
        Token token = lexer_next_token(lexer);
        CHECK(token.type == TOKEN_STRING && lexer->error_count == 0, "%s string n=%d type=%d errors=%d", escape, n,
              (int)token.type, lexer->error_count);
        CHECK(token.value && (int)strlen(token.value) == n + width, "%s length n=%d length=%d", escape, n,
              token.value ? (int)strlen(token.value) : -1);
        CHECK(token.value && memcmp(token.value + n, expected, (size_t)width) == 0, "%s bytes n=%d", escape, n);
        Token ident = lexer_next_token(lexer);
        CHECK(ident.type == TOKEN_IDENTIFIER && strcmp(ident.value, "xyz") == 0, "%s ident n=%d", escape, n);
        CHECK(token.value && (int)strlen(token.value) == n + width, "%s length after ident n=%d length=%d", escape, n,
              token.value ? (int)strlen(token.value) : -1);
        lexer_destroy(lexer);
    }
}

int main(void) {
    check_print_keyword();
    check_escapes();
    check_unicode_string("\\u4E2D", 3, (const unsigned char*)"\xE4\xB8\xAD");
    check_unicode_string("\\U0001F600", 4, (const unsigned char*)"\xF0\x9F\x98\x80");
    return failures ? 1 : 0;
}
'''


def no_core():
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))


class FrontendRegressions(unittest.TestCase):
    def check_program(self, source, error=None, run=True, expected_exit=0, expected_stdout=None):
        if not COMPILER.is_file():
            self.skipTest(f"KrtC compiler not found at {COMPILER}")
        with tempfile.TemporaryDirectory(prefix="kairote-frontend-") as directory:
            work = Path(directory)
            libs = work / "libs"
            if not libs.exists() and (ROOT / "libs").is_dir():
                libs.symlink_to(ROOT / "libs")
            source_path = work / "Main.krt"
            binary = work / "Main"
            source_path.write_text(source)
            result = subprocess.run([str(COMPILER), str(source_path), "output", str(binary)], cwd=work,
                                    capture_output=True, text=True, timeout=60)
            output = result.stdout + result.stderr
            self.assertNotIn("[KrtMemoryError]", output, output + source)
            self.assertNotIn("AddressSanitizer", output, output + source)
            self.assertNotIn("runtime error:", output, output + source)
            if error is not None:
                self.assertNotEqual(result.returncode, 0, output + source)
                self.assertIn(error, output, output + source)
                self.assertFalse(binary.exists(), output)
                return
            self.assertEqual(result.returncode, 0, output + source)
            if not run:
                return
            try:
                executed = subprocess.run([str(binary)], capture_output=True, text=True, timeout=10,
                                          preexec_fn=no_core)
            except OSError as exc:
                self.skipTest(f"compiled binary cannot execute on this host: {exc}")
            self.assertEqual(executed.returncode, expected_exit,
                             f"exit={executed.returncode}\n{source}\n{executed.stderr}")
            if expected_stdout is not None:
                self.assertIn(expected_stdout, executed.stdout)

    def test_lexer_keyword_and_escape_regressions(self):
        compiler = os.environ.get("CC", "cc")
        with tempfile.TemporaryDirectory(prefix="kairote-lexer-harness-") as directory:
            harness = Path(directory) / "Harness.c"
            binary = Path(directory) / "Harness"
            harness.write_text(LEXER_HARNESS)
            command = [compiler, "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
                       "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
                       "-I" + str(ROOT / "Re.KrtC/src"), "-I" + str(ROOT / "Re.KrtC/Shared"),
                       str(harness), *[str(ROOT / path) for path in LEXER_SOURCES],
                       "-lpthread", "-lm", "-o", str(binary)]
            try:
                build = subprocess.run(command, capture_output=True, text=True, timeout=120)
            except OSError as exc:
                self.skipTest(f"C compiler unavailable: {exc}")
            self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
            environment = dict(os.environ, ASAN_OPTIONS="detect_leaks=0:halt_on_error=1",
                               UBSAN_OPTIONS="halt_on_error=1")
            executed = subprocess.run([str(binary)], capture_output=True, text=True, timeout=60,
                                      env=environment)
            self.assertEqual(executed.returncode, 0, executed.stdout + executed.stderr)

    def test_print_call_still_compiles_through_preprocessor_macro(self):
        self.check_program('using System;\nint main() {\n    print("hi");\n    return 0;\n}\n',
                           expected_stdout="hi")

    def test_delegate_and_named_argument_error_paths_report_no_memory_error(self):
        cases = [
            ("delegate int D;\nint main() { return 0; }\n", "expected '(' after delegate name"),
            ("int main() { delegate int D(int x; return 0; }\n", "expected ')' after delegate parameters"),
            ("int main() { f(x: ); return 0; }\n", "malformed call argument list"),
            ("int main() { f(x: 1, y: ); return 0; }\n", "malformed call argument list"),
        ]
        for source, diagnostic in cases:
            with self.subTest(source=source):
                self.check_program(source, error=diagnostic, run=False)

    def test_user_defined_pointer_declarations_parse_as_declarations(self):
        sources = [
            """class Foo { int32 x; }
Foo* identity(Foo* value) {
    unsafe(using krt.mem;) {
        Foo* copy = value;
        return copy;
    }
}
int main() { return 0; }
""",
            """class Box<T> { int32 value; }
Box<int32>* wrap(Box<int32>* value) {
    unsafe(using krt.mem;) {
        Box<int32>* copy = value;
        return copy;
    }
}
int main() { return 0; }
""",
            """class Outer { class Inner { int32 y; } }
Outer.Inner* pass(Outer.Inner* value) {
    unsafe(using krt.mem;) {
        Outer.Inner* copy = value;
        return copy;
    }
}
int main() { return 0; }
""",
        ]
        for source in sources:
            with self.subTest(source=source):
                self.check_program(source, run=False)
        self.check_program("""class Foo { int32 x; }
class Box<T> { int32 value; }
class Outer { class Inner { int32 y; } }
Foo*? makeFoo() { return null; }
Box<int32>*? makeBox() { return null; }
Outer.Inner*? makeInner() { return null; }
int main() {
    unsafe(using krt.mem;) {
        Foo*? p = null;
        Foo*? q = makeFoo();
        Box<int32>*? b = makeBox();
        Outer.Inner*? i = makeInner();
        if (p != null || q != null || b != null || i != null) { return 1; }
    }
    return 0;
}
""")

    def test_statement_level_multiplication_and_declaration_priority(self):
        self.check_program("""int main() {
    var a = 2; var b = 3; var c = 4;
    a * b + c;
    if (a != 2 || b != 3 || c != 4) { return 1; }
    return 0;
}
""")
        self.check_program("""int main() {
    var a = 2; var b = 3;
    a * b;
    return 0;
}
""", error="Pointer variable 'b' requires unsafe", run=False)


if __name__ == "__main__":
    unittest.main()
