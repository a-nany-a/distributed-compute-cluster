#!/bin/sh

# OSN Project Zenith - Teammate B test runner
# Run from the project root: ./tests/run_tests.sh

set -eu

TEST_DIR="tests"
CC="${CC:-gcc}"
TEST_BUILD="build/tests"
REPORT="$TEST_BUILD/test-results.txt"

PASS=0
FAIL=0
SKIP=0

mkdir -p "$TEST_BUILD"

echo "========================================"
echo " OSN Project Zenith - Test Runner"
echo "========================================"

# Compile a C test program.
compile_test() {
    source="$1"
    output="$2"
    shift 2

    printf "Compiling %-25s ... " "$source"

    if "$CC" -Wall -Wextra -std=c11 "$@" \
        "$TEST_DIR/$source" -o "$TEST_BUILD/$output"; then
        echo "PASS"
        PASS=$((PASS + 1))
    else
        echo "FAIL"
        FAIL=$((FAIL + 1))
    fi
}

echo
echo "=== Compiling test programs ==="

compile_test infinite_loop.c infinite_loop
compile_test memory_leaker.c memory_leaker
compile_test segfault.c segfault
compile_test divide_by_zero.c divide_by_zero
compile_test checkpoint_counter.c checkpoint_counter

# Compile networking test with the shared network implementation.
printf "Compiling %-25s ... " "test_sigpipe.c"

if "$CC" -Wall -Wextra -std=c11 -pthread \
    "$TEST_DIR/test_sigpipe.c" common/net.c \
    -o "$TEST_BUILD/test_sigpipe"; then
    echo "PASS"
    PASS=$((PASS + 1))
else
    echo "FAIL"
    FAIL=$((FAIL + 1))
fi

echo
echo "=== Building local eviction binaries ==="

for name in A B C; do
    compile_test eviction_test.c "eviction_$name" "-DPROGRAM_VARIANT='$name'"
done

for name in A B C; do
    file="$TEST_BUILD/eviction_$name"

    if [ ! -f "$file" ]; then
        echo "FAIL: $file is missing"
        FAIL=$((FAIL + 1))
        continue
    fi

    if [ "$(uname)" = "Darwin" ]; then
        size=$(stat -f%z "$file")
    else
        size=$(stat -c%s "$file")
    fi

    if [ "$size" -ge 650000 ]; then
        echo "PASS: $file ($size bytes)"
        PASS=$((PASS + 1))
    else
        echo "FAIL: $file is too small ($size bytes)"
        FAIL=$((FAIL + 1))
    fi
done

# Check that the three eviction binaries have distinct hashes.
if command -v shasum >/dev/null 2>&1; then
    hashes=$(shasum -a 1 "$TEST_BUILD"/eviction_A \
        "$TEST_BUILD"/eviction_B "$TEST_BUILD"/eviction_C |
        awk '{print $1}' | sort -u | wc -l | tr -d ' ')
elif command -v sha1sum >/dev/null 2>&1; then
    hashes=$(sha1sum "$TEST_BUILD"/eviction_A \
        "$TEST_BUILD"/eviction_B "$TEST_BUILD"/eviction_C |
        awk '{print $1}' | sort -u | wc -l | tr -d ' ')
else
    hashes=0
fi

if [ "$hashes" -eq 3 ]; then
    echo "PASS: eviction binaries have three distinct hashes"
    PASS=$((PASS + 1))
else
    echo "FAIL: could not verify three distinct eviction binaries"
    FAIL=$((FAIL + 1))
fi

echo
echo "=== SIGPIPE test ==="

if [ -x "$TEST_BUILD/test_sigpipe" ]; then
    if "$TEST_BUILD/test_sigpipe"; then
        PASS=$((PASS + 1))
    else
        echo "FAIL: SIGPIPE test"
        FAIL=$((FAIL + 1))
    fi
else
    echo "SKIP: SIGPIPE test was not compiled"
    SKIP=$((SKIP + 1))
fi

echo
echo "=== Teammate B loopback checks ==="
if make scheduler client && python3 "$TEST_DIR/test_teammate_b.py"; then
    PASS=$((PASS + 1))
else
    FAIL=$((FAIL + 1))
fi

# Record manual integration test results.
record_result() {
    description="$1"

    printf "%s [p/f/s]: " "$description"
    read answer

    case "$answer" in
        p|P|pass|PASS)
            echo "PASS: $description" >> "$REPORT"
            PASS=$((PASS + 1))
            ;;
        f|F|fail|FAIL)
            echo "FAIL: $description" >> "$REPORT"
            FAIL=$((FAIL + 1))
            ;;
        *)
            echo "SKIP: $description" >> "$REPORT"
            SKIP=$((SKIP + 1))
            ;;
    esac
}

echo
echo "========================================"
echo " Manual integration test checklist"
echo "========================================"
echo "These require the actual Scheduler and Workers."
echo

echo "SECTION 13 - Executable caching and LRU eviction"

record_result "Repeated submission gives cache hit"
record_result "Changed executable triggers new transfer"
record_result "Missing cached executable is retransferred"
record_result "Cached Worker preferred when idle"
record_result "Idle Worker preferred over busy cached Worker"
record_result "LRU eviction behaves as expected"

echo
echo "SECTION 14 - Checkpoint recovery"

record_result "Migration resumes from checkpoint"
record_result "Worker failure recovers from checkpoint"

echo
echo "========================================"
echo " Test summary"
echo "========================================"
echo "PASS: $PASS"
echo "FAIL: $FAIL"
echo "SKIP: $SKIP"

{
    echo
    echo "Run completed: $(date)"
    echo "PASS: $PASS | FAIL: $FAIL | SKIP: $SKIP"
} >> "$REPORT"

echo
echo "Results appended to $REPORT"

[ "$FAIL" -eq 0 ]