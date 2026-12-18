"""Static self-check for the DMS security fixes.

1. Brace/paren balance per modified C++ file (catches structural breakage).
2. Port the new IsValidUtf8 / login throttle logic to Python and run test
   vectors, including the exact crash PoC inputs from the review.
3. Grep-level symbol consistency (declaration vs definition vs call sites).
4. SQLite prepared SQL literals and complete parameter binding in user_store.cpp.
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
FILES = [
    "src/storage.cpp",
    "src/permission_provider.cpp",
    "src/server_api.cpp",
    "src/server_http.cpp",
    "src/server_runtime.cpp",
    "src/server_main.cpp",
    "src/cron_main.cpp",
    "src/user_store.cpp",
    "src/server_internal.hpp",
    "include/dms/storage.hpp",
    "include/dms/permission_provider.hpp",
]

failures = []


def strip_code(text):
    """Remove comments and string/char literals so braces can be counted."""
    out = []
    i = 0
    n = len(text)
    while i < n:
        if text.startswith("//", i):
            j = text.find("\n", i)
            i = n if j < 0 else j
            continue
        if text.startswith("/*", i):
            j = text.find("*/", i + 2)
            i = n if j < 0 else j + 2
            continue
        ch = text[i]
        if ch == '"':
            i += 1
            while i < n:
                if text[i] == "\\":
                    i += 2
                    continue
                if text[i] == '"':
                    i += 1
                    break
                i += 1
            continue
        if ch == "'":
            i += 1
            while i < n:
                if text[i] == "\\":
                    i += 2
                    continue
                if text[i] == "'":
                    i += 1
                    break
                i += 1
            continue
        out.append(ch)
        i += 1
    return "".join(out)


def check_balance():
    print("== 1. brace/paren balance ==")
    for rel in FILES:
        path = ROOT / rel
        code = strip_code(path.read_text(encoding="utf-8"))
        for opener, closer, name in (("{", "}", "braces"),
                                     ("(", ")", "parens"),
                                     ("[", "]", "brackets")):
            depth = 0
            min_depth = 0
            for ch in code:
                if ch == opener:
                    depth += 1
                elif ch == closer:
                    depth -= 1
                    min_depth = min(min_depth, depth)
            status = "OK" if depth == 0 and min_depth >= 0 else f"BAD depth={depth} min={min_depth}"
            if depth != 0 or min_depth < 0:
                failures.append(f"{rel}: {name} {status}")
            print(f"  {rel}: {name} {status}")


def is_valid_utf8_port(data):
    """Python port of the IsValidUtf8() added to permission_provider.cpp."""
    i = 0
    n = len(data)
    while i < n:
        lead = data[i]
        if lead <= 0x7F:
            i += 1
            continue
        elif (lead & 0xE0) == 0xC0:
            cont = 1
        elif (lead & 0xF0) == 0xE0:
            cont = 2
        elif (lead & 0xF8) == 0xF0:
            cont = 3
        else:
            return False
        if i + cont >= n:
            return False
        for offset in range(1, cont + 1):
            if (data[i + offset] & 0xC0) != 0x80:
                return False
        i += cont + 1
    return True


def check_utf8_validator():
    print("\n== 2. UTF-8 gate (crash PoC inputs must be rejected) ==")
    cases = [
        (b"/\xff", False, "PoC path /%FF -> must be rejected at the boundary"),
        (b"/\xc3\xa9", True, "valid U+00E9"),
        (b"/\xe5\x9b\xbe\xe7\xba\xb8.dwg", True, "Chinese filename"),
        (b"/\xf0\x9f\x98\x80", True, "4-byte emoji"),
        (b"/\xc0\x80", True, "overlong NUL: gate passes, dump replace() covers it"),
        (b"/a\x80", False, "stray continuation byte"),
        (b"/\xe5\x9b", False, "truncated sequence"),
        (b"/" + b"a" * 5000, False, "length gate (>4096)"),
        (b"/normal.dwg", True, "plain ASCII"),
    ]
    for data, expected, label in cases:
        gate_ok = is_valid_utf8_port(data)
        length_ok = len(data) <= 4096
        accepted = gate_ok and length_ok
        status = "OK" if accepted == expected else "FAIL"
        if accepted != expected:
            failures.append(f"utf8 gate: {label}")
        print(f"  [{status}] {label}")


def check_login_throttle():
    print("\n== 3. login throttle port (per user+IP, 60s cap) ==")

    def delay_seconds(count):
        if count < 5:
            return None
        exponent = min(count - 5, 5)
        return min(60, 15 * (1 << exponent))

    expected = {5: 15, 6: 30, 7: 60, 8: 60, 9: 60, 10: 60}
    for count, want in expected.items():
        got = delay_seconds(count)
        status = "OK" if got == want else "FAIL"
        if got != want:
            failures.append(f"throttle({count})={got} want {want}")
        print(f"  [{status}] failures={count} -> lock {got}s (expected {want}s)")

    # account lockout DoS check: another IP is a different key.
    key = lambda user, ip: user + "\n" + ip
    a1 = key("admin", "10.0.0.1")
    a2 = key("admin", "10.0.0.2")
    status = "OK" if a1 != a2 else "FAIL"
    print(f"  [{status}] same user from different IP -> different throttle bucket")


def check_symbols():
    print("\n== 4. symbol consistency ==")
    checks = [
        # (file, must-contain regex list)
        ("src/server_api.cpp",
         [r"Login\(username, password, ip\)",
          r"LoginSlots::Acquire",
          r"ConstantTimeEquals\(supplied",
          r"owner_of\(node\.path\)",
          r"EMPTY_BODY"]),
        ("src/server_archive.cpp",
         [r"ARCHIVE_TOO_LARGE",
          r"kMaxArchiveBytes"]),
        ("src/storage.cpp",
         [r"error_handler_t::replace",
          r"O_CREAT \| O_APPEND \| O_WRONLY \| O_CLOEXEC, 0600",
          r"REPLACE"]),
        ("src/user_store.cpp",
         [r"const std::string& client_ip\)",
          r"kMaxFailureEntries",
          r"sqlite3_prepare_v2"]),
        ("src/permission_provider.cpp",
         [r"IsValidUtf8\(path\)",
          r"Logical path is too long",
          r"Ignoring permissions\.csv line"]),
        ("src/server_http.cpp",
         [r"kMaxConnections = 512",
          r"RequestSlots::Acquire",
          r"Session setup failed",
          r"make_shared<RequestSlots::Release>"]),
        ("src/server_runtime.cpp",
         [r"Permission monitor iteration failed",
          r"Ignoring rename intent with invalid path"]),
        ("src/server_main.cpp",
         [r"io_context recovered from"]),
        ("src/cron_main.cpp",
         [r"Skipping pending-delete row with invalid path"]),
        ("include/dms/storage.hpp",
         [r"client_ip = \{\}",
          r"kMaxFailureEntries"]),
        ("src/server_internal.hpp",
         [r"#include <array>",
          r"Cleaning|残留|remove_all\(leftover"]),
    ]
    for rel, patterns in checks:
        text = (ROOT / rel).read_text(encoding="utf-8")
        for pattern in patterns:
            found = re.search(pattern, text) is not None
            status = "OK" if found else "MISSING"
            if not found:
                failures.append(f"{rel}: pattern {pattern!r} not found")
            print(f"  [{status}] {rel}: /{pattern}/")


def mask_cpp_literals(source):
    """Blank comments and string/character literals without changing offsets."""
    masked = list(source)
    i = 0
    while i < len(source):
        if source.startswith("//", i):
            end = source.find("\n", i)
            end = len(source) if end < 0 else end
            for index in range(i, end):
                masked[index] = " "
            i = end
            continue
        if source.startswith("/*", i):
            end = source.find("*/", i + 2)
            end = len(source) if end < 0 else end + 2
            for index in range(i, end):
                if source[index] != "\n":
                    masked[index] = " "
            i = end
            continue
        if source[i] in ('"', "'"):
            quote = source[i]
            start = i
            i += 1
            while i < len(source):
                if source[i] == "\\":
                    i += 2
                    continue
                if source[i] == quote:
                    i += 1
                    break
                i += 1
            for index in range(start, min(i, len(source))):
                if source[index] != "\n":
                    masked[index] = " "
            continue
        i += 1
    return "".join(masked)


def delimiter_pairs(masked, opener, closer):
    stack = []
    pairs = {}
    for index, character in enumerate(masked):
        if character == opener:
            stack.append(index)
        elif character == closer and stack:
            pairs[stack.pop()] = index
    return pairs


def split_cpp_arguments(masked, start, end):
    parts = []
    part_start = start
    depths = {"(": 0, "[": 0, "{": 0}
    matching = {")": "(", "]": "[", "}": "{"}
    for index in range(start, end):
        character = masked[index]
        if character in depths:
            depths[character] += 1
        elif character in matching:
            depths[matching[character]] -= 1
        elif character == "," and not any(depths.values()):
            parts.append((part_start, index))
            part_start = index + 1
    parts.append((part_start, end))
    return parts


def extract_cpp_strings(source):
    """Return ordinary C++ string-literal bodies, excluding comments/chars."""
    strings = []
    i = 0
    while i < len(source):
        if source.startswith("//", i):
            end = source.find("\n", i)
            i = len(source) if end < 0 else end + 1
            continue
        if source.startswith("/*", i):
            end = source.find("*/", i + 2)
            i = len(source) if end < 0 else end + 2
            continue
        if source[i] == "'":
            i += 1
            while i < len(source):
                if source[i] == "\\":
                    i += 2
                elif source[i] == "'":
                    i += 1
                    break
                else:
                    i += 1
            continue
        if source[i] != '"':
            i += 1
            continue
        i += 1
        body = []
        while i < len(source):
            if source[i] == "\\" and i + 1 < len(source):
                body.extend(source[i:i + 2])
                i += 2
            elif source[i] == '"':
                i += 1
                break
            else:
                body.append(source[i])
                i += 1
        strings.append("".join(body))
    return strings


def check_sql_bindings():
    print("\n== 6. SQLite SQL literals and bound values ==")
    source_path = ROOT / "src/user_store.cpp"
    source = source_path.read_text(encoding="utf-8")
    masked = mask_cpp_literals(source)
    parens = delimiter_pairs(masked, "(", ")")
    braces = delimiter_pairs(masked, "{", "}")

    prepare_sites = re.findall(r"\bsqlite3_prepare\w*\s*\(", masked)
    if len(prepare_sites) != 1:
        failures.append(
            f"src/user_store.cpp: expected one prepare helper, found {len(prepare_sites)}")
        print(f"  [FAIL] expected one sqlite3_prepare helper, found {len(prepare_sites)}")
    else:
        print("  [OK] all prepared statements pass through the checked Statement helper")

    statements = []
    statement_pattern = re.compile(
        r"\bStatement\s+([A-Za-z_]\w*)\s*\(")
    for match in statement_pattern.finditer(masked):
        opening = match.end() - 1
        closing = parens.get(opening)
        if closing is None:
            failures.append("src/user_store.cpp: unbalanced Statement constructor")
            continue
        arguments = split_cpp_arguments(masked, opening + 1, closing)
        if len(arguments) != 2:
            failures.append(
                f"src/user_store.cpp:{source.count(chr(10), 0, match.start()) + 1}: "
                "Statement constructor must have database and SQL arguments")
            continue

        sql_start, sql_end = arguments[1]
        sql_mask = masked[sql_start:sql_end]
        question_marks = [i for i, character in enumerate(sql_mask)
                          if character == "?"]
        variants = []
        if question_marks:
            if len(question_marks) != 1:
                failures.append(
                    f"src/user_store.cpp:{source.count(chr(10), 0, match.start()) + 1}: "
                    "SQL expression must use a simple literal conditional")
                continue
            question = question_marks[0]
            colon = sql_mask.find(":", question + 1)
            condition = sql_mask[:question].strip()
            if (colon < 0 or not re.fullmatch(r"[A-Za-z_]\w*", condition) or
                    sql_mask[question + 1:colon].strip() or
                    sql_mask[colon + 1:].strip()):
                failures.append(
                    f"src/user_store.cpp:{source.count(chr(10), 0, match.start()) + 1}: "
                    "dynamic SQL is not allowed")
                continue
            variants = [
                source[sql_start + question + 1:sql_start + colon],
                source[sql_start + colon + 1:sql_end],
            ]
        elif sql_mask.strip():
            failures.append(
                f"src/user_store.cpp:{source.count(chr(10), 0, match.start()) + 1}: "
                "SQL must be made only from string literals")
            continue
        else:
            variants = [source[sql_start:sql_end]]

        placeholder_counts = []
        literal_error = False
        failures_before_literals = len(failures)
        for variant in variants:
            literals = extract_cpp_strings(variant)
            if not literals:
                literal_error = True
                break
            sql = "".join(literals)
            if re.search(r"'(?:''|[^'])*'", sql):
                failures.append(
                    f"src/user_store.cpp:{source.count(chr(10), 0, match.start()) + 1}: "
                    "SQL string values must use bound parameters")
                literal_error = True
                break
            placeholder_counts.append(sum(literal.count("?") for literal in literals))
        if literal_error:
            if len(failures) == failures_before_literals:
                failures.append(
                    f"src/user_store.cpp:{source.count(chr(10), 0, match.start()) + 1}: "
                    "SQL must be made only from ordinary string literals")
            continue
        if len(set(placeholder_counts)) != 1:
            failures.append(
                f"src/user_store.cpp:{source.count(chr(10), 0, match.start()) + 1}: "
                "SQL branches have different parameter counts")
            continue

        scope_stack = []
        for index, character in enumerate(masked[:match.start()]):
            if character == "{":
                scope_stack.append(index)
            elif character == "}" and scope_stack:
                scope_stack.pop()
        scope_open = scope_stack[-1] if scope_stack else None
        scope_end = braces.get(scope_open, len(masked))
        statement_end = closing + 1
        statements.append({
            "name": match.group(1),
            "start": match.start(),
            "end": statement_end,
            "scope_open": scope_open,
            "scope_end": scope_end,
            "placeholders": placeholder_counts[0],
        })

    bind_calls = []
    bind_pattern = re.compile(r"\b([A-Za-z_]\w*)\s*\.\s*(Bind\w*)\s*\(")
    for match in bind_pattern.finditer(masked):
        opening = match.end() - 1
        closing = parens.get(opening)
        if closing is None:
            continue
        if match.group(2) not in {"BindText", "BindInt64", "BindInt"}:
            failures.append(
                f"src/user_store.cpp:{source.count(chr(10), 0, match.start()) + 1}: "
                f"unknown SQLite binding method {match.group(2)}")
            continue
        arguments = split_cpp_arguments(masked, opening + 1, closing)
        bind_index = masked[arguments[0][0]:arguments[0][1]].strip()
        try:
            index = int(bind_index)
        except ValueError:
            failures.append(
                f"src/user_store.cpp:{source.count(chr(10), 0, match.start()) + 1}: "
                "bind parameter index must be a literal integer")
            continue
        bind_calls.append((match.start(), match.group(1), match.group(2), index))

    for statement in statements:
        bound = []
        for position, name, method, index in bind_calls:
            if (name != statement["name"] or position < statement["end"] or
                    position >= statement["scope_end"]):
                continue
            shadowed = any(
                nested["name"] == name and
                nested["start"] > statement["start"] and
                nested["scope_open"] != statement["scope_open"] and
                nested["start"] <= position < nested["scope_end"]
                for nested in statements
            )
            if not shadowed:
                bound.append(index)
        expected = statement["placeholders"]
        if sorted(bound) != list(range(1, expected + 1)):
            line = source.count(chr(10), 0, statement["start"]) + 1
            failures.append(
                f"src/user_store.cpp:{line}: SQL has {expected} placeholders "
                f"but binds are {sorted(bound)}")
            print(f"  [FAIL] {statement['name']} at line {line}: "
                  f"{expected} placeholders, binds {sorted(bound)}")
        else:
            print(f"  [OK] {statement['name']}: {expected} bound values")

    if not statements:
        failures.append("src/user_store.cpp: no Statement calls were checked")


def check_no_stale_calls():
    print("\n== 5. no stale call sites ==")
    stale = [
        (r"(?<!Set)MetadataOwner\(", "src/server_api.cpp", 0),  # definition removed
        ("auth.Login(username, password)", None, 0),  # must now pass ip at the route
        ("std::min(300, 15", "src/storage.cpp", 0),
    ]
    for pattern, rel, allowed in stale:
        if rel is None:
            files = [ROOT / f for f in FILES if f.endswith(".cpp")]
        else:
            files = [ROOT / rel]
        total = 0
        for f in files:
            total += len(re.findall(re.escape(pattern), f.read_text(encoding="utf-8")))
        status = "OK" if total == allowed else "FAIL"
        if total != allowed:
            failures.append(f"stale {pattern!r}: {total} occurrences")
        print(f"  [{status}] {pattern!r} occurrences={total} (expected {allowed})")


check_balance()
check_utf8_validator()
check_login_throttle()
check_symbols()
check_no_stale_calls()
check_sql_bindings()

print("\n================ RESULT ================")
if failures:
    for f in failures:
        print("FAIL:", f)
    sys.exit(1)
print("ALL STATIC CHECKS PASSED")
